# SPDX-License-Identifier: GPL-3.0-only
"""Replay DAVIS bird sequences through the offline XP4 controller at a simulated 25 Hz."""
import argparse
import ctypes as ct
import io
import json
import math
from pathlib import Path
import subprocess
import tempfile
from zipfile import ZipFile

from tools.bench_subject_cnn import DETECTION, Detector, iou

SOURCE = Path(__file__).resolve().parents[1] / "payload/src/pro_af_follow.c"
# DAVIS object numbers are local to a clip. Keep this selection independent of
# model output. Multiple IDs describe parts of one target, never alternatives.
TARGETS = {
    "bird": {"blackswan": (1,), "flamingo": (1,), "mallard-fly": (1,), "mallard-water": (1,)},
    "animal": {"bear": (1,), "dog": (1,), "cows": (1,), "elephant": (1,),
               "sheep": (1,), "dogs-jump": (1,)},
    "vehicle": {"car-roundabout": (1,), "car-shadow": (1,), "car-turn": (1,),
                "train": (1, 2, 3, 4), "drift-straight": (1,), "classic-car": (3,)},
}
TARGET_IDS = {name: ids for clips in TARGETS.values() for name, ids in clips.items()}
SEQUENCES = tuple(TARGETS["bird"])
LOCKED, COAST = 2, 3
Track, Frame, Decision = (ct.c_int32 * n for n in (13, 46, 8))


def controller():
    with tempfile.TemporaryDirectory() as tmp:
        lib = Path(tmp) / "follow.so"
        subprocess.run(["clang", "-std=c11", "-O2", "-shared", "-fPIC", str(SOURCE),
                        "-o", str(lib)], check=True)
        follow = ct.CDLL(str(lib)).gfx_af_follow
    follow.argtypes, follow.restype = [Track, Frame, Decision], None
    return follow


def labeled_frames(archive, name, *, color=False):
    """Yield (sample, mask) so the scorer can keep pixel labels outside inference."""
    import numpy as np
    from PIL import Image
    if name not in TARGET_IDS:
        raise ValueError(f"No audited DAVIS target for {name}")
    ids = TARGET_IDS[name]
    keys = sorted(k for k in archive.namelist()
                  if k.startswith(f"DAVIS/Annotations/480p/{name}/") and k.endswith(".png"))
    if not keys:
        raise ValueError(f"No masks for {name}")
    for key in keys:
        with Image.open(io.BytesIO(archive.read(key))) as im:
            mask = np.asarray(im)
        if mask.ndim != 2:
            raise ValueError(f"Expected indexed object IDs in {key}")
        selected = (mask == ids[0]) if len(ids) == 1 else np.isin(mask, ids)
        y, x = np.where(selected)
        if not len(x):
            raise ValueError(f"Missing target in {key}")
        h, w = mask.shape
        left, right = int(x.min()), int(x.max()) + 1
        top, bottom = int(y.min()), int(y.max()) + 1
        truth = ((left+right)*2048//w, (top+bottom)*2048//h,
                 (right-left)*4096//w, (bottom-top)*4096//h, 1000)
        photo = key.replace("/Annotations/", "/JPEGImages/")[:-4] + ".jpg"
        with Image.open(io.BytesIO(archive.read(photo))) as im:
            if im.size != (w, h):
                raise ValueError(f"Mask size mismatch in {key}")
            sample = truth, np.asarray(im.convert("L"))
            if color:
                sample = (*sample, im.convert("RGB"))
            yield sample, mask


def frames(archive, name, *, color=False):
    for sample, _ in labeled_frames(archive, name, color=color):
        yield sample


def detect(model, image, point, crop):
    import numpy as np
    h, w = image.shape
    side = 2048 if crop else 4096
    x, y = (max(0, min(p-side//2, 4096-side)) for p in point)
    grid = np.arange(96)
    sample = image[(y*96 + grid[:, None]*side)*h//(4096*96),
                   (x*96 + grid*side)*w//(4096*96)]
    return [(x+(2*l+a)*side//192, y+(2*t+b)*side//192, a*side//96, b*side//96, q)
            for l, t, a, b, q, _, _ in DETECTION.iter_unpack(model.run(sample.tobytes()))]


def rectangle(box):
    x, y, w, h, _ = box
    return x-w/2, y-h/2, w, h


def replay(follow, sequence, model=None, crop=False):
    """Only the initial tap uses a label in the detector runs."""
    state, out = Track(), Decision()
    tap = point = sequence[0][0][:2]
    middle = len(sequence)//2
    stats = dict(frames=len(sequence), locked=0, matched=0, held=0,
                 forecasts=0, static_error=0.0, forecast_error=0.0)
    for i, (truth, image) in enumerate(sequence):
        if model is None:
            boxes = [] if middle <= i < middle+3 else [truth]
        else:
            boxes = detect(model, image, point, crop)
        frame = Frame(i*40, 3, *tap, 0, len(boxes), *(v for box in boxes for v in box))
        follow(state, frame, out)
        _, serial, status, picked, x, y, nx, ny = out
        point = (nx, ny) if serial else tap
        stats["held"] += status == COAST
        if status != LOCKED:
            continue
        stats["locked"] += 1
        stats["matched"] += iou(rectangle(truth), rectangle(boxes[picked-1])) >= 0.5
        if model is None:
            if middle <= i < middle+3:
                raise AssertionError("Lock during injected dropout")
            if i >= middle+3:
                stats.setdefault("relock_ms_after_return", (i-middle-3)*40)
            if i+1 < len(sequence):
                target = sequence[i+1][0][:2]
                stats["forecasts"] += 1
                stats["static_error"] += math.dist((x, y), target)
                stats["forecast_error"] += math.dist((nx, ny), target)
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--bird", type=Path, help="optional GSCS Bird model")
    args = parser.parse_args()
    follow = controller()
    model = Detector(args.bird.read_bytes(), "bird") if args.bird else None
    results = {}
    with ZipFile(args.archive) as archive:
        for name in SEQUENCES:
            sequence = list(frames(archive, name))
            results[name] = {"labels": replay(follow, sequence)}
            if model:
                for key in ("full", "crop"):
                    results[name][key] = replay(follow, sequence, model, key == "crop")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
