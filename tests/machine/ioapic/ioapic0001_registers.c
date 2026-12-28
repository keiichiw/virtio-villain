/* SPDX-License-Identifier: Apache-2.0 */
/*
 * IOAPIC0001: I/O APIC registers follow their attributes.
 *
 * The 82093AA datasheet reaches all registers through IOREGSEL, whose bits 7:0
 * are read write, and IOWIN. The version register is read only. Its Maximum
 * Redirection Entry is at most 239 and its reserved bits 31:24 and 14:8 are
 * zero, while later versions use bit 15. The ID register keeps bits 27:24. In
 * a redirection entry the vector, delivery mode, destination mode, polarity,
 * trigger mode, mask and destination are read write. Delivery Status and
 * Remote IRR are read only. Bits 55:17 are reserved without a defined read
 * value, so kept bits are only a note. The two halves of an entry are separate
 * registers. The test writes only entries that Linux masked, keeps them masked
 * and restores them.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/ioapic.h"

#define MAX_APICS 8
#define READ_ONLY (IOAPIC_DELIVERY_STATUS | IOAPIC_REMOTE_IRR)
#define ENTRY_RESERVED UINT64_C(0x00fffffffffe0000)

static unsigned failures, reserved_noted;

static void check_identity(const struct machine_ioapic *apic)
{
    volatile uint8_t *base = apic->mapping.base;
    static const uint8_t selects[] = {0x00, 0x01, 0x3f, 0x55, 0xaa};
    for (size_t i = 0; i < sizeof(selects); ++i) {
        rig_mmio_write32(base + IOAPIC_SELECT, selects[i]);
        uint32_t value = rig_mmio_read32(base + IOAPIC_SELECT);
        if ((value & 0xff) != selects[i])
            MACHINE_REPORT(failures, "IOREGSEL reads 0x%08" PRIx32 " after a write of 0x%02x",
                           value, selects[i]);
    }
    uint32_t version = machine_ioapic_read(apic, IOAPIC_VERSION);
    machine_ioapic_write(apic, IOAPIC_VERSION, ~version);
    uint32_t after = machine_ioapic_read(apic, IOAPIC_VERSION);
    printf(RIG_TAG "-note I/O APIC at 0x%" PRIx64 " version 0x%08" PRIx32 "\n", apic->address,
           version);
    if (version & 0xff007f00)
        MACHINE_REPORT(failures, "the version register 0x%08" PRIx32 " sets reserved bits",
                       version);
    if (apic->entries > 240)
        MACHINE_REPORT(failures, "Maximum Redirection Entry %u exceeds 239", apic->entries - 1);
    if (after != version)
        MACHINE_REPORT(failures, "the version register changes from 0x%08" PRIx32 " to 0x%08"
                       PRIx32 " on a write", version, after);
    uint32_t id = machine_ioapic_read(apic, IOAPIC_ID);
    machine_ioapic_write(apic, IOAPIC_ID, id ^ 0x0f000000);
    uint32_t changed = machine_ioapic_read(apic, IOAPIC_ID);
    machine_ioapic_write(apic, IOAPIC_ID, id);
    if ((changed ^ id) != 0x0f000000)
        MACHINE_REPORT(failures, "the ID register reads 0x%08" PRIx32 " after a write of 0x%08"
                       PRIx32, changed, id ^ 0x0f000000);
}

static void check_entry(const struct machine_ioapic *apic, unsigned pin, uint64_t original)
{
    /* Level, active low, logical and lowest priority, then the complement of the free bits */
    static const uint64_t patterns[] = {UINT64_C(0xa50000000001a9a5),
                                        UINT64_C(0x5a0000000001005a),
                                        UINT64_C(0xff000000000120fe)};
    for (size_t i = 0; i < sizeof(patterns) / sizeof(patterns[0]); ++i) {
        machine_ioapic_set_entry(apic, pin, patterns[i]);
        uint64_t entry = machine_ioapic_entry(apic, pin);
        if (entry != patterns[i])
            MACHINE_REPORT(failures, "entry %u reads 0x%016" PRIx64 " after a write of 0x%016"
                           PRIx64, pin, entry, patterns[i]);
    }
    uint64_t base = UINT64_C(0x0100000000018031);
    machine_ioapic_set_entry(apic, pin, base);
    uint64_t before = machine_ioapic_entry(apic, pin);
    machine_ioapic_set_entry(apic, pin, base | READ_ONLY | ENTRY_RESERVED);
    uint64_t entry = machine_ioapic_entry(apic, pin);
    if ((entry ^ before) & READ_ONLY)
        MACHINE_REPORT(failures, "entry %u takes a write to Delivery Status or Remote IRR and"
                       " reads 0x%016" PRIx64, pin, entry);
    if ((entry & ENTRY_RESERVED) && !reserved_noted++)
        printf(RIG_TAG "-note entry %u keeps reserved bits and reads 0x%016" PRIx64 "\n", pin,
               entry);
    machine_ioapic_set_entry(apic, pin, base);
    machine_ioapic_write(apic, (uint8_t)(IOAPIC_TABLE + 2 * pin + 1), 0x3c000000);
    entry = machine_ioapic_entry(apic, pin);
    if ((uint32_t)entry != (uint32_t)base || entry >> 56 != 0x3c)
        MACHINE_REPORT(failures, "entry %u reads 0x%016" PRIx64 " after a write of the high"
                       " half alone", pin, entry);
    /* Edge mode clears Remote IRR in some models before the original entry returns. */
    machine_ioapic_set_entry(apic, pin, IOAPIC_REDIRECTION_MASK);
    machine_ioapic_set_entry(apic, pin, original);
}

static test_result_t registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ioapic apics[MAX_APICS];
    int count = machine_ioapics(apics, MAX_APICS, error, sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the MADT lists no I/O APIC");
    unsigned tested = 0;
    for (int i = 0; i < count; ++i) {
        check_identity(&apics[i]);
        for (unsigned pin = 0; pin < apics[i].entries && pin < 120; ++pin) {
            uint64_t entry = machine_ioapic_entry(&apics[i], pin);
            if (!(entry & IOAPIC_REDIRECTION_MASK))
                continue;
            check_entry(&apics[i], pin, entry);
            ++tested;
        }
    }
    printf(RIG_TAG "-note %u masked redirection entries\n", tested);
    machine_ioapics_release(apics, (size_t)count);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(IOAPIC0001, registers, "I/O APIC registers follow their attributes",
                      MACHINE_82093AA, "3.2");
