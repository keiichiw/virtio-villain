# SPDX-License-Identifier: Apache-2.0
"""PCIE0039 sidecar. Adds and removes a device in one empty slot per segment."""

from pathlib import Path

from rig.lifecycle import ch_command, qmp

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",)}
# Cloud Hypervisor gives devices the lowest free slots of its two segments.
CH_SEGMENTS = 2
CH_SLOT = 0x1e
# QEMU offers ACPI hotplug below root ports, so an empty one provides the slot.
QEMU_PORT = 0x10
DISK_SIZE = 1 << 20


def slots(backend):
    if backend == "ch":
        return [f"{segment:04x}:00:{CH_SLOT:02x}" for segment in range(CH_SEGMENTS)]
    return [f"0000:00:{QEMU_PORT:02x}.0/00"]


def kernel_parameters(backend):
    return "machine.hotplug=" + ",".join(slots(backend))


def launch(command, backend, workspace):
    if backend != "qemu":
        return command
    if not command[command.index("-M") + 1].startswith("q35"):
        # The ARM virt machine leaves ACPI hotplug of root ports off by default.
        command += ["-global", "acpi-ged.acpi-pci-hotplug-with-bridge-support=on"]
    return command + ["-device", f"pcie-root-port,id=hotplug_port,chassis=3,addr={QEMU_PORT:#x}"]


def add(ctx, index):
    if ctx.backend.name == "ch":
        disk = Path(ctx.tmpdir) / f"hotplug{index}.raw"
        with open(disk, "wb") as stream:
            stream.truncate(DISK_SIZE)
        ch_command(ctx, "add-disk", [f"path={disk},image_type=raw,id=hotplug{index},"
                                     f"pci_segment={index},pci_device_id={CH_SLOT}"])
    else:
        qmp(ctx, "device_add", {"driver": "virtio-rng-pci", "bus": "hotplug_port",
                                "id": f"hotplug{index}"})
    ctx.log(f"device {index} added")


def remove(ctx, index):
    if ctx.backend.name == "ch":
        ch_command(ctx, "remove-device", [f"hotplug{index}"])
    else:
        qmp(ctx, "device_del", {"id": f"hotplug{index}"})
    ctx.log(f"removal of device {index} requested")


def run(ctx):
    for index in range(len(slots(ctx.backend.name))):
        if not ctx.wait_text(f"machine-host pci-add {index}", timeout=60.0):
            return
        add(ctx, index)
        if not ctx.wait_text(f"machine-host pci-remove {index}", timeout=60.0):
            return
        remove(ctx, index)
