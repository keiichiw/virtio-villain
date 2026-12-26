/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0018: The Time and Alarm Device keeps the time that software sets.
 *
 * ACPI 6.6 section 9.17.2 returns the capabilities of the device from _GCP
 * with bits 31:9 clear and with rules that tie the wake bits together. Bit
 * 2 announces _GRT and _SRT. _GRT returns a Buffer of 16 bytes whose Valid
 * byte is 1, with every field in its range, a TimeZone of -1440 to 1440 or
 * 2047 and reserved bytes of zero. Successive calls advance with real time.
 * _SRT returns 0 on success and FFFFFFFFh on failure, section 9.17.4. The
 * test sets the last seconds of February in a leap year, so the time has to
 * carry into March. It then offers fields outside their ranges, which must
 * fail and must not change the time. The original time is restored.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "machine/acpidbg.h"
#include "machine/guest.h"

#define CAPABILITY_TIME 0x04
#define CAPABILITY_RESERVED 0xfffffe00u
#define TIME_SIZE 16
#define ZONE_UNSPECIFIED 2047
#define SET_FAILED 0xffffffffu

struct fields {
    int year, month, day, hour, minute, second, valid, zone, daylight;
};

struct device {
    struct machine_acpidbg debugger;
    char path[128];
};

static int evaluate(struct device *device, const char *method, const char *arguments,
                    struct machine_acpi_value *value, char *error, size_t error_size)
{
    char path[160];
    snprintf(path, sizeof(path), "%s.%s", device->path, method);
    return machine_acpidbg_evaluate(&device->debugger, path, arguments, value, error, error_size);
}

static void encode(const struct fields *fields, uint8_t bytes[TIME_SIZE])
{
    memset(bytes, 0, TIME_SIZE);
    bytes[0] = (uint8_t)fields->year;
    bytes[1] = (uint8_t)(fields->year >> 8);
    bytes[2] = (uint8_t)fields->month;
    bytes[3] = (uint8_t)fields->day;
    bytes[4] = (uint8_t)fields->hour;
    bytes[5] = (uint8_t)fields->minute;
    bytes[6] = (uint8_t)fields->second;
    bytes[10] = (uint8_t)fields->zone;
    bytes[11] = (uint8_t)((unsigned)fields->zone >> 8);
    bytes[12] = (uint8_t)fields->daylight;
}

static time_t seconds(const struct fields *fields)
{
    struct tm time = {.tm_year = fields->year - 1900, .tm_mon = fields->month - 1,
                      .tm_mday = fields->day, .tm_hour = fields->hour,
                      .tm_min = fields->minute, .tm_sec = fields->second};
    return timegm(&time);
}

/* Read the time. Return 1, 0 after a reported violation and -1 on error. */
static int get_time(struct device *device, struct fields *fields, unsigned *failures,
                    char *error, size_t error_size)
{
    struct machine_acpi_value value;
    if (evaluate(device, "_GRT", NULL, &value, error, error_size) < 0)
        return -1;
    if (!value.returned || !value.buffer || value.length != TIME_SIZE) {
        MACHINE_REPORT(*failures, "_GRT returns %s of %zu bytes instead of a Buffer of 16",
                       value.returned ? value.type : value.status, value.length);
        machine_acpi_value_release(&value);
        return 0;
    }
    const uint8_t *b = value.buffer;
    unsigned milliseconds = b[8] | b[9] << 8;
    *fields = (struct fields){b[0] | b[1] << 8, b[2], b[3], b[4], b[5], b[6], b[7],
                              (int16_t)(b[10] | b[11] << 8), b[12]};
    int reserved = b[13] | b[14] | b[15];
    machine_acpi_value_release(&value);
    int zone = fields->zone;
    if (fields->valid != 1 || fields->year < 1900 || fields->year > 9999 || fields->month < 1 ||
        fields->month > 12 || fields->day < 1 || fields->day > 31 || fields->hour > 23 ||
        fields->minute > 59 || fields->second > 59 || milliseconds > 1000 || reserved ||
        (fields->daylight & ~3) ||
        (zone != ZONE_UNSPECIFIED && (zone < -1440 || zone > 1440))) {
        MACHINE_REPORT(*failures, "_GRT returns %04d-%02d-%02d %02d:%02d:%02d.%u, Valid %d,"
                       " TimeZone %d, Daylight %d and reserved bytes 0x%02x", fields->year,
                       fields->month, fields->day, fields->hour, fields->minute, fields->second,
                       milliseconds, fields->valid, zone, fields->daylight, reserved);
        return 0;
    }
    return 1;
}

static int set_time(struct device *device, const struct fields *fields, uint64_t *result,
                    unsigned *failures, char *error, size_t error_size)
{
    uint8_t bytes[TIME_SIZE];
    char text[64];
    struct machine_acpi_value value;
    encode(fields, bytes);
    machine_acpidbg_buffer(bytes, sizeof(bytes), text, sizeof(text));
    if (evaluate(device, "_SRT", text, &value, error, error_size) < 0)
        return -1;
    int returned = value.returned && value.integer_count;
    if (returned)
        *result = value.integers[0];
    else
        MACHINE_REPORT(*failures, "_SRT returns %s instead of an Integer",
                       value.returned ? value.type : value.status);
    machine_acpi_value_release(&value);
    return returned;
}

