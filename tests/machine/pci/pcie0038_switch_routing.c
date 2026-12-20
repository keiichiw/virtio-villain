/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0038: Configuration Requests route through a switch by bus numbers.
 *
 * PCIe Base 6.4 section 7.3.1 lets a Downstream Port without ARI Forwarding
 * deliver only Device 0 on its Link and terminate requests for Devices 1 to
 * 31 as Unsupported Requests, which read as all ones. Section 7.3.3 has a
 * switch convert a Type 1 Configuration Request to Type 0 at the Downstream
 * Port whose Secondary Bus Number matches and forward it within the bus
 * range of that port, where section 7.5.1.3 makes both numbers read write.
 * The sidecar boots with a switch of two Downstream Ports and a device below
 * the first. Devices 1 to 31 on the Link of every Downstream Port and of the
 * port above the Upstream Port must read all ones. The test then swaps the
 * bus ranges of the two Downstream Ports. Each device must answer at the
 * new secondary bus of its port and nowhere else, and at its old bus again
 * once the ranges return.
 */
#include <inttypes.h>
#include <stdlib.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/port.h"
#include "rig/mmio.h"

#define MAX_REGIONS 16
#define BUS_NUMBERS 0x18

struct switch_ports {
    struct machine_port *upstream, *parent, *down[2];
    struct machine_ecam *region;
};

static uint32_t read_id(const struct machine_ecam *region, unsigned bus, unsigned device)
{
    volatile uint8_t *config = machine_ecam_config(region, bus, device, 0);
    return config ? rig_mmio_read32(config + PCI_VENDOR_ID) : UINT32_MAX;
}

static int absent(uint32_t id)
{
    return (id & 0xffff) == 0xffff;
}

static void check_link(const struct machine_port *port, const struct machine_ecam *region,
                       unsigned *failures)
{
    char error[MACHINE_ERROR_SIZE];
    uint32_t control = 0;
    if (machine_cfg_read(port->fd, port->express + PCI_EXP_DEVCTL2, 2, &control, error,
                         sizeof(error)) == 0 && (control & PCI_EXP_DEVCTL2_ARI))
        return;
    for (unsigned device = 1; device < 32; ++device) {
        uint32_t id = read_id(region, port->secondary, device);
        if (!absent(id))
            MACHINE_REPORT(*failures, "Device %u on the Link of %s at bus %02x answers with ID"
                           " 0x%08" PRIx32, device, machine_pci_name(&port->function),
                           port->secondary, id);
    }
}

static int write_numbers(const struct machine_port *port, uint32_t value, char *error,
                         size_t size)
{
    return machine_cfg_write(port->fd, BUS_NUMBERS, 4, value, error, size);
}

static uint32_t with_range(uint32_t numbers, uint32_t range)
{
    return (numbers & 0xff0000ffu) | (range & 0x00ffff00u);
}

static int swap(struct switch_ports *ports, unsigned *failures, char *error, size_t size)
{
    uint32_t numbers[2], ids[2];
    for (int i = 0; i < 2; ++i) {
        if (machine_cfg_read(ports->down[i]->fd, BUS_NUMBERS, 4, &numbers[i], error, size) < 0)
            return -1;
        ids[i] = read_id(ports->region, ports->down[i]->secondary, 0);
    }
    unsigned secondary[2] = {ports->down[0]->secondary, ports->down[1]->secondary};
    printf(RIG_TAG "-note swapping buses %02x and %02x of %s and %s\n", secondary[0],
           secondary[1], machine_pci_name(&ports->down[0]->function),
           machine_pci_name(&ports->down[1]->function));
    fflush(stdout);
    if (write_numbers(ports->down[0], with_range(numbers[0], numbers[1]), error, size) < 0 ||
        write_numbers(ports->down[1], with_range(numbers[1], numbers[0]), error, size) < 0)
        return -1;
    uint32_t moved[2] = {read_id(ports->region, secondary[1], 0),
                         read_id(ports->region, secondary[0], 0)};
    int restored = write_numbers(ports->down[1], numbers[1], error, size) == 0 &&
                   write_numbers(ports->down[0], numbers[0], error, size) == 0;
    for (int i = 0; i < 2; ++i) {
        const char *name = machine_pci_name(&ports->down[i]->function);
        if (moved[i] != ids[i])
            MACHINE_REPORT(*failures, "bus %02x reads ID 0x%08" PRIx32 " while %s owns it,"
                           " expected 0x%08" PRIx32 " of the device below that port",
                           secondary[!i], moved[i], name, ids[i]);
        uint32_t back = read_id(ports->region, secondary[i], 0);
        if (restored && back != ids[i])
            MACHINE_REPORT(*failures, "bus %02x reads ID 0x%08" PRIx32 " after the bus numbers"
                           " of %s returned, expected 0x%08" PRIx32, secondary[i], back, name,
                           ids[i]);
    }
    return restored ? 0 : -1;
}

