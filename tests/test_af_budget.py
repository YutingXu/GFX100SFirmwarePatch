# SPDX-License-Identifier: GPL-3.0-only
"""Budget arithmetic, synthetic fixtures and physical trace accounting."""
import io
import json
import unittest

from tools.af_budget import plan, REPORT, summarize, VARIANTS
from tools.bench_af_budget import dense_fixture, subject_fixture
from tools.bench_af_pointwise import aggregate, student_shapes

COUNTS = json.loads(REPORT.read_text())
HEADER = "request_us,start_us,end_us,usable_us\n"


class BudgetTests(unittest.TestCase):
    def test_shapes_match_report(self):
        for key, width, size in [("eye", 0, 92688), ("motion8", 8, 4736), ("motion16", 16, 17472)]:
            image, params, macs = dense_fixture(width)
            self.assertEqual(len(params), size, key)
            self.assertEqual(len(image), 256*144*3 if width else 80*80*3)
            self.assertEqual(macs, COUNTS[key]["macs"])
        for key, size in [("gscs", 14960), ("gsc1", 49316)]:
            image, blob, macs = subject_fixture(key == "gscs")
            self.assertEqual(len(blob), size)
            self.assertEqual(macs, COUNTS[key]["macs"])

    def test_instruction_variants(self):
        for key, variant in VARIANTS.items():
            row = COUNTS[key]
            self.assertEqual(row["scalar"]["smlad"], 0)
            self.assertGreater(row[variant]["smlad"], 0)
            self.assertLess(row[variant]["instructions"], row["scalar"]["instructions"])

    def test_odd_heads_cost_padded_work(self):
        pairs, packed, macs = aggregate([(96, 33, 340)])
        self.assertEqual((pairs[96], packed[96], macs), (340*17, 340*18, 340*33*96))
        for name, count in [("bird", 61414272), ("animal", 61675392), ("vehicle", 61512192)]:
            self.assertEqual(student_shapes(name)[2], count)

    def test_default(self):
        p = plan(COUNTS)
        self.assertEqual(p["instructions"], 18000000)
        self.assertEqual(p["ideal_dual_mac_slots"], 48000000)
        costs = p["costs"]
        self.assertEqual(costs["motion8"]["whole_calls"], 1)
        self.assertEqual(costs["eye"]["whole_calls"], 0)
        self.assertAlmostEqual(costs["motion8+eye"]["kernel_ms"],
                               costs["motion8"]["kernel_ms"]+costs["eye"]["kernel_ms"])
        self.assertAlmostEqual(costs["motion8+eye"]["delivery_ms"], 135.98657)

    def test_cadence_vs_deadline(self):
        self.assertEqual(plan(COUNTS, period=40)["instructions"], 6000000)
        self.assertEqual(plan(COUNTS, period=240)["instructions"], 18000000)
        self.assertEqual(plan(COUNTS, share=1)["instructions"], 36000000)
        self.assertEqual(plan(COUNTS, issue=0.01)["costs"]["motion8"]["whole_calls"], 0)

    def test_invalid_assumptions(self):
        for inputs in (dict(share=0), dict(share=1.1), dict(ipc=float("nan")), dict(period=20),
                       dict(reserve=80), dict(reserve=-1), dict(mhz=-5), dict(issue=0)):
            with self.assertRaises(ValueError):
                plan(COUNTS, **inputs)

    def test_late_and_dropped(self):
        data = "0,100,70000,80000\n120000,120500,180000,200001\n240000,250000,,\n"
        result = summarize(io.StringIO(HEADER+data), 80)
        self.assertEqual((result["tickets"], result["late"], result["dropped"]), (3, 1, 1))
        self.assertAlmostEqual(result["on_time_fraction"], 1/3)
        self.assertEqual(result["delivery_ms"]["p95"], 80.001)
        self.assertEqual(result["queue_ms"]["p50"], 0.1)
        self.assertEqual(result["kernel_ms"]["p99"], 69.9)
        self.assertEqual(result["handoff_ms"]["p100"], 20.001)
        self.assertNotIn("delivery_ms", summarize(io.StringIO(HEADER+"0,,,\n"), 80))

    def test_invalid_trace(self):
        for data in ("", "0,2,1,3", "0,,4,5", "-1,,,", "0,1,2", "1,,,\n1,,,", ",,,"):
            with self.assertRaises(ValueError):
                summarize(io.StringIO(HEADER+data), 80)
