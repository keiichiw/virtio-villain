/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PL0001: The PL031 real time clock counts, loads and matches.
 *
 * The Arm PL031 manual DDI 0224 defines the registers in section 3.2. The
 * identification registers return part number 031h and designer 41h. The
 * Data Register counts seconds and takes over the value of the Load Register,
 * also across the wrap at FFFFFFFFh. The Load, Match and Interrupt Mask
 * registers return their written value. When the counter reaches the Match
 * Register the raw interrupt status is set, the masked status follows it
 * only while the mask bit is set, and a 1 in the Interrupt Clear Register
 * clears both. A write to either status has no effect. The test restores the
 * time.
 */
#include <inttypes.h>
#include <time.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/primecell.h"

#define RTC_PART 0x031
#define RTC_DESIGNER 0x41000u
#define RTC_DR 0x00
#define RTC_MR 0x04
#define RTC_LR 0x08
#define RTC_CR 0x0c
#define RTC_IMSC 0x10
#define RTC_RIS 0x14
#define RTC_MIS 0x18
#define RTC_ICR 0x1c

static struct machine_primecell rtc;
static unsigned failures;

static uint32_t get(unsigned offset)
{
    return machine_primecell_read(&rtc, offset);
}

static void put(unsigned offset, uint32_t value)
{
    machine_primecell_write(&rtc, offset, value);
}

static int64_t seconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec;
}

static void check_register(const char *name, unsigned offset, uint32_t value, uint32_t mask)
{
    put(offset, value);
    uint32_t actual = get(offset);
    if (actual != (value & mask))
        MACHINE_REPORT(failures, "%s reads 0x%08" PRIx32 " after a write of 0x%08" PRIx32, name,
                       actual, value);
}

static void check_load(uint32_t value)
{
    check_register("RTCLR", RTC_LR, value, UINT32_MAX);
    sleep(3);
    uint32_t elapsed = get(RTC_DR) - value;
    if (elapsed < 1 || elapsed > 5)
        MACHINE_REPORT(failures, "RTCDR reads 0x%08" PRIx32 " 3 s after 0x%08" PRIx32
                       " was loaded", get(RTC_DR), value);
}

static void check_match(void)
{
    put(RTC_IMSC, 0);
    uint32_t mask_clear = get(RTC_IMSC);
    put(RTC_MR, get(RTC_DR) - 1);
    put(RTC_ICR, 1);
    uint32_t before = get(RTC_RIS);
    put(RTC_MR, get(RTC_DR) + 2);
    sleep(4);
    uint32_t raw = get(RTC_RIS), masked = get(RTC_MIS);
    put(RTC_IMSC, 1);
    uint32_t mask_set = get(RTC_IMSC), unmasked = get(RTC_MIS);
    put(RTC_RIS, 0);
    put(RTC_MIS, 0);
    uint32_t kept = get(RTC_RIS);
    put(RTC_ICR, 0);
    kept &= get(RTC_RIS);
    put(RTC_ICR, 1);
    uint32_t cleared = get(RTC_RIS) | get(RTC_MIS);
    put(RTC_IMSC, 0);
    if (mask_clear || mask_set != 1)
        MACHINE_REPORT(failures, "RTCIMSC reads %" PRIu32 " and %" PRIu32 " after writes of 0 and"
                       " 1", mask_clear, mask_set);
    if (before || raw != 1)
        MACHINE_REPORT(failures, "RTCRIS reads %" PRIu32 " before and %" PRIu32 " after the match,"
                       " expected 0 and 1", before, raw);
    if (masked || unmasked != raw)
        MACHINE_REPORT(failures, "RTCMIS reads %" PRIu32 " with the mask bit clear and %" PRIu32
                       " with it set, while RTCRIS is %" PRIu32, masked, unmasked, raw);
    if (raw == 1 && kept != 1)
        MACHINE_REPORT(failures, "RTCRIS is cleared by a write to a status register or of 0 to"
                       " RTCICR");
    if (cleared)
        MACHINE_REPORT(failures, "the interrupt status stays set after a write of 1 to RTCICR");
}

static test_result_t rtc_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int count = machine_primecell_find(RTC_PART, "ARMH0031", 0, &rtc, 1, error, sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the VM has no PL031 real time clock");
    printf(RIG_TAG "-note PL031 at 0x%" PRIx64 " with peripheral ID 0x%08" PRIx32 "\n",
           rtc.address, rtc.id);
    if ((rtc.id & 0xff000) != RTC_DESIGNER)
        MACHINE_REPORT(failures, "the peripheral ID 0x%08" PRIx32 " does not name Arm", rtc.id);
    uint32_t start = get(RTC_DR), match = get(RTC_MR);
    int64_t began = seconds();
    sleep(3);
    uint32_t elapsed = get(RTC_DR) - start;
    if (elapsed < 2 || elapsed > 4)
        MACHINE_REPORT(failures, "RTCDR advances by %" PRIu32 " in 3 s", elapsed);
    check_register("RTCMR", RTC_MR, 0xa5a55a5a, UINT32_MAX);
    check_load(1000000000);
    check_load(UINT32_MAX);
    check_match();
    put(RTC_LR, start + (uint32_t)(seconds() - began));
    put(RTC_MR, match);
    machine_primecell_release(&rtc, 1);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PL0001, rtc_registers,
                      "The PL031 real time clock counts, loads and matches",
                      MACHINE_PL031, "3.3");
