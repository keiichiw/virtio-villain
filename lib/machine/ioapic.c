/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/ioapic.h"

int machine_ioapics(struct machine_ioapic *apics, size_t max, char *error, size_t error_size)
{
    struct machine_madt_addresses addresses;
    if (machine_madt_addresses(&addresses, error, error_size) < 0)
        return -1;
    size_t count = addresses.io_apics < max ? addresses.io_apics : max;
    for (size_t i = 0; i < count; ++i) {
        apics[i].address = addresses.io_apic[i];
        if (rig_phys_map(&apics[i].mapping, apics[i].address, IOAPIC_SIZE) < 0) {
            snprintf(error, error_size, "cannot map the I/O APIC at 0x%" PRIx64 ": %s",
                     apics[i].address, strerror(errno));
            machine_ioapics_release(apics, i);
            return -1;
        }
        apics[i].entries = (machine_ioapic_read(&apics[i], IOAPIC_VERSION) >> 16 & 0xff) + 1;
    }
    return (int)count;
}

void machine_ioapics_release(struct machine_ioapic *apics, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        rig_phys_unmap(&apics[i].mapping);
}

uint32_t machine_ioapic_read(const struct machine_ioapic *apic, uint8_t index)
{
    volatile uint8_t *base = apic->mapping.base;
    rig_mmio_write32(base + IOAPIC_SELECT, index);
    return rig_mmio_read32(base + IOAPIC_WINDOW);
}

void machine_ioapic_write(const struct machine_ioapic *apic, uint8_t index, uint32_t value)
{
    volatile uint8_t *base = apic->mapping.base;
    rig_mmio_write32(base + IOAPIC_SELECT, index);
    rig_mmio_write32(base + IOAPIC_WINDOW, value);
}

uint64_t machine_ioapic_entry(const struct machine_ioapic *apic, unsigned pin)
{
    uint8_t index = (uint8_t)(IOAPIC_TABLE + 2 * pin);
    uint32_t low = machine_ioapic_read(apic, index);
    return low | (uint64_t)machine_ioapic_read(apic, (uint8_t)(index + 1)) << 32;
}

void machine_ioapic_set_entry(const struct machine_ioapic *apic, unsigned pin, uint64_t entry)
{
    uint8_t index = (uint8_t)(IOAPIC_TABLE + 2 * pin);
    machine_ioapic_write(apic, (uint8_t)(index + 1), (uint32_t)(entry >> 32));
    machine_ioapic_write(apic, index, (uint32_t)entry);
}
