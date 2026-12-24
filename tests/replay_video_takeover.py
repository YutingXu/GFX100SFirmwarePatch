"""Someone else opens the video unit while HDR HEIF holds it: what stock 2.13's own driver does, on both packaged slots.

  python3 tests/replay_video_takeover.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock's clock calls, opening, closing and driver task run for real. The unit, the events and the time are the model of
replay_play_decoder.py. enc_mine and enc_passed_on in pro_hdr_still.c rest on what this checks.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import LR, STOP, library  # noqa: E402
from tests.replay_play_decoder import ASKED, CB, CLOSE, JOB, NEVER, RECORD, STATE, UNIT, Camera  # noqa: E402

WAIT, GO, CB2, FLAG, TABLE = 0x01209494, STOP + 0x500, STOP + 0x600, 0x01878171, 0x01A3D20C
CLOCK_ON, CLOCK_OFF, CLOCK, INIT = 0x012021E0, 0x0120225C, 0x011F7820, 0x01201E6C


def settings(at):
    w = [0] * 99
    w[0:4] = 1456, 2912, 3072, 1
    w[4], w[6], w[8], w[10], w[12] = 0x00CA0000, at, 0x400000, at + 0x400000, 0x100000
    w[14], w[16], w[18], w[28], w[94], w[96] = at + 0x500000, at + 0x600000, 0x100000, 0x100000, 0x100000, 0x028F1000
    for i in range(4): w[20 + 2 * i] = at + 0x700000 + i * 0x100000
    for i in range(3): w[30 + 2 * i] = at + 0xB00000 + i * 0x100000
    return struct.pack("<99I", *w)


class Two(Camera):
    """steps: a request number, or (function, r0, r1, r2) of stock's, called in the player's place."""

    def __init__(self, *a, **kw):
        super().__init__(*a, mode=0, **kw)
        g = self.g
        self.home, self.clocks, self.other, self.trace = None, [], [], []
        g.put(GO, struct.pack("<4I", 0xE59FE000, 0xE59FF000, WAIT, 0))
        g.on(CLOCK, lambda a, b, *_: self.clocks.append((a, b)))
        g.on(CB2, lambda r, *_: self.other.append((r, self.passed_on(), g.w32(UNIT + 0x50))))
        self.at(0x01203148, lambda: self.trace.append("taken"))
        self.at(0x012074B4, self.resets)
        self.at(0x01206624, lambda: self.trace.append("table"))
        self.block = g.watch_writes(JOB, 0x190)

    def passed_on(self): return not self.g.w32(ASKED) and self.g.w32(self.g.w32(TABLE) + 0x1CC) != 0

    def resets(self):
        assert not self.passed_on(), "passed on before the reset"
        self.trace.append("reset")

    def wait(self, *_):
        g = self.g
        if self.home is None: self.home = g.reg(LR)
        step = self.steps[0] if self.steps else 0
        # "now": before the task has taken up what was asked for. Otherwise when nothing is on its way any more.
        if isinstance(step, tuple) and (step[0] == "now" or not (g.w32(ASKED) or self.due)):
            fn, *regs = step[1:] if step[0] == "now" else step
            self.steps.pop(0)
            g.u32(GO + 12, fn); g.reg(67, regs[1]); g.reg(68, regs[2]); g.reg(LR, GO)
            return regs[0]
        g.reg(LR, self.home); self.home = None
        return super().wait()


def main():
    a = argparse.ArgumentParser()
    a.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"): a.add_argument(name, type=Path, required=True)
    args = a.parse_args()
    args.ram, args.cfg = args.stock_ram.read_bytes(), args.cfgdata.read_bytes()
    ours, theirs, OURS, THEIRS = 0x08000000, 0x08001000, settings(0x0A000000), settings(0x0C000000)
    open_ours, on, off = (INIT, 0, ours, CB), (CLOCK_ON, 4, 0, 0), (CLOCK_OFF, 0, 0, 0)
    with tempfile.TemporaryDirectory() as work:
        lib = library(args.lib, work)
        for slot in "ab":
            ran = 0
            # Our session: just opened, with a job, or closing. asked: the last request has not reached the task yet.
            for before in ((RECORD,), (RECORD, CLOSE)):
                for player in (0, 1):
                    for end in (0, NEVER):
                        c = Two(args, lib, slot, True, answers=[(1500,) * 8], end=end)
                        g = c.g
                        g.put(ours, OURS); g.put(theirs, THEIRS)
                        c.play(open_ours, *before, on, (INIT, player, theirs, CB2))
                        assert g.w32(FLAG) & 1 and c.clocks == [(0, 0x380003)], c.clocks
                        now = g.get(JOB, 0x18C)
                        assert now == THEIRS, ("settings", [(hex(i), now[i:i + 4].hex(), THEIRS[i:i + 4].hex()) for i in range(0, 0x18C, 4) if now[i:i + 4] != THEIRS[i:i + 4]], c.other, c.told, c.trace)
                        assert c.trace == ["taken", "reset", "table"] * 2, c.trace
                        assert c.other == [(0, True, 1)], c.other
                        assert len(c.told) == 1 + len(before) and g.w32(STATE) == 1, (c.told, g.w32(STATE))
                        assert {pc for pc, *_ in c.block} == {pc for pc, *_ in c.block if pc < 0x60000}, "other writes to the settings"
                        ran += 1
            # Before our settings the driver refuses. The settings and the answer stay ours.
            c = Two(args, lib, slot, True, answers=[(1500,) * 8]); c.g.put(ours, OURS); c.g.put(theirs, THEIRS)
            c.play(open_ours, on, (INIT, 0, theirs, CB2), off)
            assert c.g.get(JOB, 0x18C) == OURS and not c.other and len(c.told) == 1 and c.clocks == [(0, 0x380003), (0, 0x380000)], (c.other, c.told, c.clocks)
            # The settings stay ours while nobody else opens, through a whole session.
            c = Two(args, lib, slot, True, answers=[(1500,) * 8]); c.g.put(ours, OURS)
            c.play(open_ours, RECORD, CLOSE)
            assert c.g.get(JOB, 0x18C) == OURS and [r for _, r, _ in c.told] == [0, 0, 0] and c.trace == ["taken", "reset", "table"]
            # Opened over a close that the task has not taken up: the close gets no answer, the new session does.
            c = Two(args, lib, slot, True, answers=[(1500,) * 8]); c.g.put(ours, OURS); c.g.put(theirs, THEIRS)
            c.play(open_ours, RECORD, (0x012021C4, CB, 0, 0), ("now", *on), ("now", INIT, 0, theirs, CB2))
            assert len(c.told) == 2 and c.other == [(0, True, 1)], (c.told, c.other)
            print(f"slot {slot}: ok, {ran + 3} runs")


if __name__ == "__main__":
    main()
