# SPDX-License-Identifier: Apache-2.0
"""ACPI0013 sidecar. Presses the power button of the VM when the guest asks."""

from machine import host

SUPPORTED_BACKENDS = host.BACKENDS
REQUIRED_TOOLS = host.TOOLS


def run(ctx):
    if ctx.wait_text("machine-host power-button", timeout=60.0):
        host.press_power_button(ctx)
