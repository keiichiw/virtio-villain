# SPDX-License-Identifier: Apache-2.0
"""ACPI0026 sidecar. Boots one of two CPUs and adds the second when the guest asks."""

from machine import host

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = host.TOOLS


def launch(command, backend, workspace):
    return host.one_of_two_cpus(command, backend)


def run(ctx):
    if ctx.wait_text("machine-host cpu-add", timeout=60.0):
        host.add_cpu(ctx)
