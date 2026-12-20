/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0005: FADT flags match the registers that the FADT provides.
 *
 * ACPI 6.6 Table 5.9 allows RESET_REG, SLEEP_CONTROL_REG and
 * SLEEP_STATUS_REG only in System I/O, System Memory or PCI Configuration
 * space with a Register_Bit_Width of 8 and a Register_Bit_Offset of 0, and
 * RESET_REG_SUP in Table 5.10 announces that RESET_REG is supported.
 * Without HW_REDUCED_ACPI the PM1a Event and Control blocks are required
 * with PM1_EVT_LEN at least 4 and PM1_CNT_LEN at least 2, and PM_TMR_LEN
 * is 4 with a PM timer and 0 without one. Section 4.8.3.3 makes TMR_VAL_EXT
 * announce a 32 bit timer, so a 24 bit timer leaves bits 31:24 clear. With
 * HW_REDUCED_ACPI the fixed hardware fields are ignored, as the note below
 * Table 5.9 states, so only the reset and sleep registers are checked.
 */
#include <inttypes.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

#define TIMER_SAMPLES 64

static unsigned check_register(const char *name, const struct acpi_gas *gas)
{
    unsigned failures = 0;
    if (gas->space != ACPI_SPACE_MEMORY && gas->space != ACPI_SPACE_IO &&
        gas->space != ACPI_SPACE_PCI_CONFIG)
        MACHINE_REPORT(failures, "%s uses address space %u, expected System I/O, System Memory"
                       " or PCI Configuration space", name, gas->space);
    if (gas->bit_width != 8 || gas->bit_offset != 0)
        MACHINE_REPORT(failures, "%s has Register_Bit_Width %u and Register_Bit_Offset %u,"
                       " expected 8 and 0", name, gas->bit_width, gas->bit_offset);
    return failures;
}

static unsigned check_fixed(const struct machine_fadt *fadt, int *status, char *error,
                            size_t error_size)
{
    unsigned failures = 0;
    struct acpi_gas event = machine_fadt_block(&fadt->x_pm1a_event, fadt->pm1a_event);
    struct acpi_gas control = machine_fadt_block(&fadt->x_pm1a_control, fadt->pm1a_control);
    struct acpi_gas timer = machine_fadt_block(&fadt->x_pm_timer, fadt->pm_timer);
    if (!event.address || fadt->pm1_event_length < 4)
        MACHINE_REPORT(failures, "PM1a Event block at 0x%" PRIx64 " with PM1_EVT_LEN %u,"
                       " expected a block of at least 4 bytes", event.address,
                       fadt->pm1_event_length);
    if (!control.address || fadt->pm1_control_length < 2)
        MACHINE_REPORT(failures, "PM1a Control block at 0x%" PRIx64 " with PM1_CNT_LEN %u,"
                       " expected a block of at least 2 bytes", control.address,
                       fadt->pm1_control_length);
    if (fadt->pm_timer_length != (timer.address ? 4 : 0))
        MACHINE_REPORT(failures, "PM_TMR_LEN is %u for a PM timer block at 0x%" PRIx64
                       ", expected %u", fadt->pm_timer_length, timer.address,
                       timer.address ? 4 : 0);
    if (!timer.address || (fadt->flags & ACPI_FADT_TMR_VAL_EXT))
        return failures;
    for (unsigned i = 0; i < TIMER_SAMPLES; ++i) {
        uint32_t value;
        if (machine_space_read(timer.space, timer.address, 4, &value, error, error_size) < 0) {
            *status = -1;
            break;
        }
        if (value >> 24) {
            MACHINE_REPORT(failures, "PM timer reads 0x%08" PRIx32 " although TMR_VAL_EXT"
                           " announces a 24 bit timer", value);
            break;
        }
    }
    return failures;
}

static test_result_t fadt_flags(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    printf(RIG_TAG "-note FADT of %" PRIu32 " bytes with Flags 0x%08" PRIx32 "\n", fadt.length,
           fadt.flags);
    unsigned failures = 0;
    int status = 0;
    if (fadt.flags & ACPI_FADT_RESET_REG_SUP) {
        failures += check_register("RESET_REG", &fadt.reset);
        if (!fadt.reset.address)
            MACHINE_REPORT(failures, "RESET_REG_SUP is set, but RESET_REG has no address");
    }
    if (fadt.sleep_control.address)
        failures += check_register("SLEEP_CONTROL_REG", &fadt.sleep_control);
    if (fadt.sleep_status.address)
        failures += check_register("SLEEP_STATUS_REG", &fadt.sleep_status);
    if (!(fadt.flags & ACPI_FADT_HW_REDUCED_ACPI))
        failures += check_fixed(&fadt, &status, error, sizeof(error));
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0005, fadt_flags, "FADT flags match the registers that it provides",
                      MACHINE_ACPI_6_6, "5.2.9");
