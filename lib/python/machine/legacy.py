# SPDX-License-Identifier: Apache-2.0
"""Kernel parameters for tests that program counter 0 of the 8254."""

# An HPET in legacy replacement mode takes interrupt input 0 away from the
# 8254. An idle CPU may use the 8254 as its wakeup timer, and a test that
# reprograms it then loses the wakeup.
COUNTER0 = "hpet=disable idle=poll"


def second_uart(command, backend):
    """Add COM2 on QEMU. OpenVMM has four UARTs and Cloud Hypervisor only COM1."""
    if backend != "qemu":
        return command
    # Any -serial option disables the console that -nographic puts on COM1.
    first = [] if "-serial" in command else ["-serial", "mon:stdio"]
    return command + first + ["-serial", "null"]
