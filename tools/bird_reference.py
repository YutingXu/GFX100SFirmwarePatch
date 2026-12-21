# SPDX-License-Identifier: GPL-3.0-only
"""Compare an offline pretrained detector and a Bird specialist on identical scenes."""
import argparse
from collections import Counter
import hashlib
import io
import json
from pathlib import Path
from zipfile import ZipFile

from tools.bench_subject_cnn import DETECTION, Detector, iou, voc_labels
from tools.bird_coco import selections
from tools.replay_af_follow import (Decision, Frame, LOCKED, SEQUENCES, Track, controller,
                                    frames, rectangle)


def metrics(rows):
    """All input boxes use xywh on a common 96-unit frame, predictions best first."""
    counts = Counter(frames=0, triggered=0, matched=0, other=0, top_center=0)
    bins, hits = [0]*5, [0]*5
    for truth, predictions in rows:
        counts["frames"] += 1
        counts["triggered"] += bool(predictions)
        remaining = {}
        for box in truth:
            group = sum(min(box[2:]) >= edge for edge in (4, 8, 16, 32))
            bins[group] += 1
            remaining[len(remaining)] = (box, group)
        for rank, (_, pred) in enumerate(predictions):
            if rank == 0:
                x, y, w, h = pred
                counts["top_center"] += int(any(u <= x+w/2 <= u+a and v <= y+h/2 <= v+b
                                                for u, v, a, b in truth))
            overlap, index = max(((iou(pred, b), k) for k, (b, _) in remaining.items()),
                                 default=(0, None))
            if overlap >= .5:
                counts["matched"] += 1
                hits[remaining.pop(index)[1]] += 1
            else:
                counts["other"] += 1
    return dict(counts, targets=bins, hits=hits)


def normalized(box, score):
    x, y, w, h = box
    return (int((x+w/2)*4096/96), int((y+h/2)*4096/96),
            int(w*4096/96), int(h*4096/96), int(score))


def replay(follow, rows, interval=1):
    """Only observations go to the controller. Holds are display-only estimates."""
    if not rows or interval < 1:
        raise ValueError("Expected a nonempty clip and a positive sampling interval")
    state, out = Track(), Decision()
    tap = normalized(rows[0][0][0], 1000)[:2]
    counts = Counter(calls=0, locked_match=0, locked_other=0, held_match=0, held_other=0)
    live = None
    for i, (truth, predictions) in enumerate(rows):
        if i % interval == 0:
            counts["calls"] += 1
            boxes = [normalized(p, s) for s, p in predictions]
            frame = Frame(40*i, 3, *tap, 0, len(boxes), *(v for b in boxes for v in b))
            follow(state, frame, out)
            live = boxes[out[3]-1] if out[2] == LOCKED else None
        if live:
            prefix = "held_" if i % interval else "locked_"
            overlap = iou(rectangle(live), rectangle(normalized(truth[0], 1000)))
            counts[prefix + ("match" if overlap >= .5 else "other")] += 1
    return counts


