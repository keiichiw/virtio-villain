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


def one_of_two_cpus(command, backend):
    """Boot one CPU and leave room for a second one."""
    if backend == "ch":
        command[command.index("--cpus") + 1] = "boot=1,max=2"
    else:
        command[command.index("-smp") + 1] = "1,maxcpus=2"
    return command


def add_cpu(ctx):
    if ctx.backend.name == "ch":
        ch_command(ctx, "resize", ["--cpus", "2"])
    else:
        cpus = qmp(ctx, "query-hotpluggable-cpus")["return"]
        free = next(cpu for cpu in cpus if "qom-path" not in cpu)
        qmp(ctx, "device_add", {"driver": free["type"], "id": "hotcpu", **free["props"]})
    ctx.log("CPU added")


def remove_cpu(ctx):
    if ctx.backend.name == "ch":
        ch_command(ctx, "resize", ["--cpus", "1"])
    else:
        qmp(ctx, "device_del", {"id": "hotcpu"})
    ctx.log("CPU removal requested")
