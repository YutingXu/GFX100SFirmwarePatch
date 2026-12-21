# SPDX-License-Identifier: GPL-3.0-only
"""Offline phase-cost measurements in lag bins. No calibration or motor conversion."""
import argparse
import json
from pathlib import Path


def aggregate(rows):
    """Mirror the candidate 102-word-stride C helper for preselected equal rows."""
    if not isinstance(rows, list) or not 1 <= len(rows) <= 8:
        raise ValueError("Expected one through eight rows")
    if not all(isinstance(row, list) and 5 <= len(row) <= 102
               and len(row) == len(rows[0]) for row in rows):
        raise ValueError("Expected equal rows of five through 102 lag costs")
    if any(type(v) is not int or not 0 <= v <= 0xffffffff for row in rows for v in row):
        raise ValueError("Expected unsigned 32-bit integer costs")
    return [sum(column)//len(rows) for column in zip(*rows)]


def measure(rows):
    values = aggregate(rows)
    low = min(values)
    idx = values.index(low)
    edge = idx == 0 or idx == len(values)-1
    other = min(v for i, v in enumerate(values) if abs(i-idx) > 1)
    curvature = None if edge else values[idx-1]+values[idx+1]-2*low
    # Count only rows with a unique best bin, including the immediate neighbors.
    votes = 0
    for row in rows:
        best = min(row)
        votes += row.count(best) == 1 and abs(row.index(best)-idx) <= 1
    return dict(rows=len(rows), bins=len(values), first_minimum=idx, low=low,
                span=max(values)-low, edge=edge, tied=values.count(low) > 1,
                second_difference=curvature, distant_margin=other-low,
                agreeing_rows=votes)


def examples():
    def valley(center):
        return [(i-center)**2 for i in range(9)]

    return dict(clean=[valley(4)]*3, edge=[valley(0)], flat=[[7]*9],
                repeated=[[min(a, b) for a, b in zip(valley(2), valley(6))]],
                split=[valley(2), valley(6)])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path, nargs="?", help="JSON mapping observation IDs to rows")
    args = parser.parse_args()
    groups = json.loads(args.file.read_text()) if args.file else examples()
    if not isinstance(groups, dict) or not groups:
        parser.error("Expected a nonempty object")
    print(json.dumps(dict(synthetic=args.file is None,
                          observations={k: measure(v) for k, v in groups.items()}), indent=2))
