# SPDX-License-Identifier: GPL-3.0-only
"""Offline acquisition, continuation and cached appearance tests. Never drives a lens."""
import argparse
from collections import Counter
import json
from pathlib import Path
import tempfile
from zipfile import ZipFile


from tools.af_alerts import CANDIDATES
from tools.af_specialize import predictor, conv_macs
from tools.bench_subject_cnn import MODES, iou
from tools.bird_refine import local_search
from tools.replay_af_follow import labeled_frames, TARGETS, TARGET_IDS, rectangle
from tools.replay_af_students import center_counts
from tools.run_af_stream import engine, replay, verify_arm

POLICIES = ("base", "low", "support", "gated", "memory", "reuse")


def embedding(path, mode):
    import torch
    from tools.af_embedding import Descriptor, patch, pixels
    torch.set_num_threads(1)
    state = torch.load(path, weights_only=True, map_location="cpu")
    if state["mode"] != mode:
        raise ValueError("Wrong appearance model")
    net = Descriptor().eval()
    net.load_state_dict(state["weights"])
    net.quant = True

    @torch.no_grad()
    def describe(image, boxes):
        return net(pixels([patch(image, b) for b in boxes])).numpy()
    return describe


def box96(marker):
    return tuple(v * 96 / 4096 for v in rectangle(marker))


class Search:
    """One instance per clip and tap. Fixed 120 ms requests with 80 ms delivery."""
    def __init__(self, mode, policy, predict, describe=None):
        if policy not in POLICIES or (policy in ("memory", "reuse") and describe is None):
            raise ValueError("Unknown policy or missing appearance network")
        self.mode, self.policy, self.predict = mode, policy, predict
        self.describe = describe if policy in ("memory", "reuse") else None
        self.floor = 1000*CANDIDATES[mode][1]
        self.anchor = self.recent = self.last = None
        self.strong_ms = None
        self.counts = Counter(detections=0, features=0, reused=0, weak=0, rejected=0)

    def features(self, image, boxes):
        self.counts["features"] += len(boxes)
        return self.describe(image, boxes)

    def __call__(self, image, ms, tap, marker):
        # Coordinates and timestamps come only from the replayed stream.
        tap96 = tuple(x*96/4096 for x in tap)
        visible = box96(marker) if marker else None
        age = ms-self.strong_ms if self.strong_ms is not None else None
        if age is not None and (age > 480 or age <= 0):
            self.last = self.anchor = self.recent = self.strong_ms = age = None
        if self.policy == "reuse" and visible and age == 120 and self.anchor is not None:
            # A single appearance check can replace one detector call. Never
            # refresh anchor or strong timestamp from a projected rectangle.
            feat = self.features(image, [visible])[0]
            if feat @ self.recent >= .88 and feat @ self.anchor >= .70:
                self.counts["reused"] += 1
                return [(marker[4], visible)]
        point = marker[:2] if marker else tap
        run = self.predict
        if self.mode != "vehicle":
            run = local_search(run, (point[0]/4096, point[1]/4096))
        raw = run(image)
        self.counts["detections"] += 1
        if self.policy == "low":
            return raw
        if self.policy == "base":
            return [(s, b) for s, b in raw if s >= self.floor]

        if self.policy == "support":
            strong = [(s, b) for s, b in raw if s >= self.floor]
            if visible:
                if any(iou(b, visible) >= .35 for _, b in strong):
                    self.strong_ms = ms
                elif age is not None and age <= 240:
                    weak = [(s, b) for s, b in raw if s < self.floor and iou(b, visible) >= .35]
                    self.counts["weak"] += len(weak)
                    return strong+weak
            elif strong:
                self.strong_ms = ms
            return strong

        # Acquisition must be strong. A weak continuation also needs geometric
        # support and a recent real detection. A cold start stays near the tap.
        candidates = []
        reference = visible or self.last
        for score, box in raw:
            x, y, w, h = box
            cx, cy = x+w/2, y+h/2
            weak = score < self.floor
            if reference:
                overlap = iou(reference, box)
                if weak and (age is None or age > 240 or overlap < .35):
                    continue
                if overlap < .10 and age is not None and age <= 240:
                    continue
                cost = 1-overlap
            else:
                if weak:
                    continue
                dx, dy = abs(cx-tap96[0]), abs(cy-tap96[1])
                if dx > w/2+3 or dy > h/2+3:
                    continue
                cost = (dx+dy)/48
            candidates.append((cost-score/5000, score, box))
        if not candidates:
            return []
        if self.describe:
            desc = self.features(image, [b for _, _, b in candidates])
        ranked = []
        for j, (cost, score, box) in enumerate(candidates):
            if self.anchor is not None:
                similarity = float(.6*(self.anchor @ desc[j])+.4*(self.recent @ desc[j]))
                if similarity < (.60 if score < self.floor else .35):
                    self.counts["rejected"] += 1
                    continue
                cost += 1-similarity
            ranked.append((cost, j))
        ranked.sort()
        if not ranked or (len(ranked)>1 and ranked[1][0]-ranked[0][0] < .04):
            return []
        j = ranked[0][1]
        _, score, box = candidates[j]
        if score >= self.floor:
            self.strong_ms, self.last = ms, box
            if self.describe:
                if self.anchor is None:
                    self.anchor = desc[j].copy()
                self.recent = desc[j].copy()
        else:
            self.counts["weak"] += 1
        return [(score, box)]


