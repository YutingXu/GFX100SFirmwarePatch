# SPDX-License-Identifier: GPL-3.0-only
"""Check every recorded synthetic focus decision on emulated ARMv7."""
import argparse
import json
from pathlib import Path
import struct
import tempfile

from tools.bench_af_stream import compile_arm, run_arm, STATE, INPUT, OUTPUT

HARNESS = """
#include "pro_af_motor.h"
typedef struct { AfTrack track; AfMotor motor; } State;
void replay_motor(State *s, const int32_t *rows, int32_t *out, unsigned n, unsigned lead) {
    for (unsigned i=0; i<n; ++i, rows+=5) {
        AfFrame frame;
        frame.ms = (unsigned)rows[0];
        frame.mode = 3;
        frame.ax = frame.ay = 2048;
        frame.override = 0;
        frame.count = rows[4];
        frame.boxes[0] = (AfBox){2048,2048,512,512,900};
        AfDecision target;
        gfx_af_follow(&s->track, &frame, &target);
        AfFocus focus = {frame.ms,target.serial,rows[1],rows[2]-rows[1],0,4000,160,4,1,rows[3],1,0};
        out[1] = -1;
        out[0] = gfx_af_motor_step(&s->motor, frame.ms, &target, &focus, lead, out+1);
        out += 2;
    }
}
"""


def check(report, runner):
    if report.get("motor_calibrated") is not False or len(report["simulation"]) != 6:
        raise ValueError("Expected the synthetic GF50 trial")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src = root/"motor_batch.c"
        src.write_text(HARNESS)
        entry = compile_arm(root, [src, "pro_af_follow.c", "pro_af_motor.c"])["replay_motor"]
        counts = []
        for trial in report["simulation"]:
            trace = trial["trace"]
            if len(trace) != 56:
                raise ValueError("Unexpected trace length")
            (root/"events").write_bytes(b"".join(struct.pack("<5i", r["ms"], r["position"],
                r["target"], r["ready"], r["visible"]) for r in trace))
            expected = b"".join(struct.pack("<ii", r["action"], r["goal"]) for r in trace)
            result = run_arm(runner, root, entry, [STATE, INPUT, OUTPUT, len(trace), trial["lead_ms"]],
                             [(INPUT, "events")], [(OUTPUT, len(expected), "goals")])
            if (root/"goals").read_bytes() != expected:
                raise RuntimeError("ARM action or goal mismatch")
            counts.append(result["avg_instructions"])
    return dict(frames=56*len(counts), guest_instructions=counts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("runner", type=Path)
    args = parser.parse_args()
    print(json.dumps(check(json.loads(args.report.read_text()), args.runner), indent=2))
