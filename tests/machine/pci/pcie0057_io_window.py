# SPDX-License-Identifier: Apache-2.0
"""PCIE0057 sidecar. Adds a function with an I/O BAR below a root port."""

SUPPORTED_BACKENDS = ("qemu",)


def launch(command, backend, workspace):
    return command + [
        "-device", "pcie-root-port,id=io_port,chassis=5,addr=0x11",
        # A transitional virtio device has its legacy registers in I/O BAR 0.
        "-device", "virtio-rng-pci,bus=io_port,disable-legacy=off,disable-modern=off",
    ]
