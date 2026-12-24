# SPDX-License-Identifier: GPL-2.0-only
"""The embedded bitmaps must be exactly what tools/gen_artwork.py draws."""

import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import gen_artwork as art  # noqa: E402


class ArtworkTest(unittest.TestCase):
    def test_tables_match_drawings(self):
        for name, file, text in art.tables():
            source = (art.SOURCE / file).read_text(encoding="utf-8")
            self.assertRegex(source, rf"\b{name}(\[[^\]]*\])+ = " + re.escape(text) + ";")

    def test_drive_code_decodes(self):
        def decode(code):
            out, i = [], 0
            while i < len(code):
                b, i = code[i], i + 1
                if b < 0x40:
                    out += [0] * (b + 1)
                elif b < 0x80:
                    out += [15] * (b - 0x3F)
                elif b < 0xC0:
                    for _ in range(b - 0x7E):
                        out.append(out[-36] if len(out) >= 36 else 0)
                elif b < 0xD0:
                    out.append(b - 0xC0)
                else:
                    pairs = code[i:i + b - 0xCF]
                    out += [v for p in pairs for v in (p >> 4, p & 15)]
                    i += len(pairs)
            return out
        streams = art.drive_streams()
        for icon, (parent, code) in zip(art.drive_icons(), streams):
            data = decode(code)
            if parent != 255:
                self.assertEqual(streams[parent][0], 255)
                data = [a ^ b for a, b in zip(data, decode(streams[parent][1]), strict=True)]
            self.assertEqual(data, [v for row in icon for v in row])

    def test_film_label_can_be_recognised(self):
        # osd_stamp_fsim_pro_badge finds its own label by these solid points.
        label = art.film_shell()[0]
        for x, y in [(18, 6)] + [(x, y) for x in (6, 16, 26) for y in (5, 41)]:
            self.assertEqual(label[y][x], 15, (x, y))
        # The letters are cut out of solid white, inside the area the code reads.
        for image in art.film_rec_letters():
            for y, row in enumerate(image):
                for x, value in enumerate(row):
                    if value:
                        self.assertEqual(label[y + 10][x + 5], 15, (x, y))


if __name__ == "__main__":
    unittest.main()
