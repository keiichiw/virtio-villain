# SPDX-License-Identifier: Apache-2.0
"""PCIE0059 sidecar. Injects PCI Express errors into a function below a root port."""

from rig.lifecycle import qmp

SUPPORTED_BACKENDS = ("qemu",)
HEADER = "0x11223344 0x55667788 0x99aabbcc 0xddeeff00"
OTHER = "0x01010101 0x02020202 0x03030303 0x04040404"
# The status bits match the guest test.
ERRORS = (
    ("aer-correctable", f"-c aer_device {1 << 6:#x}"),
    ("aer-nonfatal", f"aer_device {1 << 20:#x} {HEADER}"),
    ("aer-masked", f"aer_device {1 << 15:#x} {OTHER}"),
    ("aer-fatal", f"aer_device {1 << 18:#x} {OTHER}"),
    ("aer-serr", f"aer_device {1 << 14:#x} {OTHER}"),
)


def kernel_parameters(backend):
    # Without port services nothing else uses the interrupt of the root port.
    return "pcie_ports=compat"


def launch(command, backend, workspace):
    return command + ["-device", "pcie-root-port,id=aer_port,chassis=5,addr=0x11",
                      "-device", "virtio-rng-pci,aer=on,id=aer_device,bus=aer_port"]


def run(ctx):
    for request, arguments in ERRORS:
        if not ctx.wait_text(f"machine-host {request}", timeout=60.0):
            return
        line = f"pcie_aer_inject_error {arguments}"
        reply = qmp(ctx, "human-monitor-command", {"command-line": line})["return"]
        if not reply.startswith("OK"):
            raise RuntimeError(f"{line} failed: {reply}")
