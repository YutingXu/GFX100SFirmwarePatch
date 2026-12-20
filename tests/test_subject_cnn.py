# SPDX-License-Identifier: GPL-3.0-only
"""Offline checks without a photo dataset, firmware or trained weights."""
from pathlib import Path
import shutil
import struct
import tempfile
import unittest
import zlib

from tools.bench_subject_cnn import CLASSES, DETECTION, Detector, labels, score


def constant_head():
    blob = bytearray(49316)
    struct.pack_into("<4sIIIHH4B6BbB", blob, 0, b"GSC1", 1, len(blob), 0,
                     96, 96, 6, 6, 6, 11, 16, 32, 64, 96, 128, 128, 24, 45)
    # Zero weights. Final biases and Q31 multipliers produce obj=32, bird=16.
    biases = 64 + 41952
    for channel, bias in [(800, 64), (802, 32)]:
        struct.pack_into("<i", blob, biases + 4 * channel, bias)
        struct.pack_into("<i", blob, biases + 4 * (811 + channel), 1 << 30)
    struct.pack_into("<I", blob, 12, zlib.crc32(blob[16:]))
    return bytes(blob)


class SubjectCNN(unittest.TestCase):
    @unittest.skipUnless(shutil.which("clang"), "host Clang unavailable")
    def test_loader_and_detection(self):
        blob = constant_head()
        with self.assertRaisesRegex(ValueError, "loader returned -5"):
            Detector(blob[:-1] + b"\x01")
        detector = Detector(blob)
        with self.assertRaises(ValueError):
            detector.run(b"")
        raw = detector.run(bytes(96 * 96))
        self.assertEqual(len(raw), 8 * DETECTION.size)
        self.assertEqual(DETECTION.unpack_from(raw), (0, 0, 20, 20, 593, 1, 0))
        detector.ctx.threshold = 33
        self.assertEqual(detector.run(bytes(96 * 96)), b"")

    def test_label_mapping(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "labels.txt"
            path.write_text("14 0.5 0.25 0.25 0.5\n0 0.1 0.2 0.1 0.1\n15 0.5 0.5 1 1\n")
            self.assertEqual(labels(path), [(1, (36, 0, 24, 48)), (0, (0, 0, 96, 96))])

    def test_class_overlap_and_duplicate_boxes(self):
        counts = [dict(tp=0, fp=0, fn=0) for _ in CLASSES]
        truth = [(1, (0, 0, 20, 20)), (2, (40, 40, 20, 20))]
        raw = (DETECTION.pack(0, 0, 20, 10, 800, 1, 0) +  # exactly 0.5 IoU
               DETECTION.pack(0, 0, 20, 20, 700, 1, 0) +  # duplicate
               DETECTION.pack(40, 40, 20, 20, 900, 0, 0) +  # wrong class
               DETECTION.pack(40, 40, 20, 9, 900, 2, 0))  # low overlap
        score(raw, truth, counts)
        self.assertEqual(counts[0], dict(tp=0, fp=1, fn=0))
        self.assertEqual(counts[1], dict(tp=1, fp=1, fn=0))
        self.assertEqual(counts[2], dict(tp=0, fp=1, fn=1))
