# SPDX-License-Identifier: Apache-2.0
"""Verify machine launch topologies, catalog rules and guest helpers."""

import io
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from rig.appliance import source_catalog
from machine import host, suite
from machine.suite import ROOT, launch_command

TESTS = sorted((ROOT / "tests/machine").glob("*/*.c"))
PREFIXES = {"acpi": "ACPI", "fwcfg": "FWCFG", "ioapic": "IOAPIC", "legacy": "LEGACY",
            "pci": "PCIE", "primecell": "PL", "pv": "PV", "smbios": "SMBIOS"}
DOCUMENTS = set(re.findall(r'^#define MACHINE_\w+ "([^"]+)"$',
                           (ROOT / "include/machine/spec.h").read_text(), re.MULTILINE))


class LaunchTests(unittest.TestCase):
    def launch(self, binary, workspace=Path("/work"), *, firmware=None):
        return launch_command(binary, Path("/guest/bzImage"), Path("/guest/initramfs"),
                              workspace, "token-1-PCIE0002", ["PCIE0002"], firmware=firmware)

    def assert_cmdline(self, command):
        cmdline = next(word for word in command if "rdinit=/init" in word).split()
        console = "ttyAMA0" if suite.machine_arch() == "aarch64" else "ttyS0"
        for option in ("machine.shutdown=host", "machine.run=token-1-PCIE0002",
                       "machine.tests=PCIE0002", f"console={console},115200"):
            self.assertIn(option, cmdline)

    def test_cloud_hypervisor_spreads_devices_over_two_segments(self):
        command = self.launch("/vmm/cloud-hypervisor")
        self.assert_cmdline(command)
        self.assertEqual(command[command.index("--platform") + 1], "num_pci_segments=2")
        self.assertEqual(command[command.index("--disk") + 1],
                         "path=/work/disk.raw,image_type=raw,pci_segment=1")
        self.assertIn("--pvpanic", command)

    def test_openvmm_places_every_endpoint_on_a_root_port(self):
        command = self.launch("/vmm/openvmm")
        self.assert_cmdline(command)
        ports = [command[i + 1] for i, word in enumerate(command) if word == "--pcie-root-port"]
        self.assertEqual(ports, ["rc0:p0", "rc0:p1", "rc0:p2", "rc0:p3,hotplug=acpi"])
        self.assertIn("mem:64M,pcie_port=p0", command)
        self.assertEqual(command[command.index("--virtio-rng-pcie-port") + 1], "p1")
        self.assertIn("id=nvme0,pcie_port=p2", command)
        self.assertEqual(command[command.index("--guest-shutdown-action") + 1], "exit")

    def test_qemu_uses_q35_with_root_ports(self):
        with patch.object(suite.platform, "machine", return_value="x86_64"):
            command = self.launch("/usr/bin/qemu-system-x86_64")
            self.assert_cmdline(command)
        self.assertEqual(command[command.index("-M") + 1], "q35")
        self.assertEqual(command[command.index("-accel") + 1], "kvm")
        self.assertIn("nvme,drive=nvme0,serial=machine0,bus=rp1", command)
        self.assertIn("virtio-rng-pci,bus=rp0,romfile=/work/rom.bin", command)

    def test_arm64_cloud_hypervisor_uses_pl011_console(self):
        with patch.object(suite.platform, "machine", return_value="aarch64"):
            command = self.launch("/vmm/cloud-hypervisor")
        cmdline = next(word for word in command if "rdinit=/init" in word)
        self.assertIn("console=ttyAMA0,115200", cmdline)

    def test_only_arm64_guests_prefer_acpi_over_a_device_tree(self):
        for arch, expected in (("aarch64", True), ("x86_64", False)):
            with patch.object(suite.platform, "machine", return_value=arch):
                command = self.launch("/vmm/cloud-hypervisor")
            cmdline = next(word for word in command if "rdinit=/init" in word).split()
            self.assertEqual("acpi=on" in cmdline, expected)

    def test_arm64_openvmm_uses_pl011_console(self):
        with patch.object(suite.platform, "machine", return_value="aarch64"):
            command = self.launch("/vmm/openvmm")
        cmdline = next(word for word in command if "rdinit=/init" in word)
        self.assertIn("console=ttyAMA0,115200", cmdline)

    def test_arm64_qemu_exposes_acpi_with_firmware(self):
        with patch.object(suite.platform, "machine", return_value="aarch64"):
            command = self.launch("/usr/bin/qemu-system-aarch64", firmware=Path("/guest/efi.fd"))
            self.assert_cmdline(command)
        self.assertEqual(command[command.index("-M") + 1], "virt,acpi=on,gic-version=host")
        self.assertEqual(command[command.index("-bios") + 1], "/guest/efi.fd")
        self.assertEqual(command[command.index("-kernel") + 1], "/guest/bzImage")

    def test_other_vmms_are_rejected(self):
        with self.assertRaisesRegex(RuntimeError, "Cloud Hypervisor, OpenVMM or QEMU"):
            self.launch("/vmm/crosvm")


