# SPDX-License-Identifier: GPL-3.0-only
"""Summarize externally synchronized native lens moves. No camera access."""
import argparse
from collections import defaultdict
import csv
import json
import math
from pathlib import Path
from statistics import median

FIELDS = ("run", "request", "frame", "subject", "lens", "distance_mm", "temperature_c",
          "orientation", "aperture", "source_us", "request_us", "busy_us", "ready_us",
          "settled_us", "start_pos", "goal_pos", "measured_pos", "status")


def summarize(rows):
    """One row per native request. Settling must come from independent optical data."""
    seen, latest, previous = set(), {}, {}
    groups = defaultdict(list)
    missing = defaultdict(int)
    for row in rows:
        if not set(FIELDS).issubset(row):
            raise ValueError("Missing CSV columns")
        if any(row.get(k) in (None, "") for k in FIELDS if k not in
               ("busy_us", "ready_us", "settled_us", "measured_pos")):
            raise ValueError("Missing trace identity, condition or command")
        run = row["run"], row["lens"]
        key = run, row["request"]
        source, request = int(row["source_us"]), int(row["request_us"])
        if key in seen or not 0 <= source <= request or request <= latest.get(run, -1):
            raise ValueError("Duplicate request or invalid source/request order")
        latest[run] = request
        seen.add(key)
        if row["status"] not in ("complete", "cancelled", "incomplete"):
            raise ValueError("Unexpected completion status")
        if row["status"] != "complete":
            missing[row["status"]] += 1
            previous.pop(run, None)
            continue
        if not all(row[k] for k in ("busy_us", "ready_us", "measured_pos")):
            raise ValueError("Completed movement needs busy, ready and position evidence")
        busy, ready = int(row["busy_us"]), int(row["ready_us"])
        start, goal, end = (int(row[k]) for k in ("start_pos", "goal_pos", "measured_pos"))
        if not request <= busy <= ready or start == goal:
            raise ValueError("Expected an ordered movement with nonzero command")
        direction = 1 if goal > start else -1
        prior = previous.get(run)
        if prior is not None and request < prior[0]:
            raise ValueError("Overlapping moves require separate analysis")
        direction_change = None if prior is None else prior[1] != direction
        previous[run] = ready, direction
        values = dict(source_age_us=request-source, dispatch_us=busy-request, busy_us=ready-busy,
                      measured_position=end, signed_endpoint_error=(end-goal)*direction)
        if row["settled_us"]:
            settled = int(row["settled_us"])
            if settled < request:
                raise ValueError("Optical evidence precedes request")
            values.update(optical_us=settled-request, optical_minus_ready_us=settled-ready)
        else:
            missing["optical"] += 1
        distance, temp, aperture = (float(row[k]) for k in ("distance_mm", "temperature_c", "aperture"))
        if not all(map(math.isfinite, (distance, temp, aperture))) or min(distance, aperture) <= 0:
            raise ValueError("Invalid measurement conditions")
        groups[(row["lens"], distance, temp, row["orientation"], aperture, direction,
                direction_change)].append(values)
    if not seen:
        raise ValueError("No native movements supplied")
    report = []
    for key, values in groups.items():
        stats = {}
        for field in sorted(set().union(*values)):
            samples = [v[field] for v in values if field in v]
            stats[field] = dict(count=len(samples), median=median(samples), maximum=max(samples))
        report.append(dict(zip(("lens", "distance_mm", "temperature_c", "orientation", "aperture",
                                "direction", "reversed"), key), measurements=stats))
    return dict(requests=len(seen), unavailable=dict(missing), groups=report)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("csv", type=Path)
    args = p.parse_args()
    with args.csv.open(newline="") as src:
        print(json.dumps(summarize(csv.DictReader(src)), indent=2))
