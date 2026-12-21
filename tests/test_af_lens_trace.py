# SPDX-License-Identifier: GPL-3.0-only
import unittest
from tools.af_lens_trace import FIELDS, summarize


class LensTrace(unittest.TestCase):
    def setUp(self):
        self.first = dict(zip(FIELDS, "a 1 7 bird gf50 2000 23 up 4 30 40 45 90 103 5 8 9 complete".split()))
        self.back = dict(self.first, request="2", source_us="120", request_us="130", busy_us="140",
                         ready_us="170", settled_us="", start_pos="9", goal_pos="5", measured_pos="4")

    def test_separate_optical_evidence_and_direction(self):
        report = summarize([self.first, self.back])
        a, b = report["groups"]
        self.assertIsNone(a["reversed"])
        self.assertTrue(b["reversed"])
        self.assertEqual(a["measurements"]["optical_minus_ready_us"]["median"], 13)
        self.assertEqual(b["measurements"]["signed_endpoint_error"]["median"], 1)
        self.assertNotIn("optical_us", b["measurements"])
        self.assertEqual(report["unavailable"], {"optical": 1})

    def test_cancellation_and_invalid_records(self):
        cancelled = dict(self.first, status="cancelled")
        self.assertIsNone(summarize([cancelled, self.back])["groups"][0]["reversed"])
        for rows in ([], [self.first]*2, [dict(self.first, measured_pos="")],
                     [dict(self.first, temperature_c="nan")], [dict(self.back, settled_us="2")],
                     [self.first, dict(self.back, request_us="80", source_us="70")]):
            with self.assertRaises(ValueError):
                summarize(rows)
