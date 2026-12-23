/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PL0002: Hostile PL031 accesses leave the clock usable.
 *
 * The Arm PL031 manual DDI 0224 reserves most of the 4 KiB register range in
 * section 3.2 and defines registers of up to 32 bits. Two vCPUs access the
 * whole range with 1, 2, 4 and 8 bytes and with random and extreme values,
 * which moves the time, the match value and the interrupt mask back and
 * forth. The VMM must survive, the identification registers must not change
 * and the clock must count from a loaded value again.
 */
#include <inttypes.h>
#include <pthread.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/primecell.h"

#define RTC_PART 0x031
#define RTC_DR 0x00
#define RTC_LR 0x08
#define RTC_IMSC 0x10
#define RTC_ICR 0x1c
#define ROUNDS 100000
#define LOADED 1700000000u

static struct machine_primecell rtc;

static void *flood(void *argument)
{
    machine_primecell_flood(&rtc, 0, PRIMECELL_SIZE, PRIMECELL_SIZE, ROUNDS,
                            *(const unsigned *)argument);
    return NULL;
}

static test_result_t hostile_rtc(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static const unsigned seeds[2] = {1, 2};
    pthread_t thread;
    unsigned failures = 0;
    int count = machine_primecell_find(RTC_PART, "ARMH0031", 0, &rtc, 1, error, sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the VM has no PL031 real time clock");
    uint32_t start = machine_primecell_read(&rtc, RTC_DR);
    if (pthread_create(&thread, NULL, flood, (void *)(uintptr_t)&seeds[1]))
        TINFRA("cannot start the second thread");
    flood((void *)(uintptr_t)&seeds[0]);
    pthread_join(thread, NULL);
    machine_primecell_write(&rtc, RTC_IMSC, 0);
    machine_primecell_write(&rtc, RTC_ICR, 1);
    machine_primecell_write(&rtc, RTC_LR, LOADED);
    sleep(3);
    uint32_t elapsed = machine_primecell_read(&rtc, RTC_DR) - LOADED, id = 0;
    for (unsigned i = 0; i < 4; ++i)
        id |= (machine_primecell_read(&rtc, PRIMECELL_PERIPHERAL_ID + 4 * i) & 0xff) << (8 * i);
    if (elapsed < 1 || elapsed > 5)
        MACHINE_REPORT(failures, "RTCDR advances by %" PRIu32 " in the 3 s after a load",
                       elapsed);
    if (id != rtc.id)
        MACHINE_REPORT(failures, "the peripheral ID changed from 0x%08" PRIx32 " to 0x%08" PRIx32,
                       rtc.id, id);
    machine_primecell_write(&rtc, RTC_LR, start);
    machine_primecell_release(&rtc, 1);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PL0002, hostile_rtc, "Hostile PL031 accesses leave the clock usable",
                      MACHINE_PL031, "3.2");
