/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0050: Header registers kept for PCI compatibility hold PCI Express
 * values.
 *
 * PCIe Base 6.4 section 7.5.1.1.7 keeps Cache Line Size as a read write
 * register with a default of 00h. Section 7.5.1.1.8 hardwires Latency Timer
 * to 00h, section 7.5.1.1.10 hardwires BIST to 00h in Functions without
 * BIST, section 7.5.1.2.5 hardwires Min_Gnt and Max_Lat to zero and section
 * 7.5.1.3.5 makes the Secondary Latency Timer read only 00h. The rules apply
 * to Functions with a PCI Express Capability except PCI Express to PCI
 * Bridges, which follow the bridge specification.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define CACHE_LINE_SIZE 0x0c
#define LATENCY_TIMER 0x0d
#define BIST 0x0f
#define BIST_CAPABLE 0x80
#define MIN_GNT 0x3e
#define CACHE_LINE 0x10

static unsigned check_zero(int fd, const char *name, unsigned offset, size_t size,
                           const char *what, char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    uint32_t value, readback;
    if (machine_cfg_read(fd, offset, size, &value, error, error_size) < 0 ||
        machine_cfg_try(fd, offset, size, UINT32_MAX, UINT32_MAX, &readback, error,
                        error_size) < 0) {
        *status = -1;
        return 0;
    }
    if (value || readback)
        MACHINE_REPORT(failures, "%s %s reads 0x%" PRIx32 " and 0x%" PRIx32 " after writing"
                       " ones, but must be hardwired to zero", name, what, value, readback);
    return failures;
}

static unsigned check_function(const struct machine_express *function, char *error,
                               size_t error_size, int *status)
{
    const char *name = machine_pci_name(&function->function);
    unsigned failures = 0, layout = function->function.header_type & PCI_HEADER_LAYOUT;
    int fd = function->fd;
    uint32_t line, readback, bist;
    if (machine_cfg_read(fd, CACHE_LINE_SIZE, 1, &line, error, error_size) < 0 ||
        machine_cfg_try(fd, CACHE_LINE_SIZE, 1, UINT32_MAX, CACHE_LINE, &readback, error,
                        error_size) < 0 ||
        machine_cfg_read(fd, BIST, 1, &bist, error, error_size) < 0) {
        *status = -1;
        return 0;
    }
    if (line)
        MACHINE_REPORT(failures, "%s Cache Line Size starts at 0x%02" PRIx32 ", the default is"
                       " 00h", name, line);
    if (readback != CACHE_LINE)
        MACHINE_REPORT(failures, "%s Cache Line Size reads 0x%02" PRIx32 " after a write of"
                       " 0x%02x", name, readback, CACHE_LINE);
    failures += check_zero(fd, name, LATENCY_TIMER, 1, "Latency Timer", error, error_size,
                           status);
    if (*status == 0 && !(bist & BIST_CAPABLE))
        failures += check_zero(fd, name, BIST, 1, "BIST without BIST Capable", error,
                               error_size, status);
    if (*status == 0 && layout == 0)
        failures += check_zero(fd, name, MIN_GNT, 2, "Min_Gnt and Max_Lat", error,
                               error_size, status);
    if (*status == 0 && layout == 1)
        failures += check_zero(fd, name, PCI_SEC_LATENCY_TIMER, 1, "Secondary Latency Timer",
                               error, error_size, status);
    return failures;
}

static test_result_t compatibility_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count, checked = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        if (!functions[i].express ||
            machine_express_type(&functions[i]) == PCI_EXP_TYPE_PCIE_BRIDGE)
            continue;
        ++checked;
        failures += check_function(&functions[i], error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has a PCI Express Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0050, compatibility_registers,
                      "Header registers kept for PCI compatibility hold PCI Express values",
                      MACHINE_PCIE_6_4, "7.5.1.1.7");
