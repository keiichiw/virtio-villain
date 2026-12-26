# SPDX-License-Identifier: Apache-2.0
"""ACPI0020 sidecar. Restores a Cloud Hypervisor VM or gives QEMU a known ID.

QEMU keeps the ID of its command line when it loads a snapshot, so the guest
compares the ID with that value there.
"""

from rig.lifecycle import ch_command, load, save

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",)}
GUID = "324e6eaf-d1d1-4bf6-bf41-b9bb6c91fb87"


def kernel_parameters(backend):
    return f"machine.guid={GUID}" if backend == "qemu" else ""


def launch(command, backend, workspace):
    if backend != "qemu":
        return command
    return command + ["-device", f"vmgenid,guid={GUID}"]


def run(ctx):
    if ctx.backend.name != "ch" or not ctx.wait_text("machine-host save-restore", timeout=60.0):
        return
    load(ctx, save(ctx, "machine", None), lambda: None)
    ch_command(ctx, "power-button")
    ctx.log("VM saved, restored and signalled")
