# SPDX-License-Identifier: GPL-3.0-only
"""Exercise benchmark identity selection with tiny, generated DAVIS archives."""
import importlib.util
import io
import unittest
from zipfile import ZipFile

from tools.replay_af_follow import SEQUENCES, TARGETS, TARGET_IDS, frames


class TargetManifestTests(unittest.TestCase):
    def test_all_clips_have_one_selection(self):
        self.assertEqual(tuple(TARGETS["bird"]), SEQUENCES)
        self.assertEqual(set(TARGETS), {"bird", "animal", "vehicle"})
        self.assertEqual(len(TARGET_IDS), sum(map(len, TARGETS.values())))
        self.assertEqual(TARGETS["vehicle"]["classic-car"], (3,))
        self.assertEqual(TARGETS["vehicle"]["train"], (1, 2, 3, 4))
        for name, ids in TARGET_IDS.items():
            if name not in ("classic-car", "train"):
                self.assertEqual(ids, (1,), name)


@unittest.skipUnless(all(importlib.util.find_spec(k) for k in ("numpy", "PIL")),
                     "requires NumPy and Pillow")
class TargetReplayTests(unittest.TestCase):
    def decode(self, name, *masks, color=False):
        from PIL import Image
        archive = io.BytesIO()
        with ZipFile(archive, "w") as z:
            for index, points in enumerate(masks):
                mask = Image.new("L", (8, 8))
                for x, y, identity in points:
                    mask.putpixel((x, y), identity)
                for root, source, suffix in (("Annotations", mask, "png"),
                                             ("JPEGImages", Image.new("RGB", mask.size), "jpg")):
                    buf = io.BytesIO()
                    source.save(buf, format="PNG" if suffix == "png" else "JPEG")
                    z.writestr(f"DAVIS/{root}/480p/{name}/{index:05}.{suffix}", buf.getvalue())
        with ZipFile(archive) as z:
            return list(frames(z, name, color=color))

    def test_car_excludes_drivers_and_preserves_color_api(self):
        row, = self.decode("classic-car", [(0, 0, 1), (1, 1, 2), (2, 3, 3), (5, 6, 3)],
                           color=True)
        self.assertEqual(row[0], (2048, 2560, 2048, 2048, 1000))
        self.assertEqual(row[1].shape, (8, 8))
        self.assertEqual(row[2].mode, "RGB")

    def test_train_encloses_all_four_parts_only(self):
        row, = self.decode("train", [(1, 3, 1), (5, 4, 2), (3, 2, 3), (4, 7, 4), (7, 0, 5)])
        self.assertEqual(row[0], (1792, 2560, 2560, 3072, 1000))

    def test_crossing_stays_with_original_dog(self):
        first, second = self.decode("dogs-jump", [(1, 3, 1), (6, 3, 2)],
                                    [(6, 3, 1), (1, 3, 2)])
        self.assertEqual(first[0][0], 768)
        self.assertEqual(second[0][0], 3328)

    def test_center_on_mask_distinguishes_background_and_other_identity(self):
        import numpy as np
        from tools.replay_af_students import center_counts
        from tools.run_af_stream import Display
        mask = np.array([[1, 0], [3, 4]], dtype="uint8")
        events = []
        for visible, x, y in [(1, 0, 0), (1, 4095, 0), (1, 0, 4095),
                              (1, 4095, 4095), (0, 0, 0)]:
            marker = Display()
            marker[4], marker[8], marker[9] = visible, x, y
            events.append((b"", bytes(marker)))
        self.assertEqual(center_counts([mask]*5, (3, 4), events),
                         {"target": 2, "other": 1, "background": 1})
        with self.assertRaisesRegex(ValueError, "Missing frame"):
            center_counts([mask], (1,), events)

    def test_no_fallback_to_an_unrelated_object(self):
        with self.assertRaisesRegex(ValueError, "Missing target"):
            self.decode("classic-car", [(1, 1, 1)])
        with self.assertRaisesRegex(ValueError, "No audited DAVIS target"):
            self.decode("unknown", [(1, 1, 1)])
