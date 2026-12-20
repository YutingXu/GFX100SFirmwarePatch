# SPDX-License-Identifier: GPL-3.0-only
"""Summarize a contiguous capture of AF timestamps in monotonic microseconds."""
import argparse
import csv
import json
from pathlib import Path

FIELDS = ("capture_us", "tracker_done_us", "dispatch_us", "start_us", "finish_us", "consume_us")


def describe(values):
    if not values:
        return None
    samples = sorted(values)
    return {f"p{p}": samples[(p*len(samples)-1)//100] for p in (50, 95, 99, 100)}


def summarize(records):
    frames, requests = [], []
    timings = {name: [] for name in ("frame_period", "tracker_latency", "request_period",
                                      "prepare", "queue", "inference", "delivery", "source_age")}
    lost = late = 0
    for row in records:
        capture, tracker, dispatch, start, finish, consume = (
            int(row[k]) if row[k] != "" else None for k in FIELDS)
        if (capture is None or tracker is None or capture < 0 or tracker < capture or
                (frames and capture <= frames[-1])):
            raise ValueError("Invalid frame order or missing tracker measurement")
        if frames:
            timings["frame_period"].append(capture-frames[-1])
        frames.append(capture)
        timings["tracker_latency"].append(tracker-capture)
        stamps = [capture, dispatch, start, finish, consume]
        for a, b in zip(stamps, stamps[1:]):
            if b is not None and (a is None or a > b):
                raise ValueError("Invalid detector event order")
        if dispatch is None:
            continue
        if requests:
            timings["request_period"].append(capture-requests[-1])
        requests.append(capture)
        for key, a, b in zip(("prepare", "queue", "inference", "delivery"), stamps, stamps[1:]):
            if b is not None:
                timings[key].append(b-a)
        if consume is None:
            lost += 1
        else:
            age = consume-capture
            timings["source_age"].append(age)
            late += age > 80000
    if not frames:
        raise ValueError("No frames")
    return dict(frames=len(frames), requests=len(requests), incomplete=lost, over_80ms=late,
                under_120ms_spacing=sum(v < 120000 for v in timings["request_period"]),
                microseconds={k: describe(v) for k, v in timings.items()})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    with args.trace.open(newline="") as src:
        print(json.dumps(summarize(csv.DictReader(src)), indent=2))
