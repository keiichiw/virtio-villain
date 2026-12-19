/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0023: Interrupt Line is writable and Interrupt Pin is valid.
 *
 * PCIe Base 6.4 section 7.5.1.1.12 makes Interrupt Line a read/write
 * register for every function that uses an interrupt pin and permits it to
 * be hardwired to 0 only when Interrupt Pin is 00h. Section 7.5.1.1.13
 * allows only the values 00h to 04h in Interrupt Pin and only INTA for a
 * Single-Function Device. Every function is checked and its Interrupt Line
 * is restored afterwards.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

static int single_function(const struct machine_function *functions, size_t count,
                           const struct machine_function *function)
{
    if (function->function)
        return 0;
    for (size_t i = 0; i < count; ++i)
        if (functions[i].domain == function->domain && functions[i].bus == function->bus &&
            functions[i].device == function->device && functions[i].function)
            return 0;
    return !(function->header_type & PCI_HEADER_MULTIFUNCTION);
}

static int line_write(int fd, uint8_t value, uint8_t *actual, char *error, size_t error_size)
{
    if (pci_cfg_write_checked(fd, PCI_INTERRUPT_LINE, &value, sizeof(value), error,
                              error_size) < 0)
        return -1;
    return pci_cfg_read_checked(fd, PCI_INTERRUPT_LINE, actual, sizeof(*actual), error,
                                error_size);
}

/* Return violations or -1. */
static int check_function(const struct machine_function *functions, size_t count,
                          const struct machine_function *function, char *error,
                          size_t error_size)
{
    const char *name = machine_pci_name(function);
    unsigned failures = 0;
    int fd = pci_cfg_open(function->path);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s/config", function->path);
        return -1;
    }
    uint8_t pin, saved, first, second;
    int status = pci_cfg_read_checked(fd, PCI_INTERRUPT_PIN, &pin, sizeof(pin), error,
                                      error_size);
    if (status == 0)
        status = pci_cfg_read_checked(fd, PCI_INTERRUPT_LINE, &saved, sizeof(saved), error,
                                      error_size);
    if (status == 0)
        status = line_write(fd, saved ^ 0x5a, &first, error, error_size);
    if (status == 0)
        status = line_write(fd, saved ^ 0xa5, &second, error, error_size);
    if (status == 0)
        status = pci_cfg_write_checked(fd, PCI_INTERRUPT_LINE, &saved, sizeof(saved), error,
                                       error_size);
    close(fd);
    if (status < 0)
        return -1;
    if (pin > 4)
        MACHINE_REPORT(failures, "%s Interrupt Pin %02xh is reserved", name, pin);
    else if (pin > 1 && single_function(functions, count, function))
        MACHINE_REPORT(failures, "%s uses INT%c, but a Single-Function Device may only use INTA",
                       name, 'A' + pin - 1);
    int writable = first == (uint8_t)(saved ^ 0x5a) && second == (uint8_t)(saved ^ 0xa5);
    if (pin && !writable)
        MACHINE_REPORT(failures, "%s Interrupt Line reads 0x%02x and 0x%02x after writes of"
                       " 0x%02x and 0x%02x although Interrupt Pin is %02xh", name, first, second,
                       saved ^ 0x5a, saved ^ 0xa5, pin);
    else if (!pin && !writable && (saved || first || second))
        MACHINE_REPORT(failures, "%s Interrupt Line is neither writable nor hardwired to 0,"
                       " it reads 0x%02x, 0x%02x and 0x%02x", name, saved, first, second);
    return (int)failures;
}

static test_result_t interrupt_line(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i)
        if ((status = check_function(functions, count, &functions[i], error, sizeof(error))) > 0)
            failures += (unsigned)status;
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("Linux enumerated no PCI function");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0023, interrupt_line,
                      "Interrupt Line is writable where a pin is used and Interrupt Pin is valid",
                      MACHINE_PCIE_6_4, "7.5.1.1.12");
