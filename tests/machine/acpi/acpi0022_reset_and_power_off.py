# SPDX-License-Identifier: Apache-2.0
"""ACPI0022 sidecar. Keeps the VMM across a guest reset and signals the second boot."""

from machine import host

SUPPORTED_BACKENDS = host.BACKENDS
REQUIRED_TOOLS = host.TOOLS


def launch(command, backend, workspace):
    return host.restarting_launch(command, backend)


def run(ctx):
    host.signal_restarts(ctx)
