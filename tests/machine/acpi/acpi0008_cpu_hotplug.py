# SPDX-License-Identifier: Apache-2.0
"""ACPI0008 sidecar. Boots one of two CPUs, adds the second and removes it again."""

from rig.lifecycle import ch_command, qmp

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",)}


def launch(command, backend, workspace):
    if backend == "ch":
        command[command.index("--cpus") + 1] = "boot=1,max=2"
    else:
        command[command.index("-smp") + 1] = "1,maxcpus=2"
    return command


def run(ctx):
    if not ctx.wait_text("machine-host cpu-add", timeout=60.0):
        return
    if ctx.backend.name == "ch":
        ch_command(ctx, "resize", ["--cpus", "2"])
    else:
        cpus = qmp(ctx, "query-hotpluggable-cpus")["return"]
        free = next(cpu for cpu in cpus if "qom-path" not in cpu)
        qmp(ctx, "device_add", {"driver": free["type"], "id": "hotcpu", **free["props"]})
    ctx.log("CPU added")
    if not ctx.wait_text("machine-host cpu-remove", timeout=60.0):
        return
    if ctx.backend.name == "ch":
        ch_command(ctx, "resize", ["--cpus", "1"])
    else:
        qmp(ctx, "device_del", {"id": "hotcpu"})
    ctx.log("CPU removal requested")
