# SPDX-License-Identifier: GPL-3.0-only
"""Offline checks without a photo dataset, firmware or trained weights."""
from pathlib import Path
import shutil
import struct
import tempfile
import unittest
import zlib

from tools.bench_subject_cnn import CLASSES, DETECTION, Detector, labels, mode_boxes, score, voc_labels, voc_pairs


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

    @unittest.skipUnless(shutil.which("clang"), "host Clang unavailable")
    def test_compact_subject_mode(self):
        # Single-class head. There is no class score between objectness and dx.
        blob = bytearray(14960)
        struct.pack_into("<4sIIIHH4B6BbBI", blob, 0, b"GSCS", 1, len(blob), 0,
                         96, 96, 6, 6, 1, 5, 8, 16, 32, 48, 64, 64, 24, 45, 3)
        biases = 64 + 11248
        for channel, bias in [(400, 64), (401, 32)]:
            struct.pack_into("<i", blob, biases + 4 * channel, bias)
            struct.pack_into("<i", blob, biases + 4 * (405 + channel), 1 << 30)
        struct.pack_into("<I", blob, 12, zlib.crc32(blob[16:]))
        for mode in (None, "animal", "vehicle"):
            with self.assertRaisesRegex(ValueError, "matching subject mode"):
                Detector(bytes(blob), mode)
        detector = Detector(bytes(blob), "bird")
        self.assertEqual(detector.arena_bytes, 27648)
        raw = detector.run(bytes(96 * 96))
        self.assertEqual(DETECTION.unpack_from(raw), (0, 0, 22, 20, 625, 0, 0))
        self.assertEqual(len(raw), 8 * DETECTION.size)
        with self.assertRaisesRegex(ValueError, "loader returned -5"):
            Detector(bytes(blob[:-1]) + b"\x01", "bird")

    def test_subject_mode_scoring(self):
        # A train and a car are both vehicle targets. A bird is a distractor.
        truth = [(5, (10, 10, 8, 8)), (2, (50, 40, 6, 6)), (1, (5, 5, 8, 8))]
        raw = DETECTION.pack(10, 10, 8, 8, 700, 5, 0)
        boxes, selected = mode_boxes(raw, truth, "vehicle")
        self.assertEqual(selected, [(0, truth[0][1]), (0, truth[1][1])])
        self.assertEqual(DETECTION.unpack(boxes)[5], 0)
        self.assertEqual(mode_boxes(b"", truth, "animal"), (b"", []))

    def test_label_mapping(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "labels.txt"
            path.write_text("14 0.5 0.25 0.25 0.5\n0 0.1 0.2 0.1 0.1\n15 0.5 0.5 1 1\n")
            self.assertEqual(labels(path), [(1, (36, 0, 24, 48)), (0, (0, 0, 96, 96))])

    def test_voc_inclusive_coordinates_and_class_mapping(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "sample.xml"
            path.write_text("""<annotation><size><width>192</width><height>48</height></size>
                <object><name>person</name></object>
                <object><name>dog</name><difficult>1</difficult><bndbox>
                <xmin>1</xmin><ymin>1</ymin><xmax>192</xmax><ymax>48</ymax></bndbox></object>
                <object><name>motorbike</name><bndbox>
                <xmin>97</xmin><ymin>25</ymin><xmax>98</xmax><ymax>25</ymax></bndbox></object>
                </annotation>""")
            self.assertEqual(voc_labels(path), [(0, (0, 0, 96, 96)), (3, (48, 48, 1, 2))])
            path.write_text(path.read_text().replace("<xmin>1", "<xmin>0"))
            with self.assertRaises(ValueError):
                voc_labels(path)

    def test_voc_rejects_repeated_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            split = Path(tmp) / "ImageSets/Main/val.txt"
            split.parent.mkdir(parents=True)
            split.write_text("001234\n" * 2510)
            with self.assertRaises(ValueError):
                voc_pairs(Path(tmp))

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
