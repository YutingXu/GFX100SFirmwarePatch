# SPDX-License-Identifier: GPL-3.0-only
"""Evaluate a local GSC1 or GSCS blob with the firmware C kernel on COCO128 or VOC2007 validation."""
import argparse
import ctypes as ct
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET

SOURCE = Path(__file__).resolve().parents[1] / "payload/src/pro_subject_cnn.c"
CLASSES = ("animal", "bird", "car", "motorcycle", "airplane", "train")
COCO_TO_GSC = {**dict.fromkeys(range(15, 24), 0), 14: 1, 2: 2, 3: 3, 4: 4, 6: 5}
VOC_TO_GSC = {**dict.fromkeys(("cat", "cow", "dog", "horse", "sheep"), 0),
              "bird": 1, "car": 2, "motorbike": 3, "aeroplane": 4, "train": 5}
# Native menu mode and corresponding GSC1 classes. GSCS has one local class.
MODES = {"bird": (3, (1,)), "animal": (4, (0,)), "vehicle": (5, (2, 3, 4, 5))}
DETECTION = struct.Struct("<5HBB")


class Context(ct.Structure):
    _fields_ = [("model", ct.c_void_p), ("size", ct.c_uint32), ("frames", ct.c_uint32),
                ("count", ct.c_uint32), ("mask", ct.c_uint8), ("threshold", ct.c_int8),
                ("nms", ct.c_uint8), ("reserved", ct.c_uint8)]


