# SPDX-License-Identifier: Apache-2.0
"""LEGACY0007 sidecar. Gives QEMU a second UART that discards its output."""

from machine import legacy


def launch(command, backend, workspace):
    return legacy.second_uart(command, backend)