class ExecuteTests(unittest.TestCase):
    def arguments(self, binary, workspace):
        return ["--vmm", binary, "--kernel", "/guest/bzImage", "--initramfs", "/guest/initramfs",
                "--workspace", str(workspace), "--run-id", "token", "--tests", "PCIE0002"]

    def test_cloud_hypervisor_disk_exists_before_the_vmm_replaces_the_launcher(self):
        with tempfile.TemporaryDirectory() as work, \
             patch.object(suite.os, "execvp", side_effect=SystemExit(0)) as execvp, \
             patch("sys.stdout"):
            with self.assertRaises(SystemExit):
                suite.create().execute(self.arguments("/vmm/cloud-hypervisor", work))
            disk = Path(work) / "disk.raw"
            self.assertEqual(disk.stat().st_size, suite.DISK_SIZE)
            self.assertEqual(execvp.call_args.args[0], "/vmm/cloud-hypervisor")

    def test_qemu_rom_exists_before_the_vmm_replaces_the_launcher(self):
        with tempfile.TemporaryDirectory() as work, \
             patch.object(suite.platform, "machine", return_value="x86_64"), \
             patch.object(suite.os, "execvp", side_effect=SystemExit(0)), patch("sys.stdout"):
            with self.assertRaises(SystemExit):
                suite.create().execute(self.arguments("/usr/bin/qemu-system-x86_64", work))
            image = (Path(work) / suite.ROM_NAME).read_bytes()
            self.assertEqual(len(image), suite.ROM_SIZE)
            self.assertEqual(image[:3], bytes([0x55, 0xaa, suite.ROM_SIZE // 512]))
            self.assertEqual(image[0x18:0x1a], bytes(2))

    def test_openvmm_keeps_its_console_input_open(self):
        with tempfile.TemporaryDirectory() as work, \
             patch.object(suite.process, "spawn") as spawn, patch("sys.stdout"):
            spawn.return_value.__enter__.return_value = (
                type("Process", (), {"wait": lambda self: 0})(), None)
            with self.assertRaises(SystemExit) as stop:
                suite.create().execute(self.arguments("/vmm/openvmm", work))
            self.assertEqual(stop.exception.code, 0)
            self.assertIs(spawn.call_args.kwargs["stdin"], subprocess.PIPE)
            self.assertFalse((Path(work) / "disk.raw").exists())

    def test_arm64_qemu_preflight_requires_firmware(self):
        args = SimpleNamespace(vmm="/usr/bin/qemu-system-aarch64", firmware=None,
                               kernel=Path("/guest/Image"), initramfs=Path("/guest/initramfs"))
        with patch.object(suite, "machine_arch", return_value="aarch64"), \
             patch.object(suite, "executable"), \
             patch.object(suite, "QEMU_ARM64_FIRMWARE", ()), \
             self.assertRaisesRegex(RuntimeError, "needs UEFI firmware to expose ACPI"):
            suite.create().preflight(args)

    def test_arm64_qemu_validates_firmware_before_forwarding_it(self):
        firmware = Path("/guest/efi.fd")
        args = SimpleNamespace(
            vmm="/usr/bin/qemu-system-aarch64", firmware=firmware, kernel=Path("/guest/Image"),
            initramfs=Path("/guest/initramfs"), workspace=Path("/work"))
        machine = suite.create()
        with patch.object(suite, "machine_arch", return_value="aarch64"), \
             patch.object(suite, "executable"), \
             patch.object(suite, "check_files", return_value=[]) as check:
            machine.preflight(args)
        self.assertIn(("UEFI firmware", firmware, suite.validate_firmware), check.call_args.args[0])
        launch = machine.build_command(args, ["ACPI0001"], "token")
        self.assertEqual(launch[launch.index("--firmware") + 1], str(firmware))


class SidecarTests(unittest.TestCase):
    def execute(self, binary, work, source):
        path = Path(work) / "pcie0099_sidecar.py"
        path.write_text(source)
        arguments = ["--vmm", binary, "--kernel", "/guest/bzImage", "--initramfs",
                     "/guest/initramfs", "--workspace", str(work), "--run-id", "token",
                     "--tests", "PCIE0099"]
        with patch.object(suite, "find_sidecar", return_value=str(path)), \
             patch.object(suite.platform, "machine", return_value="x86_64"), \
             patch.object(suite.os, "execvp", side_effect=SystemExit(0)) as execvp, \
             patch.object(suite, "supervise", return_value=0) as supervise, \
             patch("sys.stdout"), patch("sys.stderr"), self.assertRaises(SystemExit):
            suite.create().execute(arguments)
        if execvp.called:
            return execvp.call_args.args[1], False
        return supervise.call_args.args[0], True

    def cmdline(self, command):
        return next(word for word in command if "rdinit=/init" in word).split()

    def test_unsupported_sidecar_makes_the_guest_skip(self):
        with tempfile.TemporaryDirectory() as work:
            command, supervised = self.execute(
                "/vmm/cloud-hypervisor", work,
                "SUPPORTED_BACKENDS = ('qemu',)\n\n\ndef run(ctx):\n    pass\n")
        self.assertIn("machine.host=unavailable", self.cmdline(command))
        self.assertFalse(supervised)

    def test_launch_sidecar_changes_the_topology_without_a_control_channel(self):
        source = ("def kernel_parameters(backend):\n    return 'machine.extra=' + backend\n\n\n"
                  "def launch(command, backend, workspace):\n"
                  "    return command + ['-device', 'extra']\n")
        with tempfile.TemporaryDirectory() as work:
            command, supervised = self.execute("/usr/bin/qemu-system-x86_64", work, source)
        self.assertEqual(command[-2:], ["-device", "extra"])
        self.assertIn("machine.extra=qemu", self.cmdline(command))
        self.assertNotIn("-qmp", command)
        self.assertFalse(supervised)

    def test_host_actions_get_a_short_control_socket_and_the_tool_beside_the_vmm(self):
        source = "REQUIRED_TOOLS = {'ch': ('ch-remote',)}\n\n\ndef run(ctx):\n    pass\n"
        with tempfile.TemporaryDirectory() as work:
            for tool in ("cloud-hypervisor", "ch-remote"):
                (Path(work) / tool).touch()
            # Like result directories, the workspace exceeds a Unix socket path.
            workspace = Path(work, *["artifacts"] * 12)
            workspace.mkdir(parents=True)
            command, supervised = self.execute(str(Path(work) / "cloud-hypervisor"),
                                               workspace, source)
        socket = Path(command[command.index("--api-socket") + 1].removeprefix("path="))
        self.assertTrue(supervised)
        self.assertLess(len(str(socket)), 108)
        self.assertFalse(socket.parent.exists())
        self.assertNotIn("machine.host=unavailable", self.cmdline(command))

    def test_openvmm_host_actions_use_stdin_and_keep_the_console_apart(self):
        source = "def run(ctx):\n    pass\n"
        with tempfile.TemporaryDirectory() as work:
            command, supervised = self.execute("/vmm/openvmm", work, source)
        self.assertTrue(supervised)
        self.assertTrue(command[command.index("--com1") + 1].startswith("file="))
        self.assertNotIn("machine.host=unavailable", self.cmdline(command))

    def test_openvmm_commands_and_guest_console_reach_the_sidecar(self):
        vmm = ("import sys\n"
               "serial = open(sys.argv[1], 'w')\n"
               "print('openvmm> ', end='', flush=True)\n"
               "print('machine-host boot', file=serial, flush=True)\n"
               "assert sys.stdin.readline() == 'shutdown --acpi\\n'\n"
               "print('ACPI power-button event injected', file=sys.stderr, flush=True)\n"
               "print('machine-note pressed', file=serial, flush=True)\n")
        pressed = []

        def run(ctx):
            self.assertTrue(ctx.wait_text("machine-host boot", timeout=10))
            host.press_power_button(ctx)
            pressed.append(ctx.wait_text("machine-note pressed", timeout=10))

        with tempfile.TemporaryDirectory() as work, \
             patch.object(suite.signal, "signal"), \
             patch("sys.stdout", io.TextIOWrapper(io.BytesIO())) as output, \
             patch("sys.stderr", io.TextIOWrapper(io.BytesIO())) as errors:
            serial = Path(work) / "com1"
            suite.os.mkfifo(serial)
            code = suite.supervise([sys.executable, "-c", vmm, str(serial)],
                                   SimpleNamespace(run=run), suite.OpenVmm("openvmm"),
                                   "PCIE0099", Path(work), serial)
            self.assertEqual(code, 0)
            self.assertEqual(pressed, [True])
            self.assertEqual(output.buffer.getvalue(),
                             b"machine-host boot\nmachine-note pressed\n")
            errors.flush()
            self.assertIn(b"openvmm> ", errors.buffer.getvalue())

    def test_a_restarting_vm_ends_only_with_a_power_off(self):
        for binary in ("/usr/bin/qemu-system-x86_64", "/vmm/openvmm"):
            with patch.object(suite.platform, "machine", return_value="x86_64"):
                command = launch_command(binary, Path("/guest/bzImage"), Path("/guest/initramfs"),
                                         Path("/work"), "token", ["PCIE0099"])
            command = host.restarting_launch(command, suite.backend(binary).name)
            self.assertNotIn("-no-reboot", command)
            if "--guest-reset-action" in command:
                self.assertEqual(command[command.index("--guest-reset-action") + 1], "reset")
                self.assertEqual(command[command.index("--guest-shutdown-action") + 1], "exit")


class CatalogTests(unittest.TestCase):
    def test_ids_follow_their_category_and_file_names(self):
        catalog = source_catalog(TESTS, "REGISTER_MACHINE_TEST", metadata=True,
                                 definitions=[ROOT / "include/machine/spec.h"])
        self.assertEqual(len(catalog), len(TESTS))
        for path in TESTS:
            with self.subTest(path=path.name):
                name = path.stem.split("_")[0].upper()
                self.assertTrue(name.startswith(PREFIXES[path.parent.name]))
                self.assertIn(name, catalog)
                self.assertIn(catalog[name][1], DOCUMENTS)

    def test_build_compiles_every_test(self):
        sources = suite.build(ROOT).sources(ROOT)
        self.assertTrue(set(TESTS) <= set(sources))

    def test_arm64_kernel_build_selects_image_artifact(self):
        context = type("Context", (), {
            "root": ROOT,
            "target": ROOT / "target/machine-test",
            "variables": {},
            "build_kernel": lambda self, arguments, **options: (arguments, options),
        })()
        with patch.object(suite, "machine_arch", return_value="aarch64"):
            arguments, options = suite.machine_kernel(context)
        self.assertIn("aarch64", arguments)
        self.assertEqual(options, {"expected_arch": "aarch64", "image": "Image"})

    def test_arm64_kernel_profile_uses_shared_machine_fragments(self):
        from rig import kernel

        _, configs = kernel.profile("aarch64", ROOT / "kernel/machine")
        values = kernel.config_values(kernel.merge_configs(configs))
        self.assertEqual(values["CONFIG_ARM64"], "y")
        self.assertEqual(values["CONFIG_ACPI"], "y")
        self.assertEqual(values["CONFIG_PCI"], "y")


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class GuestHelperTests(unittest.TestCase):
    def test_iomem_ecam_and_checksum_helpers(self):
        sources = ["selftest/machine/test_guest.c", "lib/machine/pci.c", "lib/machine/acpi.c",
                   "lib/machine/acpidbg.c", "lib/machine/aml.c", "lib/machine/device.c",
                   "lib/machine/resource.c", "lib/rig/pci.c", "lib/rig/pci_cap.c",
                   "lib/rig/platform.c", "lib/rig/util.c"]
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / "test"
            subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "include"),
                            '-DRIG_TAG="machine"', "-o", str(binary),
                            *(str(ROOT / source) for source in sources)],
                           check=True, capture_output=True, text=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("machine guest helper checks passed", result.stdout)


if __name__ == "__main__":
    sys.exit(unittest.main())
