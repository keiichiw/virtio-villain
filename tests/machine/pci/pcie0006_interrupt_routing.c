/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0006: Every host bridge routes the legacy interrupts of its functions.
 *
 * PCI Firmware 3.3 section 4.4 states that the routing of PCI INTx
 * interrupts cannot be deduced from configuration space and requires the
 * ACPI object _PRT under all PCI host bridges. ACPI 6.6 section 6.2.14
 * maps each device and pin to a Global System Interrupt or a link device.
 * The test requires _PRT under every host bridge, enables every function
 * that reports an Interrupt Pin so that Linux routes the pin through _PRT,
 * and on x86 requires the resulting interrupt to be an I/O APIC input.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/bridge.h"
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

static int read_text(const char *file, char *text, size_t size)
{
    FILE *stream = fopen(file, "re");
    if (!stream)
        return -1;
    int status = fgets(text, (int)size, stream) ? 0 : -1;
    fclose(stream);
    text[strcspn(text, "\n")] = '\0';
    return status;
}

static unsigned check_function(const struct machine_function *function, char *error,
                               size_t error_size, int *status)
{
    unsigned failures = 0;
    const char *name = machine_pci_name(function);
    int fd = pci_cfg_open(function->path);
    uint8_t pin = 0;
    if (fd < 0 || pci_cfg_read_checked(fd, PCI_INTERRUPT_PIN, &pin, 1, error, error_size) < 0) {
        if (fd >= 0)
            close(fd);
        snprintf(error, error_size, "cannot read the Interrupt Pin of %s", name);
        *status = -1;
        return failures;
    }
    close(fd);
    if (!pin)
        return failures;
    pci_enable(function->path);
    char file[128], text[64];
    snprintf(file, sizeof(file), "%s/irq", function->path);
    long irq = read_text(file, text, sizeof(text)) == 0 ? strtol(text, NULL, 10) : 0;
    if (irq <= 0) {
        MACHINE_REPORT(failures, "%s uses INT%c, but Linux routed it to no interrupt", name,
                       'A' + pin - 1);
        return failures;
    }
#if defined(__x86_64__)
    snprintf(file, sizeof(file), "/sys/kernel/irq/%ld/chip_name", irq);
    if (read_text(file, text, sizeof(text)) == 0 && strcmp(text, "IO-APIC"))
        MACHINE_REPORT(failures, "%s uses INT%c, routed to interrupt %ld of %s instead of an"
                       " I/O APIC", name, 'A' + pin - 1, irq, text);
#endif
    printf(RIG_TAG "-note %s INT%c routes to interrupt %ld\n", name, 'A' + pin - 1, irq);
    return failures;
}

static test_result_t interrupt_routing(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    struct machine_host_bridge *bridges = NULL;
    struct machine_function *functions;
    size_t count = 0, function_count;
    if (machine_pci_functions(&functions, &function_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int opened = machine_acpidbg_open(&debugger, error, sizeof(error)) == 0;
    int status = opened ? machine_host_bridges(&debugger, &bridges, &count, error,
                                               sizeof(error)) : -1;
    unsigned failures = 0;
    for (size_t b = 0; status == 0 && b < count; ++b) {
        char method[160];
        struct machine_acpi_value value;
        snprintf(method, sizeof(method), "%s._PRT", bridges[b].path);
        status = machine_acpidbg_evaluate(&debugger, method, NULL, &value, error,
                                          sizeof(error));
        if (status == 0 && !value.returned && strcmp(value.status, "AE_BUFFER_OVERFLOW"))
            MACHINE_REPORT(failures, "%s has no _PRT, evaluation returns %s", bridges[b].path,
                           value.status);
        if (status == 0)
            machine_acpi_value_release(&value);
    }
    if (opened)
        machine_acpidbg_close(&debugger);
    for (size_t f = 0; status == 0 && f < function_count; ++f)
        if (!(functions[f].class_code >> 8 == PCI_CLASS_HOST_BRIDGE))
            failures += check_function(&functions[f], error, sizeof(error), &status);
    free(bridges);
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the ACPI namespace has no PNP0A08 or PNP0A03 host bridge");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0006, interrupt_routing,
                      "Every host bridge has _PRT and routes the legacy interrupts of functions",
                      MACHINE_PCI_FW_3_3, "4.4");
