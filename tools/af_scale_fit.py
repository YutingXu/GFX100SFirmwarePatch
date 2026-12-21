# SPDX-License-Identifier: GPL-3.0-only
"""Calibrate pyramid levels without adding neural network operations."""
import argparse
import itertools
import json
import math
from pathlib import Path

import onnx
from onnx import numpy_helper
from PIL import Image

from tools.af_specialize import CLASSES, STRIDES, predictor
from tools.bench_subject_cnn import iou
from tools.eval_af_students import records


def level_choices(pos, neg, budget):
    # A bit represents a distinct labeled box or negative image. Only retain
    # the lowest score cutoff for each distinct set of negative images.
    choices = {}
    for q in range(10, 100):
        alarms = sum(1 << i for i, score in enumerate(neg) if score >= q*10)
        if alarms in choices or alarms.bit_count() > budget:
            continue
        hits = sum(1 << i for i, score in enumerate(pos) if score >= q*10)
        choices[alarms] = hits, q/100
    return [(alarms, hits, floor) for alarms, (hits, floor) in choices.items()]


def select(positives, negatives):
    """Maximize distinct covered targets at <=1% union of negative triggers."""
    n = len(negatives[0])
    if not n or not positives[0]:
        raise ValueError("Need both positives and negatives")
    choices = [level_choices(pos, neg, n//100) for pos, neg in zip(positives, negatives, strict=True)]
    best = None
    for candidate in itertools.product(*choices):
        alerts = hits = 0
        for alarm, match, _ in candidate:
            alerts |= alarm
            hits |= match
        if alerts.bit_count()*100 > n:
            continue
        key = hits.bit_count(), -alerts.bit_count()
        if best is None or key > best[0]:
            best = key, [row[2] for row in candidate]
    if best is None:
        raise ValueError("No feasible score floors")
    return best[1], -best[0][1]


def fit(path, mode, voc, voc12, output):
    run = predictor(path.read_bytes(), mode, .10, threads=1)
    positive = [[] for _ in STRIDES]
    negative = [[] for _ in STRIDES]
    for root, use_boxes in ((voc, True), (voc12, False)):
        for photo, truth in records(root, "val", mode):
            if bool(truth) != use_boxes:
                continue
            with Image.open(photo) as im:
                levels = run(im.convert("RGB"), per_scale=True)
            for i, candidates in enumerate(levels):
                if use_boxes:
                    for box in truth:
                        positive[i].append(max((s for s, b in candidates if iou(b, box) >= .5),
                                               default=0))
                else:
                    negative[i].append(max((s for s, _ in candidates), default=0))
    floors, alarms = select(positive, negative)
    model = onnx.load(path)
    init = {v.name: v for v in model.graph.initializer}
    for i, floor in enumerate(floors):
        bias = init[f"head.gfl_cls.{i}.bias"]
        data = numpy_helper.to_array(bias).copy()
        data[:len(CLASSES[mode])] -= math.log(floor/(1-floor))
        bias.CopyFrom(numpy_helper.from_array(data, bias.name))
    onnx.checker.check_model(model)
    with output.open("xb") as dest:
        dest.write(model.SerializeToString())
    return dict(threshold=.5, level_floors=floors, calibration_alarms=alarms,
                calibration_negatives=len(negative[0]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=CLASSES, required=True)
    for key in ("voc", "voc12", "model", "output"):
        parser.add_argument("--"+key, required=True, type=Path)
    args = parser.parse_args()
    result = fit(args.model, args.mode, args.voc, args.voc12, args.output)
    print(json.dumps({args.output.stem: result}, indent=2))
