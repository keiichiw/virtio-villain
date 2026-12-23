/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0023: Memory that the host adds appears as a memory device.
 *
 * ACPI 6.6 section 9.11 describes memory that comes and goes at runtime with
 * PNP0C80 devices. Section 9.11.1 gives a device for such memory a _STA and
 * an _EJ0 or a _DIS method. The sidecar adds memory while the guest runs.
 * Within 10 s one more device must become present and enabled, section
 * 6.3.7. Its _CRS must describe the added size in one or more ranges outside
 * the RAM of the boot memory map, and those ranges must hold data. Linux must
 * add them to its memory. When the device has an _EJ0 method, the sidecar
 * removes the memory again, and the device must no longer be present once
 * Linux ejected it.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/device.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"

#define ADDED (UINT64_C(256) << 20)
#define TIMEOUT_MS 10000
#define REMOVE_TIMEOUT_MS 30000
#define MAX_RAM 64
#define ACTIVE (ACPI_STA_PRESENT | ACPI_STA_ENABLED)

struct slot {
    struct machine_acpi_device *devices;
    size_t count;
    struct machine_acpidbg *debugger;
    /* The device to watch, or -1 for any device that was not active before */
    int index;
    char error[MACHINE_ERROR_SIZE];
};

static int status_of(struct slot *slot, size_t i, uint64_t *status)
{
    char path[160];
    struct machine_acpi_value value;
    snprintf(path, sizeof(path), "%s._STA", slot->devices[i].path);
    if (machine_acpidbg_evaluate(slot->debugger, path, NULL, &value, slot->error,
                                 sizeof(slot->error)) < 0)
        return -1;
    *status = value.integer_count ? value.integers[0] : 0;
    machine_acpi_value_release(&value);
    return 0;
}

static int appeared(void *context)
{
    struct slot *slot = context;
    for (size_t i = 0; i < slot->count; ++i) {
        uint64_t status;
        if (!machine_acpi_device_is(&slot->devices[i], "PNP0C80") ||
            (slot->devices[i].status & ACTIVE) == ACTIVE)
            continue;
        if (status_of(slot, i, &status) < 0)
            return -1;
        if ((status & ACTIVE) == ACTIVE) {
            slot->index = (int)i;
            return 1;
        }
    }
    return 0;
}

static int disappeared(void *context)
{
    struct slot *slot = context;
    uint64_t status;
    if (status_of(slot, (size_t)slot->index, &status) < 0)
        return -1;
    return !(status & ACPI_STA_PRESENT);
}

/* Return 1 when the namespace has object below the device. */
static int has_object(struct slot *slot, const char *path, const char *object)
{
    char **paths, name[160];
    size_t count;
    int found = 0;
    snprintf(name, sizeof(name), "%s.%s", path, object);
    if (machine_acpidbg_find(slot->debugger, object, &paths, &count, slot->error,
                             sizeof(slot->error)) < 0)
        return -1;
    for (size_t i = 0; i < count; ++i)
        found |= !strcmp(paths[i], name);
    machine_acpidbg_paths_release(paths, count);
    return found;
}

static int covered(void *context)
{
    const struct machine_resource *range = context;
    char error[MACHINE_ERROR_SIZE];
    return machine_iomem_ram_overlap("/proc/iomem", range->minimum,
                                     range->minimum + range->length - 1, error, sizeof(error));
}

/* Write "online_movable" to every memory block of range, so Linux can give it back. */
static unsigned online(const struct machine_resource *range)
{
    char path[96], text[32] = "";
    unsigned long long block = 0;
    unsigned done = 0;
    FILE *stream = fopen("/sys/devices/system/memory/block_size_bytes", "re");
    if (!stream || !fgets(text, sizeof(text), stream) || sscanf(text, "%llx", &block) != 1)
        block = 0;
    if (stream)
        fclose(stream);
    for (uint64_t at = range->minimum; block && at < range->minimum + range->length;
         at += block) {
        snprintf(path, sizeof(path), "/sys/devices/system/memory/memory%llu/state",
                 at / block);
        stream = fopen(path, "we");
        if (!stream)
            continue;
        int written = fputs("online_movable", stream) >= 0;
        done += !fclose(stream) && written;
    }
    return done;
}

