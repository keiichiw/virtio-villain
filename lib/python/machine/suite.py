# SPDX-License-Identifier: Apache-2.0
"""Machine launch policy for Cloud Hypervisor, OpenVMM and QEMU."""

import argparse
import os
from pathlib import Path
import platform
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading

from rig import LIBRARY, control, process, sidecar
from rig.appliance import Appliance, executable, host_shutdown_option, main, source_catalog
from rig.build import BuildSpec
from rig.formats import (
    check_files, validate_arm64_image, validate_bzimage, validate_firmware, validate_initramfs,
)
from rig.vmm import CloudHypervisor, LaunchConfig, OpenVmm, Qemu, detect
from . import PROTOCOL_PREFIX, TAG

ROOT = Path(__file__).resolve().parents[3]
CONTRACT = "machine-guest-v1"
CPUS = 2
MEMORY = "512M"
DISK_SIZE = 1 << 20
ROM_NAME = "rom.bin"
ROM_SIZE = 2048
QEMU_ARM64_FIRMWARE = (
    Path("/usr/share/qemu-efi-aarch64/QEMU_EFI.fd"),
    Path("/usr/share/AAVMF/AAVMF_CODE.fd"),
)


def tests(root):
    return sorted((root / "tests/machine").glob("*/*.c"))


def machine_arch():
    arch = platform.machine()
    return "aarch64" if arch == "arm64" else arch


def machine_kernel(context):
    arch = machine_arch()
    if arch not in ("x86_64", "aarch64"):
        raise RuntimeError(f"The machine suite does not support {arch} guests")
    variables = context.variables
    arguments = [
        "--profile-dir", context.root / "kernel/machine", "--arch", arch,
        "--build-user", "virt-villain", "--output", context.target / "kernel",
        "--cache-dir", context.target / "kernel-cache",
    ]
    for path in shlex.split(variables.get("KERNEL_CONFIGS", "")):
        arguments.extend(["--config", path])
    arguments.extend(shlex.split(variables.get("KERNEL_ARGS", "")))
    image = "bzImage" if arch == "x86_64" else "Image"
    return context.build_kernel(arguments, expected_arch=arch, image=image)


def build(root):
    def sources(root):
        names = ["bin/machine/machine.c", "lib/machine/acpi.c", "lib/machine/acpidbg.c",
                 "lib/machine/aml.c", "lib/machine/bridge.c", "lib/machine/device.c",
                 "lib/machine/fwcfg.c", "lib/machine/host.c", "lib/machine/ioapic.c",
                 "lib/machine/legacy.c", "lib/machine/pci.c", "lib/machine/port.c",
                 "lib/machine/primecell.c", "lib/machine/resource.c", "lib/machine/smbios.c",
                 "lib/machine/sriov.c", "lib/machine/uart.c", "lib/rig/irq.c",
                 "lib/rig/pci.c", "lib/rig/pci_cap.c", "lib/rig/platform.c",
                 "lib/rig/util.c"]
        return [*(root / name for name in names), *tests(root)]

    return BuildSpec(root=root, sources=sources, target_subdir=Path("machine"), cc="gcc",
                     cppflags=lambda context: [f"-I{context.root / 'include'}",
                                               f'-DRIG_TAG="{TAG}"'],
                     kernel=machine_kernel)


class MachineQemu(Qemu):
    """QEMU machine topology with ECAM, MCFG and PCIe root ports."""

    def build_launch_cmd(self, config, *, firmware=None):
        machine = "q35"
        platform_args = ()
        if machine_arch() == "aarch64":
            if firmware is None:
                raise ValueError("Machine on QEMU ARM64 requires UEFI firmware for ACPI")
            machine = "virt,acpi=on,gic-version=host"
            platform_args = ("-bios", str(firmware))
        return self._qemu_launch_cmd(config, machine=machine, accel="kvm",
                                     platform_args=platform_args,
                                     nographic=True, no_reboot=True)


def backend(binary):
    backends = {CloudHypervisor.name: CloudHypervisor, OpenVmm.name: OpenVmm,
                Qemu.name: MachineQemu}
    name = detect(str(binary))
    if name not in backends:
        raise RuntimeError(f"The machine suite needs Cloud Hypervisor, OpenVMM or QEMU: {binary}")
    return backends[name](str(binary))


