/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0062: A PCI Express to PCI bridge reaches conventional functions.
 *
 * PCIe Base 6.4 section 7.3.3 forwards Configuration Requests to the
 * secondary bus of a bridge. Behind a PCI Express to PCI Bridge, Device/Port
 * Type 0111b in section 7.5.3.2, a conventional bus follows, where every
 * Device Number can exist and absent ones read all ones. A conventional
 * function has only 256 bytes of configuration space, so section 7.6.1
 * leaves nothing to read at offset 100h and above. Closing the memory window
 * of the bridge stops accesses to the function, and Secondary Bus Reset
 * returns its Command register to 0. After both the function must work
 * again.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define PCI_MEMORY_BASE 0x20
#define MAX_REGIONS 16
#define RESET_HOLD_US 2000
/* A conventional device answers 2^25 clocks of 33 MHz after a reset. */
#define RESET_WAIT_US 1000000

static int map_bus(const struct machine_port *bridge, struct machine_ecam *region, char *error,
                   size_t error_size)
{
    struct machine_ecam regions[MAX_REGIONS];
    size_t count;
    if (machine_ecam_regions(regions, MAX_REGIONS, &count, error, error_size) < 0)
        return -1;
    for (size_t i = 0; i < count; ++i)
        if (regions[i].segment == bridge->function.domain &&
            bridge->secondary >= regions[i].start_bus && bridge->secondary <= regions[i].end_bus) {
            *region = regions[i];
            return machine_ecam_map(region, error, error_size);
        }
    snprintf(error, error_size, "no ECAM allocation covers bus %02x", bridge->secondary);
    return -1;
}

static unsigned check_bus(const struct machine_ecam *region, const struct machine_port *bridge,
                          const struct machine_function *function)
{
    unsigned failures = 0;
    for (unsigned device = 0; device < 32; ++device) {
        volatile uint8_t *config = machine_ecam_config(region, bridge->secondary, device, 0);
        uint32_t id = rig_mmio_read32(config);
        if ((id != UINT32_MAX) != (device == function->device))
            MACHINE_REPORT(failures, "device %02x on conventional bus %02x reads ID 0x%08" PRIx32,
                           device, bridge->secondary, id);
    }
    volatile uint8_t *config = machine_ecam_config(region, bridge->secondary, function->device,
                                                   function->function);
    static const unsigned offsets[] = {0x100, 0x104, 0x400, 0xffc};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        uint32_t value = rig_mmio_read32(config + offsets[i]);
        if (value != UINT32_MAX && value)
            MACHINE_REPORT(failures, "conventional function %s reads 0x%08" PRIx32 " at %03xh",
                           machine_pci_name(function), value, offsets[i]);
    }
    return failures;
}

static int check_window(const struct machine_port *bridge, const struct machine_bar *bar,
                        const char *name, unsigned *failures, char *error, size_t error_size)
{
    uint32_t window, before = 0, closed = 0, after = 0;
    if (machine_cfg_read(bridge->fd, PCI_MEMORY_BASE, 4, &window, error, error_size) < 0 ||
        machine_phys_try_read32(bar->address, &before, error, error_size) < 0 ||
        machine_cfg_write(bridge->fd, PCI_MEMORY_BASE, 4, 0x0000fff0, error, error_size) < 0)
        return -1;
    int status = machine_phys_try_read32(bar->address, &closed, error, error_size);
    if (machine_cfg_write(bridge->fd, PCI_MEMORY_BASE, 4, window, error, error_size) < 0 ||
        status < 0 || machine_phys_try_read32(bar->address, &after, error, error_size) < 0)
        return -1;
    printf(RIG_TAG "-note %s reads 0x%08" PRIx32 " at 0x%" PRIx64 "\n", name, before,
           bar->address);
    if (status && closed == before)
        MACHINE_REPORT(*failures, "%s still answers with a closed memory window of the bridge",
                       name);
    if (after != before)
        MACHINE_REPORT(*failures, "%s reads 0x%08" PRIx32 " after the window was restored,"
                       " expected 0x%08" PRIx32, name, after, before);
    return 0;
}