static unsigned check_ranges(const struct machine_acpi_device *device,
                             const struct machine_range *ram, size_t ram_count, char *error,
                             size_t error_size)
{
    unsigned failures = 0;
    uint64_t total = 0;
    for (int i = 0; i < device->resource_count; ++i) {
        const struct machine_resource *range = &device->resources[i];
        if (range->kind != RESOURCE_MEMORY && range->kind != RESOURCE_MEMORY32)
            continue;
        uint64_t end = range->minimum + range->length - 1;
        const char *invalid = range->address_space ? machine_resource_invalid(range) : NULL;
        printf(RIG_TAG "-note %s decodes 0x%" PRIx64 " to 0x%" PRIx64 "\n", device->path,
               range->minimum, end);
        total += range->length;
        if (invalid)
            MACHINE_REPORT(failures, "%s: %s", device->path, invalid);
        for (size_t r = 0; r < ram_count; ++r)
            if (range->minimum <= ram[r].end && ram[r].start <= end)
                MACHINE_REPORT(failures, "%s decodes 0x%" PRIx64 " to 0x%" PRIx64 ", which"
                               " overlaps the RAM of the boot memory map", device->path,
                               range->minimum, end);
        const uint64_t addresses[] = {range->minimum, range->minimum + range->length / 2,
                                      end - 3};
        for (size_t a = 0; a < 3; ++a) {
            uint32_t value = 0, pattern = 0x6d656d00u + (uint32_t)a;
            if (machine_phys_try_write32(addresses[a], pattern, error, error_size) != 1 ||
                machine_phys_try_read32(addresses[a], &value, error, error_size) != 1 ||
                value != pattern)
                MACHINE_REPORT(failures, "added memory at 0x%" PRIx64 " reads 0x%08" PRIx32
                               " after a write of 0x%08" PRIx32, addresses[a], value, pattern);
        }
    }
    if (total != ADDED)
        MACHINE_REPORT(failures, "%s decodes %" PRIu64 " MiB, but the host added %" PRIu64
                       " MiB", device->path, total >> 20, ADDED >> 20);
    return failures;
}

static test_result_t run(struct slot *slot, const struct machine_range *ram, size_t ram_count)
{
    struct machine_acpi_device *added = NULL;
    char error[MACHINE_ERROR_SIZE];
    size_t count;
    unsigned failures = 0;
    machine_host_request("memory-add");
    int found = machine_wait(appeared, slot, TIMEOUT_MS);
    if (found < 0)
        TINFRA("%s", slot->error);
    if (!found)
        TFAIL("no further PNP0C80 device became present within %d s of the host adding memory",
              TIMEOUT_MS / 1000);
    const char *path = slot->devices[slot->index].path;
    int eject = has_object(slot, path, "_EJ0"), disable = has_object(slot, path, "_DIS");
    if (eject < 0 || disable < 0)
        TINFRA("%s", slot->error);
    if (!eject && !disable)
        MACHINE_REPORT(failures, "%s describes memory that the host adds at runtime, but has"
                       " neither _EJ0 nor _DIS", path);
    if (machine_acpi_devices(slot->debugger, &added, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct machine_acpi_device device = {.resource_count = 0};
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(added[i].path, path))
            device = added[i];
    free(added);
    failures += check_ranges(&device, ram, ram_count, error, sizeof(error));
    unsigned blocks = 0;
    for (int i = 0; i < device.resource_count; ++i) {
        struct machine_resource *range = &device.resources[i];
        if (range->kind != RESOURCE_MEMORY && range->kind != RESOURCE_MEMORY32)
            continue;
        if (machine_wait(covered, range, TIMEOUT_MS) != 1)
            MACHINE_REPORT(failures, "Linux did not add the memory of %s within %d s", path,
                           TIMEOUT_MS / 1000);
        blocks += online(range);
    }
    printf(RIG_TAG "-note %u memory blocks are online\n", blocks);
    if (!eject || failures)
        return failures ? TEST_FAIL : TEST_PASS;
    machine_host_request("memory-remove");
    int gone = machine_wait(disappeared, slot, REMOVE_TIMEOUT_MS);
    if (gone < 0)
        TINFRA("%s", slot->error);
    if (!gone)
        TFAIL("%s is still present %d s after the host asked to remove it", path,
              REMOVE_TIMEOUT_MS / 1000);
    return TEST_PASS;
}

static test_result_t memory_hotplug(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    struct machine_range ram[MAX_RAM];
    size_t ram_count;
    int firmware;
    if (!machine_host_available())
        TSKIP("the sidecar cannot add memory on this VMM");
    if (machine_ram_ranges(ram, MAX_RAM, &ram_count, &firmware, error, sizeof(error)) < 0 ||
        machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct slot slot = {.debugger = &debugger, .index = -1};
    test_result_t result = TEST_INFRA;
    if (machine_acpi_devices(&debugger, &slot.devices, &slot.count, error, sizeof(error)) < 0) {
        printf(RIG_TAG "-infra %s\n", error);
    } else {
        result = run(&slot, ram, ram_count);
        free(slot.devices);
    }
    machine_acpidbg_close(&debugger);
    return result;
}

REGISTER_MACHINE_TEST(ACPI0023, memory_hotplug,
                      "Memory that the host adds appears as a memory device",
                      MACHINE_ACPI_6_6, "9.11");
