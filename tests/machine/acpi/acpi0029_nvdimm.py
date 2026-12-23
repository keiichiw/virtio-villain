# SPDX-License-Identifier: Apache-2.0
"""ACPI0029 sidecar. Adds two NVDIMMs of different size on QEMU."""

SUPPORTED_BACKENDS = ("qemu",)
BOOT = 512
SIZES = (128, 256)


def kernel_parameters(backend):
    return f"machine.nvdimm={sum(SIZES)}"


def launch(command, backend, workspace):
    command[command.index("-M") + 1] += ",nvdimm=on"
    command[command.index("-m") + 1] = f"{BOOT}M,slots={len(SIZES)},maxmem={BOOT + sum(SIZES)}M"
    for index, size in enumerate(SIZES):
        command += ["-object", f"memory-backend-ram,id=nvmem{index},size={size}M",
                    "-device", f"nvdimm,id=nvdimm{index},memdev=nvmem{index}"]
    return command
