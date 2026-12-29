/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0004: The CMOS RTC keeps time in every format and sets its flags.
 *
 * The MC146818A datasheet makes registers C and D and the UIP bit of register
 * A read only and every other bit of registers A and B read write. Bits 3:0 of
 * C and 6:0 of D read zero and VRT is set. While SET in register B is a 1 the
 * time stands still. DM selects binary or BCD values and 24/12 the hours,
 * where bit 7 marks PM. The clock carries into the next day, month and year
 * and knows leap years. UIP becomes a 1 before each update. PF, AF and UF are
 * set independent of their enable bits, at the programmed rate, at an alarm
 * match, which don't care codes make happen every second, and after each
 * update, and a read of register C clears them. RAM bytes hold their values.
 * A nonzero CENTURY index in the FADT points at the century in the format of
 * the other bytes, ACPI 6.6 Table 5.9.
 */
#include <inttypes.h>
#include <time.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/legacy.h"

#define REG_A 0x0a
#define REG_B 0x0b
#define REG_C 0x0c
#define REG_D 0x0d
#define UIP 0x80
#define SET 0x80
#define DM 0x04
#define H24 0x02
#define PF 0x40
#define AF 0x20
#define UF 0x10
#define PM 0x80
#define DONT_CARE 0xc0
#define RATE_4HZ 0x0e
#define FLAG_NS 3200000000LL

struct moment {
    unsigned year, month, day, weekday, hour, minute, second;
};

static unsigned failures;
/* Index of the century byte, or 0 when the FADT announces none */
static uint8_t century;

static uint8_t get(uint8_t index)
{
    machine_out8(RTC_INDEX, index);
    return machine_in8(RTC_DATA);
}

static void put(uint8_t index, uint8_t value)
{
    machine_out8(RTC_INDEX, index);
    machine_out8(RTC_DATA, value);
}

static unsigned decode(uint8_t value, uint8_t format)
{
    return format & DM ? value : (value >> 4) * 10u + (value & 0xf);
}

static uint8_t encode(unsigned value, uint8_t format)
{
    return (uint8_t)(format & DM ? value : (value / 10) << 4 | value % 10);
}

static struct moment read_time(void)
{
    static const uint8_t indexes[] = {0x09, 0x08, 0x07, 0x06, 0x04, 0x02, 0x00};
    uint8_t first[7], second[7], format = get(REG_B);
    int same;
    do {
        for (unsigned i = 0; i < 7; ++i)
            first[i] = get(indexes[i]);
        same = 1;
        for (unsigned i = 0; i < 7; ++i) {
            second[i] = get(indexes[i]);
            same &= first[i] == second[i];
        }
    } while (!same);
    struct moment now = {decode(first[0], format), decode(first[1], format),
                         decode(first[2], format), decode(first[3], format), 0,
                         decode(first[5], format), decode(first[6], format)};
    if (format & H24)
        now.hour = decode(first[4], format);
    else {
        unsigned hour = decode(first[4] & 0x7f, format);
        if (hour < 1 || hour > 12)
            MACHINE_REPORT(failures, "the hour reads 0x%02x although register B 0x%02x selects 12"
                           " hour mode", first[4], format);
        now.hour = hour % 12 + (first[4] & PM ? 12 : 0);
    }
    return now;
}

static void write_time(const struct moment *time, uint8_t format)
{
    unsigned hour = time->hour;
    uint8_t half = 0;
    if (!(format & H24)) {
        half = hour >= 12 ? PM : 0;
        hour = hour % 12 ? hour % 12 : 12;
    }
    put(REG_B, SET | format);
    put(0x09, encode(time->year, format));
    put(0x08, encode(time->month, format));
    put(0x07, encode(time->day, format));
    put(0x06, encode(time->weekday, format));
    put(0x04, encode(hour, format) | half);
    put(0x02, encode(time->minute, format));
    put(0x00, encode(time->second, format));
    if (century)
        put(century, encode(20, format));
    put(REG_B, format);
}

static void check_registers(void)
{
    uint8_t a = get(REG_A), b = get(REG_B), d = get(REG_D);
    printf(RIG_TAG "-note registers A 0x%02x, B 0x%02x, D 0x%02x\n", a, b, d);
    put(REG_A, 0x2f);
    uint8_t rate = get(REG_A);
    put(REG_A, a);
    if ((rate & ~UIP) != 0x2f)
        MACHINE_REPORT(failures, "register A reads 0x%02x after a write of 0x2f", rate);
    static const uint8_t patterns[] = {SET | 0x0f, SET, 0x70 | H24};
    for (unsigned i = 0; i < sizeof(patterns); ++i) {
        put(REG_B, patterns[i]);
        uint8_t value = get(REG_B);
        if (value != patterns[i])
            MACHINE_REPORT(failures, "register B reads 0x%02x after a write of 0x%02x", value,
                           patterns[i]);
    }
    put(REG_B, b);
    put(REG_D, 0x7f);
    d = get(REG_D);
    if (d != 0x80)
        MACHINE_REPORT(failures, "register D reads 0x%02x instead of 0x80", d);
    (void)get(REG_C);
    put(REG_C, 0xff);
    uint8_t c = get(REG_C);
    if (c & 0x0f)
        MACHINE_REPORT(failures, "register C reads 0x%02x with unused bits 3:0 set", c);
}

