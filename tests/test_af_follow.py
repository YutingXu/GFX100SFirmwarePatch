# SPDX-License-Identifier: GPL-3.0-only
"""Host regressions for the offline subject controller."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.replay_af_follow import SOURCE, controller, replay


@unittest.skipUnless(shutil.which("clang"), "requires Clang")
class FollowTests(unittest.TestCase):
    def test_association_and_drive(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "follow"
            subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=undefined,address", "-fno-sanitize-recover=all",
                            "-I", str(SOURCE.parent), str(SOURCE),
                            str(Path(__file__).with_suffix(".c")), "-o", str(binary)], check=True)
            subprocess.run([binary], check=True)

    def test_replay_constant_velocity(self):
        sequence = [((500+40*i, 900, 300, 300, 1000), None) for i in range(16)]
        report = replay(controller(), sequence)
        self.assertEqual(report["held"], 3)
        self.assertEqual(report["matched"], 11)
        self.assertEqual(report["relock_ms_after_return"], 40)
        self.assertEqual(report["forecast_error"], 0)
        self.assertEqual(report["static_error"], 40*report["forecasts"])
