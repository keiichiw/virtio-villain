/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0009: _DSM objects for PCI answer function 0 consistently.
 *
 * ACPI 6.6 section 9.1.1 has function 0 of _DSM return a Buffer with one
 * bit per supported function index, where bit 0 is set exactly when any
 * other function is supported. PCI Firmware 3.3 section 4.6 defines the
 * PCI functions for the UUID E5C937D0-3553-4D7A-9117-EA4D19C3434D, and
 * section 4.6.5 makes function 5 return the Integer 0 or 1. The test asks
 * every _DSM for the functions of that UUID at revision 2, the lowest
 * revision of function 5, evaluates every listed function with an empty
 * Package and requires each to return an object.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpidbg.h"
#include "machine/guest.h"

#define PCI_DSM_UUID "E5C937D0-3553-4D7A-9117-EA4D19C3434D"
#define REVISION 2
#define PRESERVE 5

static int evaluate(struct machine_acpidbg *debugger, const char *path, unsigned function,
                    struct machine_acpi_value *value, char *error, size_t error_size)
{
    uint8_t uuid[16];
    char uuid_text[64], arguments[128];
    machine_acpi_uuid(PCI_DSM_UUID, uuid);
    machine_acpidbg_buffer(uuid, sizeof(uuid), uuid_text, sizeof(uuid_text));
    snprintf(arguments, sizeof(arguments), "%s %x %x []", uuid_text, REVISION, function);
    return machine_acpidbg_evaluate(debugger, path, arguments, value, error, error_size);
}

static int check_dsm(struct machine_acpidbg *debugger, const char *path, unsigned *failures,
                     char *error, size_t error_size)
{
    struct machine_acpi_value value;
    if (evaluate(debugger, path, 0, &value, error, error_size) < 0)
        return -1;
    if (!value.returned || !value.buffer) {
        MACHINE_REPORT(*failures, "%s function 0 returns %s instead of a Buffer", path,
                       value.returned ? value.type : value.status);
        machine_acpi_value_release(&value);
        return 0;
    }
    uint64_t functions = 0;
    for (size_t i = 0; i < value.length && i < 8; ++i)
        functions |= (uint64_t)value.buffer[i] << (8 * i);
    machine_acpi_value_release(&value);
    printf(RIG_TAG "-note %s lists functions 0x%" PRIx64 "\n", path, functions);
    if (!(functions & 1) != !(functions >> 1))
        MACHINE_REPORT(*failures, "%s function 0 returns 0x%" PRIx64 ", whose bit 0 does not"
                       " tell whether other functions exist", path, functions);
    for (unsigned function = 1; function < 64; ++function) {
        if (!(functions >> function & 1))
            continue;
        if (evaluate(debugger, path, function, &value, error, error_size) < 0)
            return -1;
        if (!value.returned)
            MACHINE_REPORT(*failures, "%s lists function %u, which fails with %s", path,
                           function, value.status);
        else if (function == PRESERVE &&
                 (strcmp(value.type, "Integer") || !value.integer_count ||
                  value.integers[0] > 1))
            MACHINE_REPORT(*failures, "%s function 5 returns %s %" PRIu64 " instead of the"
                           " Integer 0 or 1", path, value.type,
                           value.integer_count ? value.integers[0] : 0);
        machine_acpi_value_release(&value);
    }
    return 1;
}

static test_result_t pci_dsm(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    char **paths = NULL;
    size_t count = 0;
    if (machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = machine_acpidbg_find(&debugger, "_DSM", &paths, &count, error, sizeof(error));
    unsigned failures = 0;
    for (size_t i = 0; status == 0 && i < count; ++i)
        status = check_dsm(&debugger, paths[i], &failures, error, sizeof(error)) < 0 ? -1 : 0;
    machine_acpidbg_paths_release(paths, count);
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the ACPI namespace has no _DSM");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0009, pci_dsm, "_DSM objects for PCI answer function 0 consistently",
                      MACHINE_PCI_FW_3_3, "4.6");
