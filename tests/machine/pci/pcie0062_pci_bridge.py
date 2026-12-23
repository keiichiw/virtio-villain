# SPDX-License-Identifier: Apache-2.0
"""PCIE0062 sidecar. Adds a conventional PCI bus with one device below a root port."""

SUPPORTED_BACKENDS = ("qemu",)


def launch(command, backend, workspace):
    return command + ["-device", "pcie-root-port,id=bridge_port,chassis=5,addr=0x11",
                      "-device", "pcie-pci-bridge,id=pci_bus,bus=bridge_port",
                      "-device", "edu,bus=pci_bus,addr=5"]
