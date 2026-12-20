# SPDX-License-Identifier: GPL-3.0-only
"""Evaluate the three offline reference graphs with the existing AF splits."""
import argparse
import json
from pathlib import Path

from tools.af_specialize import CLASSES, predictor
from tools.bench_subject_cnn import MODES, voc_labels, voc_pairs
from tools.bird_coco import selections
from tools.bird_reference import metrics, negatives, photos


def evaluate(args):
    from PIL import Image
    stats = {}
    images = voc_pairs(args.voc2007)
    for mode in CLASSES:
        model = predictor((args.models / f"{mode}.onnx").read_bytes(), mode)
        if mode == "bird":
            records = selections(args.coco, args.coco128, "val")
            stats["coco"] = photos(records, {mode: model})
            stats["negatives"] = photos(negatives(args.voc_test, 500), {mode: model})
        rows = []
        for path, label in images:
            gt = [box for cls, box in voc_labels(label) if cls in MODES[mode][1]]
            with Image.open(path) as image:
                rows.append((gt, model(image.convert("RGB"))))
        stats[mode] = metrics(rows)
        stats[mode]["negatives"] = sum(not gt for gt, _ in rows)
        stats[mode]["alarms"] = sum(not gt and bool(pred) for gt, pred in rows)
    return stats


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("models", "voc2007", "coco", "coco128", "voc-test"):
        parser.add_argument("--"+flag, type=Path, required=True)
    print(json.dumps(evaluate(parser.parse_args()), indent=2))
