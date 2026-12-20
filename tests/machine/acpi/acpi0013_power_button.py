# SPDX-License-Identifier: Apache-2.0
"""ACPI0013 sidecar. Presses the power button of the VM when the guest asks."""

from rig.lifecycle import ch_command, qmp

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",)}


def run(ctx):
    if not ctx.wait_text("machine-host power-button", timeout=60.0):
        return
    if ctx.backend.name == "ch":
        ch_command(ctx, "power-button")
    else:
        qmp(ctx, "system_powerdown")
    ctx.log("power button pressed")
