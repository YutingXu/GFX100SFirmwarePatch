"""Photos and Live View on the one mixer, on both packaged slots, with stock 2.13 code.

  python3 tests/replay_clarity_mixer.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock has no lock between a photo's mixer job (0x022B9034) and Live View's (0x0238CD98, end 0x0238D154). The lock acts
with CLARITY SPEED on AHEAD, and after a change to OFF until the photos that AHEAD let start early are done.
1. Two photo jobs and three frames of Live View. One side stops after every single instruction in turn while the
   other goes on, then random slices. Every job must run once, to its end, with its own settings. With AHEAD, with a
   change to OFF at that instruction while an early photo is worked on, and with a change from OFF to AHEAD.
2. OFF: both sides make the same stock calls with the same arguments in the same order as in stock, changing over
   after every call and in random orders. No wait, and no use of the lock.
3. The mixer never answers a photo or Live View, Live View hangs while closing it (in a poll, or in stock's endless
   loop when the clock can't be switched off, once or for good), or it was left open. Live View leaves its frames
   unmixed. A photo gives up once a turn lasts 10 s, and AHEAD then stays out. Each case has 4 photos on AHEAD, or after
   a change to OFF with an early one in work: all are left out and counted, with no stock call or system error. After a
   change to OFF 4 more make the same stock calls, with the same errors, as 4 photos in stock. So stock's error exit
   closes the mixer there: from state 1 or 4 only the first of them fails, from 2 or 3 all do, and if the clock can't
   be switched off the first one never returns, as in stock. If only the lock wasn't given back, all photos are complete.
   A photo waits longer if turns do end, and a turn may end just at the limit, also stopped after each instruction of its
   closing: every job is then complete or counted.
4. Live View may wait for one photo job, not for several in a row, with the times measured on the camera.
5. AHEAD must not start in the modes in which Live View uses the mixer, also if the mode changes while Clarity
   computes. Counted once per photo.
6. Which photo started early: from stock's own gate and its list of unfinished photos.
The control is stock itself: there the two must be seen to clash, or this test finds nothing.
Stock's functions and driver run here. Modelled: the registers, power, interrupt line, task switch and clock.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import collections
import contextlib
import ctypes as C
import random
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CODE_HOOK, CPSR, LR, PC, SP, STOP, TASK, Guest, library  # noqa: E402
from tests.replay_clarity import Camera  # noqa: E402

PHOTO_JOB, LIVE_JOB, LIVE_END, IRQ, STATE = 0x022B9034, 0x0238CD98, 0x0238D154, 0x021E3EE4, 0x02954660
PHOTO_SET, LIVE_SET, STEPS, DATA, LIVE_DONE = 0x02A2FE90, 0x02A5F384, 0x0005C104, 0x08100000, STOP + 0x800
LIVE, UI, LIST = 0x032BD278, 0x01C97EB8, 0x038E6E18
FIELDS = ("owner", "back", "refused", "refused_photo", "photo_waits", "live_waits", "photo_gave_up", "live_skipped",
          "live_gave_up", "live_mode", "live_jobs", "live_longest", "live_waiting", "on", "after", "early_photos", "early_last", "stock_met", "early", "early32", "early64", "early96", "turns", "gave_up_on", "jobs_failed")
NEVER = 1 << 40
# The mixer jobs of one photo with CLARITY +5, from the camera's own marks: 6, 1, 21, 1, 6, 333, 1, 21 and 332 ms, in steps of 10 ms
REAL = [1, 1, 3, 1, 1, 34, 1, 3, 34]


class Side:
    def __init__(self, name, jobs, task=0):
        self.task, self.name, self.left, self.phase = task, name, jobs, "call" if jobs else "end"
        self.ctx, self.block, self.until, self.event, self.answers = None, None, 0, False, []


class Bench:
    def __init__(self, g):
        self.g, self.now, self.saved, self.errors = g, None, None, 0
        self.on(0x011F7820, self.clock_off); self.on(0x021E3DE8, self.stuck)
        for a in (0x021E4684, 0x021E3EC0, 0x012B92F0, 0x011E8DE4, 0x023221C8, 0x023120C8, 0x023120D8,
                  0x0119E224): self.on(a, lambda *_: 0)
        self.on(0x021E3DF4, self.idle); self.on(0x021E4578, self.idle)
        self.on(0x021E43E0, self.set_up, 0x021E4414)        # inside stock's set-up: its checks run, the registers don't
        self.on(0x021E445C, self.start)
        self.on(0x011E8BA8, lambda *_: self.line(True)); self.on(0x011E8CA8, lambda *_: self.line(False))
        self.on(0x02311548, self.error)
        self.on(0x012B6094, lambda *_: self.now.task if self.now else 1)
        self.on(0x012B65AC, self.wake); self.on(0x012B64BC, self.wait)
        self.on(0x012B60A4, self.pause)
        self.on(LIVE_DONE, self.live_done)
        self.lock, self.trace, self.calls, self.byte = g.sym.get("g_pro_clarity_mix"), None, None, {}
        if self.lock:
            g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
            for v in (0, 1):
                g.run(0x0215DEBC, STOP, (0x7DD, v))
                assert g.call(g.sym["gfx_pro_native_menus_get_val"], 8) == v
                self.byte[v] = g.r8(g.sym["g_pro_menu_state"] + 20 + 8)
        g.put(DATA, bytes(0x10000))
        for i in range(8):                                  # picture records, all different
            g.put(DATA + 0x1000 + i * 0x80, struct.pack("<32I", *(0x100 * (i + 1) + 8 * n for n in range(32))))
        rec = [DATA + 0x1000 + i * 0x80 for i in range(8)]
        g.put(DATA, bytes([1]))                             # a photo: kind, list of sources, target
        g.put(DATA + 0x100, struct.pack("<5I", rec[0], rec[1], 0, 0, 0))
        g.put(DATA + 0x200, struct.pack("<3I", 1, 0, rec[7]))   # Live View: kind and table, sources, target
        g.put(DATA + 0x300, struct.pack("<8I", rec[3], rec[4], 0, 0, rec[5], 0, 0, 0))
        self.photo_args = (0, DATA, DATA + 0x100, 2, rec[2])
        self.live_args = (DATA + 0x200, DATA + 0x300, 2, rec[6], LIVE_DONE)

    def on(self, address, fn, then=None):
        """`fn` replaces a stock call and returns r0, or None to stop this side here and ask again later."""
        def hook(*_):
            if self.saved: return
            args = [self.g.reg(66 + i) for i in range(4)]
            r = fn(*args)
            if self.trace is not None and self.now and not (r is not None and fn in (self.wait, self.pause)):
                self.trace.append((self.now.name, hex(address), args[:2], self.g.r8(STATE)))
            if r is not None:
                self.g.reg(66, r); self.g.reg(PC, then or self.g.reg(LR))
                if self.calls is None or not self.now: return
                self.calls -= 1
                if self.calls: return
            self.saved = self.context(); self.g.lib.uc_emu_stop(self.g.uc)
        cb, h = CODE_HOOK(hook), C.c_size_t()
        self.g.keep.append(cb)
        self.g.ok(self.g.lib.uc_hook_add(self.g.uc, C.byref(h), 4, cb, None, address, address))

    def context(self): return [self.g.reg(i) for i in (*range(66, 79), SP, LR, PC, CPSR)]

    @contextlib.contextmanager
    def counted(self):
        n, h = [0], C.c_size_t()
        def hook(*_): n[0] += 1
        cb = CODE_HOOK(hook)
        self.g.ok(self.g.lib.uc_hook_add(self.g.uc, C.byref(h), 4, cb, None, 1, 0))
        yield n
        self.g.lib.uc_hook_del.argtypes = [C.c_void_p, C.c_size_t]
        self.g.ok(self.g.lib.uc_hook_del(self.g.uc, h)); self.g.keep.append(cb)

    def set_up(self, at, *_): self.settings = self.g.get(at, 0xB0); return 0

    # Hardware --------------------------------------------------------------------------------
    def line(self, on): self.irq = on; return 0

    def error(self, *_): self.errors += 1; return 0
    def closing(self, how): return self.now and self.now is self.live and self.now.phase == "ending" and self.hang == how
    def clock_off(self, *_): return int(bool(self.closing("loop") or self.closing("clock") or (self.hang == "clock" and self.stuck_at)))
    def stuck(self, *_): self.now.block, self.stuck_at = "stuck", self.stuck_at or self.clock; return None

    def idle(self, *_):
        if self.closing("poll"): return self.stuck()
        if self.job:
            if self.job[1] < NEVER and self.slow == 3: self.faults[f"{self.job[0]}'s job stopped by {self.now.name}"] += 1
            self.job = None
        return 0

    def start(self, *_):
        who = self.now.name
        if self.dead == who: self.began = self.clock
        if self.job: self.faults[f"{who} started over {self.job[0]}'s job"] += 1
        kind = who.removesuffix(" 2")
        if self.settings[:0x44] != self.solo.get(kind, self.settings[:0x44]):
            self.faults[f"{who}'s job ran with other settings"] += 1
        self.solo.setdefault(kind, self.settings[:0x44])
        self.job = (who, NEVER if self.dead == who else self.clock + (self.slow if who == "Live View" else self.long[self.ran[who]] if self.long else 3))
        return 0

    # Tasks -----------------------------------------------------------------------------------
    def wake(self, task, *_): {1: self.photo, 2: self.second}[task].event = True; return 0
    def live_done(self, *_): self.live.event = True; return 0

    def wait(self, _bits, out, *_):
        if self.now.event: self.now.event = False; self.g.u32(out, 0); return 0
        self.now.block = "event"; return None

    def pause(self, ms, *_):
        if not self.now: return 0                           # a plain call from the test itself
        if self.now.block == "slept": self.now.block = None; return 0
        self.now.block, self.now.until = "sleep", self.clock + -(-ms // 10) + 1; return None

    def ready(self, s):
        if s.task and self.hang and not self.stuck_at: return False     # the photos come when Live View is stuck
        if s.block == "event" and s.event: s.block = None
        if s.block == "sleep" and self.clock >= s.until: s.block = "slept"
        return s.phase != "end" and s.block in (None, "slept")

    def go(self, s, n):
        """Run one side for up to n instructions, or until it has to wait."""
        g = self.g
        while n > 0 and self.ready(s):
            if s.ctx is None:
                if s.phase == "message":                    # Live View's own message brings it to the end call
                    s.event, s.phase, pc, args = False, "ending", LIVE_END, ()
                else: pc, args = (PHOTO_JOB, self.photo_args) if s.task else (LIVE_JOB, self.live_args)
                sp = STOP + 0x40000 + 0x4000 * s.task
                if len(args) > 4: g.u32(sp, args[4])
                s.ctx = [*args[:4], *[0] * (13 - len(args[:4])), sp, STOP, pc, TASK]
            for i, v in zip((CPSR, *range(66, 79), SP, LR), (s.ctx[16], *s.ctx[:15])): g.reg(i, v)
            self.now, self.saved = s, None
            step = min(n, 100000)
            if self.calls == 0: return
            g.ok(g.lib.uc_emu_start(g.uc, s.ctx[15], STOP, 0, step))
            n -= step
            s.ctx = self.saved or self.context()
            self.saved = None
            if s.ctx[15] != STOP: continue
            r = s.ctx[0]
            assert s.ctx[4:12] == [0] * 8 and s.ctx[13] == STOP + 0x40000 + 0x4000 * s.task, f"{s.name}: registers or stack changed"
            s.ctx = None
            if s.task:
                s.answers.append(r); s.left -= 1; s.phase = "call" if s.left else "end"
            elif s.phase == "call": s.phase, s.block = "message", "event"
            else: s.left -= 1; s.phase = "call" if s.left else "end"
        self.now = None

    def tick(self):
        """Time passes: 10 ms, and an interrupt if the job is over."""
        if self.gave_at is None and self.field("photo_gave_up"): self.gave_at = self.clock
        self.clock += 1; self.g.u32(STEPS, self.clock)
        if self.job and self.clock >= self.job[1]:
            who, self.job = self.job[0], None
            self.ran[who] += 1
            if self.irq: self.now, self.saved = None, None; self.g.call(IRQ)

    def row(self, v):
        if self.lock: self.g.u8(self.g.sym["g_pro_menu_state"] + 20 + 8, self.byte[v])

    def field(self, name): return self.g.w32(self.lock + 4 * FIELDS.index(name)) if self.lock else 0

    def play(self, pick, dead=None, photos=2, frames=3, slow=3, long=None, row=1, change=None, early=False, calls=False,
             second=0, hang=None, left_open=0, kept=False, off_after=None):
        """`second`: jobs of a second photo in its own task. `hang`: how Live View hangs while closing the mixer.
        `left_open`: the mixer's state. `kept`: Live View never gave the lock back. `off_after`: OFF once so many jobs gave up.
        `pick` yields (side, instructions), with `calls` (side, hardware calls). Returns what went wrong.
        `change` = (after how many turns, value) switches CLARITY SPEED. `early`: AHEAD let photo 2 start during 1."""
        g = self.g
        g.put(STATE, bytes(16)); g.u8(STATE, left_open); g.u32(STEPS, 1000)
        self.errors = 0
        self.hang, self.stuck_at, self.gave_at, self.began = hang, None, None, 1000
        if self.lock:
            g.put(self.lock, bytes(4 * len(FIELDS)))
            for i, n in enumerate((2, 1, 0xFFFFFFFF) if early else (1, 0xFFFFFFFF)): g.u32(LIST + 8 * i, n)
            if early: g.u32(self.lock + 4 * FIELDS.index("early"), 1 << 2)
            if row or early: g.u32(self.lock + 4 * FIELDS.index("on"), 1)
            if kept: g.u32(self.lock, 7 << 2 | 2); g.u32(self.lock + 4 * FIELDS.index("turns"), 7)
        self.row(row)
        self.photo, self.live, self.second = Side("photo", photos, 1), Side("Live View", frames), Side("photo 2", second, 2)
        self.slow, self.long = slow, long
        self.job, self.irq, self.clock, self.dead, self.settings = None, False, 1000, dead, bytes(0xB0)
        self.faults, self.ran = collections.Counter(), collections.Counter()
        for turn, (who, n) in enumerate(pick):
            if change and turn == change[0]: self.row(change[1])
            if off_after and self.field("photo_gave_up") >= off_after: self.row(0)
            self.calls = n if calls else None
            if calls: n = 100000
            for s in ((self.photo, self.live, self.second), (self.live, self.photo, self.second), (self.second, self.photo, self.live))[who]:
                if self.ready(s): self.go(s, n); break
            else:
                if self.photo.phase == self.live.phase == self.second.phase == "end": break
                if self.clock > 1000 + 4000: break          # 40 s
                self.tick()
        for s in (self.photo, self.live, self.second):
            if s.phase != "end": self.faults[f"{s.name} waits for ever"] += 1
        self.faults["photo without its result"] += sum(not a for a in self.photo.answers + self.second.answers)
        return +self.faults


def after(first, k):
    """The one side stops after k instructions. The other then goes on for as long as it can."""
    yield first, k
    while True: yield 1 - first, 100000


def slices(seed, sides=2):
    r = random.Random(seed)
    while True: yield r.randrange(sides), r.choice((1, 5, 30, 200, 1000))


def by_call(kind, first, k):
    """One side makes k hardware calls, then the other goes on. Or random turns of 1 to 6 calls."""
    r = random.Random(k)
    if kind == "alternate": yield first, k
    while True: yield (1 - first, 1000) if kind == "alternate" else (r.randrange(2), r.randint(1, 6))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        failed, stock_hangs = [], {}
        for name, card, slot in (("stock", None, "a"), ("slot a", a.card, "a"), ("slot b", a.card, "b")):
            b = Bench(Guest(lib, ram, cfg, card, slot))
            b.solo = {}
            length = []
            for f, side in ((0, dict(photos=2, frames=0)), (1, dict(photos=0, frames=3))):
                with b.counted() as n: fault = b.play(after(f, 100000), **side)
                assert not fault, (name, "alone", fault)
                length.append(n[0])
            cases = [(f, k) for f in (0, 1) for k in range(length[f] + 1)] + [("random", s) for s in range(300)]
            for text, how in (("AHEAD", {}),) if not card else (("AHEAD", {}), ("AHEAD to OFF, early photo", dict(change=(1, 0), early=True)),
                                                                ("OFF to AHEAD", dict(row=0, change=(1, 1)))):
                seen, runs = collections.Counter(), 0
                for case in cases:
                    if "early" in how:                      # with OFF first, both would clash as in stock before the change
                        how["change"] = (1 + (case[1] % 40 if case[0] == "random" else 0), 0)
                    fault = b.play(slices(case[1]) if case[0] == "random" else after(*case), **how)
                    runs += 1
                    seen.update(set(fault))
                    if card and b.field("live_skipped") + b.field("photo_gave_up"): seen["gave up"] += 1
                print(f"{name}{', ' + text if card else ''}: {runs} runs, stopped after each of {length[0]} and {length[1]} instructions;",
                      "; ".join(f"{k} in {v}" for k, v in sorted(seen.items())) or "every job ran once with its own settings")
                if card: failed += [f"{name}, {text}"] * bool(seen)
                else: assert seen, "stock itself shows no clash: this test finds nothing"
            orders = [("alternate", f, k) for f in (0, 1) for k in range(1, 60)] + [("random", 0, s) for s in range(300)]
            got = []
            for kind, f, k in orders:
                b.trace = []
                fault = b.play(by_call(kind, f, k), row=0, calls=True)
                got.append((b.trace, fault, b.clock))
                if b.field("owner") + b.field("photo_waits") + b.field("live_waits") + b.field("live_longest") + b.field("on"):
                    failed.append(f"{name}, OFF used the lock")
            b.trace = b.calls = None
            if not card: stock_calls = got
            else:
                same = sum(x == y for x, y in zip(got, stock_calls))
                print(f"{name}, OFF: {same} of {len(orders)} orders have the same calls as in stock,", sum(len(x[0]) for x in got), "calls")
                failed += [f"{name}, OFF differs from stock"] * (same != len(orders))
            failed += [f"{name}: {x}" for x in hangs(b, name, stock_hangs)]
            if card:
                wait = {}
                for text, jobs, frames in (("one photo", REAL, 60), ("two photos at once", [j for j in REAL for _ in "ab"], 120)):
                    wait[text] = []
                    for seed in range(40):
                        fault = b.play(slices(seed), photos=len(jobs), frames=frames, long=jobs)
                        wait[text].append(b.field("live_longest") * 10)
                        if fault or b.field("live_skipped"): failed.append(f"{name}, {text}: {dict(fault)}")
                print(f"{name}: Live View waits at most", ", ".join(f"{max(v)} ms ({k})" for k, v in wait.items()),
                      "with the camera's own job times")
                failed += [f"{name}, Live View waits longer than one photo job"] * (max(map(max, wait.values())) > 10 * max(REAL) + 30)
                three = collections.Counter()
                for seed in range(300): three.update(b.play(slices(seed, 3), second=2))
                gave = b.field("photo_gave_up")
                print(f"{name}: two photos in two tasks and Live View, 300 random orders:", dict(three) or "every job ran once")
                failed += [f"{name}, three tasks"] * bool(three or gave)
            if card: failed += [f"{name}: {x}" for x in modes(lib, ram, cfg, card, slot) + early(lib, ram, cfg, card, slot)]
    if failed: sys.exit("FAIL: " + "; ".join(failed))
    print("Clarity and Live View on the mixer: passed")


def hangs(b, name, stock):
    """What photos do when a turn doesn't end. `stock` keeps their stock calls and faults in the control run."""
    out = []
    def photo_calls(who): return [x[1:] for x in b.trace if x[0] == who and x[1] != hex(0x012B60A4)]
    def run(who, first, n, **how):
        b.trace = []
        fault = b.play(iter(lambda: (first, 100000), 1), **{"photos": n} if who == "photo" else {"photos": 1, "second": n}, **how)
        calls, b.trace = photo_calls(who), None
        return fault, calls, sum(x[0] == hex(0x02311548) for x in calls)
    LOST = "photo without its result"
    for text, who, first, how in (
            ("Live View stuck in a poll while closing", "photo", 1, dict(hang="poll")),
            ("Live View stuck in stock's loop while closing", "photo", 1, dict(hang="loop")),
            ("the same, and the clock never goes off", "photo", 1, dict(hang="clock")),
            ("the mixer never answers Live View", "photo", 1, dict(dead="Live View")),
            *((f"the mixer was left open in state {n}", "photo", 0, dict(left_open=n, frames=0)) for n in (1, 3, 4)),
            ("the mixer never answers the first photo", "photo 2", 0, dict(dead="photo", frames=0)),
            ("the same with Live View", "photo 2", 0, dict(dead="photo"))):
        if not b.lock:
            stock[text] = fault, calls, errors = run(who, first, 4, **how)
            print(f"{name}: {text}: 4 photos, {errors} errors, {dict(fault)}")
            if how.get("hang") == "clock" and (fault["photo waits for ever"] != 1 or calls[-1][0] != hex(0x021E3DE8)):
                out.append("stock's photo doesn't hang when the clock never goes off")
            continue
        alone, stock_calls, stock_errors = stock[text]
        for kind, n, more in (("AHEAD, then OFF", 8, dict(off_after=4)), ("OFF with an early photo", 4, dict(row=0, early=True))):
            fault, calls, errors = run(who, first, n, **how, **more)
            gave, left = b.field("photo_gave_up"), b.field("jobs_failed")
            since = (b.gave_at - (b.stuck_at or b.began)) / 100 if gave else 0
            as_stock = n == 4 or calls == stock_calls
            print(f"{name}: {text}, {kind}: {left} of 4 left out, first after {since:.2f} s;", *(() if n == 4 else (
                  f"on OFF {errors} errors, calls {'as' if as_stock else 'NOT as'} in stock;",)), f"{dict(fault)}, frames unmixed {b.field('live_skipped')}")
            want = collections.Counter({k: v for k, v in alone.items() if k != LOST and (n == 8 or not (k == f"{who} waits for ever"))})
            if how.get("dead") == "photo": del want["Live View waits for ever"]      # it gives up after 2 s, frames stay unmixed
            want[LOST] = 4 + (alone[LOST] if n == 8 else 0)
            if fault != +want or left != 4 or gave < 4 or not as_stock or errors != (stock_errors if n == 8 else 0) or (n == 4 and calls) or not 10 <= since <= 10.1:
                out.append(f"{text}, {kind}")
    text = "only the lock wasn't given back"
    fault, calls, errors = run("photo", 0, 4, kept=True, frames=0)
    if not b.lock: stock[text] = fault, calls, errors
    else:
        print(f"{name}: {text}: {b.field('photo_gave_up')} of 4 photos gave up, {b.field('jobs_failed')} left out,", dict(fault) or "all complete,", f"{errors} errors")
        if fault or errors or b.field("jobs_failed") or b.field("photo_gave_up") != 4 or calls != stock[text][1]: out.append(text)
    # Each turn ends, but the second photo doesn't get one for 13.5 s
    fault = b.play(iter(lambda: (0, 100000), 1), photos=9, second=2, frames=0, long=[150] * 9)
    if b.lock:
        print(f"{name}: nine jobs of 1.5 s in a row, then the second photo:", dict(fault) or f"both complete after {(b.clock - 1000) / 100:.1f} s")
        if fault or b.field("photo_gave_up"): out.append("a long queue")
        seen, bad, runs = collections.Counter(), [], 0
        for ticks in range(985, 1017):                      # a turn ends just at the limit
            for seed in range(20):
                for how in (dict(frames=2, slow=ticks), dict(photos=1, second=2, frames=0, long=[ticks] * 2)):
                    fault, gave = b.play(slices(seed, 3), **how), b.field("photo_gave_up"); runs += 1
                    seen["gave up" if gave else "waited"] += 1
                    lost = fault.get("photo without its result", 0)
                    seen["gave up, but found the mixer closed, and finished"] += gave > lost
                    if set(fault) - {"photo without its result"} or b.errors or lost != b.field("jobs_failed") or lost > gave or b.field("owner"): bad.append((ticks, seed, dict(how), dict(fault), gave, b.field("owner")))
        def closing(k):                                     # photo 1 stops while closing, just as photo 2's limit is over
            b.second.block, b.second.until = "sleep", 1001
            while not b.ran["photo"]: yield 2, 100000
            yield 0, k
            while True: yield 2, 100000
        for k in range(200):
            fault = b.play(closing(k), photos=1, second=2, frames=0, long=[1003] * 2); runs += 1
            gave, lost = b.field("photo_gave_up"), fault.get("photo without its result", 0)
            if set(fault) - {"photo without its result"} or b.errors or lost != b.field("jobs_failed") or lost > gave or b.field("owner"): bad.append(("closing", k, dict(fault), gave))
            seen["gave up" if gave else "waited"] += 1
            seen["gave up, but found the mixer closed, and finished"] += gave > lost
        print(f"{name}: a turn ends 9.85 to 10.16 s after it began, {runs} runs: {dict(seen)}, a job lost without being counted, a stock error or a clash in {len(bad)}", *bad[:3])
        if bad or not seen["waited"] or not seen["gave up"] or not seen["gave up, but found the mixer closed, and finished"]: out.append("a turn that ends at the limit")
    return out


