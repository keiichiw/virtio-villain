/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_PRIMECELL_H
#define MACHINE_PRIMECELL_H

#include <stddef.h>
#include <stdint.h>
#include "rig/mmio.h"

/* Identification registers of every Arm PrimeCell peripheral */
#define PRIMECELL_PERIPHERAL_ID 0xfe0
#define PRIMECELL_CELL_ID 0xff0
#define PRIMECELL_CELL_VALUE 0xb105f00du
#define PRIMECELL_SIZE 0x1000

struct machine_primecell {
    uint64_t address;
    /* Peripheral ID with one byte per register: part, designer, revision, configuration */
    uint32_t id;
    struct rig_phys_mapping mapping;
};

/*
 * Find and map the peripherals with a 12 bit part number: devices with hid in
 * the ACPI namespace and those at the addresses that virtual Arm platforms
 * use. exclude is left out, or 0. Return their number or -1.
 */
int machine_primecell_find(unsigned part, const char *hid, uint64_t exclude,
                           struct machine_primecell *cells, size_t max, char *error,
                           size_t error_size);
void machine_primecell_release(struct machine_primecell *cells, int count);
uint32_t machine_primecell_read(const struct machine_primecell *cell, unsigned offset);
void machine_primecell_write(const struct machine_primecell *cell, unsigned offset,
                             uint32_t value);
/* Physical address of the UART that carries the console, or 0. */
uint64_t machine_console_address(void);
/*
 * Access the registers in [first, last) with pseudorandom values, sizes and
 * aligned offsets, except the register at skip.
 */
void machine_primecell_flood(const struct machine_primecell *cell, unsigned first,
                             unsigned last, unsigned skip, unsigned rounds, unsigned seed);

#endif
