# SPDX-License-Identifier: Apache-2.0
"""Manual post-reset re-initialization and queue-sizing regression checks."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

REINIT_SOURCES = (
    "tests/virtio/watchdog/d0035_ping_reset_ping.c",
    "tests/virtio/vring/t0086_desc_table_unaligned.c",
    "tests/virtio/state/s0020_features_all_bits.c",
    "tests/virtio/state/s0094_no_buffer_consumption_before_driver_ok.c",
    "tests/virtio/packed/p0074_desc_access_platform_no_iommu.c",
)


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class ManualReinitTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        cls.binary = Path(cls.build.name) / "test"
        subprocess.run(
            ["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-ffunction-sections",
             "-fdata-sections", "-I", str(ROOT / "include"), '-DRIG_TAG="vv"',
             "-Wl,--gc-sections,--wrap=usleep,--wrap=pread,"
             "--wrap=vring_attach,--wrap=vring_packed_attach,"
             "--wrap=vring_packed_submit_chain",
             "-o", str(cls.binary),
             str(ROOT / "selftest/virtio/test_reinit.c"),
             *(str(ROOT / src) for src in REINIT_SOURCES),
             str(ROOT / "lib/rig/util.c"),
             str(ROOT / "lib/virtio/vring.c"),
             str(ROOT / "lib/virtio/vring_packed.c")],
            check=True, text=True)

    def check_scenario(self, scenario):
        result = subprocess.run(
            [str(self.binary), scenario],
            capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_d0035_clamps_queue_size_and_fails_on_feature_or_queue_errors(self):
        for scenario in ("D0035-clamp-8", "D0035-zero-q",
                         "D0035-features-rejected"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_t0086_clamps_queue_size_and_fails_on_feature_or_queue_errors(self):
        for scenario in ("T0086-features-rejected", "T0086-clamp-8",
                         "T0086-small-q2", "T0086-zero-q"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_s0020_preserves_needs_reset_set_during_queue_attach(self):
        self.check_scenario("S0020-preserves-needs-reset")

    def test_s0094_clamps_queue_size_and_fails_on_zero_queue(self):
        for scenario in ("S0094-clamp-8", "S0094-zero-q"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_p0074_clamps_or_skips_packed_queue_size_before_driver_ok(self):
        for scenario in ("P0074-clamp-8", "P0074-small-q2", "P0074-zero-q"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)

    def test_p0074_uses_packed_submit_chain_and_unscaled_reject_wait(self):
        for scenario in ("P0074-unscaled-reject", "P0074-wedged",
                         "P0074-unexpected-pass",
                         "vv-kick-expect-reject-packed"):
            with self.subTest(scenario=scenario):
                self.check_scenario(scenario)
