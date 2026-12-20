# SPDX-License-Identifier: GPL-3.0-only
import csv
from pathlib import Path
import tempfile
import unittest

from tools.af_lens_profile import COLUMNS, WINDOW, learn, process
from tools.af_native_213 import audit


def moves(run="a", lens="sample", lens_fw="1.00", body_fw="2.13", count=28):
    rows = []
    start, previous = 1000, None
    for i in range(count):
        sign = 1 if i % 4 < 2 else -1
        onset = 7000 if previous and previous != sign else 3000
        request = 100000*i + 5000
        end = start + 20*sign
        row = [run, i, i, "fixture", lens, 2000, 23, "up", 4, request-5000, request,
               request+500, request+20000, request+onset+12000, start, end, end, "complete",
               body_fw, lens_fw, request+onset, request+onset+10000]
        rows.append(dict(zip(COLUMNS, map(str, row))))
        start, previous = end, sign
    return rows


class NativeAF(unittest.TestCase):
    def test_reject_unknown_image(self):
        with self.assertRaisesRegex(ValueError, "2.13"):
            audit(Path(__file__))

    def test_matched_reversals_and_past_only(self):
        rows = moves()
        rows[-1]["settled_us"] = str(int(rows[-1]["settled_us"]) + 9000)
        _, report = learn(rows)
        self.assertEqual(len(report["profiles"]), 4)
        self.assertEqual(report["skipped"], dict(unknown_direction_history=1, warmup=20))
        for profile in report["profiles"]:
            self.assertEqual(profile["units_per_ms"], 2)
            self.assertEqual(profile["settle_after_arrival_us"], 2000)
            if profile["reversed"]:
                self.assertEqual(profile["extra_reversal_onset_us"], 4000)
        self.assertEqual(len(report["forecasts"]), 7)
        last = report["forecasts"][-1]
        self.assertEqual(last["source_to_settled_us"], 20000)
        self.assertEqual(last["error_us"], -9000)
        self.assertEqual(last["fixed_error_us"], 11000)

    def test_cache_separation_window_replay_and_conflicts(self):
        cache, _ = learn(moves(count=160))
        self.assertEqual({len(v) for v in cache["groups"].values()}, {WINDOW})
        for changed in (dict(lens_fw="1.01"), dict(lens="other"), dict(body_fw="2.10")):
            _, report = learn(moves(run="b", count=5, **changed), cache)
            self.assertFalse(report["forecasts"])
        _, report = learn(moves(run="b", count=5), cache)
        self.assertEqual(len(report["forecasts"]), 4)
        same, report = learn(moves(count=160), cache)
        self.assertEqual(same, cache)
        self.assertEqual(report["skipped"], dict(already_imported=160))
        with self.assertRaises(ValueError):
            learn(moves(), cache)

    def test_incomplete_or_uncertain_movements_reset_direction(self):
        for field, value in (("status", "cancelled"), ("status", "incomplete"), ("motion_us", ""),
                             ("settled_us", ""), ("arrival_us", ""), ("measured_pos", "0")):
            rows = moves(count=3)
            rows[1][field] = value
            _, report = learn(rows)
            self.assertEqual(report["profiles"], [])

    def test_reject_conflicting_evidence(self):
        for field, value in (("arrival_us", "1"), ("motion_us", "1"), ("lens_fw", ""),
                             ("body_fw", "2.12"), ("lens", "unknown"), ("settled_us", "300000")):
            rows = moves(count=3)
            rows[1][field] = value
            with self.assertRaises(ValueError):
                learn(rows)

    def test_horizon_includes_age_and_declines_long_moves(self):
        rows = moves()
        rows[-1]["source_us"] = str(int(rows[-1]["request_us"]) - 70000)
        _, report = learn(rows)
        self.assertEqual(report["skipped"]["outside_horizon"], 1)
        self.assertEqual(len(report["forecasts"]), 6)

    def test_cache_on_disk(self):
        with tempfile.TemporaryDirectory() as root:
            src, dst = Path(root)/"data.csv", Path(root)/"profile.json"
            with src.open("w", newline="") as out:
                writer = csv.DictWriter(out, COLUMNS)
                writer.writeheader()
                writer.writerows(moves())
            process(src, dst)
            raw = dst.read_bytes()
            self.assertEqual(process(src, dst)["forecasts"], [])
            with self.assertRaises(ValueError):
                process(src, src)
            src.write_text(src.read_text().replace("2.13", "2.12"))
            with self.assertRaises(ValueError):
                process(src, dst)
            self.assertEqual(dst.read_bytes(), raw)
