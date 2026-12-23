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


def restarting_launch(command, backend):
    """Let a guest reset restart the VM. A power off still ends the VMM."""
    if backend == "qemu":
        command.remove("-no-reboot")
    elif backend == "openvmm":
        command[command.index("--guest-reset-action") + 1] = "reset"
    return command


def signal_restarts(ctx, limit=4):
    """Press the power button for every boot after the first, see machine_host_restarted."""
    for boot in range(1, limit + 1):
        if not ctx.wait_text("machine-host boot", timeout=120.0, count=boot):
            return
        if boot > 1:
            press_power_button(ctx)
