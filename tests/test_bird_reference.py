# SPDX-License-Identifier: GPL-3.0-only
"""Host-only reference metrics with no model or dataset dependencies."""
import shutil
import unittest

from tools.bird_reference import metrics, replay
from tools.replay_af_follow import controller


class BirdReference(unittest.TestCase):
    def test_duplicates_and_edges(self):
        boxes = [(1, 1, side, side) for side in (2, 4, 8, 16, 32)]
        report = metrics([(boxes, [(900, boxes[0]), (800, boxes[0]), (700, boxes[4])]),
                          ([], [(700, boxes[2])])])
        self.assertEqual(report["targets"], [1]*5)
        self.assertEqual(report["hits"], [1, 0, 0, 0, 1])
        self.assertEqual(report["matched"], 2)
        self.assertEqual(report["other"], 2)
        self.assertEqual(report["top_center"], 1)
        self.assertEqual(report["triggered"], 2)

    @unittest.skipUnless(shutil.which("clang"), "requires Clang")
    def test_skipped_frames_do_not_confirm_or_drive(self):
        box = (24, 24, 12, 12)
        rows = [([box], [(800, box)])]*8 + [([box], [])]*4
        result = replay(controller(), rows, 4)
        self.assertEqual(result["calls"], 3)
        self.assertEqual(result["locked_match"], 1)
        self.assertEqual(result["held_match"], 3)
        # A phantom detection at the first label must never be assumed.
        self.assertEqual(replay(controller(), [([box], [])]*5)["locked_match"], 0)
