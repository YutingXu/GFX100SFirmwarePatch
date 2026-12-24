# SPDX-License-Identifier: GPL-2.0-only
"""The build must stop when a conversion's look is not compiled from the guarded, unchanged file."""
import shutil
import tempfile
import unittest
from pathlib import Path

from packer import look_copies as c

SRC = Path(__file__).resolve().parents[1] / "payload/src"


class LookCopies(unittest.TestCase):
    def test_copies(self):
        self.assertEqual(c.check(SRC), c.FILE)

    def test_every_change_stops_the_build(self):
        std = "pro_natcolor_convert_std.c"
        with tempfile.TemporaryDirectory() as d:
            for name, change in ((c.LOOK, lambda t: t + "\n"), (c.LOOK, lambda t: t.replace("604u", "605u", 1)),
                                 (std, lambda t: t + "#define X 1\n"), (std, lambda t: t.replace('_isp.c"', '_other.c"')),
                                 (std, lambda t: t.replace("PRO_NATCOLOR_STD", "PRO_NATCOLOR_REPRO"))):
                for n in (c.LOOK, *c.COPIES):
                    shutil.copyfile(SRC / n, Path(d) / n)
                old = (Path(d) / name).read_text(encoding="utf-8")
                self.assertNotEqual(change(old), old)
                (Path(d) / name).write_text(change(old), encoding="utf-8")
                with self.assertRaises(ValueError):
                    c.check(Path(d))


if __name__ == "__main__":
    unittest.main()
