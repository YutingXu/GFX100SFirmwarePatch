"""Take the stock Clarity job apart in the emulator.

  python3 tests/profile_clarity.py --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN [--json OUT]

Runs the real stage handlers 89 to 102 for one photo. Hardware jobs finish at once, so this counts
work (CPU instructions, CPU memory traffic, picture bytes each engine moves), not seconds. The same
stages, jobs and picture traffic must come out for every Clarity value.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import STOP, Guest, library  # noqa: E402
from tests.replay_clarity import CTX, PHOTOS, STRIDE, Camera  # noqa: E402

MEM_HOOK = C.CFUNCTYPE(None, C.c_void_p, C.c_int, C.c_uint64, C.c_int, C.c_int64, C.c_void_p)
BLOCK_HOOK = C.CFUNCTYPE(None, C.c_void_p, C.c_uint64, C.c_uint32, C.c_void_p)
HANDLERS = {89: 0x0230587C, 90: 0x02305A68, 91: 0x02305A68, 92: 0x02305A68, 93: 0x023064FC,
            94: 0x02305F54, 95: 0x02305F54, 96: 0x02305F54, 97: 0x023065EC, 98: 0x02305A68,
            99: 0x02305F54, 100: 0x02306730, 101: 0x02306840, 102: 0x02306A58}
FLUSH, WAIT, MARK = 0x012B92F0, 0x012B64BC, 0x023221C8


class Profile(Camera):
    def __init__(self, g):
        super().__init__(g)
        self.jobs, self.count = [], dict(insn=0, read=0, write=0, io=0, flush=0, wait=0, map=0)
        g.on(FLUSH, lambda *_: self.bump("flush"))
        g.on(WAIT, self.waited16)
        g.on(MARK, lambda *_: 0)
        g.on(0x02311548, self.error)
        g.on(0x012E40F4, lambda *_: 0)                      # debug switches off
        g.on(0x02312F18, self.map)                          # map for the CPU
        g.on(0x02313520, lambda *_: 0)                      # unmap
        g.on(0x011F7820, lambda *_: self.bump("clock"))     # engine clock and power switches
        g.on(0x012B6094, lambda *_: 7)                      # task number
        g.on(0x012B6624, lambda *_: 0)
        g.on(0x011E8DE4, lambda *_: 0); g.on(0x011E8BA8, lambda *_: 0); g.on(0x011E8CA8, lambda *_: 0)
        g.on(0x022B7FD8, self.resize)
        g.on(0x022B9034, self.mix)
        g.on(0x011E1CCC, self.dsp)
        g.on(0x011E1BA0, lambda *_: self.bump("load")); g.on(0x011E1D60, lambda *_: 0)
        g.on(0x011E1DCC, lambda *_: 0)
        b = BLOCK_HOOK(lambda _u, _a, size, _d: self.bump("insn", size // 4))
        m = MEM_HOOK(self.memory)
        h1, h2 = C.c_size_t(), C.c_size_t()
        g.keep += [b, m]
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h1), 8, b, None, 1, 0))
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h2), 1024 | 2048, m, None, 1, 0))

    def bump(self, key, n=1):
        self.count[key] = self.count.get(key, 0) + n
        return 0

    def memory(self, _u, kind, a, size, _v, _d):
        self.bump("io" if a >= 0xFFF00000 else "read" if kind == 16 else "write", size)

    def error(self, a, *_): raise RuntimeError("stock error: " + self.g.get(a, 40).split(b"\0")[0].decode())

    def waited16(self, _bits, out, *_):
        self.g.u32(out, 0)
        return self.bump("wait")

    def map(self, *_):
        g, sp = self.g, self.g.reg(12)
        a, handle = g.w32(sp + 8), g.w32(sp + 12)
        g.u32(a, 0x9000000); g.u32(handle, 1)
        return self.bump("map")

    def yc(self, a):
        w = struct.unpack("<12I", self.g.get(a, 48))
        return dict(at=w[2] | w[3] << 32, stride=w[7], width=w[8] // 2, lines=w[9], bytes=w[8] * w[9])

    def job(self, engine, src, dst, **more): self.jobs.append(dict(engine=engine, src=src, dst=dst, **more))

    def resize(self, _frame, _r1, src, dst):
        self.job("RESIZE", [self.yc(src)], [self.yc(dst)])
        self.bump("flush"); self.bump("wait")
        return 1

    def mix(self, _frame, cfg, srcs, _n):
        g, sp = self.g, self.g.reg(12)
        src = [g.w32(srcs + 4 * i) for i in range(5)]
        self.job("MIX", [self.yc(s) if s else None for s in src], [self.yc(g.w32(sp))])
        self.bump("flush"); self.bump("wait")
        return 1

    def dsp(self, cmd, size, *_):
        g = self.g
        at = g.w32(cmd)
        self.job("DSP", [], [], words=[hex(x) for x in struct.unpack(f"<{size // 4}I", g.get(at, size))])
        return self.bump("flush")


def picture(p, n, clarity, width, lines, aspect=0, size=0):
    """One developed photo in memory, ready for Clarity."""
    g = p.g
    p.photo(n, clarity)
    at = PHOTOS + n * STRIDE
    g.u8(at + 0xD46, aspect); g.u8(at + 0x8DA, size)
    ctx = CTX + n * 0x100
    g.put(STOP + 0x200, struct.pack("<I", 0xE12FFF1E))
    g.u32(ctx + 8, STOP + 0x200)                            # progress callback
    g.u8(ctx + 0x46, 1)                                     # allowed to run
    # image record: kind, owner, address, stride, width in bytes, lines, flags
    g.put(at + 296, struct.pack("<12I", 0, 0, 0x80000000, 1, 0, 0, 0, (width * 2 + 63) & ~63, width * 2, lines, 0x01000000, 0))
    return at


# The DSP takes plain addresses, so its traffic comes from what it reads and writes (MB: read, write).
FULL, MAP = 12288 * 9216 * 2 / 1e6, 3072 * 2304 * 2 / 1e6
DSP = {93: (0, MAP), 97: (2 * FULL, FULL), 100: (MAP, MAP), 102: (2 * FULL, FULL)}


def traffic(op, job):
    if job["engine"] == "DSP": return DSP[op]
    src = [x for x in job["src"] if x and x["bytes"]]
    if len(src) > 1:                                        # unused mixer inputs all point at the constant map
        src = [x for x in src if [y["at"] for y in src].count(x["at"]) == 1]
    return tuple(sum(x["bytes"] for x in k) / 1e6 for k in (src, job["dst"]))


def run(p, n):
    rows = []
    for op in range(89, 103):
        before, jobs = dict(p.count), len(p.jobs)
        got = p.g.call(HANDLERS[op], CTX + n * 0x100, op)
        assert not got, f"stage {op} returned {got:#x}"
        moved = [traffic(op, j) for j in p.jobs[jobs:]]
        rows.append(dict(op=op, free=p.free(), engine=p.jobs[jobs]["engine"], jobs=len(moved),
                         read_mb=sum(r for r, _ in moved), write_mb=sum(w for _, w in moved),
                         **{k: v - before.get(k, 0) for k, v in p.count.items() if k in SHOWN}))
    return rows


SHOWN = ("insn", "read", "write", "flush", "wait", "map")


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--stock-ram", type=Path, required=True)
    a.add_argument("--cfgdata", type=Path, required=True)
    a.add_argument("--lib", required=True)
    a.add_argument("--json", type=Path)
    a = a.parse_args()
    ram, cfg, seen = a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), {}
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        for clarity in [v for v in range(-5, 6) if v]:
            p = Profile(Guest(lib, ram, cfg))
            p.g.call(0x022912A4, 0)
            picture(p, 2, clarity & 0xFF, 11808, 8754)
            seen[clarity] = run(p, 2)
    rows = seen[3]
    keys = ("read_mb", "write_mb", "jobs", "flush", "wait", "map")
    assert all([[r[k] for k in keys] for r in v] == [[r[k] for k in keys] for r in rows] for v in seen.values())
    print("stage engine  jobs  MB read  MB written  CPU instructions  CPU bytes read/written  flushes  waits  free blocks")
    for r in rows:
        print(f"{r['op']:5} {r['engine']:7} {r['jobs']:4} {r['read_mb']:8.1f} {r['write_mb']:11.1f} {r['insn']:17,}"
              f" {r['read']:14,}/{r['write']:<9,} {r['flush']:6} {r['wait']:6} {r['free']:9}")
    total = {k: sum(r[k] for r in rows) for k in ("jobs", "read_mb", "write_mb", "insn", "read", "write", "flush", "wait")}
    print("total", {k: round(v) for k, v in total.items()})
    print("CPU instructions for Clarity -5 to +5:", *(sum(r["insn"] for r in v) for v in seen.values()))
    if a.json:
        a.json.write_text(json.dumps(seen, indent=1))


if __name__ == "__main__":
    main()
