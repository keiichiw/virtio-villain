/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_IOAPIC_H
#define MACHINE_IOAPIC_H

#include <stddef.h>
#include <stdint.h>
#include "rig/mmio.h"

/* Intel 82093AA section 3 */
#define IOAPIC_SELECT 0x00
#define IOAPIC_WINDOW 0x10
#define IOAPIC_SIZE 0x100
#define IOAPIC_ID 0x00
#define IOAPIC_VERSION 0x01
#define IOAPIC_ARBITRATION 0x02
#define IOAPIC_TABLE 0x10
#define IOAPIC_REDIRECTION_MASK (1u << 16)
#define IOAPIC_LEVEL (1u << 15)
#define IOAPIC_REMOTE_IRR (1u << 14)
#define IOAPIC_DELIVERY_STATUS (1u << 12)

struct machine_ioapic {
    uint64_t address;
    struct rig_phys_mapping mapping;
    unsigned entries;
};

/* Map every I/O APIC of the MADT. Return their number or -1 on error. */
int machine_ioapics(struct machine_ioapic *apics, size_t max, char *error, size_t error_size);
void machine_ioapics_release(struct machine_ioapic *apics, size_t count);
/*
 * Access a register through the select and window registers. Linux uses the
 * same pair when it changes an interrupt, so tests leave used entries alone.
 */
uint32_t machine_ioapic_read(const struct machine_ioapic *apic, uint8_t index);
void machine_ioapic_write(const struct machine_ioapic *apic, uint8_t index, uint32_t value);
/* Read redirection entry pin. */
uint64_t machine_ioapic_entry(const struct machine_ioapic *apic, unsigned pin);
/* Write redirection entry pin, high half first. */
void machine_ioapic_set_entry(const struct machine_ioapic *apic, unsigned pin, uint64_t entry);

#endif