def cmdline(run_id, selected, parameters=""):
    arm64 = machine_arch() == "aarch64"
    console = "ttyAMA0,115200" if arm64 else "ttyS0,115200"
    # ARM64 Linux otherwise uses the device tree that a VMM passes along with ACPI.
    acpi = " acpi=on" if arm64 else ""
    extra = f" {parameters}" if parameters else ""
    return (f"console={console}{acpi} rdinit=/init panic=-1 quiet {host_shutdown_option(TAG)} "
            f"{TAG}.run={run_id} {TAG}.tests={','.join(selected)}{extra}")


def find_sidecar(test):
    """Return the path of the sidecar beside the source of test, or None."""
    for source in tests(ROOT):
        if source.stem.split("_")[0].upper() == test.upper():
            return sidecar.find(str(source.parent), test)
    return None


def sidecar_unavailable(module, path, vmm):
    """Return why the sidecar cannot run on vmm, or None."""
    def locate(tool):
        sibling = Path(vmm.binary).resolve().with_name(tool)
        return str(sibling) if sibling.is_file() else shutil.which(tool)

    return sidecar.unavailable(module, path, vmm.name, locate)


def control_channel(command, vmm, directory):
    """Add the control channel of vmm in directory to command and return its path as well."""
    if isinstance(vmm, CloudHypervisor):
        socket = directory / "api.sock"
        return command + ["--api-socket", f"path={socket}"], socket
    if isinstance(vmm, OpenVmm):
        # OpenVMM takes commands on stdin and prints its prompt on stdout, which
        # would splice into guest records there.
        serial = directory / "com1"
        os.mkfifo(serial)
        command = list(command)
        command[command.index("--com1") + 1] = f"file={serial}"
        return command, serial
    socket = directory / "qmp.sock"
    return command + ["-qmp", f"unix:{socket},server=on,wait=off"], socket


def supervise(command, module, vmm, test, workspace, channel):
    """Run the VMM beside the host actions of a sidecar and forward its console."""
    actor = sidecar.Actor(TAG)
    chunks, errors = [], []
    lock = threading.Lock()
    commands = isinstance(vmm, OpenVmm)
    streams = {"stdin": subprocess.PIPE, "stderr": subprocess.PIPE} if commands else {}

    def forward(source, destination, sink):
        for chunk in iter(lambda: source.read1(4096), b""):
            destination.buffer.write(chunk)
            destination.buffer.flush()
            with lock:
                sink.append(chunk)

    def forward_serial():
        with open(channel, "rb") as source:
            forward(source, sys.stdout, chunks)

    # Rig ends the launcher with SIGTERM once the guest finished.
    signal.signal(signal.SIGTERM, lambda signum, frame: sys.exit(0))
    try:
        with process.spawn(command, start_new_session=False, stdout=subprocess.PIPE,
                           **streams) as (proc, _):
            if commands:
                targets = [(forward_serial, ()), (forward, (proc.stderr, sys.stderr, errors)),
                           (forward, (proc.stdout, sys.stderr, []))]
            else:
                targets = [(forward, (proc.stdout, sys.stdout, chunks))]
            readers = [threading.Thread(target=target, args=arguments, daemon=True)
                       for target, arguments in targets]
            for reader in readers:
                reader.start()
            if commands:
                repl = control.OpenVmmConsole(proc, proc.stdin.fileno(), chunks, errors,
                                              readers[1].is_alive, command_mode=True)

            def request(command, arguments, timeout):
                timeout = 10.0 if timeout is None else timeout
                if commands:
                    return repl.command(command, arguments or (), timeout=timeout)
                return control.request(str(channel), vmm, command, arguments, timeout=timeout)

            context = sidecar.Context(
                test_id=test, backend=vmm, vmm_pid=proc.pid, tmpdir=str(workspace),
                api_sock=str(channel), disk=None, log=actor.log, output_buf=chunks,
                output_lock=lock, stop_event=actor.stop, control=request)
            actor.start(module, context, test)
            code = proc.wait()
            for reader in readers:
                reader.join(timeout=5)
            return code
    finally:
        _, extra = actor.finish("PASS", 5)
        if extra:
            print(extra, file=sys.stderr, flush=True)


def host_actions(command, module, vmm, test):
    """Run the VMM beside the host actions of a sidecar from a scratch directory."""
    # A Unix socket path must fit in 108 bytes, which result directories exceed. The
    # scratch directory also keeps VM state that host actions save out of the results.
    scratch = Path(tempfile.mkdtemp(prefix=f"{TAG}-sc-{test}."))
    try:
        if hasattr(module, "launch"):
            command = module.launch(list(command), vmm.name, scratch)
        command, channel = control_channel(command, vmm, scratch)
        print("Machine launch: " + shlex.join(command), flush=True)
        return supervise(command, module, vmm, test, scratch, channel)
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


