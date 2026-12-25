/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0014: PM1 enable bits keep their values and status bits clear on a 1.
 *
 * ACPI 6.6 section 4.8.3.1 splits the PM1a Event block into a status and an
 * enable register of PM1_EVT_LEN / 2 bytes, which software accesses as bytes
 * or words. Table 4.11 returns zero for status bits 6, 7, 12 and 13, and
 * Table 4.12 returns zero for enable bits 1 to 4, 11 to 13 and 15. GBL_EN is
 * read write, as are TMR_EN with a PM timer and the button and RTC enables
 * that clear PWR_BUTTON, SLP_BUTTON and FIX_RTC flags of the FADT announce.
 * Hardware sets the status bits, so writing a 1 clears a bit and never sets
 * one, and writing a 0 changes nothing. PM1b is optional and holds the same
 * bit positions. The test never enables an event whose status bit is set, so
 * the SCI handler of Linux stays out of the way.
 */
#include <inttypes.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

#define TMR 0x0001
#define GBL 0x0020
#define PWRBTN 0x0100
#define SLPBTN 0x0200
#define RTC 0x0400
#define STATUS_ZERO 0x30c0
#define ENABLE_ZERO 0xb81e
#define STATUS_DEFINED 0xc731
#define ATTEMPTS 8

struct event {
    struct acpi_gas block;
    unsigned half;
};

static int read_register(const struct event *event, int enable, uint32_t *value, char *error,
                         size_t error_size)
{
    return machine_space_read(event->block.space,
                              event->block.address + (enable ? event->half : 0), 2, value, error,
                              error_size);
}

static int write_register(const struct event *event, int enable, uint32_t value, char *error,
                          size_t error_size)
{
    return machine_space_write(event->block.space,
                               event->block.address + (enable ? event->half : 0), 2, value,
                               error, error_size);
}

/* Return 1 after a trial without a pending event of bits, 0 to retry and -1 on error. */
static int try_enable(const struct event *event, uint32_t bits, uint32_t *set, uint32_t *clear,
                      char *error, size_t error_size)
{
    uint32_t original, status;
    if (write_register(event, 0, bits, error, error_size) < 0 ||
        read_register(event, 1, &original, error, error_size) < 0 ||
        write_register(event, 1, original | bits, error, error_size) < 0 ||
        read_register(event, 1, set, error, error_size) < 0 ||
        write_register(event, 1, original & ~bits, error, error_size) < 0 ||
        read_register(event, 1, clear, error, error_size) < 0 ||
        write_register(event, 1, original, error, error_size) < 0 ||
        read_register(event, 0, &status, error, error_size) < 0)
        return -1;
    return !(status & bits);
}

static int check_enable(const struct event *event, uint32_t bits, const char *name,
                        unsigned *failures, char *error, size_t error_size)
{
    uint32_t set = 0, clear = 0;
    int done = 0;
    for (unsigned i = 0; !done && i < ATTEMPTS; ++i)
        if ((done = try_enable(event, bits, &set, &clear, error, error_size)) < 0)
            return -1;
    if (!done) {
        snprintf(error, error_size, "%s events keep arriving during the test", name);
        return -1;
    }
    if ((set & bits) != bits || (clear & bits))
        MACHINE_REPORT(*failures, "%s_EN is read write, but PM1 Enable reads 0x%04" PRIx32
                       " after setting it and 0x%04" PRIx32 " after clearing it", name, set,
                       clear);
    return 0;
}