MODES = (("normal", {}, 1), ("BOOST, other EVF priority", {UI + 0x553: 2, UI + 0x554: 3}, 1),
         ("EVF RESOLUTION PRIORITY without BOOST", {UI + 0x553: 1, UI + 0x554: 1}, 1),
         ("BOOST, EVF RESOLUTION PRIORITY", {UI + 0x553: 2, UI + 0x554: 1}, 0), ("filter mode", {UI: 32}, 0),
         *((f"Live View state {n}", {LIVE + 0x1C: n}, n == 4) for n in (4, 7, 8, 15)),
         ("Live View with a filter", {LIVE + 0x148: 3}, 0), ("Live View mixes frames", {LIVE + 0x18C: 1}, 0),
         ("Live View with a second picture", {LIVE + 0x160: 1}, 0))


def modes(lib, ram, cfg, card, slot):
    """May the next photo start while this one's Clarity runs? Asked three times: before, during and after the mode."""
    out = []
    for name, at, ahead in MODES:
        c = Camera(Guest(lib, ram, cfg, card, slot))
        g, mix = c.g, c.g.sym.get("g_pro_clarity_mix")
        val = g.sym["gfx_pro_native_menus_get_val"]
        g.call(0x022912A4, 0); g.call(val, 0); g.run(0x0215DEBC, STOP, (0x7DD, 1))
        assert g.call(val, 8) == 1
        for a in (UI, UI + 0x553, UI + 0x554, LIVE + 0x1C, LIVE + 0x148, LIVE + 0x160, LIVE + 0x18C): g.u8(a, 0)
        c.photo(2, 3); c.stage(2, 89, 0)
        got = [c.may_shoot(2)]
        for a, v in at.items(): g.u8(a, v)                  # changed while Clarity computes
        got += [c.may_shoot(2), c.may_shoot(2)]
        for a in at: g.u8(a, 0)
        got.append(c.may_shoot(2))
        count = g.w32(mix + 8) if mix else 0
        if got != [1, ahead, ahead, 1]: out.append(f"{name}: next shot {got}")
        if mix and count != (not ahead): out.append(f"{name}: counted {count}")
        g.lib.uc_close.argtypes = [C.c_void_p]; g.lib.uc_close(g.uc)
    print(f"slot {slot}: AHEAD in {len(MODES)} modes, changed while Clarity computes:", "; ".join(out) or "right in all, counted once per photo")
    return out


