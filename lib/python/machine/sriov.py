# SPDX-License-Identifier: Apache-2.0
"""An SR-IOV capable function below a root port for the machine sidecars."""

BACKENDS = ("qemu",)


def launch(command):
    # The port keeps room in its memory window for the BARs of the virtual functions.
    return command + ["-device",
                      "pcie-root-port,id=sriov_port,chassis=5,addr=0x11,mem-reserve=16M",
                      "-device", "igb,bus=sriov_port"]
