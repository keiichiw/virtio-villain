# SPDX-License-Identifier: Apache-2.0
"""Verify TLFS provider source selection and specification references."""

from contextlib import redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from rig.appliance import parse_args, source_catalog
from mshv import suite as mshv_suite
from tlfs import suite
from tlfs.suite import ROOT, build, tests


class CatalogTests(unittest.TestCase):
    @unittest.skipUnless(platform.machine() == "x86_64" and shutil.which("gcc")
                         and shutil.which("objdump"), "x86_64 build tools required")
    def test_state_guest_code_has_no_external_relocations(self):
        sections = ("tlfs_state_code", "tlfs_state_gp", "tlfs_state_irq", "tlfs_state_code32")
        with tempfile.TemporaryDirectory() as work:
            obj = Path(work) / "state.o"
            subprocess.run(["gcc", "-static", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "include"), "-c", str(ROOT / "lib/tlfs/state.c"),
                            "-o", str(obj)], check=True)
            table = subprocess.check_output(["objdump", "-h", obj], text=True)
            found = {fields[1] for line in table.splitlines()
                     if len(fields := line.split()) > 2 and fields[1] in sections}
            self.assertEqual(found, set(sections))
            for section in sections:
                with self.subTest(section=section):
                    relocations = subprocess.check_output(
                        ["objdump", "-r", "-j", section, obj], text=True)
                    self.assertNotIn("RELOCATION RECORDS", relocations)

    @unittest.skipUnless(platform.machine() == "x86_64" and shutil.which("gcc"),
                         "x86_64 compiler required")
    def test_every_state_case_fits_and_only_gp_satisfies_an_expected_gp(self):
        cases = [str(path) for path in sorted((ROOT / "tests/tlfs/common").glob("*.c"))
                 if "tlfs_run_state" in path.read_text()]
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / "test-state"
            subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "include"), "-o", str(binary),
                            str(ROOT / "selftest/tlfs/test_state.c"), *cases], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_help_lists_provider_with_options_for_the_selected_provider(self):
        for options, firmware in (([], False), (["--provider", "mshv"], True)):
            with self.subTest(options=options), redirect_stdout(StringIO()) as console:
                with self.assertRaises(SystemExit) as result:
                    suite.run(SimpleNamespace(root=ROOT), [*options, "--help"])
                self.assertEqual(result.exception.code, 0)
                usage, arguments = console.getvalue().split("options:", 1)
                self.assertIn("[--provider {kvm,mshv}]", usage)
                self.assertIn("--provider {kvm,mshv}", arguments)
                self.assertIn("default: kvm", arguments)
                self.assertEqual("--firmware" in arguments, firmware)

    def test_kvm_provider_launches_an_appliance_with_nested_virtualization(self):
        spec = build(ROOT, "kvm")
        output = spec.context()
        policy = suite.Kvm("TLFS", suite.CONTRACT, output.binary, output.initramfs,
                           tag="tlfs", protocol_prefix="TLFS", build_spec=spec)
        kernel = Path("/guest/bzImage")
        for binary, nesting in (("/vmm/openvmm", "--nested-virt"),
                                ("/vmm/cloud-hypervisor", "boot=1,nested=on")):
            with self.subTest(binary=binary):
                args = SimpleNamespace(vmm=binary, kernel=kernel, initramfs=output.initramfs)
                command = policy.build_command(args, ["TL0023"], "run-token")
                self.assertIn(binary, command)
                self.assertIn(str(kernel), command)
                self.assertIn(str(output.initramfs), command)
                self.assertIn(nesting, command)
                cmdline = next(word for word in command if "rdinit=/init" in word)
                self.assertIn("tlfs.shutdown=host", cmdline.split())
                self.assertIn("tlfs.run=run-token", cmdline.split())
                self.assertIn("tlfs.tests=TL0023", cmdline.split())
                self.assertNotIn("--hypervisor", command)

    def test_mshv_provider_uses_shared_boot_inputs_and_keeps_its_initramfs(self):
        with tempfile.TemporaryDirectory() as work:
            target = Path(work)
            shared = target / "mshv"
            esp = shared / "mshv-boot-inputs/esp"
            esp.mkdir(parents=True)
            firmware = shared / "openvmm-firmware/MSVM.fd"
            firmware.parent.mkdir()
            kernel = shared / "bzImage"
            for path in (firmware, kernel):
                path.write_bytes(b"fixture")
            (shared / "kernel-result.json").write_text(json.dumps({
                "image": str(kernel), "arch": "x86_64", "format": "bzImage",
            }))
            spec = build(ROOT, "mshv")
            output = spec.context(target)
            output.initramfs.parent.mkdir(parents=True)
            output.initramfs.write_bytes(b"fixture")
            policy = suite.Mshv("TLFS", suite.CONTRACT, output.binary, output.initramfs,
                                tag="mshv", protocol_prefix="TLFS", build_spec=spec)
            args = parse_args(policy, ["--build-dir", work, "--vmm", "openvmm", "TL0021"])
            with patch.object(mshv_suite, "validate_boot_inputs") as validate, \
                 patch.object(mshv_suite, "prepare_image") as prepare, \
                 patch.object(mshv_suite, "executable"), \
                 patch.object(os, "open", return_value=42), patch.object(os, "close"):
                policy.preflight(args)
            validate.assert_called_once_with(kernel, output.initramfs, esp, firmware=firmware)
            prepare.assert_called_once_with(output.target / "boot", kernel, output.initramfs,
                                            esp, firmware)

    def test_explicit_mismatches_skip_in_both_directions_without_launch(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            spec = root / "include/tlfs/spec.h"
            spec.parent.mkdir(parents=True)
            spec.write_text('#define TLFS_SPEC_V6_0B "6.0b"\n')
            ids = {"kvm": "TL0100", "mshv": "TL0101"}
            for provider, name in ids.items():
                directory = root / "tests/tlfs" / provider
                directory.mkdir(parents=True)
                (directory / f"{name.lower()}.c").write_text(
                    f'REGISTER_TLFS_TEST({name}, test, "Example", TLFS_SPEC_V6_0B, "2.4");\n')
            for provider, required in (("kvm", "mshv"), ("mshv", "kvm")):
                with self.subTest(provider=provider), patch.object(suite, "ROOT", root), \
                     redirect_stdout(StringIO()) as console:
                    output = root / f"{provider}-results"
                    name = ids[required]
                    status = suite.run(SimpleNamespace(root=root), [
                        "--provider", provider, "--output", str(output), name.lower()])
                    report = json.loads((output / "results.json").read_text())
                    self.assertEqual(status, 2)
                    self.assertEqual(report["status"], 2)
                    self.assertNotIn("kernel", report)
                    result, = report["runs"]
                    self.assertNotIn("command", result)
                    self.assertEqual(result["tests"], {name: "SKIP"})
                    reason = f"requires the {required.upper()} provider"
                    self.assertEqual(result["skip_reason"], reason)
                    self.assertIn(result["skip_reason"], console.getvalue())

    def test_provider_build_selects_shared_and_own_tests(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            for group in ("common", "mshv", "kvm"):
                directory = root / "tests/tlfs" / group
                directory.mkdir(parents=True)
                (directory / f"{group}.c").touch()
            for provider in ("kvm", "mshv"):
                with self.subTest(provider=provider):
                    selected = tests(root, provider)
                    self.assertEqual({p.stem for p in selected}, {"common", provider})
                    compiled = build(root, provider).sources(root)
                    self.assertEqual([p for p in compiled if p.is_relative_to(root / "tests")],
                                     selected)

    def test_migrated_mshv_cases_keep_their_specification_references(self):
        sections = ("7.8", "7.10.1", "7.2", "2.4", "9.4", "11.9", "9.4", "9.4", "9.4", "9.4",
                    "9.4", "9.4", "7.9", "7.9", "7.10.1", "7.9", "7.10.2", "2.4", "7.10.1", "7.9")
        expected = {f"TL{i:04}": section for i, section in enumerate(sections, 1)}
        sources = sorted((ROOT / "tests/tlfs/mshv").glob("*.c"))
        catalog = source_catalog(sources, "REGISTER_TLFS_TEST", metadata=True,
                                 definitions=[ROOT / "include/tlfs/spec.h"])
        self.assertEqual(set(catalog), set(expected))
        for source in sources:
            with self.subTest(source=source.name):
                text = source.read_text()
                name = source.stem.split("_")[0].upper()
                self.assertEqual(catalog[name][1:], ("6.0b", expected[name]))
                self.assertIn(f"TLFS 6.0b section {expected[name]}", text)
                self.assertIn("TLFS_SPEC_V6_0B,", text)
                self.assertNotIn("TLFS@", text)
                self.assertIn("Requires ", text)
