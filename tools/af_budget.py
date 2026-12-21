# SPDX-License-Identifier: GPL-3.0-only
"""Plan one serial AF worker. All rates are assumptions until calibrated on the camera."""
import argparse
import csv
import json
import math
from pathlib import Path

REPORT = Path(__file__).resolve().parents[1] / "docs/af-budget/kernels.json"
VARIANTS = {"gscs": "packed", "gsc1": "dsp", "motion8": "packed", "eye": "packed", "motion16": "packed"}


def plan(counts, *, mhz=800, ipc=0.75, share=0.5, deadline=80, period=120, reserve=20, issue=1):
    if (not all(math.isfinite(x) and x > 0 for x in (mhz, ipc, share, deadline, period, issue))
            or share > 1 or not 0 <= reserve < min(deadline, period)):
        raise ValueError("Use positive rates, 0 < share <= 1 and 0 <= reserve < both time limits")
    # One ticket, no overlap. The reserve is wall time outside the inference window.
    window = min(deadline, period) - reserve
    mips = mhz * ipc * share
    budget = math.floor(window * mips * 1000)
    dual_rate = mhz * share * issue
    slots = math.floor(dual_rate * window * 1000)
    rows = {}
    for key, variant in VARIANTS.items():
        item = counts[key]
        ins = item[variant]["instructions"]
        macs = item["macs"]
        if not (isinstance(ins, int) and ins > 0 and isinstance(macs, int) and macs > 0):
            raise ValueError("Expected positive integer counts")
        dual = item[variant]["smlad"]
        if not isinstance(dual, int) or not 0 < dual <= ins:
            raise ValueError("Invalid SMLAD count")
        rows[key] = (ins, macs, dual)
    for name in ("motion8", "motion16", "gscs"):
        rows[name+"+eye"] = tuple(a+b for a, b in zip(rows[name], rows["eye"]))
    costs = {}
    for name, (ins, macs, dual) in rows.items():
        elapsed = max(ins/mips, dual/dual_rate) / 1000
        costs[name] = dict(instructions=ins, macs=macs, kernel_ms=elapsed,
                           delivery_ms=elapsed+reserve, slack_ms=window-elapsed,
                           required_mips=ins/(1000*window), stream_mips=ins/(1000*period),
                           whole_calls=min(budget//ins, slots//dual),
                           projected_macs=min(budget*macs//ins, slots*macs//dual))
    return dict(window_ms=window, mips=mips, instructions=budget,
                ideal_dual_mac_slots=2*slots, costs=costs)


def summarize(stream, deadline):
    """Count every ticket. Timestamps are monotonic microseconds, in request order."""
    if not math.isfinite(deadline) or deadline <= 0:
        raise ValueError("Expected positive deadline")
    reader = csv.DictReader(stream)
    if reader.fieldnames != ["request_us", "start_us", "end_us", "usable_us"]:
        raise ValueError("Expected request_us,start_us,end_us,usable_us")
    stages = {name: [] for name in ("queue", "kernel", "handoff", "delivery")}
    dropped = late = 0
    last = -1
    for row in reader:
        values = list(row.values())
        if len(values) != 4 or None in values:
            raise ValueError("Malformed row")
        filled = [int(v) for v in values if v != ""]
        if (not filled or filled[0] <= last or filled != sorted(filled)
                or "" in values[:len(filled)]):
            raise ValueError("Invalid or out-of-order timestamps")
        last = filled[0]
        if len(filled) < 4:
            dropped += 1
            continue
        q, s, e, u = filled
        late += u-q > deadline*1000
        for key, duration in zip(stages, (s-q, e-s, u-e, u-q)):
            stages[key].append(duration/1000)
    count = len(stages["delivery"])
    if not count + dropped:
        raise ValueError("No tickets")
    result = dict(tickets=count+dropped, delivered=count, dropped=dropped,
                  late=late, on_time_fraction=(count-late)/(count+dropped))
    for key, times in stages.items():
        if times:
            times.sort()
            result[key+"_ms"] = {f"p{p}": times[(p*count-1)//100] for p in (50, 95, 99, 100)}
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--counts", type=Path, default=REPORT, help="Output from tools.bench_af_budget")
    ap.add_argument("--trace", type=Path, help="Summarize real ticket CSV instead of projecting time")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--mhz", type=float, default=800)
    ap.add_argument("--ipc", type=float, default=0.75, help="Instructions per scheduled cycle")
    ap.add_argument("--share", type=float, default=0.5, help="Scheduled fraction of one core")
    ap.add_argument("--issue", type=float, default=1, help="Ideal SMLAD instructions per cycle")
    ap.add_argument("--deadline", type=float, default=80, help="Maximum age in ms")
    ap.add_argument("--period", type=float, default=120, help="Request interval in ms")
    ap.add_argument("--reserve", type=float, default=20, help="Non-kernel wall time in ms")
    args = ap.parse_args()
    try:
        if args.trace:
            with args.trace.open(newline="") as f:
                print(json.dumps(summarize(f, args.deadline), indent=2))
            return
        inputs = {k: v for k, v in vars(args).items() if k not in ("counts", "trace", "json")}
        p = plan(json.loads(args.counts.read_text()), **inputs)
    except (ValueError, OSError, KeyError, TypeError) as exc:
        ap.error(str(exc))
    if args.json:
        print(json.dumps(dict(assumptions=inputs, **p), indent=2))
        return
    print("Scenario only. All times in ms, all counts in millions.")
    print(f"{p['window_ms']:g} ms at {p['mips']:g} MIPS gives {p['instructions']/1e6:.3f} M instructions")
    print(f"Ideal SMLAD-only arithmetic at {args.issue:g}/cycle gives {p['ideal_dual_mac_slots']/1e6:.3f} M MACs")
    print("Kernel           MACs    Insns  Compute  Delivery    Spare  Need MIPS   MAC cap   Calls")
    for name, r in p["costs"].items():
        print(f"{name:14} {r['macs']/1e6:6.2f} {r['instructions']/1e6:8.3f} {r['kernel_ms']:8.2f}"
              f" {r['delivery_ms']:9.2f} {r['slack_ms']:8.2f} {r['required_mips']:10.1f}"
              f" {r['projected_macs']/1e6:9.2f} {r['whole_calls']:7d}")


if __name__ == "__main__":
    main()
