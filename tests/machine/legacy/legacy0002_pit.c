/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0002: Counter 2 of the 8254 follows its modes and read commands.
 *
 * The 8254 datasheet sets OUT low and Null Count to 1 with a mode 0 control
 * word, loads the count on the next clock and sets OUT high once after the
 * count has expired. A gate of 0 stops the counter. A latched count stays
 * until it is read or the counter is reprogrammed, so a second latch command
 * before that is ignored. A new count may follow without a control word, and
 * reads and writes of its two bytes may alternate. The read-back command
 * latches status and count together and returns the status first. Bits 5:0 of
 * the status repeat the control word. Counters read and write one or two bytes
 * as programmed and count in binary or BCD. Mode 2 repeats every N clocks.
 * Mode 3 counts down by two and holds OUT high for half of N. The clock of the
 * PC is 1.193182 MHz. Port 61h of the PC holds the gate and the output of
 * counter 2.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/legacy.h"

#define OUT 0x80
#define NULL_COUNT 0x40
#define TEN_MS 11932
#define TOLERANCE 0.02

static unsigned failures;

static void gate(int on)
{
    uint8_t value = machine_in8(PIT_PORTB) & (uint8_t)~(PIT_PORTB_GATE2 | PIT_PORTB_SPEAKER);
    machine_out8(PIT_PORTB, (uint8_t)(value | (on ? PIT_PORTB_GATE2 : 0)));
}

static int near(double actual, double expected)
{
    return actual > expected * (1 - TOLERANCE) && actual < expected * (1 + TOLERANCE);
}

static void check_mode0(void)
{
    gate(1);
    machine_out8(PIT_CONTROL, 0xb0);
    uint8_t programmed = machine_pit_status(2), port = machine_in8(PIT_PORTB);
    if ((programmed & (OUT | NULL_COUNT | 0x3f)) != (NULL_COUNT | 0x30))
        MACHINE_REPORT(failures, "status 0x%02x after a mode 0 control word, expected 0x70",
                       programmed);
    if (port & PIT_PORTB_OUT2)
        MACHINE_REPORT(failures, "port 61h shows OUT high after a mode 0 control word");
    int64_t start = machine_now_ns();
    machine_out8(PIT_COUNTER2, TEN_MS & 0xff);
    machine_out8(PIT_COUNTER2, TEN_MS >> 8);
    usleep(1000);
    uint8_t loaded = machine_pit_status(2);
    if (loaded & (OUT | NULL_COUNT))
        MACHINE_REPORT(failures, "status 0x%02x while mode 0 counts, expected OUT low and the"
                       " count loaded", loaded);
    uint16_t count = machine_pit_count(2);
    if (!count || count >= TEN_MS)
        MACHINE_REPORT(failures, "mode 0 reads count %u after 1 ms of %u", count, TEN_MS);
    int64_t elapsed;
    do {
        elapsed = machine_now_ns() - start;
    } while (!(machine_in8(PIT_PORTB) & PIT_PORTB_OUT2) && elapsed < 100000000);
    if (elapsed < 9900000 || elapsed > 15000000)
        MACHINE_REPORT(failures, "mode 0 sets OUT after %" PRId64 " us instead of 10000 us",
                       elapsed / 1000);
    usleep(20000);
    if (!(machine_pit_status(2) & OUT))
        MACHINE_REPORT(failures, "mode 0 does not hold OUT high after the count expired");
}

static void check_gate(void)
{
    gate(1);
    machine_pit_program(2, 2, 0xffff);
    usleep(2000);
    gate(0);
    usleep(1000);
    uint16_t first = machine_pit_count(2);
    usleep(5000);
    uint16_t second = machine_pit_count(2);
    if (first != second)
        MACHINE_REPORT(failures, "the count moves from %u to %u with the gate at 0", first,
                       second);
    gate(1);
}

static void check_latch(void)
{
    machine_pit_program(2, 2, 0);
    usleep(1000);
    machine_out8(PIT_CONTROL, 0x80);
    usleep(10000);
    uint16_t held = machine_pit_count(2), current = machine_pit_count(2);
    uint16_t passed = (uint16_t)(held - current);
    if (passed < TEN_MS * 9 / 10)
        MACHINE_REPORT(failures, "a second latch command replaces the latched count, only %u"
                       " clocks passed within 10 ms", passed);
    /* Read back status and count of counter 2 */
    machine_out8(PIT_CONTROL, 0xc8);
    uint8_t status = machine_in8(PIT_COUNTER2);
    uint8_t low = machine_in8(PIT_COUNTER2), high = machine_in8(PIT_COUNTER2);
    uint16_t latched = (uint16_t)(low | high << 8), now = machine_pit_count(2);
    if ((status & 0x3f) != 0x34)
        MACHINE_REPORT(failures, "the read-back command returns status 0x%02x first, expected"
                       " the control bits 0x34", status);
    if ((uint16_t)(latched - now) > TEN_MS)
        MACHINE_REPORT(failures, "the read-back command returns count %u shortly before %u",
                       latched, now);
}

/* Write a count to counter 2 without a new control word. */
static void write_count(uint16_t count)
{
    machine_out8(PIT_COUNTER2, (uint8_t)count);
    machine_out8(PIT_COUNTER2, (uint8_t)(count >> 8));
}

