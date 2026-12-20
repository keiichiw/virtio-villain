# SPDX-License-Identifier: Apache-2.0
"""PCIE0036 sidecar. Adds and removes a device below an empty native hotplug port."""

from rig.lifecycle import qmp

SUPPORTED_BACKENDS = ("qemu",)
PORT = 0x10


def kernel_parameters(backend):
    # Without ASPM support Linux requests no _OSC control, so pciehp needs this.
    return f"machine.native=0000:00:{PORT:02x}.0 pcie_ports=native"


def launch(command, backend, workspace):
    if "-M" in command and command[command.index("-M") + 1].startswith("q35"):
        # q35 handles root port hotplug through ACPI unless this is off.
        command += ["-global", "ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off"]
    return command + ["-device", f"pcie-root-port,id=native_port,chassis=3,addr={PORT:#x}"]


def run(ctx):
    if not ctx.wait_text("machine-host native-add", timeout=60.0):
        return
    qmp(ctx, "device_add", {"driver": "virtio-rng-pci", "bus": "native_port", "id": "native0"})
    ctx.log("device added")
    if not ctx.wait_text("machine-host native-remove", timeout=60.0):
        return
    qmp(ctx, "device_del", {"id": "native0"})
    ctx.log("removal requested")
