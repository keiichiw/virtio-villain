# SPDX-License-Identifier: Apache-2.0
"""PCIE0060 sidecar. Adds an SR-IOV capable function on QEMU."""

from machine import sriov

SUPPORTED_BACKENDS = sriov.BACKENDS


def launch(command, backend, workspace):
    return sriov.launch(command)
