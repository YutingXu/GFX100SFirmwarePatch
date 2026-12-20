# SPDX-License-Identifier: GPL-3.0-only
"""Learn optical timing from complete runs of synchronized native AF traces, offline."""
import argparse
import csv
import hashlib
import json
from collections import Counter, defaultdict
from pathlib import Path
from statistics import median
from tempfile import NamedTemporaryFile

if __package__:
    from .af_lens_trace import FIELDS, summarize
else:
    from af_lens_trace import FIELDS, summarize

COLUMNS = (*FIELDS, "body_fw", "lens_fw", "motion_us", "arrival_us")
KEY = ("lens", "lens_fw", "body_fw", "distance_mm", "temperature_c", "orientation",
       "aperture", "direction", "step", "reversed")
METRICS = ("onset_us", "units_per_ms", "settle_after_arrival_us", "request_to_settled_us")
WINDOW = 31
MIN_COUNT = 5
LIMIT_US = 80000
REFERENCE_US = 40000


def learn(rows, cache=None):
    """Each run is one uninterrupted recording. Only past movements inform a forecast."""
    if cache is None:
        cache = dict(version=1, runs={}, groups={})
    if cache["version"] != 1:
        raise ValueError("Unknown profile format")
    runs = defaultdict(list)
    for row in rows:
        if any(row.get(col) is None for col in COLUMNS):
            raise ValueError("Missing profile columns")
        if any(row[k].strip().lower() in ("", "unknown", "n/a", "?") for k in KEY[:3]):
            raise ValueError("Require a lens alias and both firmware versions")
        runs[row["run"]].append([row[k] for k in COLUMNS])
    if not runs:
        raise ValueError("Empty trace")

    groups = {tuple(json.loads(k)): list(v) for k, v in cache["groups"].items()}
    imported = dict(cache["runs"])
    skipped = Counter()
    forecasts = []
    for run, values in runs.items():
        digest = hashlib.sha256(json.dumps(values).encode()).hexdigest()
        if run in imported:
            if imported[run] != digest:
                raise ValueError("Reused run ID with changed trace")
            skipped["already_imported"] += len(values)
            continue
        records = [dict(zip(COLUMNS, v)) for v in values]
        if len({tuple(r[k] for k in KEY[:3]) for r in records}) != 1:
            raise ValueError("Start a new run after a lens or firmware change")
        summarize(records)  # Common identity, ordering, conditions and busy/ready checks.
        imported[run] = digest
        previous = None
        available = -1
        for row in records:
            request = int(row["request_us"])
            if request < available:
                raise ValueError("Request overlaps an earlier movement or optical measurement")
            if row["status"] != "complete":
                previous = None
                skipped[row["status"]] += 1
                continue
            start, goal, end = (int(row[k]) for k in ("start_pos", "goal_pos", "measured_pos"))
            direction = 1 if goal > start else -1
            available = max(int(row["ready_us"]), int(row["settled_us"] or 0))
            if end != goal or not all(row[k] for k in ("motion_us", "arrival_us", "settled_us")):
                previous = None
                skipped["unverified"] += 1
                continue
            motion, arrival, settled = (int(row[k]) for k in ("motion_us", "arrival_us", "settled_us"))
            if not request <= motion < arrival <= settled:
                raise ValueError("Invalid movement, arrival or settling time")
            prior, previous = previous, (end, direction)
            if prior is None or prior[0] != start:
                skipped["unknown_direction_history"] += 1
                continue
            step = abs(goal-start)
            key = (row["lens"], row["lens_fw"], row["body_fw"], float(row["distance_mm"]),
                   float(row["temperature_c"]), row["orientation"], float(row["aperture"]),
                   direction, step, prior[1] != direction)
            history = groups.setdefault(key, [])
            actual = settled - request
            age = request - int(row["source_us"])
            if len(history) >= MIN_COUNT:
                estimate = median(item[3] for item in history)
                if age + estimate <= LIMIT_US:
                    forecasts.append(dict(run=run, request=row["request"], source_age_us=age,
                                          source_to_settled_us=age+estimate,
                                          actual_us=age+actual, error_us=estimate-actual,
                                          fixed_error_us=REFERENCE_US-(age+actual)))
                else:
                    skipped["outside_horizon"] += 1
            else:
                skipped["warmup"] += 1
            history.append([motion-request, step*1000/(arrival-motion), settled-arrival, actual])
            del history[:-WINDOW]

    profiles = []
    for key, history in sorted(groups.items()):
        stats = dict(zip(METRICS, map(median, zip(*history))))
        profile = dict(zip(KEY, key), count=len(history), **stats)
        steady = groups.get((*key[:-1], False), [])
        if key[-1] and min(len(steady), len(history)) >= MIN_COUNT:
            profile["extra_reversal_onset_us"] = stats["onset_us"] - median(v[0] for v in steady)
        profiles.append(profile)
    updated = dict(version=1, runs=imported, groups={json.dumps(k): v for k, v in groups.items()})
    return updated, dict(native_only=True, profiles=profiles, forecasts=forecasts, skipped=dict(skipped))


def process(src, path):
    if src.resolve() == path.resolve():
        raise ValueError("Cache must be separate from input")
    cache = json.loads(path.read_text()) if path.exists() else None
    with src.open(newline="") as stream:
        updated, report = learn(csv.DictReader(stream), cache)
    with NamedTemporaryFile("w", dir=path.parent, delete=False) as out:
        json.dump(updated, out, sort_keys=True, allow_nan=False)
    Path(out.name).replace(path)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("--cache", type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(process(args.csv, args.cache), indent=2, allow_nan=False))
