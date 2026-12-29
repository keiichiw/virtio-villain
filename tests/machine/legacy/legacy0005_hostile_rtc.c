/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0005: Hostile CMOS RTC programming leaves the clock usable.
 *
 * The MC146818A datasheet defines ranges for the time and alarm bytes and
 * leaves other values and most divider settings undefined. The test writes
 * every value to every time and alarm byte in all four formats, walks through
 * all values of registers A and B with the interrupts enabled, selects
 * indexes behind the device and hammers the ports from two vCPUs. It leaves
 * out index 0Fh, because PC platforms use the shutdown status there for a
 * reset. The VMM has to survive. After that a valid time must be kept if the
 * RTC allows a set at all, and the seconds must advance.
 */
#include <inttypes.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/legacy.h"
#include "machine/pci.h"

#define REG_A 0x0a
#define REG_B 0x0b
#define REG_C 0x0c
#define REG_D 0x0d
#define SHUTDOWN 0x0f
#define HAMMER_NS 300000000LL

static const uint8_t time_indexes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0x32};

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

static void *hammer(void *argument)
{
    unsigned cpu = *(unsigned *)argument;
    char error[MACHINE_ERROR_SIZE];
    uint32_t seed = 0x1234567 + cpu;
    if (machine_pin_cpu(cpu, error, sizeof(error)) < 0 ||
        machine_ports_enable(RTC_INDEX, 2, error, sizeof(error)) < 0)
        return NULL;
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < HAMMER_NS;)
        for (unsigned i = 0; i < 64; ++i) {
            seed = seed * 1103515245 + 12345;
            /*
             * The other vCPU may change the index between the two writes, so
             * both use only the time, alarm and format registers.
             */
            put(time_indexes[(seed >> 16) % 10], (uint8_t)(seed >> 8));
            (void)machine_in8(RTC_DATA);
        }
    return NULL;
}

static void invalid_values(void)
{
    static const uint8_t formats[] = {0x00, 0x02, 0x04, 0x06};
    for (unsigned f = 0; f < sizeof(formats); ++f)
        for (unsigned i = 0; i < sizeof(time_indexes); ++i)
            for (unsigned value = 0; value < 256; ++value) {
                put(REG_B, formats[f] | (value & 1 ? 0x80 : 0x70));
                put(time_indexes[i], (uint8_t)value);
                put(REG_B, formats[f] | 0x70);
                (void)get(time_indexes[i]);
                (void)get(REG_C);
            }
}

static void control_values(void)
{
    for (unsigned value = 0; value < 256; ++value) {
        put(REG_A, (uint8_t)value);
        put(REG_B, (uint8_t)(value * 7));
        (void)get(REG_A);
        (void)get(REG_C);
        if (value % 16 == 15)
            usleep(2000);
    }
    for (unsigned index = 0; index < 256; ++index) {
        (void)get((uint8_t)index);
        if ((index & 0x7f) != SHUTDOWN && (index & 0x7f) >= 0x40) {
            uint8_t original = get((uint8_t)index);
            put((uint8_t)index, (uint8_t)~original);
            put((uint8_t)index, original);
        }
    }
}

static test_result_t hostile_rtc(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    int ports = machine_ports_enable(RTC_INDEX, 2, error, sizeof(error));
    if (ports < 0 || machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!ports || (fadt.boot_flags & ACPI_BOOT_NO_CMOS_RTC) || get(REG_D) == 0xff)
        TSKIP("the VM has no CMOS RTC");
    uint8_t a = get(REG_A), b = get(REG_B), century = get(0x32);
    invalid_values();
    control_values();
    unsigned cpus[2] = {0, 1}, running = 0;
    pthread_t threads[2];
    while (running < 2 && !pthread_create(&threads[running], NULL, hammer, &cpus[running]))
        ++running;
    for (unsigned i = 0; i < running; ++i)
        pthread_join(threads[i], NULL);
    unsigned failures = 0;
    time_t now = time(NULL);
    struct tm parts;
    gmtime_r(&now, &parts);
    static const uint8_t indexes[] = {0x09, 0x08, 0x07, 0x06, 0x04, 0x02, 0x00};
    const int values[] = {parts.tm_year % 100, parts.tm_mon + 1, parts.tm_mday,
                          parts.tm_wday + 1, parts.tm_hour, parts.tm_min, parts.tm_sec};
    put(REG_A, 0x26);
    put(REG_B, 0x82);
    for (unsigned i = 0; i < 7; ++i)
        put(indexes[i], (uint8_t)((values[i] / 10) << 4 | values[i] % 10));
    put(0x32, century);
    put(REG_B, 0x02);
    (void)get(REG_C);
    uint8_t first = get(0x00);
    unsigned changes = 0;
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < 3200000000LL;) {
        uint8_t second = get(0x00);
        if (second != first) {
            ++changes;
            first = second;
        }
        usleep(5000);
    }
    if (changes < 2 || changes > 4)
        MACHINE_REPORT(failures, "the seconds change %u times within 3.2 s after the abuse",
                       changes);
    if ((first >> 4) > 5 || (first & 0xf) > 9)
        MACHINE_REPORT(failures, "the seconds read 0x%02x after a valid set", first);
    put(REG_A, a);
    put(REG_B, b & 0x8f);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0005, hostile_rtc,
                      "Hostile CMOS RTC programming leaves the clock usable", MACHINE_MC146818A,
                      "Registers");
