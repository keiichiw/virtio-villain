/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_RESOURCE_H
#define MACHINE_RESOURCE_H

#include <stddef.h>
#include <stdint.h>

/* ACPI 6.6 section 6.4.3.5 resource types of address space descriptors */
#define RESOURCE_MEMORY 0
#define RESOURCE_IO 1
#define RESOURCE_BUS 2
/* Kinds of other descriptors that tests use */
#define RESOURCE_IO_PORT 0x100
#define RESOURCE_MEMORY32 0x101
#define RESOURCE_OTHER 0x1ff

/* Address space descriptor General Flags */
#define RESOURCE_CONSUMER 0x01
#define RESOURCE_MIF 0x04
#define RESOURCE_MAF 0x08

struct machine_resource {
    unsigned kind;
    uint8_t tag, flags;
    int address_space;
    uint64_t granularity, minimum, maximum, translation, length;
};

/*
 * Decode a resource template up to its End Tag. Return the number of
 * descriptors or -1 when a descriptor exceeds the buffer.
 */
int machine_resources_parse(const uint8_t *template, size_t size,
                            struct machine_resource *resources, size_t max,
                            char *error, size_t error_size);
/* Check an address space descriptor against Table 6.44. Return NULL when valid. */
const char *machine_resource_invalid(const struct machine_resource *resource);

#endif
