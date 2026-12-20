# SPDX-License-Identifier: GPL-3.0-only
"""Evaluate eye points on original test photos with detector-selected crops."""
import argparse
from collections import Counter
import json
from pathlib import Path

import numpy as np
from PIL import Image
import torch

from tools.af_specialize import predictor
from tools.bird_landmarks import network, crop, decode, forward, landmarks, records
from tools.bench_subject_cnn import iou


@torch.no_grad()
def evaluate(cub, weights, model, threshold):
    net = network()
    net.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True))
    net.eval()
    detect = predictor(model.read_bytes(), "bird", threshold)
    stats = Counter()
    for path, gt, parts, train in records(cub):
        if train:
            continue
        eyes = landmarks(parts)[1:]
        visible = eyes[0, 0] >= 0
        stats.update(images=1, visible=visible.item())
        with Image.open(path) as src:
            image = src.convert("RGB")
        boxes = detect(image)
        if not boxes:
            continue
        box = np.array(boxes[0][1])*np.array(image.size*2)/96
        if min(box[2:]) < 2:
            continue
        pixels, origin, size = crop(image, box)
        _, eye, confidence = decode(forward(net, torch.from_numpy(pixels.copy())[None]))
        _, gt_origin, gt_size = crop(image, gt)
        pred = origin+eye[0].numpy()*size
        error = np.linalg.norm((eyes-pred)/gt_size, axis=1).min()
        for cutoff in (80, 90, 95, 99):
            if confidence >= cutoff/100:
                stats[f"fires_{cutoff}"] += 1
                stats[f"correct_{cutoff}"] += int(visible and error <= .05)
                stats[f"hidden_{cutoff}"] += int(not visible)
        stats.update(crops=1, box_matches=bool(iou(box, gt) >= .5),
                     eye05=bool(visible and error <= .05), eye10=bool(visible and error <= .1),
                     confident=bool(confidence >= .5),
                     confident05=bool(visible and confidence >= .5 and error <= .05),
                     hidden_fires=bool(not visible and confidence >= .5))
    return stats


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("cub", "weights", "model"):
        parser.add_argument("--"+key, type=Path, required=True)
    parser.add_argument("--threshold", type=float, default=.35)
    torch.set_num_threads(1)
    print(json.dumps(evaluate(**vars(parser.parse_args())), indent=2))
