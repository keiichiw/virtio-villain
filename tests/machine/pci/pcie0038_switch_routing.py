# SPDX-License-Identifier: Apache-2.0
"""PCIE0038 sidecar. Boots with a switch of two Downstream Ports and a device below one."""

SUPPORTED_BACKENDS = ("qemu", "openvmm")
PORT = 0x10


def launch(command, backend, workspace):
    if backend == "openvmm":
        # OpenVMM refuses switches on a host bridge with ACPI hotplug ports.
        command = [argument.replace(",hotplug=acpi", "") for argument in command]
        return command + [
            "--pcie-root-port", "rc0:p4",
            "--pcie-switch", "p4:switch0,num_downstream_ports=2",
            "--virtio-blk", "mem:1M,pcie_port=switch0-downstream-0",
        ]
    return command + [
        "-device", f"pcie-root-port,id=switch_port,chassis=3,addr={PORT:#x}",
        "-device", "x3130-upstream,id=switch_up,bus=switch_port",
        "-device", "xio3130-downstream,id=switch_down0,bus=switch_up,chassis=4,slot=0",
        "-device", "xio3130-downstream,id=switch_down1,bus=switch_up,chassis=4,slot=1",
        "-device", "virtio-rng-pci,bus=switch_down0",
    ]
