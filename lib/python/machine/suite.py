# SPDX-License-Identifier: Apache-2.0
"""Machine launch policy for Cloud Hypervisor, OpenVMM and QEMU."""

import argparse
import os
from pathlib import Path
import platform
import shlex
import subprocess
import sys

from rig import LIBRARY, process
from rig.appliance import Appliance, executable, host_shutdown_option, main, source_catalog
from rig.build import BuildSpec
from rig.formats import check_files, validate_bzimage, validate_initramfs
from rig.vmm import CloudHypervisor, LaunchConfig, OpenVmm, Qemu, detect
from . import PROTOCOL_PREFIX, TAG

ROOT = Path(__file__).resolve().parents[3]
CONTRACT = "machine-guest-v1"
CPUS = 2
MEMORY = "512M"
DISK_SIZE = 1 << 20
ROM_NAME = "rom.bin"
ROM_SIZE = 2048


def tests(root):
    return sorted((root / "tests/machine").glob("*/*.c"))


def machine_kernel(context):
    if platform.machine() != "x86_64":
        raise RuntimeError("The machine kernel profile builds x86_64 guests only")
    variables = context.variables
    arguments = [
        "--profile-dir", context.root / "kernel/machine", "--arch", "x86_64",
        "--build-user", "virt-villain", "--output", context.target / "kernel",
        "--cache-dir", context.target / "kernel-cache",
    ]
    for path in shlex.split(variables.get("KERNEL_CONFIGS", "")):
        arguments.extend(["--config", path])
    arguments.extend(shlex.split(variables.get("KERNEL_ARGS", "")))
    return context.build_kernel(arguments, expected_arch="x86_64", image="bzImage")


def build(root):
    def sources(root):
        names = ["bin/machine/machine.c", "lib/machine/acpi.c", "lib/machine/pci.c",
                 "lib/machine/port.c", "lib/rig/pci.c"]
        return [*(root / name for name in names), *tests(root)]

    return BuildSpec(root=root, sources=sources, target_subdir=Path("machine"), cc="gcc",
                     cppflags=lambda context: [f"-I{context.root / 'include'}",
                                               f'-DRIG_TAG="{TAG}"'],
                     kernel=machine_kernel)


class Q35(Qemu):
    """QEMU Q35, which provides ECAM, MCFG and PCIe root ports."""

    def build_launch_cmd(self, config):
        return self._qemu_launch_cmd(config, machine="q35", accel="kvm",
                                     nographic=True, no_reboot=True)


def backend(binary):
    backends = {CloudHypervisor.name: CloudHypervisor, OpenVmm.name: OpenVmm, Qemu.name: Q35}
    name = detect(str(binary))
    if name not in backends:
        raise RuntimeError(f"The machine suite needs Cloud Hypervisor, OpenVMM or QEMU: {binary}")
    return backends[name](str(binary))


def cmdline(run_id, selected):
    return (f"console=ttyS0,115200 rdinit=/init panic=-1 quiet {host_shutdown_option(TAG)} "
            f"{TAG}.run={run_id} {TAG}.tests={','.join(selected)}")


