"""Run stock's frame memory calls with and without the --mem-watch counters. Offline.

SPDX-License-Identifier: GPL-2.0-only

  python3 tests/replay_mem_watch.py BUILD_FOLDER        needs GFX_STOCK_RAM and GFX_UNICORN_LIB

Both runs use the same build and the same calls. The control run has stock's two calls back. Everything stock
writes, every return value and every saved register must match. The counters must match an independent record.
"""
import collections, json, random, struct, sys
from pathlib import Path
import arm_guest
from arm_guest import C, E, L

STILL_OPEN, SLOT_OPEN, CLOSE = 0x02293644, 0x02293880, 0x0229263C
MOVIE_TAKE, MOVIE_DONE, SCRATCH, QUEUES = 0x02294CDC, 0x02294ED0, 0x07D00000, 0x78B06000
SITES = {0x02294E1C: "wait", 0x02294EBC: "done"}


class Guest(E):
    def __init__(s, kit, slot, watch):
        super().__init__()
        m = json.loads((kit/"manifest.json").read_text()); s.at = int(m["mem_watch"]["address"][slot], 16)
        b = kit/"_build"
        for r in m["regions"]:
            f = b/r["file"]
            if f.exists(): s.w(int(r["address"], 16), f.read_bytes()[:r["size"]])
        for w in m["words"]:
            a, old, new = (int(w[k], 16) for k in ("address", "old", "new"))
            assert s.r32(a) == old, hex(a)
            if w["name"].startswith("mem_watch_") and not watch: continue
            if a < 0x04600000: s.w32(a, new)
        s.w32(0x00898FF8, 0x00899000+0x400*slot)
        s.w(s.at, bytes(292))
        s.ck(L.uc_mem_map(s.u, C.c_uint64(QUEUES), C.c_size_t(0x2000), 3))
        for a in (0x012B6834, 0x012B6094, 0x012B64BC, 0x012B6624, 0x02311548, 0x02313880, 0x02312F18, 0x012E40F4, 0x023221C8): s.stub(a)
        for a in (0x02294990, 0x022949C4): s.stub(a)     # the wait list. It stores unaligned, which Unicorn refuses here
        # stock's release returns a value of its own. Make it visible, with every register it may change, changed.
        s.w32(0x012B6884, 0xE3A00000, 0xE3A01011, 0xE3A02022, 0xE3A03033, 0xE3A0C044, 0xE12FFF1E)
        s.events = collections.Counter(); s.count = 0
        s.w32(0x0007C138, 500000); s.w32(0x0007C18C, 900000)
        for a, what in SITES.items():
            s.hook(lambda u, pc, n, c, what=what: s.event(what, pc), a, a)

        # nobody returns still buffers here, so a waiting still request ends with stock's wait error
        s.hook(lambda u, pc, n, c: s.reg("r0", 5), 0x022931C8, 0x022931C8)
        s.hook(lambda u, pc, n, c: s.give_back(s.reg("r4")), 0x02294E44, 0x02294E44)

    def give_back(s, t):
        """Another task returns the oldest buffer of this type while stock's task waits."""
        base = QUEUES+0xB4*t; _, first, following, used, size = s.queue(t)
        for item in s.held:                              # the caller's record: buffer number from 1, buffers taken at +0x38
            if item[0] == "movie" and item[2] == t and s.r32(item[1]) & 0xffff == first+1:
                n = s.r32(item[1]+0x38); s.held.remove(item); break
        else: raise AssertionError(f"type {t} waits, but nobody holds its first buffer: {s.queue(t)} {[(s.r32(i[1],2),s.r32(i[1]+0x38)) for i in s.held if i[2]==t and i[0]=="movie"]}")
        s.w(base+0x14+first, bytes(n)); used -= n; first = (first+n) % size
        while first != following and not s.r8(base+0x14+first): first = (first+1) % size
        s.w32(base+4, first); s.w32(base+12, used)

    def event(s, what, pc):
        k = s.reg("r4") & 255
        if what == "done": what = "granted" if s.reg("r6") & 255 else "movie_refused"
        s.events[what, k] += 1

    def rows(s):
        a, b = s.r32(0x039A6D38, 2)
        return [s.r(t+56*i, 56) for t, n in ((0x0399DB70, a), (0x0399FBD0, b)) for i in range(n)], a, b

    def queue(s, t): return s.r32(QUEUES+0xB4*t, 5)


