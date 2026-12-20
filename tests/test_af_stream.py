# SPDX-License-Identifier: GPL-3.0-only
import random
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib
from pathlib import Path

from tools.bench_subject_cnn import Detector, SOURCE
from tools.run_af_stream import SOURCES


@unittest.skipUnless(shutil.which("clang"), "requires host Clang")
class Stream(unittest.TestCase):
    def test_stream_and_worker(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "stream"
            subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-DGFX_SUBJECT_SPECIALIST_BENCH", "-DGFX_SUBJECT_PACKED_BENCH",
                            "-I", SOURCE.parent, SOURCE, SOURCE.with_name("pro_af_worker.c"),
                            *(SOURCE.parent / x for x in SOURCES),
                            Path(__file__).with_suffix(".c"), "-o", binary], check=True)
            subprocess.run([binary], check=True)

    def test_cached_kernel_matches_scalar(self):
        rng = random.Random(697)
        blob = bytearray(14960)
        struct.pack_into("<4sIIIHH4B6BbBI", blob, 0, b"GSCS", 1, len(blob), 0,
                         96, 96, 6, 6, 1, 5, 8, 16, 32, 48, 64, 64, 24, 45, 3)
        base = 64+11248
        blob[64:base] = rng.randbytes(11248)
        for c in range(405):
            struct.pack_into("<i", blob, base+4*(405+c), 1 << 30)
            blob[base+405*8+c] = 7
        struct.pack_into("<I", blob, 12, zlib.crc32(blob[16:]))
        plain, packed = (Detector(bytes(blob), "bird", packed=flag) for flag in (False, True))
        for _ in range(4):
            image = rng.randbytes(96*96)
            self.assertEqual(plain.run(image), packed.run(image))
            self.assertEqual(bytes(plain.arena), bytes(packed.arena))


class Timing(unittest.TestCase):
    def test_handoff_and_dropout(self):
        from tools.af_timing import FIELDS, summarize
        rows = [dict(zip(FIELDS, v)) for v in (
            (0, 500, 600, 1000, 70000, 80000),
            (40000, 40500, "", "", "", ""),
            (120000, 120500, 120600, 121000, 199999, 200001),
            (240000, 240500, 240600, "", "", ""))]
        stats = summarize(rows)
        self.assertEqual(stats["over_80ms"], 1)
        self.assertEqual(stats["incomplete"], 1)
        self.assertEqual(stats["under_120ms_spacing"], 0)
        self.assertEqual(stats["microseconds"]["inference"]["p50"], 69000)
        self.assertEqual(stats["microseconds"]["source_age"]["p95"], 80001)
        with self.assertRaises(ValueError):
            summarize(rows[::-1])
        with self.assertRaises(ValueError):
            summarize([dict(rows[0], finish_us="")])
