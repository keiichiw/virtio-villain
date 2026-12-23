/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0057: Closed bridge I/O windows stop port accesses below a port.
 *
 * PCIe Base 6.4 section 7.5.1.3.6 forwards I/O transactions through a bridge
 * only inside its I/O Base and I/O Limit, with a granularity of 4 KiB. A
 * Limit below the Base leaves no range to forward. Section 7.5.1.1.3 makes
 * I/O Space Enable of a Type 1 function control its response to I/O accesses
 * on its primary side. ISA Enable in Bridge Control, section 7.5.1.3.13,
 * blocks the last 768 bytes of each 1 KiB block in the first 64 KiB. For
 * each function with an I/O BAR directly below a port the test closes the
 * window in each of these ways. The BAR must then read all ones and must
 * read as before once the port is restored.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/aml.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/port.h"
#include "rig/pci.h"

#define PCI_IO_BASE 0x1c
#define PCI_IO_BASE_UPPER16 0x30
#define PCI_BRIDGE_CTL_ISA 0x0004
#define ISA_BLOCK 0x300u

enum closing { SPACE_ENABLE, LIMIT_BELOW_BASE, MOVED, ISA_ENABLE, CLOSINGS };

static const char *const names[CLOSINGS] = {
    "I/O Space Enable of the port is clear", "the I/O Limit is below the I/O Base",
    "the I/O window lies elsewhere", "ISA Enable blocks the address",
};

struct saved {
    uint32_t command, window, upper, control;
};

static int save(int fd, struct saved *saved, char *error, size_t error_size)
{
    return machine_cfg_read(fd, PCI_COMMAND, 2, &saved->command, error, error_size) < 0 ||
           machine_cfg_read(fd, PCI_IO_BASE, 2, &saved->window, error, error_size) < 0 ||
           machine_cfg_read(fd, PCI_IO_BASE_UPPER16, 4, &saved->upper, error, error_size) < 0 ||
           machine_cfg_read(fd, PCI_BRIDGE_CONTROL, 2, &saved->control, error, error_size) < 0
           ? -1 : 0;
}

static int restore(int fd, const struct saved *saved, char *error, size_t error_size)
{
    return machine_cfg_write(fd, PCI_IO_BASE, 2, saved->window, error, error_size) < 0 ||
           machine_cfg_write(fd, PCI_IO_BASE_UPPER16, 4, saved->upper, error, error_size) < 0 ||
           machine_cfg_write(fd, PCI_BRIDGE_CONTROL, 2, saved->control, error, error_size) < 0 ||
           machine_cfg_write(fd, PCI_COMMAND, 2, saved->command, error, error_size) < 0 ? -1 : 0;
}

static int close_window(int fd, const struct saved *saved, enum closing closing, uint64_t address,
                        char *error, size_t error_size)
{
    uint32_t elsewhere = ((uint32_t)address >> 8 & 0xf0) ^ 0x80;
    switch (closing) {
    case SPACE_ENABLE:
        return machine_cfg_write(fd, PCI_COMMAND, 2, saved->command & ~PCI_COMMAND_IO, error,
                                 error_size);
    case LIMIT_BELOW_BASE:
        return machine_cfg_write(fd, PCI_IO_BASE, 2, 0x00f0, error, error_size);
    case MOVED:
        return machine_cfg_write(fd, PCI_IO_BASE, 2, elsewhere | elsewhere << 8, error,
                                 error_size);
    default:
        return machine_cfg_write(fd, PCI_BRIDGE_CONTROL, 2, saved->control | PCI_BRIDGE_CTL_ISA,
                                 error, error_size);
    }
}

static int read_port(uint64_t address, uint32_t *value, char *error, size_t error_size)
{
    return machine_space_read(ACPI_SPACE_IO, address, 4, value, error, error_size);
}

