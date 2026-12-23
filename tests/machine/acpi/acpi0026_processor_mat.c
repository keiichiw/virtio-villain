/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0026: _MAT of a processor device agrees with the MADT.
 *
 * ACPI 6.6 section 6.2.11 returns interrupt controller structures in the
 * format of the MADT from _MAT. Below a processor device the structures
 * whose processor UID equals the _UID of the device describe that processor.
 * Each of them must have the length and the APIC ID of the MADT structure of
 * the same type and UID. A processor that is present and enabled needs its
 * Enabled flag, Table 5.23, before the OS can use it. The sidecar boots the
 * VM with one of two CPUs and adds the second, so the test checks every _MAT
 * before and after the hotplug.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/device.h"
#include "machine/guest.h"
#include "machine/host.h"

#define LOCAL_APIC 0
#define LOCAL_X2APIC 9
#define ENABLED 0x1u
#define TIMEOUT_MS 10000

struct processor {
    uint8_t type, length;
    uint32_t uid, id, flags;
};

/* Decode a processor structure. Return 0 for other types. */
static int decode(const uint8_t *data, struct processor *processor)
{
    *processor = (struct processor){.type = data[0], .length = data[1]};
    if (data[0] == LOCAL_APIC && data[1] >= 8) {
        processor->uid = data[2];
        processor->id = data[3];
        memcpy(&processor->flags, data + 4, 4);
        return 1;
    }
    if (data[0] == LOCAL_X2APIC && data[1] >= 16) {
        memcpy(&processor->id, data + 4, 4);
        memcpy(&processor->flags, data + 8, 4);
        memcpy(&processor->uid, data + 12, 4);
        return 1;
    }
    return 0;
}

static int madt_entry(const uint8_t *madt, size_t size, const struct processor *wanted,
                      struct processor *entry)
{
    for (size_t at = ACPI_MADT_ENTRIES; at + 2 <= size && madt[at + 1] >= 2 &&
         madt[at + 1] <= size - at; at += madt[at + 1])
        if (decode(madt + at, entry) && entry->type == wanted->type && entry->uid == wanted->uid)
            return 1;
    return 0;
}

static unsigned check_mat(const struct machine_acpi_device *device, const uint8_t *mat,
                          size_t length, const uint8_t *madt, size_t madt_size)
{
    unsigned failures = 0, own = 0;
    for (size_t at = 0; at < length; at += mat[at + 1]) {
        struct processor processor, entry;
        if (length - at < 2 || mat[at + 1] < 2 || mat[at + 1] > length - at) {
            MACHINE_REPORT(failures, "%s._MAT has a structure at offset %zu that exceeds its"
                           " %zu bytes", device->path, at, length);
            return failures;
        }
        if (!decode(mat + at, &processor) || processor.uid != device->uid)
            continue;
        ++own;
        if (!madt_entry(madt, madt_size, &processor, &entry))
            MACHINE_REPORT(failures, "%s._MAT has type %u for UID %" PRIu32 ", which the MADT"
                           " does not have", device->path, processor.type, processor.uid);
        else if (entry.id != processor.id || entry.length != processor.length)
            MACHINE_REPORT(failures, "%s._MAT has APIC ID %" PRIu32 " and length %u, the MADT"
                           " has %" PRIu32 " and %u for UID %" PRIu32, device->path,
                           processor.id, processor.length, entry.id, entry.length,
                           processor.uid);
        if ((device->status & ACPI_STA_ENABLED) && !(processor.flags & ENABLED))
            MACHINE_REPORT(failures, "%s is enabled, but its _MAT has flags 0x%" PRIx32
                           " without Enabled", device->path, processor.flags);
    }
    if (!own)
        MACHINE_REPORT(failures, "%s._MAT has no structure for its _UID %" PRIu64, device->path,
                       device->uid);
    return failures;
}

/* Check every _MAT. active returns the number of enabled processor devices with one. */
static int check_all(struct machine_acpidbg *debugger, const uint8_t *madt, size_t madt_size,
                     unsigned *checked, unsigned *active, unsigned *failures, char *error,
                     size_t error_size)
{
    struct machine_acpi_device *devices;
    size_t count;
    *checked = *active = 0;
    if (machine_acpi_devices(debugger, &devices, &count, error, error_size) < 0)
        return -1;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        char path[160];
        struct machine_acpi_value value;
        if (!machine_acpi_device_is(&devices[i], "ACPI0007"))
            continue;
        snprintf(path, sizeof(path), "%s._MAT", devices[i].path);
        status = machine_acpidbg_evaluate(debugger, path, NULL, &value, error, error_size);
        if (status < 0)
            break;
        if (value.returned && value.buffer) {
            ++*checked;
            *active += (devices[i].status & ACPI_STA_ENABLED) != 0;
            *failures += check_mat(&devices[i], value.buffer, value.length, madt, madt_size);
        }
        machine_acpi_value_release(&value);
    }
    free(devices);
    return status;
}

static int second_present(void *context)
{
    (void)context;
    return access("/sys/devices/system/cpu/cpu1", F_OK) == 0;
}

static test_result_t processor_mat(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    size_t size;
    unsigned checked = 0, active = 0, later = 0, failures = 0;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, sizeof(error));
    if (!madt || machine_acpidbg_open(&debugger, error, sizeof(error)) < 0) {
        free(madt);
        TINFRA("%s", error);
    }
    int added = 1;
    int status = check_all(&debugger, madt, size, &checked, &active, &failures, error,
                           sizeof(error));
    if (status == 0 && checked && machine_host_available()) {
        machine_host_request("cpu-add");
        added = machine_wait(second_present, NULL, TIMEOUT_MS);
        if (added)
            status = check_all(&debugger, madt, size, &checked, &later, &failures, error,
                               sizeof(error));
        printf(RIG_TAG "-note %u of %u processor devices are enabled before and %u after the"
               " hotplug\n", active, checked, later);
        if (added && status == 0 && later != active + 1)
            MACHINE_REPORT(failures, "%u processor devices are enabled after the hotplug,"
                           " expected %u", later, active + 1);
    }
    machine_acpidbg_close(&debugger);
    free(madt);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no processor device has a _MAT");
    if (!added)
        TFAIL("CPU 1 did not become present within 10 s of the host adding it");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0026, processor_mat, "_MAT of a processor device agrees with the MADT",
                      MACHINE_ACPI_6_6, "6.2.11");
