/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0011: The PM timer counts up at 3.579545 MHz in its announced width.
 *
 * ACPI 6.6 section 4.8.3.3 defines the PM timer as a free running count up
 * timer that runs off a 3.579545 MHz clock in the S0 state. It is 24 bits
 * wide with bits 31:24 reading zero unless the FADT flag TMR_VAL_EXT
 * announces a 32 bit timer. The test samples the timer for longer than one
 * period of 2^24 counts, so the samples cross a multiple of 2^24, where a
 * 24 bit timer wraps and a 32 bit timer carries into bit 24. Every step
 * between samples must count forward in the announced width, and the counts
 * over the whole interval must match CLOCK_MONOTONIC within 1 percent. With
 * HW_REDUCED_ACPI the FADT timer fields are ignored, as the note below Table
 * 5.9 states, and the test is skipped.
 */
#include <inttypes.h>
#include <time.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

#define FREQUENCY 3579545.0
#define SAMPLE_NS 4900000000LL
#define FORWARD_LIMIT (UINT32_C(1) << 23)

static int64_t now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

static test_result_t pm_timer(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (fadt.flags & ACPI_FADT_HW_REDUCED_ACPI)
        TSKIP("HW_REDUCED_ACPI makes OSPM ignore the PM timer fields");
    struct acpi_gas timer = machine_fadt_block(&fadt.x_pm_timer, fadt.pm_timer);
    if (!timer.address)
        TSKIP("the FADT describes no PM timer");
    int wide = !!(fadt.flags & ACPI_FADT_TMR_VAL_EXT);
    uint32_t mask = wide ? UINT32_MAX : 0xffffff, previous, value;
    unsigned failures = 0;
    uint64_t ticks = 0;
    unsigned long samples = 0;
    if (machine_space_read(timer.space, timer.address, 4, &previous, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int64_t start = now_ns(), elapsed;
    do {
        usleep(1000);
        if (machine_space_read(timer.space, timer.address, 4, &value, error, sizeof(error)) < 0)
            TINFRA("%s", error);
        elapsed = now_ns() - start;
        uint32_t step = (value - previous) & mask;
        if (!wide && value >> 24) {
            MACHINE_REPORT(failures, "24 bit PM timer reads 0x%08" PRIx32 " with bits 31:24"
                           " set", value);
            break;
        }
        if (step >= FORWARD_LIMIT) {
            MACHINE_REPORT(failures, "PM timer steps from 0x%08" PRIx32 " to 0x%08" PRIx32
                           ", which is not forward in %u bits", previous, value,
                           wide ? 32 : 24);
            break;
        }
        ticks += step;
        previous = value;
        ++samples;
    } while (elapsed < SAMPLE_NS);
    double frequency = (double)ticks * 1e9 / (double)elapsed;
    printf(RIG_TAG "-note PM timer at 0x%" PRIx64 " in space %u: %lu samples, %.0f Hz, %u bits\n",
           timer.address, timer.space, samples, frequency, wide ? 32 : 24);
    if (!failures && (frequency < FREQUENCY * 0.99 || frequency > FREQUENCY * 1.01))
        MACHINE_REPORT(failures, "PM timer counts at %.0f Hz, expected 3579545 Hz", frequency);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0011, pm_timer,
                      "The PM timer counts up at 3.579545 MHz in its announced width",
                      MACHINE_ACPI_6_6, "4.8.3.3");
