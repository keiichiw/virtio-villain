/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0030: The GTDT and the Arm boot flags describe the timers and PSCI.
 *
 * ACPI 6.6 section 5.2.25 describes the per processor timers of an Arm
 * system. Each timer interrupt is a private peripheral interrupt of the GIC
 * with GSIs 16 to 31, and its flags use only bits 2:0. Addresses of counter
 * blocks that do not exist hold all ones. Platform timer structures lie in
 * the table and have the lengths of Tables 5.139 and 5.142. Linux takes its
 * timer interrupt from this table, so an interrupt line of arch_timer must
 * have one of these numbers and count. Section 5.2.9.4 announces PSCI and its
 * conduit in the FADT and keeps the other bits at zero. A GTDT exists only on
 * Arm, and other architectures leave these flags at zero.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"

#define FADT_ARM_FLAGS 129
#define PSCI_COMPLIANT 0x1u
#define PSCI_USE_HVC 0x2u
#define GTDT_REVISION 3
#define GTDT_LENGTH 104
#define FIRST_PPI 16
#define LAST_PPI 31
#define TIMER_FLAGS 0x7u
#define TYPE_BLOCK 0
#define TYPE_WATCHDOG 1

static const struct {
    const char *name;
    size_t offset;
    int optional;
} timers[] = {{"secure EL1", 48, 1},  {"non-secure EL1", 56, 0}, {"virtual EL1", 64, 0},
              {"EL2", 72, 1},         {"virtual EL2", 96, 1}};

static uint64_t field(const uint8_t *data, size_t offset, size_t size)
{
    uint64_t value = 0;
    memcpy(&value, data + offset, size);
    return value;
}

/* Interrupts of arch_timer on all CPUs. number receives the GIC interrupt number. */
static uint64_t timer_interrupts(unsigned *number)
{
    char line[1024];
    uint64_t total = 0;
    FILE *stream = fopen("/proc/interrupts", "re");
    while (stream && fgets(line, sizeof(line), stream)) {
        char *chip = strstr(line, "GIC"), *cursor = strchr(line, ':');
        if (!strstr(line, "arch_timer") || !chip || !cursor || cursor > chip)
            continue;
        for (++cursor; cursor < chip;) {
            char *end;
            unsigned long value = strtoul(cursor, &end, 10);
            if (end == cursor)
                break;
            total += value;
            cursor = end;
        }
        if (sscanf(chip, "%*s %u", number) != 1)
            *number = 0;
        break;
    }
    if (stream)
        fclose(stream);
    return total;
}

static unsigned check_platform_timers(const uint8_t *gtdt, size_t size)
{
    unsigned failures = 0;
    uint64_t count = field(gtdt, 88, 4), at = field(gtdt, 92, 4);
    for (uint64_t i = 0; i < count; ++i) {
        if (at < GTDT_LENGTH || at + 3 > size) {
            MACHINE_REPORT(failures, "platform timer %" PRIu64 " lies at offset %" PRIu64
                           " of a table with %zu bytes", i, at, size);
            break;
        }
        unsigned type = gtdt[at], length = (unsigned)field(gtdt, at + 1, 2);
        unsigned minimum = type == TYPE_BLOCK ? 20 : 28;
        if (type > TYPE_WATCHDOG || length < minimum || at + length > size ||
            (type == TYPE_WATCHDOG && length != 28))
            MACHINE_REPORT(failures, "platform timer %" PRIu64 " has type %u and %u bytes", i,
                           type, length);
        if (length < 4)
            break;
        at += length;
    }
    return failures;
}

