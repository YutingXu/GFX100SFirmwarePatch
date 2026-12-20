# SPDX-License-Identifier: GPL-3.0-only
"""Isolate display translation using identical timestamped detector replies."""
import argparse
from collections import Counter
import ctypes as ct
import json
from pathlib import Path
import tempfile
from zipfile import ZipFile

from tools.af_alerts import CANDIDATES
from tools.af_specialize import predictor
from tools.bench_subject_cnn import MODES, iou
from tools.bird_refine import local_search
from tools.replay_af_follow import TARGETS, labeled_frames, rectangle
from tools.replay_af_students import center_counts
from tools.run_af_stream import Display, Input, Reply, engine, replay

# Measure the same displacement once and multiply it. A doubled translation
# is a stress control, without assuming any vendor implementation.
WRAPPER = """
#define gfx_af_shift estimate
#include "pro_af_shift.c"
#undef gfx_af_shift
int gfx_af_shift(const uint8_t *p, const uint8_t *q, AfBox *box) {
    if (GAIN == 0) return 0;
    AfBox b = *box;
    int votes = estimate(p, q, &b);
    int x = box->x + GAIN*(b.x-box->x), y = box->y + GAIN*(b.y-box->y);
    if ((unsigned)x >= 4096 || (unsigned)y >= 4096) return 0;
    box->x = x;
    box->y = y;
    return votes;
}
"""


def play(step, size, events, clip, masks, ids, check):
    state = (ct.c_uint32 * ((size+3)//4))()
    outputs = []
    hits = 0
    for (data, expected), (target, _, _) in zip(events, clip, strict=True):
        inp = Input.from_buffer_copy(data)
        reply = Reply.from_buffer_copy(data, ct.sizeof(Input))
        luma = data[ct.sizeof(Input)+ct.sizeof(Reply):]
        out = Display()
        step(state, inp, luma, reply if reply[0] else None, out)
        if check and bytes(out) != expected:
            raise RuntimeError("Single translation differs from production replay")
        outputs.append((None, bytes(out)))
        hits += bool(out[4]) and iou(rectangle(target), rectangle(out[8:])) >= .5
    return Counter(center_counts(masks, ids, outputs), matches=hits, frames=len(events))


def compare(models, davis):
    report = {}
    with tempfile.TemporaryDirectory() as tmp, ZipFile(davis) as archive:
        root = Path(tmp)
        step, size = engine(root)
        variants = {}
        for gain in (0, 1, 2):
            d = root/str(gain)
            d.mkdir()
            wrapper = d/"gain.c"
            wrapper.write_text(WRAPPER.replace("GAIN", str(gain)))
            variants[gain] = engine(d, shift_source=wrapper)
        for mode, (model, threshold) in CANDIDATES.items():
            graph = (models/(mode+"128")/(model+".onnx")).read_bytes()
            net = predictor(graph, mode, threshold, threads=1)
            report[mode] = {k: dict(totals=Counter(), clips={}) for k in variants}
            for name, ids in TARGETS[mode].items():
                clip, masks = zip(*labeled_frames(archive, name, color=True))
                _, events, _, _ = replay(archive, name, net, step, size, 2, clip=clip,
                                         mode=MODES[mode][0],
                                         cropper=local_search if mode != "vehicle" else None)
                for gain, variant in variants.items():
                    stats = play(*variant, events, clip, masks, ids, gain == 1)
                    report[mode][gain]["clips"][name] = stats
                    report[mode][gain]["totals"].update(stats)
                del clip, masks, events
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--models", type=Path, required=True)
    parser.add_argument("--davis", type=Path, required=True)
    print(json.dumps(compare(**vars(parser.parse_args())), indent=2))
