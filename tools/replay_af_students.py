# SPDX-License-Identifier: GPL-3.0-only
"""Compare one recognition call per ticket using calibrated specialist graphs."""
import argparse
from collections import Counter
import json
from pathlib import Path
import tempfile
from zipfile import ZipFile

from tools.af_specialize import predictor
from tools.bench_subject_cnn import MODES
from tools.bird_refine import local_search
from tools.replay_af_follow import TARGETS, labeled_frames
from tools.run_af_stream import Display, engine, replay, static_controls, verify_arm

CLIPS = {mode: tuple(clips) for mode, clips in TARGETS.items()}
POLICIES = {"full": {}, "crop": {"cropper": local_search},
            "adaptive": {"cropper": local_search, "full_until_lock": True, "adaptive": True}}


def center_counts(masks, ids, events):
    """Score displayed centers independently of the bounding box IoU test."""
    counts = Counter(target=0, other=0, background=0)
    if len(masks) != len(events):
        raise ValueError("Missing frame or display event")
    for mask, (_, display) in zip(masks, events):
        out = Display.from_buffer_copy(display)
        if out[4]:
            h, w = mask.shape
            x, y = out[8:10]
            if not (0 <= x < 4096 and 0 <= y < 4096):
                raise ValueError("Invalid marker center")
            obj = int(mask[y*h//4096, x*w//4096])
            counts["target" if obj in ids else "other" if obj else "background"] += 1
    return counts


def compare(models, stats, mode, davis, runner=None, voc_test=None):
    nets = {k: predictor(path.read_bytes(), mode, stats[k]["threshold"], threads=1)
            for k, path in models.items()}
    report = {k: {policy: dict(totals=Counter(), clips={}, centers={}, target_ids=TARGETS[mode])
                  for policy in POLICIES} for k in nets}
    with tempfile.TemporaryDirectory() as tmp, ZipFile(davis) as archive:
        root = Path(tmp)
        step, size = engine(root)
        for name in CLIPS[mode]:
            # Decode once per clip. Only the first center is used to aim the AF point.
            clip, masks = zip(*labeled_frames(archive, name, color=True))
            for key, net in nets.items():
                for policy, options in POLICIES.items():
                    result, events, _, _ = replay(archive, name, net, step, size, 2,
                                                   mode=MODES[mode][0], clip=clip, **options)
                    row = report[key][policy]
                    row["totals"].update(result)
                    row["clips"][name] = result
                    row["centers"][name] = center_counts(masks, TARGETS[mode][name], events)
                    if runner:
                        counts = verify_arm(runner, root, {name: events})
                        row.setdefault("arm_tracker_instructions", {}).update(counts)
            del clip, masks
        if voc_test:
            for key, net in nets.items():
                for policy, detector in (("full", net), ("crop", local_search(net, (.5, .5)))):
                    report[key][policy]["controls"] = static_controls(
                        voc_test, detector, step, size, 2, mode)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--davis", type=Path, required=True)
    parser.add_argument("--scores", type=Path, required=True)
    parser.add_argument("--voc-test", type=Path, help="500 repeated negative scenes per mode")
    parser.add_argument("--runner", type=Path, help="check the C stream on ARM with host detections")
    parser.add_argument("models", type=Path, nargs="+")
    args = parser.parse_args()
    variants = {p.stem: p for p in args.models}
    if len(variants) != len(args.models):
        parser.error("Model stems must be distinct")
    print(json.dumps(compare(variants, json.loads(args.scores.read_text()), args.mode,
                             args.davis, args.runner, args.voc_test), indent=2))
