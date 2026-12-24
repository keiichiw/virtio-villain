# SPDX-License-Identifier: Apache-2.0
"""Host tests for the x86-64 Linux userspace Virtio oracle runner."""

import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
IS_X86_64_LINUX = platform.system() == "Linux" and platform.machine() == "x86_64"


@unittest.skipUnless(
    IS_X86_64_LINUX and shutil.which("cc") and shutil.which("make"),
    "x86-64 Linux with cc and make required",
)
class OracleRunnerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.work.cleanup)
        cls.work_path = Path(cls.work.name)
        cls.target = cls.work_path / "target"

        env = dict(os.environ)
        for name in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL"):
            env.pop(name, None)
        cls.make_env = env

        subprocess.run(
            [
                "make",
                f"-j{os.cpu_count() or 1}",
                "--no-print-directory",
                "-C",
                str(ROOT),
                "virtio-oracle",
                f"TARGET={cls.target}",
                "VIRTIO_ORACLE_CATEGORIES=mmio pci vring",
            ],
            check=True,
            capture_output=True,
            text=True,
            env=cls.make_env,
            timeout=120,
        )
        cls.runner = cls.target / "virtio/oracle"
        cls.mock_oracle = ROOT / "selftest/virtio/mock_oracle.py"

    def run_runner(self, *args, oracle_bin=None, extra_env=None):
        with tempfile.TemporaryDirectory(dir=self.work_path) as tmpdir:
            env = dict(os.environ)
            env["TMPDIR"] = tmpdir
            if oracle_bin is not None:
                env["LEAN_VIRTIO_ORACLE"] = str(oracle_bin)
            if extra_env:
                env.update(extra_env)
            result = subprocess.run(
                [str(self.runner), *args],
                env=env,
                capture_output=True,
                text=True,
                timeout=10,
            )
            leftovers = list(Path(tmpdir).iterdir())
            return result, leftovers

    def test_x86_mmio_decode_unit_suite(self):
        binary = self.work_path / "test_x86_mmio_decode"
        compile_res = subprocess.run(
            [
                "cc",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "lib/virtio/oracle"),
                "-I",
                str(ROOT / "include"),
                '-DRIG_TAG="vv"',
                "-o",
                str(binary),
                str(ROOT / "selftest/virtio/test_x86_mmio_decode.c"),
                str(ROOT / "lib/virtio/oracle/x86_mmio_decode.c"),
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(
            compile_res.returncode, 0, compile_res.stdout + compile_res.stderr
        )
        result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("x86_mmio_decode selftest passed", result.stdout)

    def test_non_x86_64_guard_rejects_unsupported_architecture(self):
        result = subprocess.run(
            [
                "cc",
                "-E",
                "-U__x86_64__",
                "-I",
                str(ROOT / "lib/virtio/oracle"),
                str(ROOT / "lib/virtio/oracle/x86_mmio_decode.h"),
            ],
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires x86-64 Linux", result.stderr)

    def test_help_and_list_and_cli_errors(self):
        help_res = subprocess.run(
            [str(self.runner), "--help"], capture_output=True, text=True, timeout=10
        )
        self.assertEqual(help_res.returncode, 0, help_res.stderr)
        self.assertIn("--oracle PATH", help_res.stdout)
        self.assertIn("--list-tsv", help_res.stdout)

        for flag in ("--list", "--list-tsv"):
            list_res = subprocess.run(
                [str(self.runner), flag], capture_output=True, text=True, timeout=10
            )
            self.assertEqual(list_res.returncode, 0, list_res.stderr)
            names = [line.split("\t")[0] for line in list_res.stdout.splitlines() if line]
            self.assertIn("M0034", names)
            self.assertIn("PCI0103", names)
            self.assertIn("T0006", names)

        unknown = subprocess.run(
            [str(self.runner), "NO_SUCH_TEST"], capture_output=True, text=True, timeout=10
        )
        self.assertEqual(unknown.returncode, 2)
        self.assertIn("Unknown test", unknown.stderr)

        extra = subprocess.run(
            [str(self.runner), "M0034", "M0035"], capture_output=True, text=True, timeout=10
        )
        self.assertEqual(extra.returncode, 2)
        self.assertIn("unexpected extra argument", extra.stderr)

    def test_mmio_pci_and_vring_tests_run_against_mock_oracle(self):
        for test_id in ("M0034", "M0035", "PCI0026", "PCI0103", "PCI0104", "T0006"):
            with self.subTest(test_id=test_id):
                result, leftovers = self.run_runner(
                    "--oracle", str(self.mock_oracle), test_id
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn(f"[PASS] {test_id}", result.stdout)
                self.assertEqual(leftovers, [])

    def test_oracle_failures_abort_cleanly_and_clean_sysfs(self):
        missing = self.work_path / "does_not_exist"
        res_missing, leftovers = self.run_runner("--oracle", str(missing), "M0034")
        self.assertNotEqual(res_missing.returncode, 0)
        self.assertIn("not executable", res_missing.stderr)
        self.assertEqual(leftovers, [])

        res_init, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={"MOCK_ORACLE_MODE": "fail_init"},
        )
        self.assertNotEqual(res_init.returncode, 0)
        self.assertIn("DEV_INIT failed", res_init.stderr)
        self.assertEqual(leftovers, [])

        res_crash, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={"MOCK_ORACLE_MODE": "crash_read"},
        )
        self.assertNotEqual(res_crash.returncode, 0)
        self.assertNotIn("[PASS]", res_crash.stdout)
        self.assertIn("oracle process exited", res_crash.stderr)
        self.assertEqual(leftovers, [])

        # DEV_READ ERR must abort as a bridge error, not masquerade as val=0/SKIP.
        res_err, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={"MOCK_ORACLE_MODE": "err_read"},
        )
        self.assertNotEqual(res_err.returncode, 0)
        self.assertNotIn("[SKIP]", res_err.stdout)
        self.assertIn("oracle DEV_READ error", res_err.stderr)
        self.assertEqual(leftovers, [])

        # Non-numeric val in OK DEV_READ must abort as a bridge error, not SKIP.
        res_bad_val, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={"MOCK_ORACLE_MODE": "bad_val_read"},
        )
        self.assertNotEqual(res_bad_val.returncode, 0)
        self.assertNotIn("[SKIP]", res_bad_val.stdout)
        self.assertIn("oracle DEV_READ error", res_bad_val.stderr)
        self.assertEqual(leftovers, [])

        # Malformed SG ranges must abort as a bridge error, not masquerade as REJECT.
        res_sg, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "T0006",
            extra_env={"MOCK_ORACLE_MODE": "bad_sg"},
        )
        self.assertNotEqual(res_sg.returncode, 0)
        self.assertNotIn("[REJECT]", res_sg.stdout)
        self.assertIn("malformed or oversized split SG ranges", res_sg.stderr)
        self.assertEqual(leftovers, [])

        # DEV_COMPLETE_SPLIT ERR must abort as a bridge error, not REJECT.
        res_comp, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "T0006",
            extra_env={"MOCK_ORACLE_MODE": "err_complete"},
        )
        self.assertNotEqual(res_comp.returncode, 0)
        self.assertNotIn("[REJECT]", res_comp.stdout)
        self.assertIn("oracle DEV_COMPLETE_SPLIT error", res_comp.stderr)
        self.assertEqual(leftovers, [])

        # DEV_MSIX_COUNT ERR must abort as a bridge error, not silently return 0.
        res_msix, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "PCI0103",
            extra_env={"MOCK_ORACLE_MODE": "err_msix"},
        )
        self.assertNotEqual(res_msix.returncode, 0)
        self.assertNotIn("[PASS]", res_msix.stdout)
        self.assertIn("oracle DEV_MSIX_COUNT error", res_msix.stderr)
        self.assertEqual(leftovers, [])

        # Non-numeric count in DEV_MSIX_COUNT must abort as a bridge error.
        res_bad_msix, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "PCI0103",
            extra_env={"MOCK_ORACLE_MODE": "bad_msix_count"},
        )
        self.assertNotEqual(res_bad_msix.returncode, 0)
        self.assertNotIn("[PASS]", res_bad_msix.stdout)
        self.assertIn("oracle DEV_MSIX_COUNT error", res_bad_msix.stderr)
        self.assertEqual(leftovers, [])

        # Truncated reply without newline before EOF must report child exit,
        # not misclassify the partial fragment as a protocol line.
        res_trunc, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={"MOCK_ORACLE_MODE": "truncated_eof"},
        )
        self.assertNotEqual(res_trunc.returncode, 0)
        self.assertIn("oracle process exited with status 1", res_trunc.stderr)
        self.assertEqual(leftovers, [])

        # Hanging oracle that ignores SIGTERM must hit RPC deadline and be SIGKILLed.
        res_hang, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={
                "MOCK_ORACLE_MODE": "hang_read",
                "VIRTIO_ORACLE_RPC_TIMEOUT_MS": "200",
            },
        )
        self.assertNotEqual(res_hang.returncode, 0)
        self.assertIn("timed out", res_hang.stderr)
        self.assertEqual(leftovers, [])

        # DEV_FREE timeout must fail the C runner exit status rather than returning 0.
        res_hang_free, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={
                "MOCK_ORACLE_MODE": "hang_free",
                "VIRTIO_ORACLE_RPC_TIMEOUT_MS": "200",
            },
        )
        self.assertNotEqual(res_hang_free.returncode, 0)
        self.assertIn("timed out", res_hang_free.stderr)
        self.assertEqual(leftovers, [])

        # DEV_FREE ERR must also propagate to the C runner exit status.
        res_err_free, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "M0034",
            extra_env={"MOCK_ORACLE_MODE": "err_free"},
        )
        self.assertNotEqual(res_err_free.returncode, 0)
        self.assertIn("oracle DEV_FREE error", res_err_free.stderr)
        self.assertEqual(leftovers, [])

    def test_external_mmap_translates_for_cross_page_tests(self):
        log_file = self.work_path / "t0058_desc.log"
        result, leftovers = self.run_runner(
            "--oracle",
            str(self.mock_oracle),
            "T0058",
            extra_env={"MOCK_ORACLE_LOG": str(log_file)},
        )
        self.assertEqual(leftovers, [])
        self.assertTrue(log_file.is_file(), result.stdout + result.stderr)
        first_line = log_file.read_text(encoding="utf-8").splitlines()[0]
        addr_s, dlen_s, _flags_s = first_line.split()
        addr = int(addr_s, 16)
        dlen = int(dlen_s)
        self.assertGreaterEqual(addr, 0x00010000)
        self.assertLess(addr, 0x20000000)
        self.assertGreater(addr + dlen, 0x20000000)
        self.assertEqual(addr & 0xFFF, 0x1000 - 32)
        self.assertEqual(dlen, 48)

    def test_category_shrink_relinks_oracle_binary(self):
        cat_target = self.work_path / "cat-target"
        subprocess.run(
            [
                "make",
                f"-j{os.cpu_count() or 1}",
                "--no-print-directory",
                "-C",
                str(ROOT),
                "virtio-oracle",
                f"TARGET={cat_target}",
                "VIRTIO_ORACLE_CATEGORIES=mmio pci",
            ],
            check=True,
            capture_output=True,
            text=True,
            env=self.make_env,
            timeout=120,
        )
        runner = cat_target / "virtio/oracle"
        before = subprocess.check_output([str(runner), "--list"], text=True, timeout=10)
        self.assertIn("M0034\t", before)
        self.assertIn("PCI0103\t", before)

        subprocess.run(
            [
                "make",
                f"-j{os.cpu_count() or 1}",
                "--no-print-directory",
                "-C",
                str(ROOT),
                "virtio-oracle",
                f"TARGET={cat_target}",
                "VIRTIO_ORACLE_CATEGORIES=mmio",
            ],
            check=True,
            capture_output=True,
            text=True,
            env=self.make_env,
            timeout=120,
        )
        after = subprocess.check_output([str(runner), "--list"], text=True, timeout=10)
        self.assertIn("M0034\t", after)
        self.assertNotIn("PCI0103\t", after)

    def test_python_oracle_runner_parallel_and_timeout(self):
        run_script = ROOT / "run"
        log_dir = self.work_path / "oracle-logs" / "nested"
        res = subprocess.run(
            [
                str(run_script),
                "virtio",
                "oracle",
                "--runner",
                str(self.runner),
                "--oracle",
                str(self.mock_oracle),
                "-j",
                "2",
                "--log-dir",
                str(log_dir),
                "--format",
                "json",
                "M0034",
                "PCI0103",
                "T0006",
            ],
            capture_output=True,
            text=True,
            timeout=20,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        doc = json.loads(res.stdout)
        self.assertEqual(doc["backend"], "oracle")
        self.assertEqual(doc["total"], 3)
        self.assertEqual(doc["counts"]["pass"], 3)
        self.assertTrue(log_dir.is_dir())
        for tid in ("M0034", "PCI0103", "T0006"):
            log_file = log_dir / f"{tid}.log"
            self.assertTrue(log_file.is_file(), f"missing log file {log_file}")
            self.assertIn(f"[PASS] {tid}", log_file.read_text(encoding="utf-8"))

        hang_env = dict(os.environ)
        hang_env["MOCK_ORACLE_MODE"] = "hang_read"
        hang_env["VIRTIO_ORACLE_RPC_TIMEOUT_MS"] = "30000"
        res_to = subprocess.run(
            [
                str(run_script),
                "virtio",
                "oracle",
                "--runner",
                str(self.runner),
                "--oracle",
                str(self.mock_oracle),
                "-t",
                "0.4",
                "--format",
                "json",
                "M0034",
            ],
            capture_output=True,
            text=True,
            env=hang_env,
            timeout=15,
        )
        self.assertNotEqual(res_to.returncode, 0)
        doc_to = json.loads(res_to.stdout)
        self.assertEqual(doc_to["tests"][0]["status"], "WEDGED")
        self.assertIn("TIMEOUT", doc_to["tests"][0]["output"])

        # Timeout during teardown after [PASS] was printed must still report WEDGED.
        hang_free_env = dict(os.environ)
        hang_free_env["MOCK_ORACLE_MODE"] = "hang_free"
        hang_free_env["VIRTIO_ORACLE_RPC_TIMEOUT_MS"] = "30000"
        res_free = subprocess.run(
            [
                str(run_script),
                "virtio",
                "oracle",
                "--runner",
                str(self.runner),
                "--oracle",
                str(self.mock_oracle),
                "-t",
                "0.4",
                "--format",
                "json",
                "M0034",
            ],
            capture_output=True,
            text=True,
            env=hang_free_env,
            timeout=15,
        )
        self.assertNotEqual(res_free.returncode, 0)
        doc_free = json.loads(res_free.stdout)
        self.assertEqual(doc_free["tests"][0]["status"], "WEDGED")
        self.assertIn("TIMEOUT", doc_free["tests"][0]["output"])

        # When DEV_FREE hits the internal RPC deadline before the Python deadline,
        # the C runner must propagate the shutdown error as FAIL instead of PASS.
        rpc_free_env = dict(os.environ)
        rpc_free_env["MOCK_ORACLE_MODE"] = "hang_free"
        rpc_free_env["VIRTIO_ORACLE_RPC_TIMEOUT_MS"] = "200"
        res_rpc_free = subprocess.run(
            [
                str(run_script),
                "virtio",
                "oracle",
                "--runner",
                str(self.runner),
                "--oracle",
                str(self.mock_oracle),
                "-t",
                "5.0",
                "--format",
                "json",
                "M0034",
            ],
            capture_output=True,
            text=True,
            env=rpc_free_env,
            timeout=15,
        )
        self.assertNotEqual(res_rpc_free.returncode, 0)
        doc_rpc_free = json.loads(res_rpc_free.stdout)
        self.assertEqual(doc_rpc_free["tests"][0]["status"], "FAIL")
        self.assertIn("timed out", doc_rpc_free["tests"][0]["output"])

        # --output must be rejected for --format text instead of silently ignored.
        out_path = self.work_path / "ignored.txt"
        res_out = subprocess.run(
            [
                str(run_script),
                "virtio",
                "oracle",
                "--runner",
                str(self.runner),
                "--oracle",
                str(self.mock_oracle),
                "--output",
                str(out_path),
                "M0034",
            ],
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertNotEqual(res_out.returncode, 0)
        self.assertIn("--output requires --format json or --format junit", res_out.stderr)
        self.assertFalse(out_path.exists())

    def test_clean_target_removes_oracle_outputs(self):
        # rig.clean rejects paths outside ROOT, so test clean-virtio-oracle under ROOT/target.
        clean_target = ROOT / "target/selftest-oracle-clean"
        self.addCleanup(shutil.rmtree, clean_target, ignore_errors=True)
        subprocess.run(
            [
                "make",
                f"-j{os.cpu_count() or 1}",
                "--no-print-directory",
                "-C",
                str(ROOT),
                "virtio-oracle",
                f"TARGET={clean_target}",
                "VIRTIO_ORACLE_CATEGORIES=mmio",
            ],
            check=True,
            capture_output=True,
            text=True,
            env=self.make_env,
            timeout=60,
        )
        self.assertTrue((clean_target / "virtio/oracle").is_file())
        self.assertTrue((clean_target / "virtio/obj/oracle").is_dir())
        subprocess.run(
            [
                "make",
                "--no-print-directory",
                "-C",
                str(ROOT),
                "clean-virtio-oracle",
                f"TARGET={clean_target}",
            ],
            check=True,
            capture_output=True,
            text=True,
            env=self.make_env,
            timeout=30,
        )
        self.assertFalse((clean_target / "virtio/oracle").exists())
        self.assertFalse((clean_target / "virtio/obj/oracle").exists())
        help_out = subprocess.check_output(
            ["make", "--no-print-directory", "-C", str(ROOT), "help"],
            text=True,
            env=self.make_env,
            timeout=10,
        )
        self.assertIn("virtio-oracle:", help_out)
        self.assertIn("clean-virtio-oracle:", help_out)
        self.assertIn("VIRTIO_ORACLE_CATEGORIES", help_out)


if __name__ == "__main__":
    unittest.main()
