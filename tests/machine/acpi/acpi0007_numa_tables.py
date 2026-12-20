# SPDX-License-Identifier: Apache-2.0
"""ACPI0007 sidecar. Boots the NUMA layout of machine.numa."""

from machine import numa

SUPPORTED_BACKENDS = numa.BACKENDS


def kernel_parameters(backend):
    return numa.parameters(backend)


def launch(command, backend, workspace):
    return numa.launch(command, backend)
