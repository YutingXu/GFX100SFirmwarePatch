# SPDX-License-Identifier: GPL-3.0-only
"""Compare offline AF predictors in closed loop with synthetic lens dynamics."""
import argparse
from collections import defaultdict
import ctypes as ct
import json
import math
from pathlib import Path
import random
import statistics
import struct
import subprocess
import tempfile

from tools.bench_af_stream import STATE, INPUT, OUTPUT, compile_arm, run_arm

# Serial 1 is a synthetic, already-associated subject. No real lens interface.
BATCH = """
#include "pro_af_motor.h"
void replay_sweep(AfMotor *s, const int32_t *rows, int32_t *out, unsigned n) {
    for (unsigned i=0; i<n; ++i, rows+=6, out+=2) {
        if (rows[0]==0)
            for (unsigned j=0; j<sizeof(*s); ++j) ((unsigned char *)s)[j]=0;
        AfDecision t = {.ms=rows[0], .serial=1, .picked=1,
                        .state=rows[4] ? AF_LOCKED : AF_IDLE};
        AfFocus f = {t.ms,1,rows[1],rows[2]-rows[1],0,4000,160,4,1,rows[3],1,0};
        out[1] = -1;
        if (rows[5]==2) out[0] = gfx_af_motor_adaptive(s,t.ms,&t,&f,40,out+1);
        else out[0] = gfx_af_motor_step(s,t.ms,&t,&f,rows[5] ? 40 : 0,out+1);
    }
}
"""
POLICIES = ("zero", "fixed", "adaptive")
FRAMES = 96


class Lens:
    """Synthetic plant with an optional speed ramp, backlash and settling."""
    def __init__(self, speed, ramp):
        self.speed = speed
        self.ramp = ramp
        self.position = 2000
        self.direction = 0
        self.path = []

    def advance(self, elapsed):
        if self.path:
            self.position = self.path[min(elapsed, len(self.path))-1]
            del self.path[:elapsed]

    def apply(self, action, goal):
        if action == 2:
            # Assume instantaneous acknowledgement and cessation of motion.
            self.path.clear()
        elif action == 1:
            if self.path or not (0 <= goal <= 4000 and 4 < abs(goal-self.position) <= 160):
                raise RuntimeError("Overlapping or invalid request")
            direction = 1 if goal > self.position else -1
            distance = abs(goal-self.position)
            if self.ramp:
                # Time-symmetric trapezoid, with a triangular profile for
                # short moves. Choose the shortest duration with enough area.
                if self.direction == -direction:
                    self.path.extend([self.position]*math.ceil(8/self.speed))
                duration = math.ceil(distance/self.speed)
                while True:
                    scale = [min(t, duration+1-t, 8) for t in range(1, duration+1)]
                    total = sum(scale)
                    if total*self.speed >= distance*8:
                        break
                    duration += 1
                covered = 0
                for part in scale:
                    covered += part
                    self.path.append(self.position + direction*(distance*covered//total))
                self.path.extend([goal]*8)
            else:
                self.path.extend(range(self.position+direction*self.speed,
                                       goal, direction*self.speed))
                self.path.append(goal)
            self.direction = direction
        elif action != 0:
            raise RuntimeError("Invalid action")


def trajectories():
    # The predictor never receives the trajectory name or future points.
    frames = range(FRAMES)
    yield "steady", [2000+min(i, 80)*20 for i in frames]
    yield "reversals", [2000+40*(24-abs(i % 48-24)) for i in frames]
    yield "smooth", [2000+round(420*math.sin(i*math.pi/24)) for i in frames]
    approach = [sum(range(60, 60-2*min(i,30), -2)) for i in range(48)]
    yield "braking", [2000+x for x in approach]+[2000+approach[-1]-x for x in approach]
    yield "loss", [2000 if i < 10 else 3400 if i < 13 else 1500 for i in frames]
    yield "hold", [2000]*FRAMES


def build(root):
    src = Path(__file__).resolve().parents[1]/"payload/src"
    harness = root/"sweep.c"
    harness.write_text(BATCH)
    sources = [harness, src/"pro_af_follow.c", src/"pro_af_motor.c"]
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-shared",
                    "-fPIC", "-I", src, *sources, "-o", root/"sweep.so"], check=True)
    step = ct.CDLL(str(root/"sweep.so")).replay_sweep
    step.argtypes = [ct.c_void_p]*3 + [ct.c_uint]
    step.restype = None
    return step, sources


def trial(step, name, targets, speed, ramp, policy):
    lens = Lens(speed, ramp)
    state = (ct.c_uint32*14)()
    out = (ct.c_int32*2)()
    rng = random.Random(327)
    now = 0
    trace = []
    for i, target in enumerate(targets):
        if i:
            now += 40
            lens.advance(40)
        noise = rng.randint(-8, 8) if name == "hold" else 0
        valid = name != "loss" or i not in (14, 15, 16)
        row = (now, lens.position, target+noise, int(not lens.path), int(valid), policy)
        step(state, (ct.c_int32*6)(*row), out, 1)
        lens.apply(*out)
        if not valid and lens.path:
            raise RuntimeError("Movement during loss")
        trace.append((*row, *out))
    errors = [abs(t-r[1]) for t, r in zip(targets, trace)]
    # The first three samples after each abrupt reversal or braking stop.
    turns = {"reversals": (24, 48, 72), "braking": (30, 78), "steady": (80,)}
    transient = [e for t in turns.get(name, ()) for e in errors[t+1:t+4]]
    return trace, dict(trajectory=name, transient=statistics.mean(transient) if transient else None, speed=speed, ramp=ramp, policy=POLICIES[policy],
                       mae=statistics.mean(errors), peak=max(errors),
                       moves=sum(r[6] == 1 for r in trace), stops=sum(r[6] == 2 for r in trace))


def sweep(runner=None):
    results, events, expected = [], bytearray(), bytearray()
    by_scene = defaultdict(list)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        step, sources = build(root)
        for name, targets in trajectories():
            for speed in (2, 8, 40):
                for ramp in (False, True):
                    for policy in range(len(POLICIES)):
                        trace, metrics = trial(step, name, targets, speed, ramp, policy)
                        results.append(metrics)
                        by_scene[name, policy].append(metrics["mae"])
                        for row in trace:
                            events.extend(struct.pack("<6i", *row[:6]))
                            expected.extend(struct.pack("<2i", *row[6:]))
        summary = {s: {k: statistics.mean(by_scene[s, i]) for i, k in enumerate(POLICIES)}
                   for s, _ in trajectories()}
        report = dict(motor_calibrated=False, frames=len(expected)//8, summary=summary,
                      trials=results, arm_verified=False)
        if runner:
            entry = compile_arm(root, sources)["replay_sweep"]
            (root/"events").write_bytes(events)
            cost = run_arm(runner, root, entry, [STATE, INPUT, OUTPUT, report["frames"]],
                           [(INPUT, "events")], [(OUTPUT, len(expected), "goals")])
            if (root/"goals").read_bytes() != expected:
                raise RuntimeError("ARM and host disagree")
            report.update(arm_verified=True, guest_instructions=cost["avg_instructions"])
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", type=Path, help="Verify each action and goal on ARMv7")
    print(json.dumps(sweep(parser.parse_args().runner), indent=2))