def early(lib, ram, cfg, card, slot):
    """AHEAD's yes, then stock's own list. The lock must act for the photo that started early, and for no other."""
    out, checks = [], 0

    class Case:
        def __init__(self, row, older=None):
            self.g = g = Guest(lib, ram, cfg, card, slot)
            self.c, self.b = Camera(g), Bench(g)
            for i in range(129): g.u32(LIST + 8 * i, 0xFFFFFFFF)
            self.b.row(row)
            g.call(0x022912A4, 0); self.c.photo(2, 3); self.c.stage(2, 89, 0)
            if older: self.join(older)
            self.join(2)
            assert self.shoot() == row

        def start_over(self, older):
            """Photo 2 is being worked on, an older one too, and AHEAD has just said yes."""
            for i in range(129): self.g.u32(LIST + 8 * i, 0xFFFFFFFF)
            self.g.put(self.b.lock, bytes(4 * len(FIELDS))); self.b.row(1); self.join(older); self.join(2)
            assert self.shoot() == 1

        def yes(self, n): self.g.u32(self.b.lock + 4 * FIELDS.index("after"), n + 1)

        def part(self, pc, n, k):
            """Run k instructions of a stock call. None if it ended."""
            g = self.g
            for i, v in zip((CPSR, 66, SP, LR), (TASK, n, STOP + 0x50000, STOP)): g.reg(i, v)
            g.ok(g.lib.uc_emu_start(g.uc, pc, STOP, 0, k))
            return None if g.reg(PC) == STOP else self.b.context()

        def finish(self, at):
            if not at: return
            for i, v in zip((CPSR, *range(66, 79), SP, LR), (at[16], *at[:15])): self.g.reg(i, v)
            self.g.ok(self.g.lib.uc_emu_start(self.g.uc, at[15], STOP, 0, 100000)); assert self.g.reg(PC) == STOP

        def shoot(self): return self.c.may_shoot(2)
        def join(self, n): self.g.call(0x022E0034, n, 0)    # stock: a photo begins
        def leave(self, n): self.g.call(0x022E011C, n)      # stock: a photo is finished

        def ask(self):
            """Would a photo's job starting now take the lock?"""
            g, lock = self.g, self.b.lock
            g.u32(lock + 4 * FIELDS.index("on"), 0)
            got = g.call(g.sym["gfx_pro_clarity_mix_photo_take"]); g.u32(lock, 0)
            return got

        def check(self, text, want):
            nonlocal checks
            got = self.ask(); checks += 1
            if got != want: out.append(f"{text}: lock {got}, expected {want}")
    if "g_pro_clarity_mix" not in Guest(lib, ram, cfg, card, slot).sym: return ["no lock in this build"]
    t = Case(1); t.check("row on AHEAD", 1); t.b.row(0); t.check("no photo started early yet", 0)
    t = Case(1); t.join(5); t.b.row(0); t.check("photo 5 started early", 1); t.leave(2); t.check("photo 2 done", 1)
    t.join(6); t.check("one more photo, by stock", 1); t.leave(5); t.check("photo 5 done", 0); t.leave(6); t.check("all done", 0)
    t.join(5); t.check("the same number again, by stock", 0)
    t = Case(1); t.join(5); t.leave(2); t.b.row(0); t.check("photo 2 done before a job asked", 1); t.leave(5); t.check("photo 5 done", 0)
    t = Case(1); t.join(5); t.join(5); t.b.row(0); t.check("stock refuses a second join", 1)
    t = Case(1); t.b.row(0); t.shoot(); t.join(5); t.check("a yes that was not used, photo 2 still open", 0)
    t = Case(1); t.b.row(0); t.leave(2); t.join(5); t.check("a yes that was not used, photo 2 done", 0)
    t = Case(1); t.join(5); t.yes(5); t.join(6); t.b.row(0); t.leave(2); t.leave(5); t.check("the second early photo", 1)
    t = Case(1); t.join(5); t.yes(5); t.join(6); t.b.row(0); t.leave(2); t.leave(6); t.check("the first early photo", 1)
    t = Case(1, older=9); t.join(5); t.leave(2); t.b.row(0); t.check("an even older photo is open", 1); t.leave(9); t.check("and done", 1)
    t.leave(5); t.check("early photo done", 0)
    t = Case(0); t.join(5); t.check("OFF all the time", 0)
    t = Case(1); t.g.u32(t.b.lock + 4 * FIELDS.index("photo_gave_up"), 1); checks += 1
    if t.shoot(): out.append("AHEAD goes on after a photo gave up")
    t = Case(1)
    for text, pc, n in (("OFF during the join", 0x022E0034, 5), ("OFF while photo 2 leaves", 0x022E011C, 2)):
        k, at = 0, True
        while at:                                           # stop stock's call after every instruction
            k += 1
            t.start_over(9)
            if n == 2: t.join(5)
            at = t.part(pc, n, k)
            t.b.row(0); got = t.ask(); t.finish(at); t.check(f"{text}, {k}", 1)
            if n == 2 and not got: out.append(f"{text}, {k}: no lock meanwhile")
        print(f"slot {slot}: {text}, at each of {k} instructions")
    # One job stops after every instruction of its question. Meanwhile AHEAD says yes again and a photo joins, or a
    # second job asks. Afterwards one photo that started early is left, the newer one or the older one.
    take = Guest(lib, ram, cfg, card, slot).sym["gfx_pro_clarity_mix_photo_take"]
    for text, last in (("a yes during a question", 6), ("two questions at once", 5)):
        k, at, bad = 0, True, 0
        while at:
            k += 1
            t.start_over(9); t.join(5)
            if last == 5: t.yes(5); t.join(6)
            t.b.row(0); t.g.u32(t.b.lock + 4 * FIELDS.index("on"), 0)
            at = t.part(take, 0, k)
            if last == 6: t.yes(5); t.join(6)
            else: t.g.u32(t.b.lock, 0); t.ask()             # only the question matters here, not the lock itself
            t.finish(at); t.g.u32(t.b.lock, 0)
            for n in (2, 9, 11 - last): t.leave(n)
            bad += t.ask() != 1; checks += 1
        print(f"slot {slot}: {text}, at each of {k} instructions, lock missing afterwards: {bad}")
        if bad: out.append(f"{text}: lock missing {bad} times")
    print(f"slot {slot}: which photo started early:", "; ".join(out) or f"right in {checks} checks")
    return out


if __name__ == "__main__":
    main()
