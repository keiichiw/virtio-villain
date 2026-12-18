# SPDX-License-Identifier: Apache-2.0
"""TLFS provider selection and launch policy."""

import argparse
from pathlib import Path
import shlex
import sys

from mshv.build import kernel as mshv_kernel
from mshv.suite import MshvSuite
from rig import LIBRARY
from rig.appliance import Appliance, executable, host_shutdown_option, main, source_catalog
from rig.build import BuildSpec
from rig.formats import check_files, validate_bzimage, validate_initramfs
from rig.vmm import CloudHypervisor, LaunchConfig, OpenVmm, detect
from . import PROTOCOL_PREFIX, TAG

ROOT = Path(__file__).resolve().parents[3]
CONTRACT = "tlfs-guest-v1"
PROVIDERS = ("kvm", "mshv")


def add_provider_argument(parser):
    parser.add_argument("--provider", choices=PROVIDERS, default="kvm",
                        help="TLFS provider under test (default: %(default)s)")


def kvm_kernel(context):
    variables = context.variables
    arguments = [
        "--profile-dir", context.root / "kernel/tlfs", "--arch", "x86_64",
        "--build-user", "virt-villain", "--output", context.target / "kernel",
        "--cache-dir", context.target / "kernel-cache",
    ]
    for path in shlex.split(variables.get("KERNEL_CONFIGS", "")):
        arguments.extend(["--config", path])
    arguments.extend(shlex.split(variables.get("KERNEL_ARGS", "")))
    return context.build_kernel(arguments, expected_arch="x86_64", image="bzImage")


def tests(root, provider):
    directory = root / "tests/tlfs"
    return sorted(path for group in ("common", provider)
                  for path in (directory / group).glob("*.c"))


def build(root, provider):
    def sources(root):
        names = ["bin/tlfs/tlfs.c", "lib/tlfs/guest.c", "lib/tlfs/state.c",
                 f"lib/tlfs/{provider}.c"]
        if provider == "mshv":
            names += ["lib/mshv/appliance.c", "lib/mshv/lifecycle.c", "lib/mshv/registers.c",
                      "lib/mshv/translation.c", "lib/rig/io.c"]
        return [*(root / name for name in names), *tests(root, provider)]

    def cppflags(context):
        flags = [f"-I{context.root / 'include'}"]
        if provider == "mshv":
            flags.append("-DTLFS_MSHV")
        return flags

    return BuildSpec(root=root, sources=sources, directory=Path(provider),
                     target_subdir=Path("tlfs"), cc="gcc", cppflags=cppflags,
                     kernel=mshv_kernel if provider == "mshv" else kvm_kernel)


class Catalog:
    def add_arguments(self, parser):
        add_provider_argument(parser)
        super().add_arguments(parser)

    def source_catalog(self, sources):
        return source_catalog(sources, "REGISTER_TLFS_TEST", metadata=True,
                              definitions=[ROOT / "include/tlfs/spec.h"])

    def list_tests(self, binary):
        return self.source_catalog(tests(ROOT, self.provider))

    def unsupported_tests(self):
        unsupported = {}
        for provider in PROVIDERS:
            if provider == self.provider:
                continue
            sources = sorted((ROOT / "tests/tlfs" / provider).glob("*.c"))
            if sources:
                unsupported.update({
                    name: (info, f"requires the {provider.upper()} provider")
                    for name, info in self.source_catalog(sources).items()
                })
        if unsupported and {name.upper() for name in unsupported} & {
                name.upper() for name in self.list_tests(None)}:
            raise RuntimeError("TLFS test IDs must be unique across providers")
        return unsupported


class Kvm(Catalog, Appliance):
    provider = "kvm"

    def add_arguments(self, parser):
        super().add_arguments(parser)
        parser.add_argument("--vmm", default="cloud-hypervisor",
                            help="Cloud Hypervisor or OpenVMM executable")

    def preflight(self, args):
        executable(args.vmm)
        errors = check_files([("bzImage kernel", args.kernel, validate_bzimage),
                              ("initramfs", args.initramfs, validate_initramfs)])
        if errors:
            raise RuntimeError("Invalid nested KVM boot inputs:\n" + "\n".join(errors))
        self.backend(args.vmm)

    @staticmethod
    def backend(binary):
        backends = {CloudHypervisor.name: CloudHypervisor, OpenVmm.name: OpenVmm}
        name = detect(binary)
        if name not in backends:
            raise RuntimeError(f"Nested KVM requires Cloud Hypervisor or OpenVMM: {binary}")
        return backends[name](binary)

    def build_command(self, args, selected, run_id):
        cmdline = (f"console=ttyS0,115200 rdinit=/init panic=-1 quiet "
                   f"{host_shutdown_option(TAG)} {TAG}.run={run_id} "
                   f"{TAG}.tests={','.join(selected)}")
        config = LaunchConfig(cpus=1, memory="512M", kernel=args.kernel,
                              initramfs=args.initramfs, cmdline=cmdline)
        backend = self.backend(args.vmm)
        if isinstance(backend, OpenVmm):
            command = backend.build_launch_cmd(config, serial="console")
            return [sys.executable, str(Path(__file__).with_name("launch.py")), str(LIBRARY),
                    *command, "--nested-virt"]
        return backend.build_launch_cmd(config, nested=True, serial="tty", console="off")


class Mshv(Catalog, MshvSuite):
    provider = "mshv"


def run(context, argv):
    """Run TLFS tests on KVM or MSHV."""
    parser = argparse.ArgumentParser(prog="run tlfs", add_help=False, allow_abbrev=False)
    add_provider_argument(parser)
    options, extra = parser.parse_known_args(argv)
    spec = build(context.root, options.provider)
    mshv = options.provider == "mshv"
    appliance = Mshv if mshv else Kvm
    out = spec.context()
    hint = ("Build it with make mshv-kernel MSHV_SOURCE=PATH." if mshv
            else "Build it with make tlfs-kernel.")
    policy = appliance(
        name="TLFS (MSHV / Hyper-V)" if mshv else "TLFS (KVM)",
        contract=CONTRACT, binary=out.binary, initramfs=out.initramfs, build_spec=spec,
        tag="mshv" if mshv else TAG, protocol_prefix=PROTOCOL_PREFIX, host_shutdown=True,
        kernel_build_hint=hint, allow_guest_skips=True)
    return main(policy, [f"--provider={options.provider}", *extra])
