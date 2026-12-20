/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/port.h"
#include "rig/pci.h"

int machine_cfg_read(int fd, unsigned offset, size_t size, uint32_t *value,
                     char *error, size_t error_size)
{
    uint8_t bytes[4] = {0};
    if (size > sizeof(bytes) ||
        pci_cfg_read_checked(fd, offset, bytes, size, error, error_size) < 0)
        return -1;
    *value = bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
             (uint32_t)bytes[3] << 24;
    return 0;
}

int machine_cfg_write(int fd, unsigned offset, size_t size, uint32_t value,
                      char *error, size_t error_size)
{
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16),
                        (uint8_t)(value >> 24)};
    if (size > sizeof(bytes))
        return -1;
    return pci_cfg_write_checked(fd, offset, bytes, size, error, error_size);
}

void machine_ports_release(struct machine_port *ports, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (ports[i].fd >= 0)
            close(ports[i].fd);
    free(ports);
}

int machine_ports(struct machine_port **ports, size_t *count, char *error, size_t error_size)
{
    struct machine_function *functions;
    size_t total, used = 0;
    if (machine_pci_functions(&functions, &total, error, error_size) < 0)
        return -1;
    struct machine_port *list = calloc(total ? total : 1, sizeof(*list));
    int status = list ? 0 : -1;
    if (!list)
        snprintf(error, error_size, "cannot allocate the port list");
    for (size_t i = 0; status == 0 && i < total; ++i) {
        if ((functions[i].header_type & PCI_HEADER_LAYOUT) != 1)
            continue;
        struct machine_port *port = &list[used];
        port->function = functions[i];
        port->fd = pci_cfg_open(functions[i].path);
        if (port->fd < 0) {
            snprintf(error, error_size, "cannot open %s/config: %s", functions[i].path,
                     strerror(errno));
            status = -1;
            break;
        }
        uint32_t flags = 0, buses = 0;
        int found = machine_pci_capability(port->fd, PCI_CAP_ID_EXP, &port->express, error,
                                           error_size);
        if (found == 1)
            found = machine_cfg_read(port->fd, port->express + PCI_EXP_FLAGS, 2, &flags,
                                     error, error_size) < 0 ||
                    machine_cfg_read(port->fd, PCI_SECONDARY_BUS, 2, &buses,
                                     error, error_size) < 0 ? -1 : 1;
        if (found < 0) {
            close(port->fd);
            status = -1;
            break;
        }
        if (!found) {
            close(port->fd);
            continue;
        }
        port->flags = (uint16_t)flags;
        port->secondary = (uint8_t)buses;
        port->subordinate = (uint8_t)(buses >> 8);
        ++used;
    }
    free(functions);
    if (status < 0) {
        machine_ports_release(list, used);
        return -1;
    }
    *ports = list;
    *count = used;
    return 0;
}

unsigned machine_port_type(const struct machine_port *port)
{
    return (port->flags & PCI_EXP_FLAGS_TYPE) >> 4;
}

int machine_port_downstream(const struct machine_port *port)
{
    unsigned type = machine_port_type(port);
    return type == PCI_EXP_TYPE_ROOT_PORT || type == PCI_EXP_TYPE_DOWNSTREAM;
}

int machine_port_below(const struct machine_port *port, const struct machine_function *function)
{
    return function->domain == port->function.domain && port->secondary &&
           function->bus >= port->secondary && function->bus <= port->subordinate;
}

int machine_port_occupied(const struct machine_port *port,
                          const struct machine_function *functions, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (functions[i].domain == port->function.domain && port->secondary &&
            functions[i].bus == port->secondary)
            return 1;
    return 0;
}

int machine_slot_command(const struct machine_port *port, uint16_t control,
                         char *error, size_t error_size)
{
    unsigned base = port->express;
    uint32_t capabilities, status;
    if (machine_cfg_read(port->fd, base + PCI_EXP_SLTCAP, 4, &capabilities, error,
                         error_size) < 0 ||
        machine_cfg_write(port->fd, base + PCI_EXP_SLTSTA, 2, PCI_EXP_SLTSTA_CC, error,
                          error_size) < 0 ||
        machine_cfg_write(port->fd, base + PCI_EXP_SLTCTL, 2, control, error, error_size) < 0)
        return -1;
    if (!(capabilities & PCI_EXP_SLTCAP_HPC) || (capabilities & PCI_EXP_SLTCAP_NCCS))
        return 1;
    for (unsigned waited = 0;; ++waited) {
        if (machine_cfg_read(port->fd, base + PCI_EXP_SLTSTA, 2, &status, error,
                             error_size) < 0)
            return -1;
        if (status & PCI_EXP_SLTSTA_CC)
            return machine_cfg_write(port->fd, base + PCI_EXP_SLTSTA, 2, PCI_EXP_SLTSTA_CC,
                                     error, error_size) < 0 ? -1 : 1;
        if (waited >= PCI_EXP_COMMAND_TIMEOUT_MS)
            return 0;
        usleep(1000);
    }
}