static struct machine_port *parent_of(struct machine_port *ports, size_t count,
                                      const struct machine_port *child)
{
    for (size_t i = 0; i < count; ++i)
        if (ports[i].function.domain == child->function.domain &&
            ports[i].secondary == child->function.bus && &ports[i] != child)
            return &ports[i];
    return NULL;
}

static test_result_t switch_routing(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    if (!machine_host_available())
        TSKIP("the sidecar cannot add a switch on this VMM");
    struct machine_port *ports;
    struct machine_function *functions;
    size_t count, function_count, region_count;
    struct machine_ecam regions[MAX_REGIONS];
    if (machine_ports(&ports, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_pci_functions(&functions, &function_count, error, sizeof(error)) < 0 ||
        machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, count);
        TINFRA("%s", error);
    }
    struct switch_ports found = {0};
    for (size_t i = 0; i < count && !found.upstream; ++i)
        if (ports[i].express && machine_port_type(&ports[i]) == PCI_EXP_TYPE_UPSTREAM)
            found.upstream = &ports[i];
    for (size_t i = 0; found.upstream && i < count; ++i) {
        struct machine_port *port = &ports[i];
        if (!port->express || machine_port_type(port) != PCI_EXP_TYPE_DOWNSTREAM ||
            port->function.domain != found.upstream->function.domain ||
            port->function.bus != found.upstream->secondary)
            continue;
        if (!found.down[0] && machine_port_occupied(port, functions, function_count))
            found.down[0] = port;
        else if (!found.down[1])
            found.down[1] = port;
    }
    if (found.upstream)
        found.parent = parent_of(ports, count, found.upstream);
    for (size_t i = 0; found.upstream && i < region_count; ++i)
        if (regions[i].segment == found.upstream->function.domain &&
            regions[i].start_bus <= found.upstream->function.bus &&
            found.upstream->function.bus <= regions[i].end_bus)
            found.region = &regions[i];
    const char *problem = NULL;
    if (!found.upstream)
        problem = "no Switch Upstream Port appeared although the sidecar added a switch";
    else if (!found.parent || !found.down[0] || !found.down[1])
        problem = "the switch lacks the port above it, an occupied Downstream Port or a second"
                  " Downstream Port";
    else if (!found.region)
        problem = "no MCFG allocation covers the switch";
    else if (machine_ecam_map(found.region, error, sizeof(error)) < 0)
        problem = error;
    unsigned failures = 0;
    int status = 0;
    if (!problem) {
        check_link(found.parent, found.region, &failures);
        for (size_t i = 0; i < count; ++i)
            if (ports[i].express && machine_port_type(&ports[i]) == PCI_EXP_TYPE_DOWNSTREAM &&
                ports[i].function.domain == found.upstream->function.domain &&
                ports[i].function.bus == found.upstream->secondary)
                check_link(&ports[i], found.region, &failures);
        status = swap(&found, &failures, error, sizeof(error));
        machine_ecam_unmap(found.region);
    }
    free(functions);
    machine_ports_release(ports, count);
    if (problem)
        TINFRA("%s", problem);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0038, switch_routing,
                      "Configuration Requests route through a switch by bus numbers",
                      MACHINE_PCIE_6_4, "7.3.3");
