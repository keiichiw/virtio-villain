# SPDX-License-Identifier: Apache-2.0
"""PCIE0064 sidecar. Adds two PCI segments with five buses each on OpenVMM."""


def launch(command, backend, workspace):
    if backend != "openvmm":
        return command
    # The default root complex decodes 256 buses and is aligned by its position alone.
    return command + ["--pcie-root-complex", "rc1,segment=1,end_bus=4",
                      "--pcie-root-complex", "rc2,segment=2,end_bus=4"]
