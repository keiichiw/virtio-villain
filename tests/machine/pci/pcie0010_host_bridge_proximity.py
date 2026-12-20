# SPDX-License-Identifier: Apache-2.0
"""PCIE0010 sidecar. Boots the NUMA layout whose host bridge domains machine.pxm lists."""

from machine import numa

SUPPORTED_BACKENDS = numa.BACKENDS


def kernel_parameters(backend):
    return numa.parameters(backend)


def launch(command, backend, workspace):
    return numa.launch(command, backend)
