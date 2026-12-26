/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0017: Abuse of the event device register keeps later events working.
 *
 * ACPI 6.6 section 5.6.9 lets a Generic Event Device replace the fixed event
 * registers. Its _EVT method reads the pending events from a register that
 * the DSDT declares as the field GDAT or ESEL. The test reads and writes
 * that register directly with every access size, calls _EVT without a
 * pending event and keeps reading from two vCPUs while the host presses the
 * power button many times. Those reads may take events away from Linux. The
 * VMM must keep running, and once the abuse stops, the next power button
 * press must reach the guest.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/acpidbg.h"
#include "machine/aml.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"

#define MAX_BUTTONS 8
#define STORM_US 3000000
#define PRESS_TIMEOUT_MS 10000

struct storm {
    const struct machine_aml_field *field;
    unsigned cpu;
    atomic_int *stop;
    unsigned long reads;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static void *storm_run(void *argument)
{
    struct storm *storm = argument;
    uint32_t value;
    storm->status = machine_pin_cpu(storm->cpu, storm->error, sizeof(storm->error));
    while (!storm->status && !atomic_load(storm->stop)) {
        storm->status = machine_field_read(storm->field, 1, &value, storm->error,
                                           sizeof(storm->error));
        ++storm->reads;
    }
    return NULL;
}

static int abuse(const struct machine_aml_field *field, char *error, size_t error_size)
{
    static const uint32_t values[] = {0, 1, 0x7f, 0x80, 0xff, 0xffff, UINT32_MAX};
    for (unsigned size = 1; size <= 4; size *= 2) {
        uint32_t value;
        for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
            if (machine_field_write(field, size, values[i], error, error_size) < 0 ||
                machine_field_read(field, size, &value, error, error_size) < 0)
                return -1;
    }
    return 0;
}

/* Call every _EVT with interrupt numbers that raised nothing. */
static int spurious(unsigned *called, char *error, size_t error_size)
{
    static const char *const arguments[] = {"0", "FFFFFFFF", "9"};
    struct machine_acpidbg debugger;
    char **paths = NULL;
    size_t count = 0;
    if (machine_acpidbg_open(&debugger, error, error_size) < 0)
        return -1;
    int status = machine_acpidbg_find(&debugger, "_EVT", &paths, &count, error, error_size);
    for (size_t i = 0; status == 0 && i < count; ++i)
        for (size_t a = 0; status == 0 && a < sizeof(arguments) / sizeof(arguments[0]); ++a) {
            struct machine_acpi_value value;
            status = machine_acpidbg_evaluate(&debugger, paths[i], arguments[a], &value, error,
                                              error_size);
            if (status == 0) {
                machine_acpi_value_release(&value);
                ++*called;
            }
        }
    machine_acpidbg_paths_release(paths, count);
    machine_acpidbg_close(&debugger);
    return status;
}

static void drain(void)
{
    int fds[MAX_BUTTONS];
    size_t count = machine_power_buttons(fds, MAX_BUTTONS);
    machine_power_button_wait(fds, count, 500);
}

static test_result_t hostile_event_device(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_aml aml;
    struct machine_aml_field field;
    if (!machine_host_available())
        TSKIP("the sidecar cannot press the power button on this VMM");
    if (machine_aml_load(&aml, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int found = machine_aml_field(&aml, "GDAT", &field) || machine_aml_field(&aml, "ESEL", &field);
    machine_aml_release(&aml);
    if (!found)
        TSKIP("the DSDT declares no event register of a Generic Event Device");
    unsigned called = 0;
    if (abuse(&field, error, sizeof(error)) < 0 || spurious(&called, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    atomic_int stop = 0;
    struct storm storms[2] = {{.field = &field, .cpu = 0, .stop = &stop},
                              {.field = &field, .cpu = 1, .stop = &stop}};
    pthread_t threads[2];
    for (unsigned i = 0; i < 2; ++i)
        if (pthread_create(&threads[i], NULL, storm_run, &storms[i]))
            TINFRA("cannot start a reader thread");
    machine_host_request("press-storm");
    usleep(STORM_US);
    atomic_store(&stop, 1);
    for (unsigned i = 0; i < 2; ++i)
        pthread_join(threads[i], NULL);
    for (unsigned i = 0; i < 2; ++i)
        if (storms[i].status < 0)
            TINFRA("%s", storms[i].error);
    printf(RIG_TAG "-note %lu register reads and %u spurious _EVT calls\n",
           storms[0].reads + storms[1].reads, called);
    drain();
    int fds[MAX_BUTTONS];
    size_t count = machine_power_buttons(fds, MAX_BUTTONS);
    if (!count)
        TFAIL("no input device named Power Button exists");
    machine_host_request("press-final");
    if (!machine_power_button_wait(fds, count, PRESS_TIMEOUT_MS))
        TFAIL("no power button press arrives after the abuse of the event register");
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0017, hostile_event_device,
                      "Abuse of the event device register keeps later events working",
                      MACHINE_ACPI_6_6, "5.6.9");
