# SPDX-License-Identifier: GPL-3.0-only
"""Calibrate on VOC2012 val at a maximum 1% negative-image trigger rate."""
import argparse
import json
from pathlib import Path
from PIL import Image
from tools.af_specialize import predictor
from tools.bench_subject_cnn import voc_labels
from tools.bird_reference import metrics


def calibrate(model, root):
    detect = predictor(model.read_bytes(), "bird", .10)
    rows = []
    for key in (root/"ImageSets/Main/val.txt").read_text().split():
        truth = [box for cls, box in voc_labels(root/"Annotations"/f"{key}.xml") if cls == 1]
        with Image.open(root/"JPEGImages"/f"{key}.jpg") as im:
            rows.append((truth, detect(im.convert("RGB"))))
    if not rows or not any(gt for gt, _ in rows):
        raise ValueError("Expected VOC2012 validation images with birds")
    negatives = sum(not gt for gt, _ in rows)
    for q in range(10, 101):
        alarms = sum(not gt and bool(pred) and pred[0][0] >= 10*q for gt, pred in rows)
        if 100*alarms <= negatives:
            scored = metrics((gt, [p for p in pred if p[0] >= 10*q]) for gt, pred in rows)
            return dict(threshold=q/100, negatives=negatives, alarms=alarms, **scored)
    raise ValueError("No threshold met the requested ceiling")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("voc", type=Path)
    parser.add_argument("models", type=Path)
    args = parser.parse_args()
    print(json.dumps({name: calibrate(args.models/f"{name}.onnx", args.voc)
                      for name in ("baseline", "student")}, indent=2))
