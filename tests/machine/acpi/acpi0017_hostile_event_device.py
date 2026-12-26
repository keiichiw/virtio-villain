# SPDX-License-Identifier: Apache-2.0
"""ACPI0017 sidecar. Presses the power button many times and then once more."""

import time

from rig.lifecycle import ch_command, qmp

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",)}
PRESSES = 20


def press(ctx):
    if ctx.backend.name == "ch":
        ch_command(ctx, "power-button")
    else:
        qmp(ctx, "system_powerdown")


def run(ctx):
    if not ctx.wait_text("machine-host press-storm", timeout=60.0):
        return
    for _ in range(PRESSES):
        press(ctx)
        time.sleep(0.05)
    if not ctx.wait_text("machine-host press-final", timeout=60.0):
        return
    press(ctx)
    ctx.log(f"power button pressed {PRESSES + 1} times")
