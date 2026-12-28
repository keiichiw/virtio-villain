/* SPDX-License-Identifier: Apache-2.0 */
/*
 * IOAPIC0002: Hostile I/O APIC access keeps the entries of the OS working.
 *
 * The 82093AA datasheet defines registers up to the last redirection entry
 * and only 32 bit accesses to IOWIN. The test selects every index, also
 * beyond the last register, writes random entries with reserved delivery
 * modes, accesses the page with other sizes and offsets and writes the EOI
 * register at offset 40h that later versions have. The random entries stay
 * masked or name an unused input. The test switches its inputs between
 * masked and unmasked while a second vCPU keeps the serial console busy, so
 * interrupts arrive in between. Entries that Linux uses must keep their
 * values and the VMM must survive.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/ioapic.h"
#include "machine/pci.h"

#define MAX_APICS 8
#define MAX_PINS 120
#define ROUNDS 200
#define EOI_REGISTER 0x40
/* The volatile bits of an entry in use */
#define STATUS_BITS (UINT64_C(1) << 12 | UINT64_C(1) << 14)

static atomic_int stop;

static void *console_run(void *argument)
{
    unsigned long *lines = argument;
    char error[MACHINE_ERROR_SIZE];
    if (machine_pin_cpu(1, error, sizeof(error)) < 0)
        return NULL;
    while (!atomic_load(&stop)) {
        printf("machine console traffic %lu\n", ++*lines);
        fflush(stdout);
        usleep(2000);
    }
    return NULL;
}

static uint32_t next(uint32_t *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static void sweep(const struct machine_ioapic *apic, uint32_t *seed)
{
    volatile uint8_t *base = apic->mapping.base;
    unsigned last = IOAPIC_TABLE + 2 * apic->entries;
    for (unsigned index = 0; index < 256; ++index) {
        (void)machine_ioapic_read(apic, (uint8_t)index);
        if ((index > IOAPIC_ID && index < IOAPIC_TABLE) || index >= last)
            machine_ioapic_write(apic, (uint8_t)index, next(seed));
    }
    rig_mmio_write32(base + IOAPIC_SELECT, 0xffffff00u | IOAPIC_VERSION);
    (void)rig_mmio_read32(base + IOAPIC_WINDOW);
    rig_mmio_write32(base + IOAPIC_SELECT, IOAPIC_VERSION);
    for (unsigned offset = 0; offset < IOAPIC_SIZE; offset += 4) {
        (void)rig_mmio_read8(base + offset);
        (void)rig_mmio_read16(base + offset);
        (void)rig_mmio_read32(base + offset);
        if (offset != IOAPIC_SELECT && offset != IOAPIC_WINDOW && offset != EOI_REGISTER)
            rig_mmio_write32(base + offset, next(seed));
    }
    /* Vectors below 10h belong to no interrupt of the OS. */
    for (unsigned vector = 0; vector < 16; ++vector)
        rig_mmio_write32(base + EOI_REGISTER, vector);
}

static void abuse_entry(const struct machine_ioapic *apic, unsigned pin, uint32_t *seed)
{
    uint8_t index = (uint8_t)(IOAPIC_TABLE + 2 * pin);
    for (unsigned mode = 0; mode < 8; ++mode) {
        uint32_t low = (next(seed) & 0xf8ff) | mode << 8;
        machine_ioapic_write(apic, (uint8_t)(index + 1), next(seed));
        machine_ioapic_write(apic, index, low | IOAPIC_REDIRECTION_MASK);
        /* Fixed delivery of the spurious vector is harmless should the input ever fire. */
        machine_ioapic_write(apic, index, 0xff);
        machine_ioapic_write(apic, index, 0xff | IOAPIC_REDIRECTION_MASK);
    }
}

static unsigned check_apic(const struct machine_ioapic *apic)
{
    unsigned failures = 0, pins = apic->entries < MAX_PINS ? apic->entries : MAX_PINS;
    uint64_t original[MAX_PINS];
    uint32_t seed = 0x2468ace1, version = machine_ioapic_read(apic, IOAPIC_VERSION);
    for (unsigned pin = 0; pin < pins; ++pin)
        original[pin] = machine_ioapic_entry(apic, pin);
    for (unsigned round = 0; round < ROUNDS; ++round) {
        sweep(apic, &seed);
        for (unsigned pin = 0; pin < pins; ++pin)
            if (original[pin] & IOAPIC_REDIRECTION_MASK)
                abuse_entry(apic, pin, &seed);
    }
    for (unsigned pin = 0; pin < pins; ++pin) {
        uint64_t entry = machine_ioapic_entry(apic, pin);
        if (original[pin] & IOAPIC_REDIRECTION_MASK)
            machine_ioapic_set_entry(apic, pin, original[pin]);
        else if ((entry ^ original[pin]) & ~STATUS_BITS)
            MACHINE_REPORT(failures, "entry %u in use changes from 0x%016" PRIx64 " to 0x%016"
                           PRIx64, pin, original[pin], entry);
    }
    uint32_t after = machine_ioapic_read(apic, IOAPIC_VERSION);
    if (after != version)
        MACHINE_REPORT(failures, "the version register reads 0x%08" PRIx32 " instead of 0x%08"
                       PRIx32, after, version);
    return failures;
}

static test_result_t hostile_access(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ioapic apics[MAX_APICS];
    int count = machine_ioapics(apics, MAX_APICS, error, sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the MADT lists no I/O APIC");
    pthread_t thread;
    unsigned long lines = 0;
    if (machine_pin_cpu(0, error, sizeof(error)) < 0 ||
        pthread_create(&thread, NULL, console_run, &lines))
        TINFRA("cannot start the console thread");
    unsigned failures = 0;
    for (int i = 0; i < count; ++i)
        failures += check_apic(&apics[i]);
    atomic_store(&stop, 1);
    pthread_join(thread, NULL);
    printf(RIG_TAG "-note %lu console lines during the abuse\n", lines);
    machine_ioapics_release(apics, (size_t)count);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(IOAPIC0002, hostile_access,
                      "Hostile I/O APIC access keeps the entries of the OS working",
                      MACHINE_82093AA, "3.1");