/* Return 1 when the window was checked, 0 when nothing answers through it and -1 on error. */
static int check_port(const struct machine_port *port, const char *name, struct machine_bar *bar,
                      int fd, uint64_t size, unsigned *failures, char *error, size_t error_size)
{
    struct saved saved;
    uint32_t before, value;
    /* An address that ISA Enable blocks, while the BAR stays in the same 4 KiB. */
    uint64_t address = (bar->address & ~UINT64_C(0xfff)) | ISA_BLOCK;
    if (size > 0x100 || address == bar->address)
        address = bar->address;
    if (address != bar->address &&
        machine_bar_move(fd, bar, address, error, error_size) < 0)
        return -1;
    if (save(port->fd, &saved, error, error_size) < 0 ||
        read_port(address, &before, error, error_size) < 0)
        return -1;
    printf(RIG_TAG "-note %s reads 0x%08" PRIx32 " at port 0x%" PRIx64 "\n", name, before,
           address);
    if (before == UINT32_MAX)
        return 0;
    for (enum closing closing = 0; closing < CLOSINGS; ++closing) {
        if (closing == ISA_ENABLE && !(address & ISA_BLOCK))
            continue;
        int status = close_window(port->fd, &saved, closing, address, error, error_size);
        if (status == 0)
            status = read_port(address, &value, error, error_size);
        if (restore(port->fd, &saved, error, error_size) < 0 || status < 0)
            return -1;
        if (value != UINT32_MAX)
            MACHINE_REPORT(*failures, "%s still reads 0x%08" PRIx32 " at port 0x%" PRIx64
                           " although %s", name, value, address, names[closing]);
        if (read_port(address, &value, error, error_size) < 0)
            return -1;
        if (value != before)
            MACHINE_REPORT(*failures, "%s reads 0x%08" PRIx32 " after the port was restored,"
                           " expected 0x%08" PRIx32, name, value, before);
    }
    return 1;
}

static int check_function(const struct machine_port *port, const struct machine_function *function,
                          unsigned *failures, char *error, size_t error_size)
{
    int fd = pci_cfg_open(function->path);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s", function->path);
        return -1;
    }
    int status = 0;
    pci_enable(function->path);
    for (unsigned i = 0; status == 0 && i < machine_bar_count(function->header_type); ++i) {
        struct machine_bar bar;
        uint32_t readback[2];
        uint64_t size;
        status = machine_bar_read(fd, i, &bar, error, error_size);
        if (status < 0 || !bar.io || !bar.address) {
            i += status == 0 && bar.is64;
            continue;
        }
        status = machine_bar_size(fd, &bar, readback, &size, error, error_size);
        if (status == 0)
            status = machine_command_update(fd, 0, PCI_COMMAND_IO, NULL, error, error_size);
        if (status == 0)
            status = check_port(port, machine_pci_name(function), &bar, fd, size, failures,
                                error, error_size);
        break;
    }
    close(fd);
    return status;
}

static test_result_t io_window(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    struct machine_function *functions;
    size_t port_count, count;
    unsigned failures = 0, checked = 0;
#if !defined(__x86_64__)
    TSKIP("the architecture has no I/O port instructions");
#endif
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, port_count);
        TINFRA("%s", error);
    }
    int status = 0;
    for (size_t p = 0; status == 0 && p < port_count; ++p)
        for (size_t i = 0; status == 0 && i < count; ++i) {
            if (!ports[p].secondary || functions[i].bus != ports[p].secondary ||
                functions[i].domain != ports[p].function.domain || functions[i].has_driver)
                continue;
            status = check_function(&ports[p], &functions[i], &failures, error, sizeof(error));
            if (status > 0) {
                ++checked;
                status = 0;
            }
        }
    free(functions);
    machine_ports_release(ports, port_count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function below a port answers at an I/O BAR");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0057, io_window,
                      "Closed bridge I/O windows stop port accesses below a port",
                      MACHINE_PCIE_6_4, "7.5.1.3.6");
