/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0013: A power button press from the host reaches the guest.
 *
 * ACPI 6.6 section 4.8.2.2.1 provides the power button either as fixed
 * hardware, which sets PWRBTN_STS and raises an SCI as section 4.8.2.2.1.1
 * describes, or as the control method power button of section 4.8.2.2.1.2,
 * a PNP0C0C device that notifies OSPM with 80h. Linux reports either as a
 * KEY_POWER press of an input device named "Power Button". The sidecar
 * presses the power button through the control channel of the VMM, and the
 * press must arrive within 10 s.
 */
#include <stdio.h>
#include "machine/guest.h"
#include "machine/host.h"

#define MAX_BUTTONS 8
#define TIMEOUT_MS 10000

static test_result_t power_button(void *context)
{
    (void)context;
    if (!machine_host_available())
        TSKIP("the sidecar cannot press the power button on this VMM");
    int fds[MAX_BUTTONS];
    size_t count = machine_power_buttons(fds, MAX_BUTTONS);
    if (!count)
        TFAIL("no input device named Power Button exists");
    printf(RIG_TAG "-note %zu power button input devices\n", count);
    machine_host_request("power-button");
    if (!machine_power_button_wait(fds, count, TIMEOUT_MS))
        TFAIL("no KEY_POWER press arrived within 10 s of the host power button request");
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0013, power_button, "A power button press from the host reaches the guest",
                      MACHINE_ACPI_6_6, "4.8.2.2.1");
