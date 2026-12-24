# SPDX-License-Identifier: GPL-2.0-only
"""The build must stop when a film look or log profile changes."""
import shutil
import tempfile
import unittest
from pathlib import Path

from packer import look_guard as g

SRC = Path(__file__).resolve().parents[1] / "payload/src"


class LookGuard(unittest.TestCase):
    def test_looks_are_original(self):
        self.assertEqual(g.check(SRC), 15)

    def test_every_change_stops_the_build(self):
        with tempfile.TemporaryDirectory() as d:
            for name, old, new in ((g.NATURAL, "1016,", "1425,"), (g.NATURAL, "604u", "605u"), (g.NATURAL, "440u", "441u"),
                                   (g.NATURAL, "216u", "217u"), (g.LOG, "4095.0f", "4094.0f"), (g.FILM, "pro_hwlut_build_reala_ace(uint16_t *dst_4096x4) {", "pro_hwlut_build_reala_ace(uint16_t *dst_4096x4) { return;")):
                for n in (g.NATURAL, g.LOG, g.FILM):
                    shutil.copyfile(SRC / n, Path(d) / n)
                text = (Path(d) / name).read_text(encoding="utf-8")
                self.assertIn(old, text)
                (Path(d) / name).write_text(text.replace(old, new, 1), encoding="utf-8")
                with self.assertRaises(ValueError, msg=(name, old)):
                    g.check(Path(d))

    def test_comments_do_not_count(self):
        with tempfile.TemporaryDirectory() as d:
            for n in (g.NATURAL, g.LOG, g.FILM):
                (Path(d) / n).write_text("/* licence */\n" + (SRC / n).read_text(encoding="utf-8"), encoding="utf-8")
            self.assertEqual(g.check(Path(d)), 15)


if __name__ == "__main__":
    unittest.main()
