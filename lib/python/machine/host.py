# SPDX-License-Identifier: Apache-2.0
"""Host actions that several machine sidecars share."""

from rig.lifecycle import ch_command, qmp

BACKENDS = ("ch", "qemu", "openvmm")
TOOLS = {"ch": ("ch-remote",)}


def press_power_button(ctx):
    if ctx.backend.name == "qemu":
        qmp(ctx, "system_powerdown")
    else:
        ch_command(ctx, "power-button")
    ctx.log("power button pressed")