def bird_model(path):
    import numpy as np
    detector = Detector(path.read_bytes(), "bird")
    if not detector.specialist:
        raise ValueError("Expected a Bird GSCS specialist")

    def predict(image, threshold):
        detector.ctx.threshold = threshold
        grid = np.arange(96)
        data = np.asarray(image.convert("L"))[grid[:, None]*image.height//96, grid*image.width//96]
        return [(s, (x, y, w, h)) for x, y, w, h, s, _, _ in
                DETECTION.iter_unpack(detector.run(data.tobytes()))]
    return predict


def reference_model(path):
    """FP32 NanoDet-Plus-m 320. Use the highest-scoring class, then retain birds."""
    import numpy as np
    import onnxruntime as ort
    from PIL import Image
    options = ort.SessionOptions()
    options.intra_op_num_threads = 2
    options.log_severity_level = 3
    session = ort.InferenceSession(str(path), options, providers=["CPUExecutionProvider"])
    name = session.get_inputs()[0].name

    def predict(image, gray=False, low=False):
        if gray:
            image = image.convert("L").convert("RGB")
        if low:
            image = image.resize((96, 96), Image.Resampling.BILINEAR)
        bgr = np.asarray(image.resize((320, 320), Image.Resampling.BILINEAR))[:, :, ::-1]
        data = (bgr - [103.53, 116.28, 123.675]) / [57.375, 57.12, 58.395]
        raw = session.run(None, {name: data.astype("f").transpose(2, 0, 1)[None]})[0]
        if raw.shape != (1, 2125, 112):
            raise ValueError("Expected NanoDet-Plus-m-320 with a single decoded class output")
        start, candidates = 0, []
        for stride in (8, 16, 32, 64):
            side = 320//stride
            group = raw[0, start:start+side*side]
            start += side*side
            for i in np.where((group[:, 14] >= .35) & (group[:, :80].argmax(1) == 14))[0]:
                x, y = i % side, i // side
                z = group[i, 80:].reshape(4, 8)
                weights = np.exp(z-z.max(1, keepdims=True))
                l, t, r, b = weights @ np.arange(8) / weights.sum(1)
                left, top = max(0, x-l), max(0, y-t)
                box = left, top, min(side, x+r)-left, min(side, y+b)-top
                candidates.append((float(group[i, 14])*1000, tuple(float(p*96/side) for p in box)))
        result = []
        for score, box in sorted(candidates, reverse=True):
            if all(iou(box, other) <= .45 for _, other in result):
                result.append((score, box))
            if len(result) == 8:
                break
        return result
    return predict


def negatives(folder, count, classes=(1,)):
    ids = (folder / "ImageSets/Main/test.txt").read_text().split()
    for key in sorted(ids, key=lambda s: hashlib.sha256(s.encode()).digest()):
        if not any(cls in classes for cls, _ in voc_labels(folder / "Annotations" / f"{key}.xml")):
            yield folder / "JPEGImages" / f"{key}.jpg", []
            count -= 1
            if not count:
                return
    raise ValueError("Insufficient VOC test negatives")


def photos(records, models):
    from PIL import Image
    outputs = {name: [] for name in models}
    for path, boxes in records:
        with Image.open(path) as source:
            image = source.convert("RGB")
        w, h = image.size
        truth = [(x*96/w, y*96/h, a*96/w, b*96/h) for x, y, a, b in boxes]
        for name, predict in models.items():
            outputs[name].append((truth, predict(image)))
    return {name: metrics(rows) for name, rows in outputs.items()}


def videos(path, models):
    from PIL import Image
    follow = controller()
    results = {}
    with ZipFile(path) as archive:
        for name in SEQUENCES:
            rows = {key: [] for key in models}
            for i, (target, _) in enumerate(frames(archive, name)):
                key = f"DAVIS/JPEGImages/480p/{name}/{i:05}.jpg"
                with Image.open(io.BytesIO(archive.read(key))) as im:
                    image = im.convert("RGB")
                truth = [tuple(v*96/4096 for v in rectangle(target))]
                for tag, predict in models.items():
                    rows[tag].append((truth, predict(image)))
            results[name] = {tag: {step: replay(follow, samples, step) for step in (1, 2, 4)}
                             for tag, samples in rows.items()}
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("bird", "reference", "coco", "coco128", "voc-test", "davis"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    bird = bird_model(args.bird)
    reference = reference_model(args.reference)
    models = {"v3": lambda im: bird(im, 24), "reference": reference}
    variants = dict(models, q16=lambda im: bird(im, 16), q0=lambda im: bird(im, 0),
                    gray=lambda im: reference(im, True), low=lambda im: reference(im, True, True))
    result = dict(bird_sha256=hashlib.sha256(args.bird.read_bytes()).hexdigest(),
                  reference_sha256=hashlib.sha256(args.reference.read_bytes()).hexdigest(),
                  coco=photos(selections(args.coco, args.coco128, "val"), variants),
                  negatives=photos(negatives(args.voc_test, 500), models),
                  davis=videos(args.davis, models))
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
