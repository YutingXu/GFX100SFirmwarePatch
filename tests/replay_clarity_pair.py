"""Two photos in Clarity at the same time, on both packaged slots, with stock 2.13 code.

  python3 tests/replay_clarity_pair.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Two workers run the stock stage handlers 89 to 102. They switch at random points, wait on the stock
locks, and share the stock memory pool, resizer, mixer and DSP. Every hardware job must get exactly
what the same photo gets when it runs alone on stock: same sizes, geometry, tables and buffers.
Stock keeps two photos apart with pools of one per engine. Three photos would run out of memory and
wait for ever, which is why AHEAD never lets a third job start (tests/replay_clarity.py).
The engines are modelled as busy times. No picture is computed here.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import hashlib
import random
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CPSR, LR, PC, SP, STACK, STOP, CODE_HOOK, Guest, library  # noqa: E402
from tests.replay_clarity import CTX, PHOTOS, STRIDE, Camera  # noqa: E402
from tests.profile_clarity import HANDLERS, picture  # noqa: E402
from tests import clarity_timing as timing  # noqa: E402

OPS = range(89, 103)
MIXER_STATE = 0x02954660
WIDTH, LINES = 11808, 8754                                  # the developed photo with its margins
MB = 1 << 20


INPUT, INPUT_SIZE = 0xE0000000, 0x8000000                   # developed photo n: outside pool and table values


def g_owner(g, photo): return struct.unpack("<H", g.get(PHOTOS + photo * STRIDE + 0x2C, 2))[0]


class Collision(Exception):
    pass


class Worker:
    def __init__(self, n, photo, start):
        self.n, self.photo, self.clock, self.ops = n, photo, start, list(OPS)
        self.regs, self.block, self.job, self.jobs, self.op, self.spans, self.starved = None, None, None, [], None, [], 0


class Pair:
    """A few stock engine calls are replaced: the ones that touch hardware registers."""

    def __init__(self, g, speed=2000 * MB, strict=True):
        self.g, self.strict, self.speed = g, strict, speed
        self.c = Camera.__new__(Camera)                     # its helpers, without its lock stubs
        self.c.g, self.c.drive, self.c.waits = g, 0, 0
        g.u32(0x038EBD20 + 0x898, PHOTOS)
        self.now = self.saved = None
        self.overlap = self.idle = 0
        self.locks, self.engine, self.windows, self.log = {}, {}, {}, []
        for a in (0x012B92F0, 0x023221C8, 0x012E40F4, 0x02313520, 0x011F7820, 0x012B6624, 0x011E8DE4,
                  0x011E8BA8, 0x011E8CA8, 0x011E1D60, 0x0128F5C8, 0x021E3DF4, 0x0119E224):
            self.on(a, lambda *_: 0)
        self.on(0x02311548, self.error)
        self.on(0x02312F18, self.map)
        self.on(0x012B6094, lambda *_: self.now.n if self.now else 1)
        self.on(0x012B6834, self.take)
        self.on(0x012B6884, self.give)
        self.on(0x012B60A4, self.sleep)
        self.on(0x012B64BC, self.wait)
        self.on(0x022922F4, self.queue)                     # its place in the memory queue
        # Resizer: open takes stock lock 4, then the geometry, then the start with addresses.
        self.on(0x0128F474, lambda *_: self.take(4))
        self.on(0x0128F518, lambda *_: self.give(4))
        self.on(0x012904F8, lambda a, *_: self.config("RESIZE", g.get(a, 0x50) + g.get(a + 0x54, 0x100)))
        self.on(0x0128F6A0, lambda a, *_: self.start("RESIZE", g.get(a, 48)))
        # Mixer: stock open and close run. The job record and both tables are read when it is set up.
        self.on(0x021E43BC, self.mix)
        self.on(0x021E44D0, lambda *_: self.start("MIX", b""))
        self.on(0x021E45CC, self.mixed)
        # DSP: open takes stock lock 126.
        self.on(0x011E1BA0, lambda *_: self.take(126))
        self.on(0x011E1DCC, lambda *_: self.give(126))
        self.on(0x011E1CCC, self.dsp)
        cb, h = CODE_HOOK(lambda *_: self.fetched()), C.c_size_t()
        g.keep.append(cb)
        g.ok(g.lib.uc_hook_add(g.uc, C.byref(h), 4, cb, None, 0x02292060, 0x02292060))
        self.table, self.rnd, self.workers = {}, None, []

    # Tasks -----------------------------------------------------------------------------------
    def on(self, address, fn):
        """`fn` replaces a stock call and returns r0, or None to stop this worker and ask again later.
        The slice ends here, so that a call never runs twice."""
        def hook(_uc, _pc, _size, _data):
            if self.saved: return
            try:
                r = fn(*(self.g.reg(66 + i) for i in range(4)))
            except Exception as e:                          # Python drops what a callback raises
                self.bad(f"test fault {e!r}")
                r = 0
            if r is not None:
                self.g.reg(66, r)
                self.g.reg(PC, self.g.reg(LR))
            if self.now is None:                            # a plain call from the test itself
                assert r is not None
                return
            self.saved = self.context()
            self.g.lib.uc_emu_stop(self.g.uc)
        cb, h = CODE_HOOK(hook), C.c_size_t()
        self.g.keep.append(cb)
        self.g.ok(self.g.lib.uc_hook_add(self.g.uc, C.byref(h), 4, cb, None, address, address))

    def context(self): return [self.g.reg(i) for i in (*range(66, 79), SP, LR, PC, CPSR)]

    def take(self, n, *_):
        if self.now is None: return 0
        owner = self.locks.get(n)
        if owner and owner is not self.now:
            self.now.block = ("lock", n)
            return None
        self.locks[n] = self.now
        return 0

    def give(self, n, *_):
        if self.now is None: return 0
        self.locks[n] = None
        for w in self.workers:
            if w.block == ("lock", n):
                w.block, w.clock = None, max(w.clock, self.now.clock)
        return 0

    def sleep(self, ms, *_):
        w = self.now
        if w is None: return 0
        if w.block == "slept":
            w.block = None
            return 0
        w.block = "sleep"
        w.clock += ms * 1e-3
        return None

    def queue(self, *_): return 0

    def wait(self, _bits, out, *_):
        w = self.now
        if w.job is None:                                   # waiting for memory
            if w.block == "slept":
                w.block = None
                return 0
            w.block, w.starved, self.idle = "sleep", w.starved + 1, self.idle + 1
            if self.idle > 3000: self.bad("the jobs wait for each other's memory for ever")
            w.clock += 1e-3
            return None
        engine, end = w.job
        if w.clock < end:
            w.block, w.clock = "engine", end
            return None
        self.g.u32(out, 0)
        if engine == "MIX": self.g.u8(MIXER_STATE, 3)       # what its interrupt does
        w.job = None
        self.engine[engine] = None
        return 0

    # Engines ---------------------------------------------------------------------------------
    def bad(self, text):
        self.log.append(text)                               # raised after the slice, not in a callback

    def error(self, a, *_):
        self.bad(f"photo {self.now.photo} stage {self.now.op}: stock error "
                 + self.g.get(a, 40).split(b"\0")[0].decode())
        return 0

    def map(self, _pool, _r1, lo, _hi):
        """One window per photo, at the same offset in it."""
        g, sp = self.g, self.g.reg(SP)
        g.u32(g.w32(sp + 8), 0x9000000 + self.now.photo * 0x100000); g.u32(g.w32(sp + 12), 1)
        self.windows[self.now.photo] = lo
        return 0

    def fetched(self):
        """Stock looked up one picture of the pool. Remember where it is."""
        g = self.g
        w = struct.unpack("<12I", g.get(g.reg(70), 48))
        key = (g.reg(71) & 0xFFFF, g.reg(72))
        self.table.pop(key, None)
        if any(w): self.table[key] = (w[2], w[6])

    def names(self, raw):
        """Replace buffer addresses by the picture they belong to."""
        g, own = self.g, g_owner(self.g, self.now.photo)
        held = [(INPUT + self.now.photo * INPUT_SIZE, INPUT_SIZE, ("input", 0))]
        for (owner, kind), (at, size) in reversed(self.table.items()):
            held.append((at, size, ("own" if owner == own else "OTHER", kind)))
        held.sort(key=lambda h: h[2][0] == "OTHER")
        out = []
        for i in range(0, len(raw) - 3, 4):
            v = struct.unpack_from("<I", raw, i)[0]
            out.append(next(((who, v - at) for at, size, who in held if at <= v < at + size), v))
        return out

    def config(self, engine, raw, table=b""):
        busy = self.engine.get(engine)
        if busy: self.bad(f"photo {self.now.photo} stage {self.now.op} set up the {engine} while photo {busy} used it")
        self.now.setup, self.now.lut = raw, table
        return 0

    def mix(self, desc, *_):
        g = self.g
        state = g.r8(MIXER_STATE)
        if state not in (1, 4): return -14
        window = 0x9000000 + self.now.photo * 0x100000
        job = bytearray(g.get(desc, 0xB0))
        job[0x91:0x94] = bytes(3)                           # stock copies a byte with three unset ones
        self.config("MIX", job, g.get(window, 0x400))
        g.u8(MIXER_STATE, 4)
        return 0

    def mixed(self, *_):
        if self.g.r8(MIXER_STATE) not in (2, 3, 4): return -14
        self.g.u8(MIXER_STATE, 1)
        return 0

    def dsp(self, cmd, size, *_):
        window = 0x9000000 + self.now.photo * 0x100000
        self.config("DSP", self.g.get(self.g.w32(cmd), size), self.g.get(window + 0x400, 0x100))
        return self.start("DSP", b"")

    def start(self, engine, raw):
        w, self.idle = self.now, 0
        if engine == "MIX": self.g.u8(MIXER_STATE, 2)
        if self.engine.get(engine): self.bad(f"{engine} started twice")
        self.overlap += any(v for k, v in self.engine.items() if k != engine)
        self.engine[engine] = w.photo
        w.jobs.append((w.op, engine, w.lut, *self.names(w.setup + raw)))
        seconds = JOB_MB[w.op][sum(1 for j in w.jobs if j[0] == w.op) - 1] * MB / self.speed
        if self.rnd: seconds *= self.rnd.choice((0.001, 0.1, 1, 3))
        w.job = (engine, w.clock + seconds)
        w.hold = self.rnd.choice((0, 10, 100, 400)) if self.rnd and self.rnd.storm else 0
        w.spans.append((engine, w.op, w.clock, w.clock + seconds))
        return 0

    # Run -------------------------------------------------------------------------------------
    def run(self, workers, rnd=None):
        g, self.workers, self.table, self.rnd = self.g, workers, {}, rnd
        while True:
            live = [w for w in workers if w.ops or w.regs]
            ready = [w for w in live if not (isinstance(w.block, tuple))]
            if not live: break
            if not ready: raise Collision("both workers wait for each other")
            if rnd and rnd.storm:                           # any order the camera's four cores could produce
                w = rnd.choice(ready)
                if w.block == "engine" and w.hold and len(ready) > 1:
                    w.hold -= 1
                    continue
                w.clock = max(w.clock, min(x.clock for x in ready))
            else:
                w = min(ready, key=lambda w: (w.clock, w.n))
            self.now = w
            if w.block == "sleep": w.block = "slept"
            elif w.block == "engine": w.block = None
            if w.regs is None:
                w.op = w.ops.pop(0)
                w.regs = [CTX + w.photo * 0x100, w.op] + [0] * 11 + [STACK - w.n * 0x8000, STOP, HANDLERS[w.op], 0x13]
            for i, v in zip((*range(66, 79), SP, LR, CPSR), w.regs[:15] + w.regs[16:]): g.reg(i, v)
            steps = rnd.choice((7, 40, 200, 1000, 4000)) if rnd else 0
            g.ok(g.lib.uc_emu_start(g.uc, w.regs[15], STOP, 0, steps))
            w.regs, self.saved = self.saved or self.context(), None
            if self.strict and self.log: raise Collision(self.log[0])
            if len(self.log) > 50: raise Collision("many errors")
            w.clock += (steps or 2000) * 1e-9 * (rnd.choice((0.2, 1, 5)) if rnd else 1)
            if w.regs[15] == STOP:
                if w.regs[0]: self.bad(f"photo {w.photo} stage {w.op} returned {w.regs[0]:#x}")
                w.regs = None
        self.now = None


# Megabytes each job moves, in order, for the largest picture (tests/profile_clarity.py).
FULL = 12288 * 9216 * 2 / MB
JOB_MB = {89: (194 + 204, FULL + 4), 90: (4, ), 91: (1, ), 92: (1, ), 93: (14, ), 94: (4, ), 95: (1, 14),
          96: (1, 4, FULL + 14), 97: (3 * FULL, ), 98: (FULL + 4, 4, 1), 99: (1, 14), 100: (28, ),
          101: (2 * FULL + 32, ), 102: (3 * FULL, )}


SHAPES = [(aspect, size) for aspect in range(8) for size in range(3)]


def fresh(lib, ram, cfg, card=None, slot="a", option=0, **kw):
    g = Guest(lib, ram, cfg, card, slot)
    p = Pair(g, **kw)
    g.call(0x022912A4, 0)                                   # stock pools for still pictures
    if card:
        val = g.sym["gfx_pro_native_menus_get_val"]
        g.call(val, 0)
        g.run(0x0215DEBC, STOP, (0x7DD, option))
        assert g.call(val, 8) == option
    return p


def close(p):
    p.g.lib.uc_close.argtypes = [C.c_void_p]
    p.g.lib.uc_close(p.g.uc)


def shoot(p, *shots, rnd=None):
    """shots: (photo, clarity, start time[, aspect, size])."""
    workers = []
    for n, clarity, start, *shape in shots:
        at = picture(p.c, n, clarity & 0xFF, WIDTH, LINES, *shape)
        p.g.u32(at + 296 + 8, INPUT + n * INPUT_SIZE)
        workers.append(Worker(n, n, start))
    p.run(workers, rnd)
    for n, *_ in shots:
        p.g.call(0x022F3E68, CTX + n * 0x100, 83, 20)       # JPEG made
    if p.strict: assert p.c.free() == 93, "a memory block leaked"
    return workers


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("card", type=Path)
    a.add_argument("--stock-ram", type=Path, required=True)
    a.add_argument("--cfgdata", type=Path, required=True)
    a.add_argument("--lib", required=True)
    a.add_argument("--seeds", type=int, default=24)
    a = a.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    levels = [v for v in range(-5, 6) if v]
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)

        def alone(clarity, *shape, **kw):
            p = fresh(lib, ram, cfg, **kw)
            jobs = shoot(p, (1, clarity, 0.0, *shape))[0].jobs
            close(p)
            return jobs

        want = {v: alone(v) for v in levels}
        assert all(len(j) == 21 for j in want.values())
        print("stock, one photo: 21 hardware jobs for each Clarity value,",
              len({str(j) for j in want.values()}), "different sets")
        for shape in SHAPES:
            assert alone(3, *shape) == want[3], "stock works on the full picture, whatever the shape"
        print("stock, one photo: same jobs for all", len(SHAPES), "shapes and sizes")

        def together(seed, count=2, **kw):
            rnd = random.Random(seed)
            rnd.storm = seed % 2 == 1                       # any order four cores could produce
            level = [rnd.choice(levels) for _ in range(count)]
            gap = 0.0 if rnd.storm else rnd.choice((0.0, 0.01, 0.2, 0.6))
            p = fresh(lib, ram, cfg, **kw)
            try:
                got = shoot(p, *((n + 1, v, n * gap) for n, v in enumerate(level)), rnd=rnd)
                if [w.jobs for w in got] != [want[v] for v in level]: p.log.append("wrong job contents")
            except Collision as e:
                p.log.append(str(e))
            close(p)
            return p.log[:1], p.overlap

        def pairs(**kw):
            runs = [together(seed, **kw) for seed in range(a.seeds)]
            assert not any(log for log, _ in runs), [log for log, _ in runs if log]
            overlap = sum(n for _, n in runs)
            assert overlap, "no run had two engines busy at once"
            return f"{a.seeds} of {a.seeds} runs with two photos match, two engines busy together {overlap} times"

        print("stock:", pairs())
        three = [together(seed, 3)[0] for seed in range(1, 12, 2)]
        assert all(three), "three jobs were expected to hang"
        print("stock, three photos forced in at once:", three[0][0])
        for slot in "ab":
            for option in (0, 1):
                kw = dict(card=a.card, slot=slot, option=option)
                for v in levels: assert alone(v, **kw) == want[v]
            print(f"slot {slot}: AHEAD:", pairs(**kw))
        # Stock's own timing recorder, read back with tests/clarity_timing.py.
        p = fresh(lib, ram, cfg)
        g = p.g
        p.on(0x012B720C, lambda out, *_: g.u32(out, int(p.now.clock * 100)) or 0)
        p.on(0x0005A7BC, lambda _n, out, *_: g.u32(out, 540000 - int(p.now.clock * 54e6) % 540000) or 0)
        g.u32(timing.BUFFER + 0x20, 0); g.u32(0x01A3F2A8, timing.BUFFER); g.u32(0x019F8170, 1)
        w = shoot(p, (1, 3, 0.0), (2, 3, 0.3))
        raw = g.get(timing.BUFFER, timing.SIZE)
        close(p)
        got = [s for s in timing.spans(raw) if s[0] != "stage"]
        true = sorted((a * 1000, b * 1000) for x in w for _, _, a, b in x.spans)
        assert len(got) == len(true) == 42 and len(timing.spans(raw)) == 42 + 28
        assert all(abs(x - y) < 0.1 for (_, *s), t in zip(got, true) for x, y in zip(s, t))
        print("stock timing recorder reads back; model:", timing.report(raw).splitlines()[0])
        base = None
        for gap in (None, 0.3, 0.6, 1.0):                   # in units of one job, engines at one speed
            p = fresh(lib, ram, cfg)
            last = shoot(p, (1, 3, 0.0), *(() if gap is None else ((2, 3, gap * base),)))[-1].spans[-1][3]
            close(p)
            base = base or last
            if gap: print(f"model: second photo started {gap:.1f} job later, both done after {last / base:.2f} jobs")


if __name__ == "__main__":
    main()
