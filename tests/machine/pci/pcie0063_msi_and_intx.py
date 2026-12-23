# SPDX-License-Identifier: Apache-2.0
"""PCIE0063 sidecar. Adds the edu device of QEMU, which interrupts on request."""

SUPPORTED_BACKENDS = ("qemu",)


def launch(command, backend, workspace):
    return command + ["-device", "edu"]
