# SPDX-License-Identifier: Apache-2.0
"""PL0006 sidecar. Gives QEMU a second UART that discards its output."""

from machine import legacy


def launch(command, backend, workspace):
    return legacy.second_uart(command, backend)