def option_rom():
    """Return an Expansion ROM image without a PCI Data Structure, which firmware skips."""
    image = bytearray(i & 0xff for i in range(ROM_SIZE))
    image[0:3] = bytes([0x55, 0xaa, ROM_SIZE // 512])
    image[0x18:0x1a] = bytes(2)
    return bytes(image)


def launch_command(binary, kernel, initramfs, workspace, run_id, selected, *, firmware=None,
                   parameters=""):
    """Return the VMM argv with the default topology of its backend."""
    vmm = backend(binary)
    config = LaunchConfig(cpus=CPUS, memory=MEMORY, kernel=kernel, initramfs=initramfs,
                          cmdline=cmdline(run_id, selected, parameters))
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
    return vmm.build_launch_cmd(config, firmware=firmware) + [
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
        parser.add_argument("--firmware", type=Path,
                            help="QEMU ARM64 UEFI firmware override for ACPI boot")

    def list_tests(self, binary):
        return source_catalog(tests(ROOT), "REGISTER_MACHINE_TEST", metadata=True,
                              definitions=[ROOT / "include/machine/spec.h"])

    def preflight(self, args):
        arch = machine_arch()
        if arch not in ("x86_64", "aarch64"):
            raise RuntimeError(f"The machine suite does not support {arch} guests")
        executable(args.vmm)
        vmm = backend(args.vmm)
        kernel_validator = validate_bzimage if arch == "x86_64" else validate_arm64_image
        kernel_kind = "bzImage" if arch == "x86_64" else "ARM64 Image"
        checks = [(kernel_kind, args.kernel, kernel_validator),
                  ("initramfs", args.initramfs, validate_initramfs)]
        if arch == "aarch64" and isinstance(vmm, MachineQemu):
            firmware = args.firmware or next(
                (path for path in QEMU_ARM64_FIRMWARE if path.is_file()), None)
            if firmware is None:
                raise RuntimeError("QEMU ARM64 needs UEFI firmware to expose ACPI. "
                                   "Install qemu-efi-aarch64 or specify --firmware PATH.")
            args.firmware = firmware.resolve()
            checks.append(("UEFI firmware", args.firmware, validate_firmware))
        elif args.firmware is not None:
            raise RuntimeError("--firmware is only supported with QEMU ARM64")
        errors = check_files(checks)
        if errors:
            raise RuntimeError("Invalid machine boot inputs:\n" + "\n".join(errors))

    def build_command(self, args, selected, run_id):
        command = [sys.executable, str(Path(__file__).with_name("launch.py")), str(LIBRARY),
                   "--vmm", str(args.vmm), "--kernel", str(args.kernel),
                   "--initramfs", str(args.initramfs), "--workspace", str(args.workspace),
                   "--run-id", run_id, "--tests", ",".join(selected)]
        if args.firmware is not None:
            command += ["--firmware", str(args.firmware)]
        return command

    def execute(self, argv):
        parser = argparse.ArgumentParser(description="Boot one machine appliance")
        for option in ("--vmm", "--kernel", "--initramfs", "--workspace", "--run-id", "--tests"):
            parser.add_argument(option, required=True)
        parser.add_argument("--firmware", type=Path)
        args = parser.parse_args(argv)
        vmm = backend(args.vmm)
        workspace = Path(args.workspace)
        if isinstance(vmm, CloudHypervisor):
            with open(workspace / "disk.raw", "xb") as disk:
                disk.truncate(DISK_SIZE)
        elif isinstance(vmm, Qemu):
            (workspace / ROM_NAME).write_bytes(option_rom())
        selected = args.tests.split(",")
        path = find_sidecar(selected[0]) if len(selected) == 1 else None
        module = sidecar.load(path, TAG) if path else None
        reason = sidecar_unavailable(module, path, vmm) if module else None
        parameters = ""
        if reason:
            # The guest test reads this parameter and skips.
            print(f"Machine sidecar {Path(path).name} is unavailable: {reason}", file=sys.stderr)
            parameters = f"{TAG}.host=unavailable"
        elif module is not None and hasattr(module, "kernel_parameters"):
            parameters = module.kernel_parameters(vmm.name)
        command = launch_command(args.vmm, args.kernel, args.initramfs, args.workspace,
                                 args.run_id, selected, firmware=args.firmware,
                                 parameters=parameters)
        active = module is not None and reason is None
        if active and hasattr(module, "run"):
            sys.exit(host_actions(command, module, vmm, selected[0]))
        if active and hasattr(module, "launch"):
            command = module.launch(list(command), vmm.name, workspace)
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
