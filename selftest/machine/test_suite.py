# SPDX-License-Identifier: Apache-2.0
"""Verify machine launch topologies and guest helpers."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from machine import suite
from machine.suite import ROOT, launch_command


class LaunchTests(unittest.TestCase):
    def launch(self, binary, workspace=Path("/work")):
        return launch_command(binary, Path("/guest/bzImage"), Path("/guest/initramfs"),
                              workspace, "token-1-PCIE0002", ["PCIE0002"])

    def assert_cmdline(self, command):
        cmdline = next(word for word in command if "rdinit=/init" in word).split()
        for option in ("machine.shutdown=host", "machine.run=token-1-PCIE0002",
                       "machine.tests=PCIE0002", "console=ttyS0,115200"):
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
        self.assertEqual(ports, ["rc0:p0", "rc0:p1", "rc0:p2"])
        self.assertIn("mem:64M,pcie_port=p0", command)
        self.assertEqual(command[command.index("--virtio-rng-pcie-port") + 1], "p1")
        self.assertIn("id=nvme0,pcie_port=p2", command)
        self.assertEqual(command[command.index("--guest-shutdown-action") + 1], "exit")

    def test_qemu_uses_q35_with_root_ports(self):
        command = self.launch("/usr/bin/qemu-system-x86_64")
        self.assert_cmdline(command)
        self.assertEqual(command[command.index("-M") + 1], "q35")
        self.assertEqual(command[command.index("-accel") + 1], "kvm")
        self.assertIn("nvme,drive=nvme0,serial=machine0,bus=rp1", command)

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


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class GuestHelperTests(unittest.TestCase):
    def test_iomem_ecam_and_checksum_helpers(self):
        sources = ["selftest/machine/test_guest.c", "lib/machine/pci.c", "lib/machine/acpi.c",
                   "lib/rig/pci.c"]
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