static void check_capabilities(uint64_t capabilities, unsigned *failures)
{
    static const struct {
        unsigned bit, needs;
    } rules[] = {{1, 0}, {6, 5}, {5, 0}, {8, 7}, {7, 1}, {7, 5}, {8, 6},
                 {5, 4}, {6, 4}, {7, 4}, {8, 4}};
    if (capabilities & ~(uint64_t)~CAPABILITY_RESERVED)
        MACHINE_REPORT(*failures, "_GCP returns 0x%" PRIx64 " with reserved bits set",
                       capabilities);
    for (size_t i = 0; i < sizeof(rules) / sizeof(rules[0]); ++i)
        if ((capabilities >> rules[i].bit & 1) && !(capabilities >> rules[i].needs & 1))
            MACHINE_REPORT(*failures, "_GCP returns 0x%" PRIx64 " with bit %u but without bit"
                           " %u", capabilities, rules[i].bit, rules[i].needs);
}

static int near(time_t actual, time_t expected)
{
    return actual >= expected - 1 && actual <= expected + 2;
}

static int check_time(struct device *device, unsigned *failures, char *error, size_t error_size)
{
    struct fields original, later;
    int status = get_time(device, &original, failures, error, error_size);
    if (status <= 0)
        return status;
    time_t started = time(NULL);
    sleep(3);
    if ((status = get_time(device, &later, failures, error, error_size)) <= 0)
        return status;
    if (!near(seconds(&later), seconds(&original) + 3))
        MACHINE_REPORT(*failures, "_GRT advances by %lld s within 3 s",
                       (long long)(seconds(&later) - seconds(&original)));
    const struct fields leap = {2024, 2, 29, 23, 59, 58, 0, original.zone, 0};
    uint64_t result = 0;
    if ((status = set_time(device, &leap, &result, failures, error, error_size)) <= 0)
        return status;
    sleep(3);
    if (result)
        MACHINE_REPORT(*failures, "_SRT returns 0x%" PRIx64 " for 2024-02-29 23:59:58", result);
    else if (get_time(device, &later, failures, error, error_size) == 1 &&
             (later.month != 3 || later.day != 1 || !near(seconds(&later), seconds(&leap) + 3)))
        MACHINE_REPORT(*failures, "_GRT returns %04d-%02d-%02d %02d:%02d:%02d 3 s after a set"
                       " to 2024-02-29 23:59:58", later.year, later.month, later.day, later.hour,
                       later.minute, later.second);
    static const struct fields invalid[] = {
        {1899, 12, 31, 0, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {10000, 1, 1, 0, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 0, 1, 0, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 13, 1, 0, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 1, 0, 0, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 1, 32, 0, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 1, 1, 24, 0, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 1, 1, 0, 60, 0, 0, ZONE_UNSPECIFIED, 0},
        {2024, 1, 1, 0, 0, 60, 0, ZONE_UNSPECIFIED, 0},
        {2024, 1, 1, 0, 0, 0, 0, 1441, 0},
    };
    if (get_time(device, &later, failures, error, error_size) < 0)
        return -1;
    time_t before = seconds(&later), clock = time(NULL);
    int reported = 0;
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        const struct fields *f = &invalid[i];
        if ((status = set_time(device, f, &result, failures, error, error_size)) <= 0)
            return status;
        if (!result)
            MACHINE_REPORT(*failures, "_SRT accepts %d-%d-%d %d:%d:%d with TimeZone %d", f->year,
                           f->month, f->day, f->hour, f->minute, f->second, f->zone);
        else if (result != SET_FAILED && !reported++)
            MACHINE_REPORT(*failures, "_SRT reports a failure as 0x%" PRIx64 " instead of"
                           " 0xffffffff", result);
    }
    if ((status = get_time(device, &later, failures, error, error_size)) < 0)
        return -1;
    if (status && !near(seconds(&later), before + (time(NULL) - clock)))
        MACHINE_REPORT(*failures, "rejected _SRT calls change the time by %lld s",
                       (long long)(seconds(&later) - before));
    time_t now = seconds(&original) + (time(NULL) - started);
    struct tm parts;
    gmtime_r(&now, &parts);
    const struct fields restored = {parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                                    parts.tm_hour, parts.tm_min, parts.tm_sec, 0,
                                    original.zone, original.daylight};
    return set_time(device, &restored, &result, failures, error, error_size) < 0 ? -1 : 0;
}

static test_result_t time_and_alarm(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct device device;
    char **paths = NULL;
    size_t count = 0;
    if (machine_acpidbg_open(&device.debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = machine_acpidbg_find(&device.debugger, "_GCP", &paths, &count, error,
                                      sizeof(error));
    unsigned failures = 0;
    if (status == 0 && count) {
        snprintf(device.path, sizeof(device.path), "%s", paths[0]);
        char *dot = strrchr(device.path, '.');
        if (dot)
            *dot = '\0';
        struct machine_acpi_value value;
        status = evaluate(&device, "_GCP", NULL, &value, error, sizeof(error));
        if (status == 0) {
            uint64_t capabilities = value.integer_count ? value.integers[0] : 0;
            if (!value.returned || !value.integer_count)
                MACHINE_REPORT(failures, "_GCP returns %s instead of an Integer",
                               value.returned ? value.type : value.status);
            machine_acpi_value_release(&value);
            printf(RIG_TAG "-note %s capabilities 0x%" PRIx64 "\n", device.path, capabilities);
            check_capabilities(capabilities, &failures);
            if (capabilities & CAPABILITY_TIME)
                status = check_time(&device, &failures, error, sizeof(error)) < 0 ? -1 : 0;
        }
    }
    machine_acpidbg_paths_release(paths, count);
    machine_acpidbg_close(&device.debugger);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the ACPI namespace has no Time and Alarm Device");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0018, time_and_alarm,
                      "The Time and Alarm Device keeps the time that software sets",
                      MACHINE_ACPI_6_6, "9.17");
