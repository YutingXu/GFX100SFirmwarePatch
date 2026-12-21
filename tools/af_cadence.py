# SPDX-License-Identifier: GPL-3.0-only
"""Measure the cost of delayed detections on display markers, never on the lens."""
import argparse
from collections import Counter
import ctypes as ct
import io
import json
from pathlib import Path
import subprocess
import tempfile
from zipfile import ZipFile

from tools.bird_reference import normalized, reference_model
from tools.replay_af_follow import (Decision, Frame, LOCKED, SEQUENCES, SOURCE, Track,
                                    controller, frames, iou, rectangle)

Box = ct.c_int32 * 5


def shifter():
    with tempfile.TemporaryDirectory() as tmp:
        lib = Path(tmp) / "shift.so"
        subprocess.run(["clang", "-std=c11", "-O3", "-shared", "-fPIC",
                        SOURCE.with_name("pro_af_shift.c"), "-o", lib], check=True)
        shift = ct.CDLL(str(lib)).gfx_af_shift
    shift.argtypes = [ct.c_char_p, ct.c_char_p, Box]
    shift.restype = ct.c_int
    return shift


def clip(archive, name, predict):
    from PIL import Image
    rows = []
    for i, (truth, gray) in enumerate(frames(archive, name)):
        photo = f"DAVIS/JPEGImages/480p/{name}/{i:05}.jpg"
        with Image.open(io.BytesIO(archive.read(photo))) as im:
            boxes = [normalized(p, s) for s, p in predict(im.convert("RGB"))]
        luma = Image.fromarray(gray).resize((128, 128), Image.Resampling.BILINEAR)
        rows.append((truth, luma.tobytes(), boxes))
    return rows


def simulate(rows, follow, shift, interval, delay):
    """Use source timestamps for association. Reprocess buffered frames on arrival."""
    if not rows or interval < 1 or delay < 0:
        raise ValueError("Expected frames, a positive interval and a nonnegative delay")
    tap = rows[0][0][:2]
    state, out = Track(), Decision()
    stats = Counter(calls=0, arrived=0, displayed=0, fixed=0, shifted=0, attempts=0, accepted=0)
    marker = None
    for i, (truth, _, _) in enumerate(rows):
        if i % interval == 0:
            stats["calls"] += 1
        source = i-delay
        if source >= 0 and source % interval == 0:
            stats["arrived"] += 1
            boxes = rows[source][2]
            frame = Frame(40*source, 3, *tap, 0, len(boxes), *(v for b in boxes for v in b))
            follow(state, frame, out)
            marker = None
            if out[2] == LOCKED:
                fixed = boxes[out[3]-1]
                marker = Box(*fixed)
                last = acquired = source
        if marker is None:
            continue
        if (i-acquired)*40 > 180:
            marker = None
            continue
        while last < i:
            stats["attempts"] += 1
            stats["accepted"] += bool(shift(rows[last][1], rows[last+1][1], marker))
            last += 1
        stats["displayed"] += 1
        stats["fixed"] += iou(rectangle(truth), rectangle(fixed)) >= .5
        stats["shifted"] += iou(rectangle(truth), rectangle(marker)) >= .5
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--davis", type=Path, required=True)
    args = parser.parse_args()
    predict = reference_model(args.reference)
    follow, shift = controller(), shifter()
    results = {}
    with ZipFile(args.davis) as archive:
        for name in SEQUENCES:
            rows = clip(archive, name, predict)
            results[name] = {f"{step}/{lag}": simulate(rows, follow, shift, step, lag)
                             for step in range(1, 5) for lag in range(step+1)}
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
