# SPDX-License-Identifier: GPL-3.0-only
"""Choose per-model score floors on VOC12 val and measure on VOC07 test."""
import argparse
import json
from pathlib import Path
import statistics
import time

from PIL import Image

from tools.af_specialize import conv_macs, predictor
from tools.bench_subject_cnn import MODES, voc_labels
from tools.bird_reference import metrics


def records(root, split, mode):
    keys = (root/f"ImageSets/Main/{split}.txt").read_text().split()
    if not keys or len(keys) != len(set(keys)):
        raise ValueError("Expected distinct image IDs")
    for key in keys:
        gt = [box for cls, box in voc_labels(root/"Annotations"/f"{key}.xml")
              if cls in MODES[mode][1]]
        yield root/"JPEGImages"/f"{key}.jpg", gt


def choose_floor(negative_peaks):
    """Lowest 0.01 step from 0.10 with at most 1% of negative images triggered."""
    if not negative_peaks:
        raise ValueError("Expected calibration negatives")
    for q in range(10, 100):
        alarms = sum(score >= 10*q for score in negative_peaks)
        if 100*alarms <= len(negative_peaks):
            return q/100, alarms
    raise ValueError("No operating point meets the ceiling")


def evaluate(paths, mode, voc12, test, fixed=None):
    models = {}
    report = {}
    for key, path in paths.items():
        blob = path.read_bytes()
        models[key] = predictor(blob, mode, .1, threads=1)
        report[key] = dict(macs=conv_macs(blob), model_bytes=len(blob))
    peaks = {key: [] for key in paths}
    for path, gt in records(voc12, "val", mode):
        if gt:
            continue
        with Image.open(path) as im:
            rgb = im.convert("RGB")
        for key, model in models.items():
            boxes = model(rgb)
            peaks[key].append(boxes[0][0] if boxes else 0)
    for key, path in paths.items():
        if fixed is None:
            floor, alarms = choose_floor(peaks[key])
        else:
            floor = fixed
            alarms = sum(x >= floor*1000 for x in peaks[key])
        report[key].update(threshold=floor, calibration_alarms=alarms,
                           calibration_negatives=len(peaks[key]))
        models[key] = predictor(path.read_bytes(), mode, floor, threads=1)
    rows = {key: [] for key in paths}
    latencies = {key: [] for key in paths}
    for path, gt in records(test, "test", mode):
        with Image.open(path) as im:
            rgb = im.convert("RGB")
        for key, model in models.items():
            start = time.perf_counter_ns()
            boxes = model(rgb)
            latencies[key].append((time.perf_counter_ns()-start)/1e6)
            rows[key].append((gt, boxes))
    for key, results in rows.items():
        report[key].update(metrics(results), negatives=sum(not gt for gt, _ in results),
                           alarms=sum(not gt and bool(p) for gt, p in results),
                           host_median_ms=statistics.median(latencies[key]))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--voc12", type=Path, required=True)
    parser.add_argument("--test", type=Path, required=True)
    parser.add_argument("--fixed", type=float, help="override calibration for pre-tuned models")
    parser.add_argument("models", nargs="+", type=Path)
    args = parser.parse_args()
    if args.fixed is not None and not .1 <= args.fixed < 1:
        parser.error("Expected a fixed floor in [0.10, 1)")
    paths = {p.stem: p for p in args.models}
    if len(paths) != len(args.models):
        parser.error("Model stems must be distinct")
    print(json.dumps(evaluate(paths, args.mode, args.voc12, args.test, args.fixed), indent=2))
