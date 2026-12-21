# SPDX-License-Identifier: Apache-2.0
"""Guest initialization, queue reset and IOMMU probe checks."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class ResetTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        cls.binary = Path(cls.build.name) / "test"
        subprocess.run(
            ["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-ffunction-sections",
             "-fdata-sections", "-I", str(ROOT / "include"), '-DRIG_TAG="vv"',
             "-Wl,--gc-sections,--wrap=usleep,--wrap=pread,--wrap=virtio_pci_kick",
             "-o", str(cls.binary), str(ROOT / "selftest/virtio/test_reset.c"),
             str(ROOT / "lib/virtio/virtio_pci.c"), str(ROOT / "lib/virtio/vring.c"),
             str(ROOT / "lib/virtio/vring_packed.c"),
             str(ROOT / "lib/virtio/dispatch.c"),
             str(ROOT / "lib/rig/util.c"),
             str(ROOT / "lib/rig/platform.c")],
            check=True, text=True)

    def check_scenario(self, scenario):
        result = subprocess.run(
            [str(self.binary), scenario], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_packed_initialization_distinguishes_unsupported_devices(self):
        for scenario in ("packed-supported", "packed-unsupported"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_expected_failure_preserves_rejection_and_skip(self):
        self.check_scenario("xfail")

    def test_access_platform_omission_recovers_with_either_optional_outcome(self):
        for scenario in ("features-reject", "features-reject-optional",
                         "features-accept-optional"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_access_platform_policy_and_recovery_failures_cannot_pass(self):
        for scenario in ("features-accept-required", "features-control-failure",
                         "features-recovery-failure", "features-io-failure",
                         "features-invalid-status", "features-absent"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_unmapped_tx_accepts_matching_iommu_fault_or_needs_reset(self):
        for scenario in ("fault-valid", "fault-no-progress", "fault-wedge"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_unmapped_tx_requires_translation_evidence(self):
        for scenario in ("fault-absent", "fault-wrong-endpoint",
                         "fault-wrong-address", "fault-no-address", "fault-short"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_reset_waits_after_queue_enable_clears(self):
        self.check_scenario("complete")

    def test_incomplete_or_absent_reset_cannot_pass(self):
        for scenario in ("timeout", "absent"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_mq_requires_exact_success_acknowledgement(self):
        for scenario in ("mq-good", "mq-error-ack", "mq-missing-ack", "mq-bad-length"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_mq_reset_failure_is_not_a_skip(self):
        self.check_scenario("mq-reset-failure")

    def test_late_writes_to_each_reset_resource_are_detected(self):
        self.check_scenario("canaries")
