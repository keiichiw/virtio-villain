/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0024: Resources of ACPI devices are valid and do not conflict.
 *
 * ACPI 6.6 section 6.2.2 describes the resources that a device decodes in
 * _CRS with the descriptors of section 6.4. A present and enabled device
 * decodes them, section 6.3.7, so two devices cannot claim the same address,
 * no device other than a memory device can claim usable RAM and none can lie
 * in a memory window of a PCI host bridge that it does not belong to, since
 * the OS may place a BAR there. Motherboard resources of PNP0C02 devices
 * reserve ranges for others and are only notes when they overlap. I/O port
 * windows of host bridges cover legacy devices on every PC, so only memory
 * windows count.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/device.h"
#include "machine/guest.h"

#define MAX_RAM 64
#define MOTHERBOARD "PNP0C02"
#define MEMORY_DEVICE "PNP0C80"

static int host_bridge(const struct machine_acpi_device *device)
{
    return machine_acpi_device_is(device, "PNP0A03") || machine_acpi_device_is(device, "PNP0A08");
}

static int active(const struct machine_acpi_device *device)
{
    return (device->status & (ACPI_STA_PRESENT | ACPI_STA_ENABLED)) ==
           (ACPI_STA_PRESENT | ACPI_STA_ENABLED);
}

/* Return 1 and the range that resource claims in memory or, for io, in I/O space. */
static int range(const struct machine_resource *resource, int io, uint64_t *start, uint64_t *end)
{
    int match = io ? resource->kind == RESOURCE_IO_PORT || resource->kind == RESOURCE_IO
                   : resource->kind == RESOURCE_MEMORY32 || resource->kind == RESOURCE_MEMORY;
    if (!match || !resource->length)
        return 0;
    *start = resource->minimum;
    *end = resource->minimum + resource->length - 1;
    return 1;
}

static int below(const struct machine_acpi_device *device,
                 const struct machine_acpi_device *parent)
{
    size_t length = strlen(parent->path);
    return !strncmp(device->path, parent->path, length) && device->path[length] == '.';
}

static unsigned check_pair(const struct machine_acpi_device *a,
                           const struct machine_acpi_device *b)
{
    unsigned failures = 0;
    int bridges = host_bridge(a) || host_bridge(b);
    /* Host bridge windows against each other are the subject of PCIE0005. */
    if ((host_bridge(a) && host_bridge(b)) || below(a, b) || below(b, a))
        return 0;
    for (int io = 0; io < 2; ++io)
        for (int i = 0; i < a->resource_count; ++i)
            for (int j = 0; j < b->resource_count; ++j) {
                uint64_t first, last, start, end;
                if (!range(&a->resources[i], io, &first, &last) ||
                    !range(&b->resources[j], io, &start, &end) || first > end || start > last)
                    continue;
                if (machine_acpi_device_is(a, MOTHERBOARD) ||
                    machine_acpi_device_is(b, MOTHERBOARD) || (io && bridges))
                    continue;
                MACHINE_REPORT(failures, "%s claims %s 0x%" PRIx64 " to 0x%" PRIx64 " and %s"
                               " claims 0x%" PRIx64 " to 0x%" PRIx64, a->path,
                               io ? "I/O ports" : "memory", first, last, b->path, start, end);
            }
    return failures;
}

static unsigned check_device(const struct machine_acpi_device *device,
                             const struct machine_range *ram, size_t ram_count)
{
    unsigned failures = 0;
    for (int i = 0; i < device->resource_count; ++i) {
        const struct machine_resource *resource = &device->resources[i];
        const char *invalid = resource->address_space ? machine_resource_invalid(resource) : NULL;
        if (invalid)
            MACHINE_REPORT(failures, "%s descriptor %d: %s", device->path, i, invalid);
        uint64_t start, end;
        if (range(resource, 1, &start, &end) && end > UINT16_MAX)
            MACHINE_REPORT(failures, "%s claims I/O ports up to 0x%" PRIx64, device->path, end);
        if (host_bridge(device) || machine_acpi_device_is(device, MEMORY_DEVICE) ||
            !range(resource, 0, &start, &end))
            continue;
        for (size_t r = 0; r < ram_count; ++r)
            if (start <= ram[r].end && ram[r].start <= end)
                MACHINE_REPORT(failures, "%s claims 0x%" PRIx64 " to 0x%" PRIx64 ", which is"
                               " usable RAM", device->path, start, end);
    }
    return failures;
}

static test_result_t device_resources(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    struct machine_acpi_device *devices;
    struct machine_range ram[MAX_RAM];
    size_t count, ram_count;
    int firmware;
    if (machine_ram_ranges(ram, MAX_RAM, &ram_count, &firmware, error, sizeof(error)) < 0 ||
        machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = machine_acpi_devices(&debugger, &devices, &count, error, sizeof(error));
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    unsigned failures = 0, checked = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!active(&devices[i]) || devices[i].resource_count <= 0)
            continue;
        ++checked;
        failures += check_device(&devices[i], ram, ram_count);
        for (size_t j = i + 1; j < count; ++j)
            if (active(&devices[j]))
                failures += check_pair(&devices[i], &devices[j]);
    }
    free(devices);
    printf(RIG_TAG "-note %u of %zu devices are enabled and have resources\n", checked, count);
    if (!checked)
        TSKIP("no enabled device has a _CRS");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0024, device_resources,
                      "Resources of ACPI devices are valid and do not conflict",
                      MACHINE_ACPI_6_6, "6.2.2");
