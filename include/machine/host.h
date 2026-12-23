/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_HOST_H
#define MACHINE_HOST_H

#include <stddef.h>

/*
 * Tests with a sidecar ask the host for actions such as hot plug. The
 * launcher passes machine.host=unavailable when the sidecar cannot run on
 * the VMM, and the sidecar may pass its own machine.* kernel parameters.
 */

/* Return 1 unless the launcher reported that the sidecar of the test cannot run. */
int machine_host_available(void);
/* Copy the value of the kernel parameter machine.<name>=. Return 1 when present. */
int machine_parameter(const char *name, char *value, size_t size);
/* Ask the sidecar for action, which it finds as the console line "machine-host <action>". */
void machine_host_request(const char *action);
/*
 * Return 1 in every boot after the first, 0 in the first boot and -1 when no
 * power button receives the host signal. The sidecar presses the button for
 * each boot after the first, because no VM state survives a restart on every
 * VMM.
 */
int machine_host_restarted(void);
/* Wait up to timeout_ms for done(context) to return nonzero. Return its last result. */
int machine_wait(int (*done)(void *context), void *context, unsigned timeout_ms);
/* Open the input devices that Linux names "Power Button". Return how many opened. */
size_t machine_power_buttons(int *fds, size_t max);
/* Wait up to timeout_ms for a KEY_POWER press on fds and close them. Return 1 on a press. */
int machine_power_button_wait(int *fds, size_t count, unsigned timeout_ms);

#endif