static int check_reset(const struct machine_port *bridge, const struct machine_bar *bar, int fd,
                       const char *name, unsigned *failures, char *error, size_t error_size)
{
    uint32_t control, command, bars[6], identity, value = 0, before = 0;
    if (machine_phys_try_read32(bar->address, &before, error, error_size) < 0 ||
        machine_cfg_read(fd, PCI_VENDOR_ID, 4, &identity, error, error_size) < 0 ||
        machine_cfg_read(fd, PCI_COMMAND, 2, &command, error, error_size) < 0)
        return -1;
    for (unsigned i = 0; i < 6; ++i)
        if (machine_cfg_read(fd, PCI_BASE_ADDRESS_0 + 4 * i, 4, &bars[i], error, error_size) < 0)
            return -1;
    if (machine_cfg_read(bridge->fd, PCI_BRIDGE_CONTROL, 2, &control, error, error_size) < 0 ||
        machine_cfg_write(bridge->fd, PCI_BRIDGE_CONTROL, 2, control | PCI_BRIDGE_CTL_BUS_RESET,
                          error, error_size) < 0)
        return -1;
    usleep(RESET_HOLD_US);
    if (machine_cfg_write(bridge->fd, PCI_BRIDGE_CONTROL, 2, control, error, error_size) < 0)
        return -1;
    usleep(RESET_WAIT_US);
    if (machine_cfg_read(fd, PCI_VENDOR_ID, 4, &value, error, error_size) < 0)
        return -1;
    if (value != identity)
        MACHINE_REPORT(*failures, "%s reads ID 0x%08" PRIx32 " after Secondary Bus Reset", name,
                       value);
    if (machine_cfg_read(fd, PCI_COMMAND, 2, &value, error, error_size) < 0)
        return -1;
    if (value)
        MACHINE_REPORT(*failures, "%s Command reads 0x%04" PRIx32 " after Secondary Bus Reset,"
                       " expected 0", name, value);
    for (unsigned i = 0; i < 6; ++i)
        if (machine_cfg_write(fd, PCI_BASE_ADDRESS_0 + 4 * i, 4, bars[i], error, error_size) < 0)
            return -1;
    if (machine_cfg_write(fd, PCI_COMMAND, 2, command, error, error_size) < 0 ||
        machine_phys_try_read32(bar->address, &value, error, error_size) < 0)
        return -1;
    if (value != before)
        MACHINE_REPORT(*failures, "%s reads 0x%08" PRIx32 " after it was set up again, expected"
                       " 0x%08" PRIx32, name, value, before);
    return 0;
}

static int check_bridge(const struct machine_port *bridge, const struct machine_function *function,
                        unsigned *failures, char *error, size_t error_size)
{
    struct machine_ecam region = {0};
    struct machine_bar bar;
    const char *name = machine_pci_name(function);
    uint8_t express;
    printf(RIG_TAG "-note bridge %s leads to bus %02x with %s\n",
           machine_pci_name(&bridge->function), bridge->secondary, name);
    if (map_bus(bridge, &region, error, error_size) < 0)
        return -1;
    *failures += check_bus(&region, bridge, function);
    machine_ecam_unmap(&region);
    int fd = pci_cfg_open(function->path);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s", function->path);
        return -1;
    }
    pci_enable(function->path);
    int status = machine_pci_capability(fd, PCI_CAP_ID_EXP, &express, error, error_size);
    if (status == 1)
        MACHINE_REPORT(*failures, "%s has a PCI Express Capability on a conventional bus", name);
    if (status >= 0)
        status = machine_bar_read(fd, 0, &bar, error, error_size);
    if (status == 0 && !bar.io && bar.address) {
        status = machine_command_update(fd, 0, PCI_COMMAND_MEMORY, NULL, error, error_size);
        if (status == 0)
            status = check_window(bridge, &bar, name, failures, error, error_size);
        if (status == 0)
            status = check_reset(bridge, &bar, fd, name, failures, error, error_size);
    }
    close(fd);
    return status;
}

static test_result_t pci_bridge(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    struct machine_function *functions;
    size_t port_count, count;
    unsigned failures = 0, checked = 0;
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, port_count);
        TINFRA("%s", error);
    }
    int status = 0;
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        if (machine_port_type(&ports[p]) != PCI_EXP_TYPE_PCIE_BRIDGE || !ports[p].secondary)
            continue;
        for (size_t i = 0; status == 0 && i < count; ++i) {
            if (functions[i].domain != ports[p].function.domain ||
                functions[i].bus != ports[p].secondary || functions[i].has_driver)
                continue;
            status = check_bridge(&ports[p], &functions[i], &failures, error, sizeof(error));
            ++checked;
            break;
        }
    }
    free(functions);
    machine_ports_release(ports, port_count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no PCI Express to PCI bridge has a function without a driver");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0062, pci_bridge,
                      "A PCI Express to PCI bridge reaches conventional functions",
                      MACHINE_PCIE_6_4, "7.3.3");