def controls(root, net, describe, mode, step, size):
    """Repeat two fresh requests on stationary negatives, as in static_controls."""
    from PIL import Image
    import numpy as np
    from tools.bird_reference import negatives
    counts = Counter({name: 0 for name in POLICIES})
    for path, _ in negatives(root, 500, MODES[mode][1]):
        with Image.open(path) as src:
            im = src.convert("RGB")
        # Both requests precede the first possible marker, so use the same
        # detector output and identical crop for every policy on these frames.
        if mode == "vehicle":
            raw = net(im)
        else:
            # Same integer rounding as local_search, including odd sizes.
            w, h = im.width//2, im.height//2
            x, y = round((im.width-w)/2), round((im.height-h)/2)
            raw = net(im.crop((x, y, x+w, y+h)))
        if not raw:
            continue
        gray = np.asarray(im.convert("L"))
        clip = [((2048, 2048, 1, 1, 0), gray, im)]*6
        for policy in POLICIES:
            search = Search(mode, policy, lambda image: raw, describe)
            stats, _, _, _ = replay(None, "static", None, step, size, 2,
                                     mode=MODES[mode][0], clip=clip, search=search)
            counts[policy] += int(bool(stats["shown"]))
    return counts


def evaluate(models, weights, davis, mode, runner=None, voc_test=None):
    name, _ = CANDIDATES[mode]
    graph = (models/(mode+"128")/(name+".onnx")).read_bytes()
    net = predictor(graph, mode, .10, threads=1)
    describe = embedding(weights/(mode+".pt"), mode)
    report = {k: dict(clips={}, totals=Counter()) for k in POLICIES}
    with tempfile.TemporaryDirectory() as tmp, ZipFile(davis) as archive:
        step, size = engine(Path(tmp))
        for name in TARGETS[mode]:
            clip, masks = zip(*labeled_frames(archive, name, color=True))
            for policy in POLICIES:
                search = Search(mode, policy, net, describe)
                stats, events, _, _ = replay(archive, name, None, step, size, 2,
                                             mode=MODES[mode][0], clip=clip, search=search)
                centers = center_counts(masks, TARGET_IDS[name], events)
                stats.update(on_target=centers["target"], on_other=centers["other"],
                             background=centers["background"])
                stats.update(search.counts)
                report[policy]["clips"][name] = stats
                report[policy]["totals"].update(stats)
                if runner and policy in ("memory", "reuse"):
                    arm = verify_arm(runner, Path(tmp), {name: events})
                    report[policy].setdefault("arm_tracker_instructions", {}).update(arm)
            del clip, masks
        if voc_test:
            for name, count in controls(voc_test, net, describe, mode, step, size).items():
                report[name]["controls"] = dict(scenes=500, marked=count)
    return dict(mode=mode, detector_macs=conv_macs(graph), policies=report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("models", "weights", "davis"):
        parser.add_argument("--"+key, type=Path, required=True)
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--runner", type=Path)
    parser.add_argument("--voc-test", type=Path)
    print(json.dumps(evaluate(**vars(parser.parse_args())), indent=2))