static void check_ram(void)
{
    for (uint8_t index = 0x0e; index < 0x40; ++index) {
        /*
         * PC firmware reads the shutdown status at 0Fh after a reset. PCs keep
         * the century at 32h and PS/2 machines at 37h.
         */
        if (index == 0x0f || index == 0x32 || index == 0x37 || index == century)
            continue;
        uint8_t original = get(index), pattern = (uint8_t)~original;
        put(index, pattern);
        uint8_t value = get(index);
        put(index, original);
        if (value != pattern)
            MACHINE_REPORT(failures, "RAM byte 0x%02x reads 0x%02x after a write of 0x%02x",
                           index, value, pattern);
    }
}

static void check_carry(const struct moment *from, const struct moment *to, uint8_t format,
                        const char *name)
{
    write_time(from, format);
    sleep(3);
    struct moment now = read_time();
    if (now.year != to->year || now.month != to->month || now.day != to->day ||
        now.weekday != to->weekday || now.hour != to->hour || now.minute != to->minute ||
        now.second > 2)
        MACHINE_REPORT(failures, "3 s after a set to %02u-%02u-%02u %02u:%02u:%02u in %s mode the"
                       " time is %02u-%02u-%02u %02u:%02u:%02u with weekday %u", from->year,
                       from->month, from->day, from->hour, from->minute, from->second, name,
                       now.year, now.month, now.day, now.hour, now.minute, now.second,
                       now.weekday);
}

static void check_time(void)
{
    static const struct moment leap = {24, 2, 28, 4, 23, 59, 58}, leap_day = {24, 2, 29, 5, 0, 0, 0};
    static const struct moment eve = {23, 12, 31, 1, 23, 59, 58}, year = {24, 1, 1, 2, 0, 0, 0};
    check_carry(&leap, &leap_day, DM | H24, "binary 24 hour");
    check_carry(&eve, &year, 0, "BCD 12 hour");
    static const struct moment noon = {24, 6, 15, 7, 11, 59, 58}, after = {24, 6, 15, 7, 12, 0, 0};
    check_carry(&noon, &after, DM, "binary 12 hour");
    put(REG_B, SET | H24);
    uint8_t second = get(0x00);
    usleep(1500000);
    if (get(0x00) != second)
        MACHINE_REPORT(failures, "the seconds advance while SET is a 1");
    put(REG_B, H24);
}

static void check_flags(void)
{
    uint8_t a = get(REG_A), b = get(REG_B);
    put(0x01, DONT_CARE);
    put(0x03, DONT_CARE);
    put(0x05, DONT_CARE);
    put(REG_A, 0x20 | RATE_4HZ);
    put(REG_B, b & (uint8_t)~0x70);
    (void)get(REG_C);
    unsigned periodic = 0, alarms = 0, updates = 0, combined = 0;
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < FLAG_NS;) {
        uint8_t c = get(REG_C);
        periodic += !!(c & PF);
        alarms += !!(c & AF);
        updates += !!(c & UF);
        combined += !!(c & 0x80);
        usleep(1000);
    }
    printf(RIG_TAG "-note %u periodic, %u alarm and %u update flags within 3.2 s\n", periodic,
           alarms, updates);
    if (periodic < 11 || periodic > 14)
        MACHINE_REPORT(failures, "PF is set %u times within 3.2 s at a rate of 4 Hz", periodic);
    if (alarms < 2 || alarms > 4)
        MACHINE_REPORT(failures, "AF is set %u times within 3.2 s with an alarm every second",
                       alarms);
    if (updates < 2 || updates > 4)
        MACHINE_REPORT(failures, "UF is set %u times within 3.2 s", updates);
    if (combined)
        MACHINE_REPORT(failures, "IRQF is set %u times although no interrupt is enabled",
                       combined);
    int progress = 0;
    for (int64_t start = machine_now_ns(); !progress && machine_now_ns() - start < 2200000000LL;)
        progress = !!(get(REG_A) & UIP);
    if (!progress)
        MACHINE_REPORT(failures, "UIP never becomes a 1 within 2.2 s");
    put(REG_A, a);
    put(REG_B, b);
}

static test_result_t rtc(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    int ports = machine_ports_enable(RTC_INDEX, 2, error, sizeof(error));
    if (ports < 0 || machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!ports || (fadt.boot_flags & ACPI_BOOT_NO_CMOS_RTC) || get(REG_D) == 0xff)
        TSKIP("the VM has no CMOS RTC");
    uint8_t a = get(REG_A), b = get(REG_B);
    struct moment original = read_time();
    time_t started = time(NULL);
    century = fadt.century;
    if (century && decode(get(century), b) != 20)
        MACHINE_REPORT(failures, "the century at index 0x%02x reads 0x%02x", century,
                       get(century));
    check_registers();
    check_ram();
    check_time();
    check_flags();
    struct tm parts = {.tm_year = (int)original.year + 100, .tm_mon = (int)original.month - 1,
                       .tm_mday = (int)original.day, .tm_hour = (int)original.hour,
                       .tm_min = (int)original.minute, .tm_sec = (int)original.second};
    time_t now = timegm(&parts) + (time(NULL) - started);
    gmtime_r(&now, &parts);
    struct moment restored = {(unsigned)parts.tm_year - 100, (unsigned)parts.tm_mon + 1,
                              (unsigned)parts.tm_mday, (unsigned)parts.tm_wday + 1,
                              (unsigned)parts.tm_hour, (unsigned)parts.tm_min,
                              (unsigned)parts.tm_sec};
    write_time(&restored, b);
    put(REG_A, a);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0004, rtc,
                      "The CMOS RTC keeps time in every format and sets its flags",
                      MACHINE_MC146818A, "Registers");
