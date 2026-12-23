/* SPDX-License-Identifier: Apache-2.0 */
/* Access to an SR-IOV capable function without a driver. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "machine/sriov.h"
#include "rig/pci.h"

#define MAX_REGIONS 16
#define ARI_FORWARDING_SUPPORTED 0x00000020u

static int map_region(struct machine_sriov *sriov, char *error, size_t error_size)
{
    struct machine_ecam regions[MAX_REGIONS];
    size_t count;
    if (machine_ecam_regions(regions, MAX_REGIONS, &count, error, error_size) < 0)
        return -1;
    for (size_t i = 0; i < count; ++i) {
        if (regions[i].segment != sriov->function.domain ||
            sriov->function.bus < regions[i].start_bus || sriov->function.bus > regions[i].end_bus)
            continue;
        sriov->region = regions[i];
        return machine_ecam_map(&sriov->region, error, error_size);
    }
    snprintf(error, error_size, "no ECAM allocation covers the function");
    return -1;
}

/* Take the port above the function. Return 1, 0 without ARI Forwarding and -1 on error. */
static int find_port(struct machine_sriov *sriov, char *error, size_t error_size)
{
    struct machine_port *ports;
    size_t count;
    int found = 0;
    if (machine_ports(&ports, &count, error, error_size) < 0)
        return -1;
    for (size_t i = 0; i < count && !found; ++i) {
        uint32_t capabilities;
        if (ports[i].secondary != sriov->function.bus || !ports[i].secondary ||
            ports[i].function.domain != sriov->function.domain)
            continue;
        if (machine_cfg_read(ports[i].fd, ports[i].express + PCI_EXP_DEVCAP2, 4, &capabilities,
                             error, error_size) < 0) {
            found = -1;
        } else if (capabilities & ARI_FORWARDING_SUPPORTED) {
            sriov->port = ports[i].function;
            sriov->port_express = ports[i].express;
            sriov->port_fd = pci_cfg_open(ports[i].function.path);
            found = sriov->port_fd < 0 ? -1 : 1;
        }
        if (found < 0)
            snprintf(error, error_size, "cannot use the port above the function");
    }
    machine_ports_release(ports, count);
    return found;
}

int machine_sriov_find(struct machine_sriov *sriov, char *error, size_t error_size)
{
    struct machine_express *functions;
    size_t count;
    memset(sriov, 0, sizeof(*sriov));
    sriov->fd = sriov->port_fd = -1;
    if (machine_express_functions(&functions, &count, error, error_size) < 0)
        return -1;
    int found = 0;
    for (size_t i = 0; i < count && !found; ++i) {
        if (!functions[i].express || functions[i].function.has_driver)
            continue;
        found = machine_extended_capability(functions[i].fd, PCI_EXT_CAP_ID_SRIOV, 0,
                                            &sriov->capability, error, error_size);
        if (found != 1)
            continue;
        sriov->function = functions[i].function;
        found = find_port(sriov, error, error_size);
    }
    machine_express_release(functions, count);
    if (found == 1) {
        sriov->fd = pci_cfg_open(sriov->function.path);
        if (sriov->fd < 0) {
            snprintf(error, error_size, "cannot open %s", sriov->function.path);
            found = -1;
        } else if (map_region(sriov, error, error_size) < 0) {
            found = -1;
        }
    }
    if (found != 1)
        machine_sriov_release(sriov);
    return found;
}

void machine_sriov_release(struct machine_sriov *sriov)
{
    machine_ecam_unmap(&sriov->region);
    if (sriov->fd >= 0)
        close(sriov->fd);
    if (sriov->port_fd >= 0)
        close(sriov->port_fd);
    sriov->fd = sriov->port_fd = -1;
}

int machine_sriov_forwarding(const struct machine_sriov *sriov, int enabled, char *error,
                             size_t error_size)
{
    uint32_t control;
    unsigned offset = sriov->port_express + PCI_EXP_DEVCTL2;
    if (machine_cfg_read(sriov->port_fd, offset, 2, &control, error, error_size) < 0)
        return -1;
    control = enabled ? control | PCI_EXP_DEVCTL2_ARI : control & ~(uint32_t)PCI_EXP_DEVCTL2_ARI;
    return machine_cfg_write(sriov->port_fd, offset, 2, control, error, error_size);
}

int machine_sriov_enable(const struct machine_sriov *sriov, unsigned count, char *error,
                         size_t error_size)
{
    if (machine_cfg_write(sriov->fd, sriov->capability + PCI_SRIOV_CONTROL, 2, 0, error,
                          error_size) < 0)
        return -1;
    usleep(PCI_SRIOV_SETTLE_US);
    if (!count)
        return 0;
    if (machine_cfg_write(sriov->fd, sriov->capability + PCI_SRIOV_NUM_VFS, 2, count, error,
                          error_size) < 0 ||
        machine_cfg_write(sriov->fd, sriov->capability + PCI_SRIOV_CONTROL, 2, PCI_SRIOV_ARI,
                          error, error_size) < 0 ||
        machine_cfg_write(sriov->fd, sriov->capability + PCI_SRIOV_CONTROL, 2,
                          PCI_SRIOV_ARI | PCI_SRIOV_VF_ENABLE, error, error_size) < 0)
        return -1;
    usleep(PCI_SRIOV_SETTLE_US);
    return 0;
}

volatile uint8_t *machine_sriov_config(const struct machine_sriov *sriov, unsigned index)
{
    char error[128];
    uint32_t first, stride;
    if (machine_cfg_read(sriov->fd, sriov->capability + PCI_SRIOV_FIRST_VF, 2, &first, error,
                         sizeof(error)) < 0 ||
        machine_cfg_read(sriov->fd, sriov->capability + PCI_SRIOV_VF_STRIDE, 2, &stride, error,
                         sizeof(error)) < 0)
        return NULL;
    const struct machine_function *own = &sriov->function;
    unsigned id = ((own->bus << 8 | own->device << 3 | own->function) + first + index * stride) &
                  0xffff;
    if (id >> 8 > sriov->region.end_bus)
        return NULL;
    return machine_ecam_config(&sriov->region, id >> 8, id >> 3 & 0x1f, id & 7);
}
