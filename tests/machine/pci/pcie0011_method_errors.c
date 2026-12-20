/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0011: ACPI methods that PCI depends on evaluate without errors.
 *
 * ACPI 6.6 section 6 defines _STA, _CRS, _PRT, _OSC and _DSM, which OSPM
 * evaluates during boot and later. The kernel log must hold no ACPI Error,
 * ACPI BIOS Error or ACPI Exception from boot. The test then evaluates every
 * object of those names. _OSC gets a query with an unknown UUID, which
 * section 6.2.12 answers with Unrecognized UUID, and _DSM gets function 0 of
 * an unknown UUID, which section 9.1.1 answers with a Buffer. Every
 * evaluation must return an object. AE_BUFFER_OVERFLOW only reports that a
 * result exceeds the debugger buffer and counts as a result.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include "machine/acpidbg.h"
#include "machine/guest.h"

#define SYSLOG_ACTION_READ_ALL 3
#define SYSLOG_ACTION_SIZE_BUFFER 10
#define UNKNOWN_UUID "B3A1E0F2-5C9D-4E8A-9F1B-6D2C7A0E4F35"
#define MAX_REPORTS 10

static unsigned check_log(char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    int size = klogctl(SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
    char *log = size > 0 ? malloc((size_t)size + 1) : NULL;
    int length = log ? klogctl(SYSLOG_ACTION_READ_ALL, log, size) : -1;
    if (length < 0) {
        snprintf(error, error_size, "cannot read the kernel log");
        free(log);
        *status = -1;
        return failures;
    }
    log[length] = '\0';
    static const char *markers[] = {"ACPI Error", "ACPI BIOS Error", "ACPI Exception"};
    char *save = NULL;
    for (char *line = strtok_r(log, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
        for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); ++i)
            if (strstr(line, markers[i]) && failures < MAX_REPORTS)
                MACHINE_REPORT(failures, "boot log: %.180s", line);
    free(log);
    return failures;
}

static const char *arguments_for(const char *path, char *text, size_t size)
{
    size_t length = strlen(path);
    uint8_t uuid[16], capabilities[8] = {1};
    char uuid_text[64], buffer_text[48];
    machine_acpi_uuid(UNKNOWN_UUID, uuid);
    machine_acpidbg_buffer(uuid, sizeof(uuid), uuid_text, sizeof(uuid_text));
    if (length >= 4 && !strcmp(path + length - 4, "_OSC")) {
        machine_acpidbg_buffer(capabilities, sizeof(capabilities), buffer_text,
                               sizeof(buffer_text));
        snprintf(text, size, "%s 1 2 %s", uuid_text, buffer_text);
        return text;
    }
    if (length >= 4 && !strcmp(path + length - 4, "_DSM")) {
        snprintf(text, size, "%s 1 0 []", uuid_text);
        return text;
    }
    return NULL;
}

static test_result_t method_errors(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int status = 0;
    unsigned failures = check_log(error, sizeof(error), &status), evaluated = 0;
    if (status < 0)
        TINFRA("%s", error);
    struct machine_acpidbg debugger;
    if (machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    static const char *names[] = {"_STA", "_CRS", "_PRT", "_OSC", "_DSM"};
    for (size_t n = 0; status == 0 && n < sizeof(names) / sizeof(names[0]); ++n) {
        char **paths = NULL;
        size_t count = 0;
        status = machine_acpidbg_find(&debugger, names[n], &paths, &count, error,
                                      sizeof(error));
        for (size_t i = 0; status == 0 && i < count; ++i) {
            char text[160];
            struct machine_acpi_value value;
            status = machine_acpidbg_evaluate(&debugger, paths[i],
                                              arguments_for(paths[i], text, sizeof(text)),
                                              &value, error, sizeof(error));
            if (status < 0)
                break;
            ++evaluated;
            if (!value.returned && strcmp(value.status, "AE_BUFFER_OVERFLOW"))
                MACHINE_REPORT(failures, "%s fails with %s", paths[i], value.status);
            machine_acpi_value_release(&value);
        }
        machine_acpidbg_paths_release(paths, count);
    }
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    printf(RIG_TAG "-note %u objects evaluated\n", evaluated);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0011, method_errors,
                      "ACPI methods that PCI depends on evaluate without errors",
                      MACHINE_ACPI_6_6, "6");