static void check_reprogramming(void)
{
    /* A count latched before a control word is gone afterwards. */
    machine_pit_program(2, 2, 0xf000);
    usleep(1000);
    machine_out8(PIT_CONTROL, 0x80);
    machine_pit_program(2, 2, 0x0400);
    usleep(1000);
    uint16_t count = machine_pit_count(2);
    if (count > 0x0400)
        MACHINE_REPORT(failures, "a count latched before a new control word survives it, the"
                       " read returns 0x%04x for a count of 0x0400", count);
    /* Drain what is left, so the next checks start in order. */
    for (unsigned i = 0; i < 6; ++i)
        (void)machine_in8(PIT_COUNTER2);

    /* A new count needs no control word and starts with the next period. */
    machine_pit_program(2, 2, 0x0400);
    usleep(2000);
    /* The low bytes differ enough to show a byte of an earlier count. */
    static const uint16_t counts[] = {0x08f0, 0x0310};
    for (unsigned c = 0; c < 2; ++c) {
        uint16_t largest = 0;
        write_count(counts[c]);
        usleep(5000);
        for (unsigned i = 0; i < 2000; ++i) {
            uint16_t value = machine_pit_count(2);
            largest = value > largest ? value : largest;
        }
        if (largest > counts[c] || largest + 0x80 < counts[c])
            MACHINE_REPORT(failures, "the largest count is 0x%04x after a new count of 0x%04x"
                           " without a control word", largest, counts[c]);
    }

    /* Reads and writes of the two bytes may alternate. */
    machine_pit_program(2, 2, 0x2000);
    usleep(1000);
    machine_out8(PIT_CONTROL, 0x80);
    uint8_t low = machine_in8(PIT_COUNTER2);
    machine_out8(PIT_COUNTER2, 0x34);
    uint8_t high = machine_in8(PIT_COUNTER2);
    machine_out8(PIT_COUNTER2, 0x02);
    usleep(20000);
    uint16_t read = (uint16_t)(low | high << 8), now = machine_pit_count(2);
    if (read > 0x2000 || now > 0x0234)
        MACHINE_REPORT(failures, "alternating byte accesses read 0x%04x of 0x2000 and then count"
                       " from 0x%04x for a new count of 0x0234", read, now);
}

static void check_rates(void)
{
    double rate = machine_pit_rate(2, 200), square = machine_pit_rate(3, 200);
    printf(RIG_TAG "-note mode 2 counts at %.0f Hz and mode 3 at %.0f Hz\n", rate, square);
    if (!near(rate, PIT_HZ))
        MACHINE_REPORT(failures, "mode 2 counts at %.0f Hz instead of 1193182 Hz", rate);
    if (!near(square, 2 * PIT_HZ))
        MACHINE_REPORT(failures, "mode 3 counts at %.0f Hz, but it counts down by two at"
                       " 1193182 Hz", square);
    machine_pit_program(2, 3, 2 * TEN_MS);
    unsigned long high = 0, total = 0, changes = 0;
    int last = -1;
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < 200000000;) {
        int out = !!(machine_in8(PIT_PORTB) & PIT_PORTB_OUT2);
        high += (unsigned long)out;
        ++total;
        changes += last >= 0 && out != last;
        last = out;
    }
    double share = total ? (double)high / (double)total : 0;
    if (share < 0.4 || share > 0.6 || changes < 17 || changes > 23)
        MACHINE_REPORT(failures, "mode 3 with a period of 20 ms keeps OUT high for %.0f percent"
                       " and changes it %lu times within 200 ms", share * 100, changes);
}

static void check_formats(void)
{
    machine_out8(PIT_CONTROL, 0xb5);
    machine_out8(PIT_COUNTER2, 0x99);
    machine_out8(PIT_COUNTER2, 0x99);
    usleep(1000);
    for (unsigned i = 0; i < 200; ++i) {
        uint16_t count = machine_pit_count(2);
        if ((count & 0xf) > 9 || (count >> 4 & 0xf) > 9 || (count >> 8 & 0xf) > 9 ||
            count >> 12 > 9) {
            MACHINE_REPORT(failures, "a BCD counter reads 0x%04x", count);
            break;
        }
        usleep(37);
    }
    static const struct {
        uint8_t control, count;
        const char *name;
    } single[] = {{0x94, 0x40, "low"}, {0xa4, 0x40, "high"}};
    for (unsigned s = 0; s < 2; ++s) {
        machine_out8(PIT_CONTROL, single[s].control);
        machine_out8(PIT_COUNTER2, single[s].count);
        usleep(1000);
        for (unsigned i = 0; i < 200; ++i) {
            machine_out8(PIT_CONTROL, 0x80);
            uint8_t value = machine_in8(PIT_COUNTER2);
            if (value > single[s].count || (!s && !value)) {
                MACHINE_REPORT(failures, "a counter with only the %s byte reads 0x%02x for a"
                               " count of 0x%02x", single[s].name, value, single[s].count);
                break;
            }
        }
    }
}

static test_result_t pit(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int present = machine_pit_open(error, sizeof(error));
    if (present < 0)
        TINFRA("%s", error);
    if (!present)
        TSKIP("the VM has no 8254 timer");
    uint8_t original = machine_in8(PIT_PORTB);
    check_mode0();
    check_gate();
    check_latch();
    check_reprogramming();
    check_rates();
    check_formats();
    machine_pit_program(2, 0, 0);
    machine_out8(PIT_PORTB, original & 0x0f);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0002, pit,
                      "Counter 2 of the 8254 follows its modes and read commands",
                      MACHINE_8254, "Programming the 8254");
