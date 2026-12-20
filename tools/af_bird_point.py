# SPDX-License-Identifier: GPL-3.0-only
"""Check whether a point lands on the tracked bird. DAVIS has no eye labels."""
import argparse
from collections import Counter
import json
from pathlib import Path
import tempfile
from zipfile import ZipFile

import numpy as np
import torch

from tools.af_identity import Search, box96
from tools.af_specialize import predictor
from tools.bird_landmarks import crop, decode, forward, network
from tools.replay_af_follow import labeled_frames, TARGETS
from tools.run_af_stream import Display, engine, replay


@torch.no_grad()
def score(clip, masks, ids, events, net):
    counts = Counter(shown=0, center=0, head=0, eye=0, confident=0,
                     confident_on_mask=0, cached_head=0, refresh=0)
    offset = None
    for (_, _, image), mask, (_, data) in zip(clip, masks, events, strict=True):
        out = Display.from_buffer_copy(data)
        if not out[4]:
            offset = None
            continue
        h, w = mask.shape
        box = np.asarray(box96(out[8:]))*np.array((w, h, w, h))/96
        pixels, origin, size = crop(image, box)
        head, eye, confidence = decode(forward(net, torch.from_numpy(pixels.copy())[None]))
        if out[1] or offset is None:
            offset = head[0].numpy()
            counts["refresh"] += 1

        def inside(point):
            x, y = np.floor(point).astype(int)
            return bool(0 <= x < w and 0 <= y < h and mask[y, x] in ids)

        eye_hit = inside(origin+eye[0].numpy()*size)
        certain = confidence.item() >= .80
        counts.update(shown=1, center=inside(box[:2]+.5*box[2:]),
                      head=inside(origin+head[0].numpy()*size), eye=eye_hit,
                      confident=certain, confident_on_mask=certain and eye_hit,
                      cached_head=inside(origin+offset*size))
    return counts


def evaluate(model, landmarks, davis):
    torch.set_num_threads(1)
    net = network()
    net.load_state_dict(torch.load(landmarks, map_location="cpu", weights_only=True))
    net.eval()
    detect = predictor(model.read_bytes(), "bird", .10, threads=1)
    report = {k: dict(totals=Counter(), clips={}) for k in ("base", "support")}
    with tempfile.TemporaryDirectory() as tmp, ZipFile(davis) as archive:
        step, size = engine(Path(tmp))
        for name, ids in TARGETS["bird"].items():
            clip, masks = zip(*labeled_frames(archive, name, color=True))
            for policy, row in report.items():
                _, events, _, _ = replay(archive, name, None, step, size, 2, clip=clip,
                                         search=Search("bird", policy, detect))
                stats = score(clip, masks, ids, events, net)
                row["totals"].update(stats)
                row["clips"][name] = stats
            del clip, masks, events
    return report


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("model", "landmarks", "davis"):
        p.add_argument("--"+key, type=Path, required=True)
    print(json.dumps(evaluate(**vars(p.parse_args())), indent=2))
