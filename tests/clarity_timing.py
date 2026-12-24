"""Read stock's own timing recorder after photos with Clarity. Reads a file, talks to no camera.

  python3 tests/clarity_timing.py DUMP

DUMP is 0x1FE24 bytes from 0x019D834C, the buffer stock keeps for this. To record on 2.13:
  before   word 0x019F8170 must read 0 (recorder off)
  start    word 0x019D836C = 0, word 0x01A3F2A8 = 0x019D834C, then word 0x019F8170 = 1
  stop     word 0x019F8170 = 0, then read the buffer
Each entry is 12 bytes: mark, timer 7, 10 ms ticks. The timer counts 540000 down to 0 in each tick.
SPDX-License-Identifier: GPL-2.0-only
"""
import struct
import sys
from pathlib import Path

BUFFER, SIZE, LIMIT = 0x019D834C, 0x1FE24, 10880
ENGINES = {0x06023330: "resizer", 0x06023371: "mixer", 0x06023380: "DSP"}
STAGE, END = 0x06027C00, 0x10000000


def spans(raw):
    """[(name, start ms, end ms)] in order of start. Marks without a partner are left out."""
    count = min(struct.unpack_from("<I", raw, 0x20)[0], LIMIT, (len(raw) - 0x24) // 12)
    waiting, out = {}, []
    for i in range(count):
        mark, timer, ticks = struct.unpack_from("<3I", raw, 0x24 + 12 * i)
        name = ENGINES.get(mark & ~END) or ("stage" if mark & ~END == STAGE else None)
        if not name: continue
        ms = ticks * 10 + (540000 - timer) / 54000
        if not mark & END: waiting.setdefault(name, []).append(ms)
        elif waiting.get(name): out.append((name, waiting[name].pop(0), ms))
    return sorted(out, key=lambda s: s[1])


def busy(parts):
    """Length of the union of the spans."""
    total, reach = 0.0, float("-inf")
    for _, a, b in sorted(parts, key=lambda s: s[1]):
        total += max(0.0, b - max(a, reach))
        reach = max(reach, b)
    return total


def report(raw):
    parts = spans(raw)
    stages = [s for s in parts if s[0] == "stage"]
    if not stages: return "no Clarity stage recorded"
    first, last = stages[0][1], max(s[2] for s in stages)
    work = [s for s in parts if s[0] != "stage" and s[1] >= first and s[2] <= last]
    wall, any_engine = last - first, busy(work)
    lines = [f"{len(stages)} stages, {len(stages) / 14:.1f} photos, {wall:.0f} ms from first to last"]
    for name in ENGINES.values():
        own = [s for s in work if s[0] == name]
        lines.append(f"  {name:8} {len(own):3} jobs {sum(b - a for _, a, b in own):7.1f} ms")
    both = sum(b - a for _, a, b in work) - any_engine
    lines.append(f"  two engines at once {both:.1f} ms")
    lines.append(f"  no engine busy      {wall - any_engine:.1f} ms (software, cache flushes, waits)")
    return "\n".join(lines)


if __name__ == "__main__":
    print(report(Path(sys.argv[1]).read_bytes()))
