# SPDX-License-Identifier: Apache-2.0
"""PCIE0058 sidecar. Adds a function with a serial number on QEMU."""


def launch(command, backend, workspace):
    if backend != "qemu":
        return command
    return command + ["-device", "pcie-root-port,id=serial_port,chassis=5,addr=0x11",
                      "-device", "e1000e,bus=serial_port"]