static unsigned check_timers(const uint8_t *gtdt)
{
    unsigned failures = 0;
    for (size_t i = 0; i < sizeof(timers) / sizeof(timers[0]); ++i) {
        uint64_t interrupt = field(gtdt, timers[i].offset, 4);
        uint64_t flags = field(gtdt, timers[i].offset + 4, 4);
        printf(RIG_TAG "-note the %s timer has GSI %" PRIu64 " and flags 0x%" PRIx64 "\n",
               timers[i].name, interrupt, flags);
        if (!interrupt && timers[i].optional)
            continue;
        if (interrupt < FIRST_PPI || interrupt > LAST_PPI)
            MACHINE_REPORT(failures, "the %s timer has GSI %" PRIu64 ", expected 16 to 31",
                           timers[i].name, interrupt);
        if (flags & ~(uint64_t)TIMER_FLAGS)
            MACHINE_REPORT(failures, "the %s timer has reserved flags in 0x%" PRIx64,
                           timers[i].name, flags);
        for (size_t j = 0; j < i; ++j)
            if (field(gtdt, timers[j].offset, 4) == interrupt)
                MACHINE_REPORT(failures, "the %s and the %s timer share GSI %" PRIu64,
                               timers[j].name, timers[i].name, interrupt);
    }
    unsigned number = 0;
    uint64_t before = timer_interrupts(&number);
    sleep(1);
    uint64_t after = timer_interrupts(&number);
    int listed = 0;
    for (size_t i = 0; i < sizeof(timers) / sizeof(timers[0]); ++i)
        listed |= number && field(gtdt, timers[i].offset, 4) == number;
    if (!listed || after <= before)
        MACHINE_REPORT(failures, "Linux uses timer interrupt %u, which counts from %" PRIu64
                       " to %" PRIu64 " within 1 s", number, before, after);
    return failures;
}

static test_result_t generic_timer(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct utsname name;
    size_t size, fadt_size;
    unsigned failures = 0;
    if (uname(&name) < 0)
        TINFRA("cannot identify the architecture");
    int arm = !strcmp(name.machine, "aarch64");
    uint8_t *fadt = machine_acpi_sysfs_table("FACP", &fadt_size, error, sizeof(error));
    if (!fadt)
        TINFRA("%s", error);
    uint64_t flags = fadt_size >= FADT_ARM_FLAGS + 2 ? field(fadt, FADT_ARM_FLAGS, 2) : 0;
    free(fadt);
    uint8_t *gtdt = machine_acpi_sysfs_table("GTDT", &size, error, sizeof(error));
    printf(RIG_TAG "-note the Arm boot flags are 0x%04" PRIx64 "\n", flags);
    if (!arm) {
        if (gtdt)
            MACHINE_REPORT(failures, "a GTDT exists on %s", name.machine);
        if (flags)
            MACHINE_REPORT(failures, "the Arm boot flags are 0x%04" PRIx64 " on %s", flags,
                           name.machine);
        free(gtdt);
        return failures ? TEST_FAIL : TEST_PASS;
    }
    if (flags & ~(uint64_t)(PSCI_COMPLIANT | PSCI_USE_HVC) ||
        ((flags & PSCI_USE_HVC) && !(flags & PSCI_COMPLIANT)))
        MACHINE_REPORT(failures, "the Arm boot flags 0x%04" PRIx64 " have reserved bits or a PSCI"
                       " conduit without PSCI", flags);
    if (!gtdt)
        TFAIL("no GTDT describes the timers of the processors");
    if (size < GTDT_LENGTH || ((struct acpi_header *)gtdt)->revision < GTDT_REVISION) {
        MACHINE_REPORT(failures, "the GTDT has %zu bytes and revision %u, expected at least %u and"
                       " %u", size, ((struct acpi_header *)gtdt)->revision, GTDT_LENGTH,
                       GTDT_REVISION);
    } else {
        static const size_t blocks[] = {36, 80};
        for (size_t i = 0; i < 2; ++i)
            if (!field(gtdt, blocks[i], 8))
                MACHINE_REPORT(failures, "the counter block address at offset %zu is 0, expected"
                               " an address or all ones", blocks[i]);
        if (field(gtdt, 44, 4))
            MACHINE_REPORT(failures, "the reserved field at offset 44 is 0x%" PRIx64,
                           field(gtdt, 44, 4));
        failures += check_timers(gtdt);
        failures += check_platform_timers(gtdt, size);
    }
    free(gtdt);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0030, generic_timer,
                      "The GTDT and the Arm boot flags describe the timers and PSCI",
                      MACHINE_ACPI_6_6, "5.2.25");
