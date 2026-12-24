"""A clip's decoder that does not answer, on both packaged slots, with stock 2.13's own driver task.

  python3 tests/replay_play_decoder.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock's task 0x012042BC runs from its start, with its own start, header, reset and end of a job. The video unit, the
events, the time and the player's requests are a model. See docs/PLAY_DECODER.md.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CODE_HOOK, LR, PC, SP, STOP, Guest, library  # noqa: E402

UNIT, TICKS, CB = 0xFFE00000, 0x0005C104, STOP + 0x400
STATE, ASKED, ANSWERED, CALLBACK = 0x01878E34, 0x01878E1C, 0x01878E24, 0x01B1BFA4
SESSION, MODE, JOB, HEADER = 0x01C7C008, 0x01C05A48, 0x01B08E28, 0x01A3CC00
WORK, PROGRAM = 0x0A000000, 0x09F00000
HOOKS = {0x0120409C: 0xEB000D67, 0x012043E8: 0xEB001429}
INIT, RECORD, OPEN, PICTURE, STOPPED, CLOSE = 1, 2, 3, 5, 6, 7
FOREVER, NEVER = 0xFFFFFFFF, 10**9


class Camera:
    """answers: for each start of the unit, the time in ms of every answer. end: ms until a job has ended.
    nudge: wake the task every so many ms for nothing. cut: (ms, request) that comes while a header is open."""

    def __init__(self, args, lib, slot, fixed, answers=(), end=0, nudge=0, error=0, mode=1, reset=True, cut=None):
        g = self.g = Guest(lib, args.ram, args.cfg, args.card, slot)
        if not fixed:
            for at, word in HOOKS.items(): g.u32(at, word)
        g.ok(lib.uc_mem_map(g.uc, UNIT, 0x100000, 3))
        self.answers, self.end, self.nudge, self.error, self.cut = list(answers), end, nudge, error, cut
        self.time = self.starts = self.asked = self.opened = 0
        self.due, self.ending, self.told, self.waits, self.hung, self.steps = [], None, [], [], False, []
        g.u32(TICKS, 5000); g.u32(UNIT + 0x10, 0xFFFF if reset else 0)
        g.u32(MODE, mode); g.u32(JOB + 0x18, WORK); g.u32(HEADER, 1)
        g.u32(JOB + 0x10, PROGRAM); g.u32(PROGRAM + 0x64, 0x30000); g.u32(PROGRAM + 0x68, 0x39)     # its size only
        g.on(0x01209494, self.wait); g.on(0x0120935C, self.sleep)
        g.on(CB, lambda r, *_: self.told.append((self.time, struct.unpack("<i", struct.pack("<I", r))[0], g.w32(STATE))))
        for quiet in (0x01208710, 0x012087D4, 0x012089CC, 0x01209028, 0x01209080, 0x01209474): g.on(quiet, lambda *_: 0)
        self.at(0x01207598, self.job_starts); self.at(0x012076D8, self.job_ends)

    def at(self, address, fn):
        cb, h = CODE_HOOK(lambda *_: fn()), C.c_size_t()
        self.g.keep.append(cb)
        self.g.ok(self.g.lib.uc_hook_add(self.g.uc, C.byref(h), 4, cb, None, address, address))

    def job_starts(self):
        if self.g.w32(UNIT + 0x218):
            self.g.u32(UNIT + 0x218, 0)
            plan = self.answers[self.starts] if self.starts < len(self.answers) else ()
            self.starts += 1
            self.due, self.ending = [self.time + t for t in plan], None

    def job_ends(self):
        if self.ending is None: self.ending = self.time + self.end
        self.pass_time(0)

    def ask(self, what):
        self.asked += what != PICTURE                       # that one is answered by the picture itself
        if what == OPEN: self.opened = self.time
        self.g.u32(CALLBACK, CB); self.g.u32(STATE, what); self.g.u32(ASKED, 1)

    def pass_time(self, ms):
        self.time += ms
        self.g.u32(TICKS, 5000 + self.time // 10)
        if self.ending is not None and self.time >= self.ending: self.g.u32(UNIT + 0x218, 0)
        if self.cut and self.g.w32(STATE) == OPEN and self.time >= self.opened + self.cut[0]:
            what, self.cut = self.cut[1], None
            self.ask(what)

    def sleep(self, steps, *_):
        self.pass_time(steps * 10)
        return 0

    def wait(self, *_):
        g = self.g
        ms = g.w32(g.reg(SP))
        self.waits.append(ms)
        if g.w32(ASKED): return 0
        full = until = self.time + (NEVER if ms == FOREVER else ms)
        if g.w32(STATE) == OPEN:
            if self.nudge and self.time < 60000: until = min(until, self.time + self.nudge)
            if self.cut: until = min(until, max(self.time, self.opened + self.cut[0]))
        if self.due and self.due[0] <= until:
            self.pass_time(max(0, self.due.pop(0) - self.time))
            s = g.w32(SESSION)
            g.u32(s + 0x2C, g.w32(s + 0x2C) - 1)
            if self.error: g.u32(s + 0x1C, 0x20000)
            g.u32(ANSWERED, 1)
            return 0
        if until < full:
            self.pass_time(until - self.time)
            return 0
        if ms != FOREVER:
            self.pass_time(ms)
            return -50
        # Nothing will wake the task. A player that has its answer asks for the next thing, one without waits for ever.
        self.hung = len(self.told) < self.asked
        if self.hung or not self.steps:
            g.lib.uc_emu_stop(g.uc)
            g.reg(LR, STOP)
            return 0
        self.ask(self.steps.pop(0))
        return 0

    def play(self, *steps):
        g, self.steps = self.g, list(steps)
        g.reg(LR, STOP); g.reg(SP, STOP + 0x7F000)
        g.ok(g.lib.uc_emu_start(g.uc, 0x012042BC, STOP, 0, 400_000_000))
        assert g.reg(PC) == STOP, f"still running at {g.reg(PC):#x}"
        return self

    results = property(lambda self: [r for _, r, _ in self.told])

    def counts(self): return struct.unpack("<5I", self.g.get(self.g.sym["g_pro_play_decoder"] + 4, 20))


def main():
    a = argparse.ArgumentParser()
    a.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"): a.add_argument(name, type=Path, required=True)
    args = a.parse_args()
    args.ram, args.cfg = args.stock_ram.read_bytes(), args.cfgdata.read_bytes()
    clip, none = (INIT, OPEN, CLOSE), (0,) * 5
    with tempfile.TemporaryDirectory() as work:
        lib = library(args.lib, work)
        for slot in "ab":
            def run(fixed, *steps, **kw): return Camera(args, lib, slot, fixed, **kw).play(*steps)
            def both(*steps, **kw): return run(False, *steps, **kw), run(True, *steps, **kw)

            # A unit that works, up to just before the limit: same answers at the same time as stock, nothing counted.
            for kw in (dict(answers=[(20, 40)] * 2), dict(answers=[(20, 40)] * 2, nudge=15), dict(answers=[(500, 990)] * 2)):
                old, new = both(*clip, *clip, **kw)
                assert not old.hung and old.told == new.told and new.results == [0] * 6, (old.told, new.told)
                assert old.starts == new.starts == 2 and new.counts() == none, new.counts()
            # An error of the unit goes to the player once, and nothing is started again.
            old, new = both(*clip, answers=[(20,)], error=1)
            assert old.told == new.told and new.results == [0, -9, 0] and new.starts == 1 and new.counts() == none, new.told

            # The fault: no answer, one of two, only wake-ups, or both.
            for kw in (dict(), dict(answers=[(20,)] * 40), dict(nudge=500), dict(answers=[(700,)] * 40, nudge=90)):
                old, new = both(*clip, *clip, **kw)
                assert old.hung and old.results == [0], "stock did not hang"
                assert not new.hung and new.results == [0, -9, 0] * 2, new.told
                took = new.told[1][0] - new.told[0][0]
                assert 1900 <= took <= 2500 and new.starts == 4 and new.counts()[2:] == (2, 0, 2), (took, new.counts())
            # Too late the first time, in time at the second start. The next clip is an ordinary one.
            for first in ((), (20, 1010)):
                new = run(True, *clip, *clip, answers=[first, (20, 990), (20, 40)])
                assert new.results == [0] * 6 and new.counts()[2:] == (1, 1, 0) and new.starts == 3, (new.told, new.counts())
            # Both answers just after the second limit too: they count for nothing, and the next clip is an ordinary one.
            new = run(True, *clip, *clip, answers=[(1010, 1020), (1010, 1020), (20, 40)])
            assert new.results == [0, -9, 0, 0, 0, 0] and new.counts()[2:] == (1, 0, 1), (new.told, new.counts())

            # The player asks for the picture even after an error. None comes, it closes, and the next clip is an ordinary one.
            new = run(True, INIT, OPEN, PICTURE, STOPPED, CLOSE, *clip, answers=[(), (), (20, 40)])
            assert new.results == [0, -9, 0, 0, 0, 0, 0] and new.counts()[2:] == (1, 0, 1), (new.told, new.counts())

            # Another request while the header is being ended: it gets its own answer, and the header none.
            for at in (500, 1005, 2015):
                for what in (STOPPED, CLOSE):
                    new = run(True, INIT, OPEN, *clip, cut=(at, what), answers=[(), (20, 40)] if at < 2000 else [(), (), (20, 40)])
                    assert [t for t in new.told if t[1]] == [], (at, what, new.told)
                    assert len(new.told) == new.asked - 1 and new.counts()[4] == 0 and new.counts()[3] == 0, (new.told, new.counts())

            # Closing: ends late, or never, with a reset that works or doesn't. Stock tells the player at once.
            for end, reset, want in ((50, True, (1, 0)), (NEVER, True, (1, 1)), (NEVER, False, (1, 1))):
                old, new = both(*clip, answers=[(20, 40)], end=end, reset=reset)
                assert old.told[2][0] == old.told[1][0] and old.g.w32(UNIT + 0x218), "stock waited"
                took = new.told[2][0] - new.told[1][0]
                assert new.counts()[:2] == want and 50 <= took <= 210, (took, new.counts())
                assert not new.g.w32(UNIT + 0x218) if end == 50 else new.g.w32(UNIT + 0x50) == 1
            # No answer, no end and no reset either: still over within 3 s.
            new = run(True, *clip, end=NEVER, reset=False)
            assert new.results == [0, -9, 0] and new.time <= 3000, (new.told, new.time)

            # The recorder: stock's answers, waits and time, also with a job that never ends.
            for end in (0, 50, NEVER):
                old, new = both(INIT, RECORD, CLOSE, answers=[(1500,) * 8], end=end, mode=0)
                assert (old.told, old.waits, old.time, old.hung) == (new.told, new.waits, new.time, new.hung), (old.told, new.told)
                assert new.counts() == none, new.counts()
            print(f"slot {slot}: ok. Recorder answers {new.results}")


if __name__ == "__main__":
    main()
