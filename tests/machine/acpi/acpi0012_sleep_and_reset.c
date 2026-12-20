/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0012: Invalid sleep types and wrong reset values keep the VM running.
 *
 * ACPI 6.6 section 7.4.2 gives each supported system state a \_Sx package
 * whose first value is the SLP_TYP for PM1a_CNT or, on HW-reduced
 * platforms, for SLEEP_CONTROL_REG. Sections 4.8.3.2.1 and 4.8.3.7 enter
 * the state that SLP_TYP selects when SLP_EN is written, so a SLP_TYP that
 * no \_Sx package provides selects no state. Section 4.8.3.6 resets the
 * system when RESET_VALUE is written to RESET_REG. The test writes every
 * SLP_TYP value that no \_Sx package uses together with SLP_EN, unless \_S5
 * is missing, since S5 is always supported and its SLP_TYP is then unknown.
 * It then writes 00h and the bitwise complement of RESET_VALUE to
 * RESET_REG. The complement leaves out SLP_EN when RESET_REG is also
 * SLEEP_CONTROL_REG. These values share no bit with RESET_VALUE. The VMM
 * must neither crash nor stop or reset the VM, so the guest must still run
 * afterwards.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

#define PM1_SLP_TYP_SHIFT 10
#define PM1_SLP_TYP_MASK (0x7u << PM1_SLP_TYP_SHIFT)
#define PM1_SLP_EN (1u << 13)
#define SLEEP_SLP_TYP_SHIFT 2
#define SLEEP_SLP_EN (1u << 5)
/* Lets the VMM print each note before a write that might stop the VM. */
#define SETTLE_US 200000

static int sleep_types(uint8_t *used, int *soft_off, char *error, size_t error_size)
{
    struct machine_aml aml;
    if (machine_aml_load(&aml, error, error_size) < 0)
        return -1;
    *used = 0;
    *soft_off = 0;
    for (char state = '0'; state <= '5'; ++state) {
        char name[5] = {'_', 'S', state, '_', '\0'};
        uint8_t type;
        if (machine_aml_sleep_type(&aml, name, &type) == 1) {
            *used |= (uint8_t)(1u << (type & 7));
            *soft_off |= state == '5';
            printf(RIG_TAG "-note \\%s selects SLP_TYP %u\n", name, type & 7);
        }
    }
    machine_aml_release(&aml);
    return 0;
}

static int write_sleep(const struct machine_fadt *fadt, unsigned type, char *error,
                       size_t error_size)
{
    if (fadt->flags & ACPI_FADT_HW_REDUCED_ACPI)
        return machine_space_write(fadt->sleep_control.space, fadt->sleep_control.address, 1,
                                   type << SLEEP_SLP_TYP_SHIFT | SLEEP_SLP_EN, error,
                                   error_size);
    struct acpi_gas control = machine_fadt_block(&fadt->x_pm1a_control, fadt->pm1a_control);
    uint32_t value;
    if (machine_space_read(control.space, control.address, 2, &value, error, error_size) < 0)
        return -1;
    value = (value & ~PM1_SLP_TYP_MASK) | type << PM1_SLP_TYP_SHIFT | PM1_SLP_EN;
    return machine_space_write(control.space, control.address, 2, value, error, error_size);
}

static test_result_t sleep_and_reset(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    uint8_t used;
    int soft_off;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0 ||
        sleep_types(&used, &soft_off, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int reduced = !!(fadt.flags & ACPI_FADT_HW_REDUCED_ACPI);
    struct acpi_gas control = machine_fadt_block(&fadt.x_pm1a_control, fadt.pm1a_control);
    int sleep = reduced ? fadt.sleep_control.address != 0 : control.address != 0;
    if (sleep && !soft_off) {
        printf(RIG_TAG "-note no \\_S5 package names the soft off SLP_TYP, so no SLP_TYP is"
               " written\n");
        sleep = 0;
    }
    int reset = (fadt.flags & ACPI_FADT_RESET_REG_SUP) && fadt.reset.address &&
                fadt.reset.space != ACPI_SPACE_PCI_CONFIG;
    if (!sleep && !reset)
        TSKIP("the FADT describes neither a sleep control register nor a reset register");
    unsigned written = 0;
    for (unsigned type = 0; sleep && type < 8; ++type) {
        if (used & (1u << type))
            continue;
        printf(RIG_TAG "-note writing SLP_TYP %u with SLP_EN\n", type);
        fflush(stdout);
        usleep(SETTLE_US);
        if (write_sleep(&fadt, type, error, sizeof(error)) < 0)
            TINFRA("%s", error);
        usleep(SETTLE_US);
        ++written;
    }
    if (reset) {
        uint8_t complement = (uint8_t)~fadt.reset_value;
        if (fadt.sleep_control.address == fadt.reset.address &&
            fadt.sleep_control.space == fadt.reset.space)
            complement &= (uint8_t)~SLEEP_SLP_EN;
        uint8_t values[2] = {0, complement};
        for (unsigned i = 0; i < 2; ++i) {
            if (values[i] & fadt.reset_value)
                continue;
            printf(RIG_TAG "-note writing 0x%02x to RESET_REG, whose RESET_VALUE is 0x%02x\n",
                   values[i], fadt.reset_value);
            fflush(stdout);
            usleep(SETTLE_US);
            if (machine_space_write(fadt.reset.space, fadt.reset.address, 1, values[i], error,
                                    sizeof(error)) < 0)
                TINFRA("%s", error);
            usleep(SETTLE_US);
            ++written;
        }
    }
    if (!written)
        TSKIP("every SLP_TYP value selects a state and RESET_VALUE leaves no other value");
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0012, sleep_and_reset,
                      "Invalid sleep types and wrong reset values keep the VM running",
                      MACHINE_ACPI_6_6, "4.8.3.6");