def option_rom():
    """Return an Expansion ROM image without a PCI Data Structure, which firmware skips."""
    image = bytearray(i & 0xff for i in range(ROM_SIZE))
    image[0:3] = bytes([0x55, 0xaa, ROM_SIZE // 512])
    image[0x18:0x1a] = bytes(2)
    return bytes(image)


def launch_command(binary, kernel, initramfs, workspace, run_id, selected):
    """Return the VMM argv with the default topology of its backend."""
    vmm = backend(binary)
    config = LaunchConfig(cpus=CPUS, memory=MEMORY, kernel=kernel, initramfs=initramfs,
                          cmdline=cmdline(run_id, selected))
    if isinstance(vmm, OpenVmm):
        command = vmm.build_launch_cmd(config, serial="console", exit_on_guest_end=True)
        command += ["--pcie-root-complex", "rc0"]
        # OpenVMM needs an empty ACPI hotplug port at boot. ACPI hotplug keeps
        # pciehp off the slot that the slot tests drive.
        for port in ("p0", "p1", "p2", "p3,hotplug=acpi"):
            command += ["--pcie-root-port", f"rc0:{port}"]
        return command + [
            "--virtio-blk", "mem:64M,pcie_port=p0",
            "--virtio-rng", "--virtio-rng-pcie-port", "p1",
            "--nvme-pci", "id=nvme0,pcie_port=p2", "--disk", "mem:64M,on=nvme0",
        ]
    if isinstance(vmm, CloudHypervisor):
        # Like Virtio, keep seccomp off so filter gaps do not hide emulation behavior.
        command = vmm.build_launch_cmd(config, serial="tty", console="off", seccomp=False)
        return command + [
            "--platform", "num_pci_segments=2",
            "--rng", "src=/dev/urandom",
            "--disk", f"path={Path(workspace) / 'disk.raw'},image_type=raw,pci_segment=1",
            "--pvpanic",
        ]
    return vmm.build_launch_cmd(config) + [
        "-nic", "none",
        "-device", "pcie-root-port,id=rp0,chassis=1",
        "-device", "pcie-root-port,id=rp1,chassis=2",
        "-blockdev", "driver=null-co,node-name=blk0,size=67108864,read-zeroes=on",
        "-blockdev", "driver=null-co,node-name=nvme0,size=67108864,read-zeroes=on",
        "-device", "virtio-blk-pci,drive=blk0",
        "-device", f"virtio-rng-pci,bus=rp0,romfile={Path(workspace) / ROM_NAME}",
        "-device", "nvme,drive=nvme0,serial=machine0,bus=rp1",
    ]


class Machine(Appliance):
    def add_arguments(self, parser):
        parser.add_argument("--vmm", default="cloud-hypervisor",
                            help="Cloud Hypervisor, OpenVMM or QEMU executable")

    def list_tests(self, binary):
        return source_catalog(tests(ROOT), "REGISTER_MACHINE_TEST", metadata=True,
                              definitions=[ROOT / "include/machine/spec.h"])

    def preflight(self, args):
        if platform.machine() != "x86_64":
            raise RuntimeError("The machine suite launches x86_64 guests only")
        executable(args.vmm)
        backend(args.vmm)
        errors = check_files([("bzImage kernel", args.kernel, validate_bzimage),
                              ("initramfs", args.initramfs, validate_initramfs)])
        if errors:
            raise RuntimeError("Invalid machine boot inputs:\n" + "\n".join(errors))

    def build_command(self, args, selected, run_id):
        return [sys.executable, str(Path(__file__).with_name("launch.py")), str(LIBRARY),
                "--vmm", str(args.vmm), "--kernel", str(args.kernel),
                "--initramfs", str(args.initramfs), "--workspace", str(args.workspace),
                "--run-id", run_id, "--tests", ",".join(selected)]

    def execute(self, argv):
        parser = argparse.ArgumentParser(description="Boot one machine appliance")
        for option in ("--vmm", "--kernel", "--initramfs", "--workspace", "--run-id", "--tests"):
            parser.add_argument(option, required=True)
        args = parser.parse_args(argv)
        vmm = backend(args.vmm)
        if isinstance(vmm, CloudHypervisor):
            with open(Path(args.workspace) / "disk.raw", "xb") as disk:
                disk.truncate(DISK_SIZE)
        elif isinstance(vmm, Qemu):
            (Path(args.workspace) / ROM_NAME).write_bytes(option_rom())
        command = launch_command(args.vmm, args.kernel, args.initramfs, args.workspace,
                                 args.run_id, args.tests.split(","))
        print("Machine launch: " + shlex.join(command), flush=True)
        if isinstance(vmm, OpenVmm):
            # OpenVMM leaves its REPL at the end of input, so stdin stays open.
            with process.spawn(command, stdin=subprocess.PIPE,
                               start_new_session=False) as (proc, _):
                sys.exit(proc.wait())
        os.execvp(command[0], command)


def create():
    spec = build(ROOT)
    context = spec.context()
    return Machine(name="Machine", contract=CONTRACT, binary=context.binary,
                   initramfs=context.initramfs, build_spec=spec, tag=TAG,
                   protocol_prefix=PROTOCOL_PREFIX, host_shutdown=True,
                   fail_interrupted_test=True, allow_guest_skips=True,
                   kernel_build_hint="Build it with make machine-kernel.")


def run(context, argv):
    """Run machine tests on Cloud Hypervisor, OpenVMM or QEMU."""
    return main(create(), argv)
