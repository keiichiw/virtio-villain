/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0025: Devices with a common ID have different _UID values.
 *
 * ACPI 6.6 section 6.1.12 requires a _UID that is unique across all devices
 * with a common _HID or _CID. The object is required when a device has no
 * other way to report a persistent unique ID, which leaves out a device
 * alone with its IDs and devices with an _ADR. Processor devices with the
 * _HID ACPI0007 need an Integer, because the MADT refers to it. The test
 * compares the _HID and every _CID of all devices in the namespace, present
 * or not.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/device.h"
#include "machine/guest.h"

/* Return an ID that both devices have, or NULL. */
static const char *common_id(const struct machine_acpi_device *a,
                             const struct machine_acpi_device *b)
{
    for (size_t i = 0; i < a->id_count; ++i)
        if (machine_acpi_device_is(b, a->ids[i]))
            return a->ids[i];
    return NULL;
}

static unsigned check_pair(const struct machine_acpi_device *a,
                           const struct machine_acpi_device *b, const char *id)
{
    unsigned failures = 0;
    if (!a->has_uid || !b->has_uid) {
        const struct machine_acpi_device *missing = a->has_uid ? b : a;
        if (!missing->has_address)
            MACHINE_REPORT(failures, "%s and %s both have the ID %s, but %s has no _UID",
                           a->path, b->path, id, missing->path);
    } else if (!strcmp(a->uid_text, b->uid_text) && a->uid == b->uid) {
        MACHINE_REPORT(failures, "%s and %s both have the ID %s and _UID %s0x%" PRIx64, a->path,
                       b->path, id, a->uid_text, a->uid);
    }
    return failures;
}

static test_result_t unique_ids(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    struct machine_acpi_device *devices;
    size_t count;
    if (machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = machine_acpi_devices(&debugger, &devices, &count, error, sizeof(error));
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    unsigned failures = 0, pairs = 0;
    for (size_t i = 0; i < count; ++i) {
        if (machine_acpi_device_is(&devices[i], "ACPI0007") &&
            (!devices[i].has_uid || devices[i].uid_text[0]))
            MACHINE_REPORT(failures, "processor device %s has no Integer _UID", devices[i].path);
        for (size_t j = i + 1; j < count; ++j) {
            const char *id = common_id(&devices[i], &devices[j]);
            if (!id)
                continue;
            ++pairs;
            failures += check_pair(&devices[i], &devices[j], id);
        }
    }
    free(devices);
    printf(RIG_TAG "-note %zu devices, %u pairs with a common ID\n", count, pairs);
    if (!count)
        TSKIP("the namespace has no device with a _HID");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0025, unique_ids, "Devices with a common ID have different _UID values",
                      MACHINE_ACPI_6_6, "6.1.12");
