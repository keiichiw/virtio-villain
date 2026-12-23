# SPDX-License-Identifier: Apache-2.0
"""ACPI0008 sidecar. Boots one of two CPUs, adds the second and removes it again."""

from machine import host

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = host.TOOLS


def launch(command, backend, workspace):
    return host.one_of_two_cpus(command, backend)


def run(ctx):
    if not ctx.wait_text("machine-host cpu-add", timeout=60.0):
        return
    host.add_cpu(ctx)
    if ctx.wait_text("machine-host cpu-remove", timeout=60.0):
        host.remove_cpu(ctx)
