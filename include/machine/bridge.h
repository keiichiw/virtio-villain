/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_BRIDGE_H
#define MACHINE_BRIDGE_H

#include <stddef.h>
#include <stdint.h>
#include "machine/acpidbg.h"
#include "machine/resource.h"

#define MACHINE_BRIDGE_RESOURCES 64

/* A PCI host bridge device in the ACPI namespace, PCI Firmware 3.3 section 4.3. */
struct machine_host_bridge {
    char path[128];
    char hid[16];
    /* _SEG, or 0 when absent as ACPI 6.6 section 6.5.6 defines */
    uint64_t segment;
    /* Decoded _CRS, or a count of -1 with the exception in crs_status */
    struct machine_resource resources[MACHINE_BRIDGE_RESOURCES];
    int resource_count;
    char crs_status[48];
};

int machine_host_bridges(struct machine_acpidbg *debugger, struct machine_host_bridge **bridges,
                         size_t *count, char *error, size_t error_size);
/* Return 1 when bus lies in a bus number range that bridge produces. */
int machine_bridge_decodes_bus(const struct machine_host_bridge *bridge, unsigned bus);

#endif
