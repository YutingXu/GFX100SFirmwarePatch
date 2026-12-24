# SPDX-License-Identifier: GPL-2.0-only
"""The verdict of tools/movie_raw.py on small made-up clips. No picture is unpacked."""
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).resolve().parents[1] / "tools" / "movie_raw.py"
HEAD = 8 + 4 + 8        # ftyp with a brand, then the head of mdat


def box(kind, body):
    return struct.pack(">I4s", 8 + len(body), kind) + body


def table(kind, *values):
    return box(kind, struct.pack(f">{len(values) + 1}I", 0, *values))


def frame(number, size, w=2304, h=1296, x=792, y=456, budget=2304):
    head = struct.pack("<I6H3Ii I2H".replace(" ", ""), 0x57524647, 1, 64, w, h, x, y, size, number, number + 1, 0, 4000, budget, 0)
    strip = b"IS" + bytes(3) + struct.pack(">H", h) + bytes(2) + struct.pack(">H", w)      # as a still RAF has it
    return head.ljust(64, b"\0") + strip.ljust(size, b"\x55")[:size]


def clip(sizes, closed=True, **shape):
    media, places = b"", []
    for i, size in enumerate(sizes):
        places.append(HEAD + len(media))
        media += frame(i, size, **shape)
    data = box(b"ftyp", b"qt  ") + box(b"mdat", media)
    if closed:
        n = len(sizes)
        entry = box(b"gfrw", bytes(78))
        stbl = (box(b"stsd", struct.pack(">2I", 0, 1) + entry) + table(b"stts", 1, n, 1001) + table(b"stsc", 1, 1, 1, 1)
                + table(b"stsz", 0, n, *(64 + s for s in sizes)) + table(b"stco", n, *places))
        mdia = box(b"mdia", table(b"mdhd", 0, 0, 24000, 1001 * n, 0) + box(b"minf", box(b"stbl", stbl)))
        data += box(b"moov", box(b"trak", mdia))
    return data


class Verdict(unittest.TestCase):
    def run_tool(self, data):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "clip.mov"
            path.write_bytes(data)
            p = subprocess.run([sys.executable, str(TOOL), str(path), "--info"], capture_output=True, text=True)
        return p.returncode, json.loads(p.stdout) if p.stdout else p.stderr

    def test_complete(self):
        code, report = self.run_tool(clip([960, 1920, 960]))
        self.assertEqual((code, report["verdict"], report["frames"], report["without_picture"]), (0, "COMPLETE", 3, []))
        self.assertAlmostEqual(report["rate"], 24000 / 1001)

    def test_true_size_of_raw_4k(self):
        """3840 x 2166 at (24, 20), and a slow card's budgets."""
        code, report = self.run_tool(clip([960, 1920], w=3840, h=2166, x=24, y=20, budget=1152))
        self.assertEqual((code, report["size"], report["budgets"], report["found_by"]), (0, [3840, 2166], [1152], "index"))
        code, report = self.run_tool(clip([960, 1920], closed=False, w=3840, h=2166, x=24, y=20, budget=1824))
        self.assertEqual((code, report["size"], report["found_by"]), (4, [3840, 2166], "search"))

    def test_frame_without_picture(self):
        code, report = self.run_tool(clip([960, 0, 960]))
        self.assertEqual((code, report["verdict"], report["without_picture"]), (3, "INCOMPLETE", [1]))

    def test_never_closed(self):
        code, report = self.run_tool(clip([960, 960, 960], closed=False)[:-100])
        self.assertEqual((code, report["verdict"], report["frames"]), (4, "BROKEN", 2))

    def test_other_file(self):
        code, text = self.run_tool(box(b"ftyp", b"qt  ") + box(b"mdat", bytes(4096)))
        self.assertEqual(code, 1)
        self.assertIn("No RAW frames", text)


if __name__ == "__main__":
    unittest.main()
