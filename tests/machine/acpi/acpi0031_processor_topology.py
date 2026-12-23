# SPDX-License-Identifier: Apache-2.0
"""ACPI0031 sidecar. Boots two packages with two cores of two threads."""

SUPPORTED_BACKENDS = ("ch", "qemu")
PACKAGES, CORES, THREADS = 2, 2, 2
CPUS = PACKAGES * CORES * THREADS


def kernel_parameters(backend):
    return f"machine.topology={PACKAGES}.{CORES}.{THREADS}"


def launch(command, backend, workspace):
    if backend == "ch":
        command[command.index("--cpus") + 1] = (
            f"boot={CPUS},max={CPUS},topology={THREADS}:{CORES}:1:{PACKAGES}")
    else:
        command[command.index("-smp") + 1] = (
            f"{CPUS},sockets={PACKAGES},cores={CORES},threads={THREADS}")
    return command
