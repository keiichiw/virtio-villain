# SPDX-License-Identifier: Apache-2.0
"""PCIE0061 sidecar. Adds a CXL memory device with DOE mailboxes on QEMU."""

SUPPORTED_BACKENDS = ("qemu",)


def launch(command, backend, workspace):
    machine = command.index("-M") + 1
    command[machine] += ",cxl=on"
    return command + [
        "-object", "memory-backend-ram,id=cxl_memory,size=256M",
        "-device", "pxb-cxl,id=cxl_bridge,bus=pcie.0,bus_nr=64",
        "-device", "cxl-rp,id=cxl_port,bus=cxl_bridge,port=0,chassis=7,slot=2",
        "-device", "cxl-type3,bus=cxl_port,volatile-memdev=cxl_memory,id=cxl_device",
    ]