def run(kit, slot, watch, mode, seed, steps):
    g = Guest(kit, slot, watch); rng = random.Random(seed); g.w(0x0399B348, bytes([mode]))
    peak = collections.Counter(); kib = most = 0; top = [0, 0]; moviepeak = collections.Counter(); returns = []; held = g.held = []; low = 500000; cost = 0
    movie = mode == 5
    if movie:
        g.w(0x02FECD64, b"\6")
        for t in range(33):
            n = g.r32(0x02734DA0+264*6+8*t); g.w32(0x02D88A6C+4*t, QUEUES+0xB4*t); g.w32(QUEUES+0xB4*t, 0, 0, 0, 0, n)
    pairs = g.r(0x02720F40, 68); pairs = pairs[:pairs.index(0x21, 0)] if 0x21 in pairs[::2] else pairs
    mapped = set(pairs[::2])                             # these types are still pools underneath
    types = [t for t in range(33) if movie and 0 < g.queue(t)[4] <= 32]
    pools = [p for p in range(0x1B, 0x67)]+[1, 5, 12]
    def saved():
        for i in range(4, 11): g.reg(f"r{i}", 0x1000*i+i)
    def back(): return [g.reg(f"r{i}") for i in range(4, 11)]+[g.reg("sp")]
    for k in range(steps):
        saved(); x = rng.random(); at = SCRATCH+64*(k % 2000)
        if rng.random() < .01: low = rng.randrange(100000, 500000); g.w32(0x0007C138, low)
        if movie and x < .5 and types:
            t = rng.choice(types); g.w(at, bytes(64))
            size = 1                    # one buffer. Stock's own queue can lose count when it mixes sizes
            r = g.call(MOVIE_TAKE, t, int(t in mapped or rng.random() < .3), size, at, count=600000)
            if r & 255: held.append(("movie", at, t)); moviepeak[t] = 0 if t in mapped else max(moviepeak[t], g.queue(t)[3])
        elif x < .8 or not held:
            p = rng.choice(pools); g.w(at, struct.pack("<h2xI8x", rng.randrange(1, 9), 0)+bytes(48))
            r = g.call(STILL_OPEN, at, p, rng.randrange(3), 0, int(rng.random() < .7), 0, SCRATCH-256, count=600000)
            if r: held.append(("still", at, p))
        else:
            kind, a, p = held.pop(rng.randrange(len(held)))
            if kind == "still": r = g.call(CLOSE, a, p, rng.randrange(3), 0, count=600000)
            else: r = g.call(MOVIE_DONE, a, count=600000)
        returns.append((r, back()))
        rows, a, b = g.rows(); top = [max(top[0], a), max(top[1], b)]
        c = collections.Counter(v[2] for v in rows)
        for p, n in c.items(): peak[p] = max(peak[p], n)
        most = max(most, sum(struct.unpack_from("<I", v, 0x20)[0] >> 10 for v in rows))
    for w in json.loads((kit/"manifest.json").read_text())["words"]:      # the calls themselves may differ
        if w["name"].startswith("mem_watch_"): g.w32(int(w["address"], 16), int(w["old"], 16))
    size = 0x07C00000
    a, b = g.at, g.at+292
    state = g.r(0, a)+g.r(b, size-b)+g.r(SCRATCH, 0x40000)+g.r(QUEUES, 0x2000)
    return g, state, returns, dict(peak=peak, rows=top, kib=most, movie={t: n for t, n in moviepeak.items() if n})


def decode(b):
    h = struct.unpack_from("<7I", b); m = struct.unpack_from("<132H", b, 28)
    return dict(magic=h[0], bytes=h[2], seq=h[3], calls=h[4], heap=h[5:7],
                movie={i: m[4*i:4*i+4] for i in range(33) if any(m[4*i:4*i+4])})


def main():
    kit = Path(sys.argv[1])
    for slot in (0, 1):
        for mode, seed, steps in ((0, 1, 1500), (0, 2, 1500), (6, 3, 800), (5, 4, 1500), (5, 5, 1500)):
            g0, s0, r0, _ = run(kit, slot, False, mode, seed, steps)
            g1, s1, r1, t = run(kit, slot, True, mode, seed, steps)
            assert r0 == r1, "a return value or saved register differs"
            if s0 != s1:
                i = next(i for i in range(len(s0)) if s0[i] != s1[i]); raise AssertionError(f"stock memory differs near {i:#x}")
            assert g0.r(g0.at, 292) == bytes(292) and g0.events == g1.events
            w = decode(g1.r(g1.at, 292)); ev = g1.events; bad = collections.defaultdict(dict)
            if mode != 5:                                    # still pools have no taps, so nothing may be counted
                assert g1.r(g1.at, 292) == bytes(292); print(f"PASS slot {'AB'[slot]} mode {mode}: {steps} still calls as stock, counters untouched"); continue
            assert w["magic"] == 0x574D454D and w["bytes"] == 292 and not w["seq"] & 1
            for (what, k), n in ev.items(): bad[what][k] = n
            for i, (p, all_, waits, refused) in w["movie"].items():
                assert p == t["movie"][i] and waits == bad["wait"].get(i, 0) and refused == bad["movie_refused"].get(i, 0), (i, p, t["movie"][i])
            assert set(t["movie"]) <= set(w["movie"])
            print(f"PASS slot {'AB'[slot]} mode {mode}: {steps} calls, {w['calls']} counted, movie types {len(w['movie'])}, "
                  f"{sum(bad['wait'].values())} waits, {sum(bad['movie_refused'].values())} refused")


if __name__ == "__main__":
    main()
