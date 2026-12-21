# SPDX-License-Identifier: GPL-3.0-only
"""Dataset and threshold tests without external weights or training dependencies."""
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools.bird_trial import cub_rows, operating_point, training_rows


class BirdTrial(unittest.TestCase):
    def test_threshold_includes_all_ties(self):
        self.assertEqual(operating_point([5]*95 + [17]*3 + [35]*2), 18)
        self.assertEqual(operating_point([0]*96 + [10]*4), 1)
        with self.assertRaises(ValueError):
            operating_point([])
        with self.assertRaises(ValueError):
            operating_point([127]*50)

    def test_cub_uses_official_split_and_xywh(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "images.txt").write_text("1 a.jpg\n2 b.jpg\n")
            (root / "train_test_split.txt").write_text("1 1\n2 0\n")
            (root / "bounding_boxes.txt").write_text("1 0 0 200 100\n2 100 25 200 50\n")
            with patch("tools.bird_trial.read_frame", return_value=(b"x", 200, 100)):
                self.assertEqual(list(cub_rows(root, True)), [(b"x", [(0, 0, 96, 96)])])
                self.assertEqual(list(cub_rows(root, False)), [(b"x", [(48, 24, 48, 48)])])

    def test_dedup_before_oversampling(self):
        box = [(1, 2, 3, 4)]
        rows = training_rows([(b"a", box), (b"b", [])], [(b"a", box), (b"c", [])],
                             [(b"d", box)], {hashlib.sha256(b"b").digest()})
        self.assertEqual([r[0] for r in rows], [b"a", b"c", b"d"] + [b"a"]*9)
        self.assertEqual(rows[1][1], [])


class CocoBirds(unittest.TestCase):
    def test_exclude_crowds_and_pilot_ids(self):
        import json
        from tools.bird_coco import selections
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "annotations").mkdir()
            photos = root / "images/train2017"
            photos.mkdir(parents=True)
            for index in range(128):
                (photos / f"{index:012d}.jpg").touch()
            records = [dict(image_id=key, category_id=cls, bbox=[2, 4, 6, 8], iscrowd=crowd)
                       for key, cls, crowd in [(10, 16, 0), (130, 16, 0), (130, 16, 1),
                                               (131, 17, 0), (132, 16, 0)]]
            path = root / "annotations/instances_train2017.json"
            path.write_text(json.dumps(dict(annotations=records)))
            self.assertEqual(selections(root, root, "train"),
                             [(root / "train2017/000000000132.jpg", [[2, 4, 6, 8]])])
