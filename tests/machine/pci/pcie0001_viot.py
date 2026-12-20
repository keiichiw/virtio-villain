# SPDX-License-Identifier: Apache-2.0
"""PCIE0001 sidecar. Attaches the functions that machine.viot lists to a virtio-iommu."""

SUPPORTED_BACKENDS = ("ch", "qemu")
# Cloud Hypervisor translates segment 1 and this slot of segment 0.
CH_RNG_SLOT = 5


def kernel_parameters(backend):
    if backend == "ch":
        return f"machine.viot=0001,0000:00:{CH_RNG_SLOT:02x}.0"
    return "machine.viot=0000"


def launch(command, backend, workspace):
    if backend == "qemu":
        return command + ["-device", "virtio-iommu-pci"]
    command[command.index("--platform") + 1] += ",iommu_segments=[1]"
    command[command.index("--rng") + 1] += f",iommu=virtio,pci_device_id={CH_RNG_SLOT}"
    disk = command.index("--disk") + 1
    command[disk] += ",iommu=virtio"
    return command
