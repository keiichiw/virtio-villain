# SPDX-License-Identifier: Apache-2.0
"""ACPI0023 sidecar. Adds 256 MiB of memory and removes it when the guest asks."""

from machine import host
from rig.lifecycle import ch_command, qmp

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = host.TOOLS
BOOT = 512
ADDED = 256


def launch(command, backend, workspace):
    if backend == "ch":
        command[command.index("--memory") + 1] = (
            f"size={BOOT}M,hotplug_method=acpi,hotplug_size={ADDED * 2}M")
    else:
        command[command.index("-m") + 1] = f"{BOOT}M,slots=2,maxmem={BOOT + ADDED * 2}M"
    return command


def run(ctx):
    if not ctx.wait_text("machine-host memory-add", timeout=60.0):
        return
    if ctx.backend.name == "ch":
        ch_command(ctx, "resize", ["--memory", f"{BOOT + ADDED}M"])
    else:
        qmp(ctx, "object-add", {"qom-type": "memory-backend-ram", "id": "hotmem",
                                "size": ADDED << 20})
        qmp(ctx, "device_add", {"driver": "pc-dimm", "id": "hotdimm", "memdev": "hotmem"})
    ctx.log("memory added")
    if ctx.wait_text("machine-host memory-remove", timeout=60.0):
        # Cloud Hypervisor cannot remove memory, and its devices have no _EJ0.
        qmp(ctx, "device_del", {"id": "hotdimm"})
        ctx.log("memory removal requested")
