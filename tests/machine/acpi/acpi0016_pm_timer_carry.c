/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0016: A change of the last PM timer bit sets TMR_STS and raises an SCI.
 *
 * ACPI 6.6 section 4.8.2.1 sets TMR_STS any time the last bit of the PM
 * timer changes in either direction, which is bit 23 or with TMR_VAL_EXT bit
 * 31. When TMR_EN is set, that raises an ACPI event. The test clears
 * TMR_STS, waits for the bit to change and expects TMR_STS within 100 ms,
 * once for each direction. It then sets TMR_EN before a third change and
 * expects the SCI. Linux has no handler for that event, so its SCI handler
 * counts it in ff_pmtimer and clears TMR_EN. Bit 23 changes every 2.3
 * seconds. Bit 31 changes every 10 minutes, so a 32 bit timer is tested
 * only when a change is near.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

#define TMR 0x0001
#define TICKS_PER_MS 3580u
#define MARGIN_TICKS (50 * TICKS_PER_MS)
#define SETTLE_US 100000
#define LONGEST_WAIT_MS 5000

struct timer {
    struct acpi_gas block, event;
    unsigned half;
    uint32_t last;
};

static int read_timer(const struct timer *timer, uint32_t *value, char *error, size_t error_size)
{
    return machine_space_read(timer->block.space, timer->block.address, 4, value, error,
                              error_size);
}

static uint32_t remaining(const struct timer *timer, uint32_t value)
{
    return timer->last - (value & (timer->last - 1));
}

static unsigned long sci_count(void)
{
    char line[128] = "";
    FILE *stream = fopen("/sys/firmware/acpi/interrupts/ff_pmtimer", "re");
    if (!stream)
        return 0;
    if (!fgets(line, sizeof(line), stream))
        line[0] = '\0';
    fclose(stream);
    return strtoul(line, NULL, 10);
}

/*
 * Clear TMR_STS well before a change, wait for the change and return the
 * status afterwards. early tells whether the bit was set before the change.
 */
static int carry(const struct timer *timer, int enable, uint32_t *before, uint32_t *status,
                 int *early, char *error, size_t error_size)
{
    uint32_t value, enabled;
    if (read_timer(timer, &value, error, error_size) < 0)
        return -1;
    while (remaining(timer, value) < 2 * MARGIN_TICKS) {
        usleep(10000);
        if (read_timer(timer, &value, error, error_size) < 0)
            return -1;
    }
    *before = value & timer->last;
    if (machine_space_write(timer->event.space, timer->event.address, 2, TMR, error,
                            error_size) < 0 ||
        machine_space_read(timer->event.space, timer->event.address + timer->half, 2, &enabled,
                           error, error_size) < 0 ||
        (enable && machine_space_write(timer->event.space, timer->event.address + timer->half, 2,
                                       enabled | TMR, error, error_size) < 0))
        return -1;
    uint32_t margin = remaining(timer, value) - MARGIN_TICKS;
    usleep((useconds_t)(margin / TICKS_PER_MS) * 1000);
    if (machine_space_read(timer->event.space, timer->event.address, 2, status, error,
                           error_size) < 0 ||
        read_timer(timer, &value, error, error_size) < 0)
        return -1;
    *early = (*status & TMR) && (value & timer->last) == *before;
    while ((value & timer->last) == *before) {
        usleep(1000);
        if (read_timer(timer, &value, error, error_size) < 0)
            return -1;
    }
    usleep(SETTLE_US);
    return machine_space_read(timer->event.space, timer->event.address, 2, status, error,
                              error_size);
}

static test_result_t pm_timer_carry(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (fadt.flags & ACPI_FADT_HW_REDUCED_ACPI)
        TSKIP("HW_REDUCED_ACPI makes OSPM ignore the PM timer fields");
    int wide = !!(fadt.flags & ACPI_FADT_TMR_VAL_EXT);
    struct timer timer = {.block = machine_fadt_block(&fadt.x_pm_timer, fadt.pm_timer),
                          .event = machine_fadt_block(&fadt.x_pm1a_event, fadt.pm1a_event),
                          .half = fadt.pm1_event_length / 2u,
                          .last = wide ? UINT32_C(1) << 31 : UINT32_C(1) << 23};
    if (!timer.block.address)
        TSKIP("the FADT describes no PM timer");
    if (!timer.event.address || timer.half < 2)
        TFAIL("the FADT describes no PM1a Event block for TMR_STS");
    uint32_t value;
    if (read_timer(&timer, &value, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (remaining(&timer, value) / TICKS_PER_MS > LONGEST_WAIT_MS)
        TSKIP("bit 31 of the 32 bit PM timer changes only in %" PRIu32 " s",
              remaining(&timer, value) / TICKS_PER_MS / 1000);
    unsigned failures = 0, directions = wide ? 1 : 2;
    for (unsigned i = 0; i < directions; ++i) {
        uint32_t before, status;
        int early;
        if (carry(&timer, 0, &before, &status, &early, error, sizeof(error)) < 0)
            TINFRA("%s", error);
        if (early)
            MACHINE_REPORT(failures, "TMR_STS is set before bit %u of the PM timer changes",
                           wide ? 31 : 23);
        if (!(status & TMR))
            MACHINE_REPORT(failures, "TMR_STS stays clear after bit %u of the PM timer changed"
                           " from %d to %d", wide ? 31 : 23, before != 0, before == 0);
    }
    if (wide || failures)
        return failures ? TEST_FAIL : TEST_PASS;
    uint32_t before, status, enable;
    int early;
    unsigned long count = sci_count();
    if (carry(&timer, 1, &before, &status, &early, error, sizeof(error)) < 0 ||
        machine_space_read(timer.event.space, timer.event.address + timer.half, 2, &enable,
                           error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned long raised = sci_count() - count;
    if (!raised)
        MACHINE_REPORT(failures, "no SCI arrives for a PM timer carry with TMR_EN set, PM1"
                       " Status 0x%04" PRIx32 " and Enable 0x%04" PRIx32, status, enable);
    if ((enable & TMR) && machine_space_write(timer.event.space, timer.event.address + timer.half,
                                              2, enable & ~TMR, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    printf(RIG_TAG "-note %lu SCI for one PM timer carry\n", raised);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0016, pm_timer_carry,
                      "A change of the last PM timer bit sets TMR_STS and raises an SCI",
                      MACHINE_ACPI_6_6, "4.8.2.1");
