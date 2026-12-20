/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0004: I/O APIC structures match their I/O APICs and overrides are valid.
 *
 * ACPI 6.6 section 5.2.12.3 declares one structure per I/O APIC with its ID,
 * a unique address and the Global System Interrupt where its inputs start.
 * The Max Redirection Entry register of the I/O APIC sets the number of
 * inputs, so the interrupt ranges of different I/O APICs must not overlap,
 * and the ID register of each I/O APIC must hold the declared ID. Section
 * 5.2.12.5 supports overrides only for ISA interrupt sources, so Bus must
 * be 0 and Source an ISA IRQ, and the overridden Global System Interrupt
 * must belong to an I/O APIC. Table 5.26 reserves the Polarity and Trigger
 * Mode encodings 10b and Flags bits 15:4.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "rig/mmio.h"

#define MAX_IO_APICS 16
#define IO_APIC_DATA 0x10
#define IO_APIC_ID 0x00
#define IO_APIC_VERSION 0x01
#define MADT_OVERRIDE 2
#define ISA_IRQS 16

struct io_apic {
    uint8_t id;
    uint32_t address, base, inputs;
};

static int io_apic_read(uint32_t address, uint32_t index, uint32_t *value, char *error,
                        size_t error_size)
{
    struct rig_phys_mapping mapping;
    if (rig_phys_map(&mapping, address, IO_APIC_DATA + 4) < 0) {
        snprintf(error, error_size, "cannot map the I/O APIC at 0x%" PRIx32 ": %s", address,
                 strerror(errno));
        return -1;
    }
    rig_mmio_write32(mapping.base, index);
    *value = rig_mmio_read32((volatile uint8_t *)mapping.base + IO_APIC_DATA);
    rig_phys_unmap(&mapping);
    return 0;
}

static unsigned check_overrides(const uint8_t *madt, size_t size, const struct io_apic *apics,
                                size_t count)
{
    unsigned failures = 0;
    for (size_t offset = ACPI_MADT_ENTRIES; offset + 2 <= size; offset += madt[offset + 1]) {
        if (madt[offset] != MADT_OVERRIDE || madt[offset + 1] < 10)
            continue;
        uint8_t bus = madt[offset + 2], source = madt[offset + 3];
        uint32_t gsi;
        uint16_t flags;
        memcpy(&gsi, madt + offset + 4, sizeof(gsi));
        memcpy(&flags, madt + offset + 8, sizeof(flags));
        if (bus != 0 || source >= ISA_IRQS)
            MACHINE_REPORT(failures, "override of bus %u source %u is not an ISA interrupt"
                           " source", bus, source);
        int owned = 0;
        for (size_t i = 0; i < count; ++i)
            owned |= gsi >= apics[i].base && gsi - apics[i].base < apics[i].inputs;
        if (!owned)
            MACHINE_REPORT(failures, "override of IRQ %u targets Global System Interrupt %"
                           PRIu32 ", which no I/O APIC provides", source, gsi);
        if ((flags & 0x3) == 0x2 || (flags & 0xc) == 0x8 || (flags & 0xfff0))
            MACHINE_REPORT(failures, "override of IRQ %u has MPS INTI flags 0x%04x with a"
                           " reserved encoding or reserved bits", source, flags);
    }
    return failures;
}

static test_result_t io_apics(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    size_t size;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, sizeof(error));
    if (!madt)
        TINFRA("%s", error);
    struct io_apic apics[MAX_IO_APICS];
    size_t count = 0;
    unsigned failures = 0;
    int status = 0;
    for (size_t offset = ACPI_MADT_ENTRIES; status == 0 && offset < size;) {
        if (size - offset < 2 || madt[offset + 1] < 2 || madt[offset + 1] > size - offset) {
            snprintf(error, sizeof(error), "MADT entry at offset %zu exceeds the table", offset);
            status = -1;
            break;
        }
        if (madt[offset] == ACPI_MADT_IO_APIC && madt[offset + 1] >= 12 &&
            count < MAX_IO_APICS) {
            struct io_apic *apic = &apics[count++];
            uint32_t id = 0, version = 0;
            apic->id = madt[offset + 2];
            memcpy(&apic->address, madt + offset + 4, sizeof(apic->address));
            memcpy(&apic->base, madt + offset + 8, sizeof(apic->base));
            status = io_apic_read(apic->address, IO_APIC_ID, &id, error, sizeof(error)) < 0 ||
                     io_apic_read(apic->address, IO_APIC_VERSION, &version, error,
                                  sizeof(error)) < 0 ? -1 : 0;
            apic->inputs = ((version >> 16) & 0xff) + 1;
            printf(RIG_TAG "-note I/O APIC %u at 0x%08" PRIx32 ": GSI %" PRIu32 " to %" PRIu32
                   ", ID register 0x%08" PRIx32 "\n", apic->id, apic->address, apic->base,
                   apic->base + apic->inputs - 1, id);
            if (status == 0 && (id >> 24) != apic->id)
                MACHINE_REPORT(failures, "I/O APIC at 0x%08" PRIx32 " has ID %" PRIu32 " in its"
                               " ID register, but the MADT declares ID %u", apic->address,
                               id >> 24, apic->id);
        }
        offset += madt[offset + 1];
    }
    for (size_t i = 0; status == 0 && i < count; ++i)
        for (size_t j = i + 1; j < count; ++j) {
            if (apics[i].address == apics[j].address)
                MACHINE_REPORT(failures, "I/O APICs %u and %u share address 0x%08" PRIx32,
                               apics[i].id, apics[j].id, apics[i].address);
            if (apics[i].base < apics[j].base + apics[j].inputs &&
                apics[j].base < apics[i].base + apics[i].inputs)
                MACHINE_REPORT(failures, "I/O APICs %u and %u have overlapping Global System"
                               " Interrupt ranges", apics[i].id, apics[j].id);
        }
    if (status == 0)
        failures += check_overrides(madt, size, apics, count);
    free(madt);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the MADT describes no I/O APIC");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0004, io_apics,
                      "I/O APIC structures match their I/O APICs and overrides are valid",
                      MACHINE_ACPI_6_6, "5.2.12.3");