class PackedContext(Context):
    _fields_ = [("packed", ct.c_uint32 * (11248//2))]


class Detector:
    def __init__(self, blob, mode=None, *, packed=False):
        self.specialist = blob[:4] == b"GSCS"
        if self.specialist:
            if mode not in MODES or len(blob) < 64 or struct.unpack_from("<I", blob, 32)[0] != MODES[mode][0]:
                raise ValueError("GSCS requires a matching subject mode")
        self.defines = ("-DGFX_SUBJECT_SPECIALIST_BENCH",) if self.specialist else ()
        if packed:
            if not self.specialist:
                raise ValueError("Only GSCS supports the packed experiment")
            self.defines += ("-DGFX_SUBJECT_PACKED_BENCH",)
        self.arena_bytes = 27648 if self.specialist else 55296
        self.head_offset = 18432 if self.specialist else 36864
        self.head_bytes = 36 * (5 if self.specialist else 11)
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp) / "subject.so"
            subprocess.run(["clang", "-std=c11", "-O2", "-fPIC", "-shared", *self.defines,
                            str(SOURCE), "-o", str(lib)], check=True)
            self.lib = ct.CDLL(str(lib))
        ptr, u32 = ct.c_void_p, ct.c_uint32
        init = self.lib.gfx_pro_subject_cnn_init
        init.argtypes, init.restype = [ptr], None
        load = self.lib.gfx_pro_subject_cnn_load_model
        load.argtypes, load.restype = [ptr, ptr, u32], ct.c_int32
        self.detect = self.lib.gfx_pro_subject_cnn_detect
        self.detect.argtypes = [ptr, ptr, u32, u32, u32, ptr, u32, ptr, u32]
        self.detect.restype = ct.c_int32
        self.ctx = PackedContext() if packed else Context()
        self.model = ct.create_string_buffer(blob)  # zero-copy loader borrows this storage
        self.arena = (u32 * (self.arena_bytes // 4))()
        init(ct.byref(self.ctx))
        status = load(ct.byref(self.ctx), self.model, len(blob))
        if status:
            raise ValueError(f"Model loader returned {status}")
        if mode and not self.specialist:
            self.ctx.mask = sum(1 << i for i in MODES[mode][1])

    def run(self, frame):
        if len(frame) != 96 * 96:
            raise ValueError("Expected 96 x 96 luma bytes")
        output = ct.create_string_buffer(8 * DETECTION.size)
        n = self.detect(ct.byref(self.ctx), frame, 96, 96, 96, self.arena,
                        ct.sizeof(self.arena), output, 8)
        if not 0 <= n <= 8:
            raise RuntimeError(f"detect returned {n}")
        return output.raw[:n * DETECTION.size]


def sample(path):
    from PIL import Image
    with Image.open(path) as image:
        gray = image.convert("L")
    # Match chase_downsample_yycbcr422_to_y96, including the sample origin.
    pixels = gray.load()
    return bytes(pixels[x * gray.width // 96, y * gray.height // 96]
                 for y in range(96) for x in range(96))


def labels(path):
    result = []
    for line in path.read_text().splitlines():
        if not line.strip():
            continue
        cls, cx, cy, w, h = line.split()
        if int(cls) in COCO_TO_GSC:
            cx, cy, w, h = (float(v) * 96 for v in (cx, cy, w, h))
            result.append((COCO_TO_GSC[int(cls)], (cx - w/2, cy - h/2, w, h)))
    return result


def voc_labels(path):
    """Score all mapped objects, including difficult and truncated instances."""
    tree = ET.parse(path)
    w, h = int(tree.findtext("size/width")), int(tree.findtext("size/height"))
    result = []
    for obj in tree.findall("object"):
        cls = VOC_TO_GSC.get(obj.findtext("name"))
        if cls is None:
            continue
        x1, y1, x2, y2 = (int(obj.findtext("bndbox/" + field))
                          for field in ("xmin", "ymin", "xmax", "ymax"))
        if not (1 <= x1 <= x2 <= w and 1 <= y1 <= y2 <= h):
            raise ValueError(f"Invalid VOC box in {path.name}")
        # VOC pixel endpoints are one-based and inclusive.
        result.append((cls, ((x1-1)*96/w, (y1-1)*96/h,
                             (x2-x1+1)*96/w, (y2-y1+1)*96/h)))
    return result


def voc_pairs(root):
    ids = (root / "ImageSets/Main/val.txt").read_text().split()
    if len(ids) != 2510 or len(set(ids)) != len(ids) or not all(i.isdigit() for i in ids):
        raise ValueError("Expected 2,510 distinct VOC2007 validation IDs")
    return [(root / f"JPEGImages/{i}.jpg", root / f"Annotations/{i}.xml") for i in ids]


def iou(a, b):
    x, y, w, h = a
    u, v, s, t = b
    overlap = (max(0, min(x+w, u+s) - max(x, u)) *
               max(0, min(y+h, v+t) - max(y, v)))
    return overlap / (w*h + s*t - overlap)


def score(raw, truth, counts):
    remaining = truth.copy()
    for x, y, w, h, _, cls, _ in sorted(DETECTION.iter_unpack(raw),
                                        key=lambda d: d[4], reverse=True):
        best, index = max(((iou((x, y, w, h), box), i)
                           for i, (c, box) in enumerate(remaining) if c == cls),
                          default=(0, None))
        if best >= 0.5:
            counts[cls]["tp"] += 1
            remaining.pop(index)
        else:
            counts[cls]["fp"] += 1
    for cls, _ in remaining:
        counts[cls]["fn"] += 1


def image_pairs(root):
    images = sorted((root / "images/train2017").glob("*.jpg"))
    annotations = root / "labels/train2017"
    if len(images) != 128 or not annotations.is_dir():
        raise ValueError("Expected extracted COCO128 images and labels")
    pairs = []
    for image in images:
        path = annotations / (image.stem + ".txt")
        if path.is_file():
            pairs.append((image, path))
        elif image.stem not in ("000000000250", "000000000508"):
            raise ValueError(f"Missing label file for {image.name}")
    return pairs


def mode_boxes(raw, truth, mode):
    """Score all vehicle subtypes as the single target exposed by the menu."""
    classes = MODES[mode][1]
    boxes = b"".join(DETECTION.pack(x, y, w, h, value, 0, 0)
                     for x, y, w, h, value, _, _ in DETECTION.iter_unpack(raw))
    return boxes, [(0, box) for cls, box in truth if cls in classes]


def evaluate(blob, root, threshold=None, *, voc=False, mode=None):
    pairs = voc_pairs(root) if voc else image_pairs(root)
    read_labels = voc_labels if voc else labels
    detector = Detector(blob, mode)
    if threshold is not None:
        if not -128 <= threshold <= 127:
            raise ValueError("Objectness threshold must fit in INT8")
        detector.ctx.threshold = threshold
    names = (mode,) if mode else CLASSES
    counts = [dict(tp=0, fp=0, fn=0) for _ in names]
    negatives = false_alarms = triggered = 0
    for image, path in pairs:
        truth = read_labels(path)
        raw = detector.run(sample(image))
        if mode:
            raw, truth = mode_boxes(raw, truth, mode)
        score(raw, truth, counts)
        triggered += bool(raw)
        if not truth:
            negatives += 1
            false_alarms += bool(raw)
    return dict(sha256=hashlib.sha256(blob).hexdigest(), threshold=detector.ctx.threshold,
                nms=detector.ctx.nms, images=len(pairs), triggered=triggered,
                negatives=negatives, negative_triggers=false_alarms,
                classes=dict(zip(names, counts)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--mode", choices=MODES, help="Select one specialist or mask the GSC1 detector")
    data = parser.add_mutually_exclusive_group(required=True)
    data.add_argument("--coco128", type=Path)
    data.add_argument("--voc2007", type=Path, help="Path to VOCdevkit/VOC2007")
    parser.add_argument("--threshold", type=int, help="Override the model's INT8 objectness threshold")
    args = parser.parse_args()
    report = evaluate(args.model.read_bytes(), args.voc2007 or args.coco128,
                      args.threshold, voc=args.voc2007 is not None, mode=args.mode)
    print(json.dumps(report, indent=2))
