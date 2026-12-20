# SPDX-License-Identifier: GPL-3.0-only
import unittest

from tools.af_phase_trial import Estimate, Sample, forecast, fuse, trial


class PhaseTrialTests(unittest.TestCase):
    def test_rejects_stale_cross_target_duplicates_and_low_contrast(self):
        valid = [Sample(i, 40, 7, 10, .8) for i in range(3)]
        self.assertAlmostEqual(fuse(valid, 55, 40, 7).error, 10)
        for bad in (Sample(2, 0, 7, 10, .8), Sample(2, 40, 8, 10, .8),
                    Sample(2, 40, 7, 10, .1), Sample(2, 40, 7, float("nan"), .9), valid[0]):
            self.assertIsNone(fuse(valid[:2]+[bad], 55, 40, 7))
        for now in (39, 121):
            self.assertIsNone(fuse(valid, now, 40, 7))

    def test_consensus_and_history(self):
        samples = [Sample(i, 40, 1, x, .8) for i, x in enumerate((-80, 9, 10, 11, 99))]
        current = fuse(samples, 64, 40, 1)
        self.assertAlmostEqual(current.error, 10)
        self.assertIsNone(fuse(samples[::2], 64, 40, 1))
        self.assertAlmostEqual(forecast(Estimate(0, 1, 2), current, 64, 16), 18)
        self.assertAlmostEqual(forecast(Estimate(0, 2, 2), current, 64, 16), 10)
        self.assertAlmostEqual(forecast(Estimate(0, 1, 100), current, 64, 16), -2)
        self.assertAlmostEqual(forecast(None, current, 64, 16), 10)
        self.assertIsNone(forecast(current, None, 104, 16))
        self.assertIsNone(forecast(None, current, 121, 16))

    def test_synthetic_controls(self):
        results = trial()["scenes"]
        self.assertEqual(results["invalid"]["fusion"]["fallback"], 240)
        self.assertIsNone(results["invalid"]["projection"]["mae"])
        self.assertGreater(results["weak"]["fusion"]["fallback"], 100)
        for key in ("motion", "outliers", "turns"):
            row = results[key]
            self.assertGreater(row["projection"]["paired"], 220)
            self.assertLess(row["projection"]["paired_mae"], row["center"]["paired_mae"])