static int check_enables(const struct event *event, const struct machine_fadt *fadt,
                         unsigned *failures, char *error, size_t error_size)
{
    struct acpi_gas timer = machine_fadt_block(&fadt->x_pm_timer, fadt->pm_timer);
    const struct {
        int present;
        uint32_t bits;
        const char *name;
    } enables[] = {
        {!!timer.address, TMR, "TMR"},
        {1, GBL, "GBL"},
        {!(fadt->flags & ACPI_FADT_PWR_BUTTON), PWRBTN, "PWRBTN"},
        {!(fadt->flags & ACPI_FADT_SLP_BUTTON), SLPBTN, "SLPBTN"},
        {!(fadt->flags & ACPI_FADT_FIX_RTC), RTC, "RTC"},
    };
    for (size_t i = 0; i < sizeof(enables) / sizeof(enables[0]); ++i)
        if (enables[i].present && check_enable(event, enables[i].bits, enables[i].name, failures,
                                               error, error_size) < 0)
            return -1;
    uint32_t original, reserved, low, high;
    if (read_register(event, 1, &original, error, error_size) < 0 ||
        write_register(event, 1, original | ENABLE_ZERO, error, error_size) < 0 ||
        read_register(event, 1, &reserved, error, error_size) < 0 ||
        write_register(event, 1, original, error, error_size) < 0 ||
        machine_space_read(event->block.space, event->block.address + event->half, 1, &low,
                           error, error_size) < 0 ||
        machine_space_read(event->block.space, event->block.address + event->half + 1, 1, &high,
                           error, error_size) < 0)
        return -1;
    if (reserved & ENABLE_ZERO)
        MACHINE_REPORT(*failures, "PM1 Enable reserved bits always return zero, but read 0x%04"
                       PRIx32 " after writing ones", reserved & ENABLE_ZERO);
    if ((low | high << 8) != original)
        MACHINE_REPORT(*failures, "PM1 Enable reads 0x%04" PRIx32 " as bytes and 0x%04" PRIx32
                       " as a word", low | high << 8, original);
    return 0;
}

static int check_status(const struct event *event, unsigned *failures, char *error,
                        size_t error_size)
{
    uint32_t before, zeros, after;
    /* The timer may carry between two accesses, so only other bits can prove a change. */
    if (read_register(event, 0, &before, error, error_size) < 0 ||
        write_register(event, 0, 0, error, error_size) < 0 ||
        read_register(event, 0, &zeros, error, error_size) < 0 ||
        write_register(event, 0, STATUS_DEFINED, error, error_size) < 0 ||
        read_register(event, 0, &after, error, error_size) < 0)
        return -1;
    printf(RIG_TAG "-note PM1 Status 0x%04" PRIx32 " before and 0x%04" PRIx32 " after writing"
           " ones\n", before, after);
    if ((before | after) & STATUS_ZERO)
        MACHINE_REPORT(*failures, "PM1 Status 0x%04" PRIx32 " sets reserved bits that always"
                       " return zero", before | after);
    if (before & ~zeros)
        MACHINE_REPORT(*failures, "PM1 Status changes from 0x%04" PRIx32 " to 0x%04" PRIx32
                       " on a write of zero", before, zeros);
    if (!(after & STATUS_DEFINED))
        return 0;
    /* A carry of the timer right after the write is legitimate once, not twice. */
    if (write_register(event, 0, STATUS_DEFINED, error, error_size) < 0 ||
        read_register(event, 0, &after, error, error_size) < 0)
        return -1;
    if (after & STATUS_DEFINED)
        MACHINE_REPORT(*failures, "PM1 Status reads 0x%04" PRIx32 " after writing ones, which"
                       " clear status bits", after);
    return 0;
}

static test_result_t pm1_events(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (fadt.flags & ACPI_FADT_HW_REDUCED_ACPI)
        TSKIP("HW_REDUCED_ACPI provides no PM1 registers");
    struct event event = {.block = machine_fadt_block(&fadt.x_pm1a_event, fadt.pm1a_event),
                          .half = fadt.pm1_event_length / 2u};
    if (!event.block.address || event.half < 2)
        TFAIL("the FADT describes no PM1a Event block of at least 4 bytes");
    unsigned failures = 0;
    if (event.block.address & 3)
        MACHINE_REPORT(failures, "the PM1a Event block at 0x%" PRIx64 " is not aligned to 32"
                       " bits", event.block.address);
    if (check_status(&event, &failures, error, sizeof(error)) < 0 ||
        check_enables(&event, &fadt, &failures, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0014, pm1_events,
                      "PM1 enable bits keep their values and status bits clear on a 1",
                      MACHINE_ACPI_6_6, "4.8.3.1");
