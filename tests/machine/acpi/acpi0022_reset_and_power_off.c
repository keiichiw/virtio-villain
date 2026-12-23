/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0022: RESET_REG restarts the system and S5 turns it off.
 *
 * ACPI 6.6 section 4.8.3.6 resets the entire system when RESET_VALUE is
 * written to RESET_REG, and software then starts as after a cold boot. The
 * Generic Address Structure of the register is 8 bits wide at bit offset 0.
 * Section 7.4.2.6 leaves the soft off state S5 only through a full boot.
 * Software enters it by writing the SLP_TYP value of the \_S5 package
 * together with SLP_EN to PM1a_CNT, section 4.8.3.2.1, or to
 * SLEEP_CONTROL_REG on HW-reduced platforms, section 4.8.3.7. A platform
 * without one of these registers uses other means such as PSCI. The test
 * resets the VM in its first boot and powers it off in the second one. The
 * sidecar tells the boots apart and keeps the VMM running through the
 * reset, so only the power off ends it.
 */
#include <stdio.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"
#include "machine/host.h"

#define EFFECT_S 10

static test_result_t reset_and_power_off(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    struct machine_aml aml;
    uint8_t type;
    if (!machine_host_available())
        TSKIP("the sidecar cannot signal a restart on this VMM");
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0 ||
        machine_aml_load(&aml, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int soft_off = machine_aml_sleep_type(&aml, "_S5_", &type);
    machine_aml_release(&aml);
    int sleeps = fadt.flags & ACPI_FADT_HW_REDUCED_ACPI ? fadt.sleep_control.address != 0
                 : machine_fadt_block(&fadt.x_pm1a_control, fadt.pm1a_control).address != 0;
    int resets = (fadt.flags & ACPI_FADT_RESET_REG_SUP) && fadt.reset.address;
    if (!sleeps && !resets)
        TSKIP("the FADT describes neither a reset nor a sleep control register");
    int restarted = machine_host_restarted();
    if (restarted < 0)
        TINFRA("no Power Button input device receives the host signal");
    if (!restarted) {
        if ((fadt.flags & ACPI_FADT_RESET_REG_SUP) &&
            (fadt.reset.bit_width != 8 || fadt.reset.bit_offset))
            TFAIL("RESET_REG is %u bits wide at bit offset %u, expected 8 bits at 0",
                  fadt.reset.bit_width, fadt.reset.bit_offset);
        rig_appliance_restart();
        int written = machine_reset(&fadt, error, sizeof(error));
        if (written < 0)
            TINFRA("%s", error);
        if (written) {
            sleep(EFFECT_S);
            TFAIL("the system still runs %d s after RESET_VALUE 0x%02x was written to RESET_REG",
                  EFFECT_S, fadt.reset_value);
        }
        printf(RIG_TAG "-note the FADT describes no reset register\n");
    }
    if (!sleeps) {
        printf(RIG_TAG "-note the FADT describes no sleep control register\n");
        return TEST_PASS;
    }
    if (soft_off != 1)
        TFAIL("the namespace has no \\_S5 package");
    printf(RIG_TAG "-note entering S5 with SLP_TYP %u after %s\n", type & 7,
           restarted ? "a reset" : "a cold boot");
    rig_appliance_poweroff();
    if (machine_sleep_enter(&fadt, type & 7, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    sleep(EFFECT_S);
    TFAIL("the system still runs %d s after SLP_EN was written with SLP_TYP %u", EFFECT_S,
          type & 7);
}

REGISTER_MACHINE_TEST(ACPI0022, reset_and_power_off,
                      "RESET_REG restarts the system and S5 turns it off",
                      MACHINE_ACPI_6_6, "4.8.3.6");
