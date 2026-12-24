"""AUDIO FILTER at the microphone chip. Stock 2.13 code writes the registers, both slots.

  python3 tests/replay_audio_filter.py CARD_DIR [--before OLD_CARD_DIR] --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

The chip is a table of registers in place of stock's write at 0x01291EF8. STANDARD and LOW CUT must give exactly
what stock gives without our hooks. LIMIT and VOICE must give what OLD_CARD_DIR gave, a build that still wrote its
bytes into stock's parameter copy. Here that copy is never written. A choice in the menu reaches the chip at once,
through stock's own message and audio task. A clip keeps the choice it started with, for the chip and for the
samples, and a choice made in it is taken over by the recorder task's receive call once the clip is closed.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

COPY, SIZE, CTX, STOP = 0x04E08000, 0x72000, 0x01CA9670, 0x7FF00000
INT_ALL, INT_STEP, EXT_STEP = 0x01292B10, 0x01294934, 0x01294AF4
ROW, STANDARD, LOW_CUT, LIMIT, VOICE = 0x7F4, 0, 1, 2, 3
MIC_INT, MIC_EXT, LINE = (0, 0), (1, 0), (1, 1)
REC_LINK, REC_CTX, UI_RECORD = 0x02F3BDEC, 0x02F3BDF0, 0x02D6A83E
DRC = (0x114, 0x115, 0x116, 0x117, 0x118)


class Camera:
    def __init__(self, lib, ram, cfgdata, card, slot):
        self.g = g = Guest(lib, ram, cfgdata, card, slot)
        self.card, self.chip, self.order, self.sent = card, {}, [], []
        self.original = g.get(COPY, SIZE)
        self.writes = g.watch_writes(COPY, SIZE)
        g.on(0x01291EF8, self.chip_write)
        g.on(0x012B60A4, lambda *a: 0)                      # stock's wait
        g.on(0x012B6094, lambda *a: 5)                      # number of the task that asks
        g.on(0x012B6C9C, self.send)
        g.on(0x012B6EE8, self.receive)
        self.arrives = None
        self.record(0)
        if card:
            g.call(g.sym["gfx_pro_native_menus_get_val"], 0)

    def chip_write(self, reg, value, *_):
        if not reg & 0x8000:
            v = struct.unpack("<H", self.g.get(value, 2))[0]
            self.chip[reg] = v; self.order.append((reg, v))
        return 0

    def send(self, _task, message, *_):
        """Stock's send. {id, from, to, length, pointer}"""
        code, _, to, length, at = struct.unpack("<HBBII", self.g.get(message, 12))
        self.sent.append((code, to, self.g.get(at, length)))
        return 0

    def record(self, on, ui=0):
        self.g.u32(REC_LINK, REC_CTX if on else 0xFFFFFFFF); self.g.put(UI_RECORD, struct.pack("<H", ui))

    def receive(self, *_):
        """Stock's receive call. `arrives` is what other code did while the recorder task waited."""
        self.g.put(0x02D6A730, struct.pack("<H", 0x1273))
        if self.arrives: self.arrives()
        return 0

    def recorder(self, arrives=None):
        """The recorder task takes its next message, through stock's own routine."""
        self.arrives = arrives; self.g.call(0x0232C80C); self.arrives = None

    def filters(self):
        """1 when the meter's pass over the samples uses a filter. An empty run, so no sample is touched."""
        g = self.g; g.u32(g.sym["aud_cur"] + 12, 0); g.put(0x0A010000, bytes(0x68 + 128 * 12))
        g.call(g.sym["gfx_pro_audio_meter_hook"], 0x0A010000, 1, 0x1234, 0)
        return int(g.w32(g.sym["aud_cur"] + 12) != 0)

    def state(self, source, level, limiter):
        g = self.g
        g.u8(CTX, 5); g.u8(CTX + 0xF63, source[0]); g.u8(CTX + 0xF64, source[1]); g.u8(CTX + 0xF5C, limiter)
        g.u32(CTX + (0xF58 if source[0] else 0xF54), level)

    def choose(self, mode):
        if self.card: self.g.call(self.g.sym["gfx_pro_hook_menu_commit"], ROW, mode)

    def step(self, source, level): self.g.call(EXT_STEP if source[0] else INT_STEP, level)

    def start(self, source, level):
        """A stream starts: stock's full set, then the level."""
        if not source[0]: self.g.call(INT_ALL)
        self.step(source, level)

    def deliver(self):
        """Stock's audio task takes the messages in state 5."""
        for code, to, body in self.sent:
            assert to == 73 and code in (0x142D, 0x1431), (hex(code), to)
            row = 22 if code == 0x142D else 26
            handler = self.g.w32(0x01815CD0 + 4 * (13 * row + 4))
            assert handler == (0x0129547C if row == 22 else 0x0129536C), hex(handler)
            self.g.put(0x0A000000, body); self.g.call(handler, 0x0A000000)
        self.sent = []

    def quiet(self): assert not self.writes and self.g.get(COPY, SIZE) == self.original, self.writes[:4]


def run(lib, ram, cfgdata, card, before, slot):
    make = lambda c: Camera(lib, ram, cfgdata, c, slot)  # noqa: E731
    new, stock, old = make(card), make(None), make(before) if before else None
    values = instant = clips = 0
    levels = [-1, *range(26)]
    for source in (MIC_INT, MIC_EXT, LINE):
        for limiter in (0, 1):
            for level in levels:
                for x in (new, stock): x.state(source, level, limiter)
                stock.chip = {}; stock.start(source, level)
                for mode in (STANDARD, LOW_CUT, LIMIT, VOICE):
                    new.choose(mode); new.sent = []; new.chip = {}; new.order = []
                    new.start(source, level)
                    assert set(new.chip) == set(stock.chip) and set(DRC) <= set(new.chip)
                    if mode < LIMIT:
                        assert new.chip == stock.chip, (source, level, mode)
                    elif old:
                        # The old build put its originals back at the next level after STANDARD.
                        old.state(source, level, limiter)
                        old.choose(STANDARD); old.step(source, level); old.choose(mode); old.step(source, level)
                        old.chip = {}; old.start(source, level)
                        same = {r: old.chip[r] for r in new.chip}
                        # At level 0 the old build left the step to stock's next start of the stream.
                        assert new.chip == same, (source, level, limiter, mode, new.chip, same)
                    if mode >= LIMIT: assert new.chip != stock.chip
                    values += len(new.chip)
                    new.quiet()
    for source in (MIC_INT, MIC_EXT, LINE):
        for level in (-1, 0, 1, 13, 25):
            new.state(source, level, 1); stock.state(source, level, 1)
            want = {}
            for mode in (STANDARD, LOW_CUT, LIMIT, VOICE):
                new.choose(mode); new.sent = []; new.chip = {}; new.start(source, level); want[mode] = dict(new.chip)
            stock.chip = {}; stock.start(source, level); assert want[STANDARD] == stock.chip
            for first in want:
                for then in want:
                    # No clip: the choice alone brings the chip to the state of a fresh start.
                    new.choose(first); new.deliver(); assert new.chip == want[first], (source, level, first)
                    new.choose(then); assert len(new.sent) == 1
                    new.deliver(); assert new.chip == want[then], (source, level, first, then)
                    instant += 1
                    # In a clip: nothing is sent or written, and the chip and the samples keep the first choice.
                    # The clip ends in the recorder task, which then waits again. That brings the new choice.
                    for late in (0, 1):
                        new.choose(first); new.deliver(); new.record(1, 2)
                        had = dict(new.chip); new.order = []
                        new.recorder(); new.choose(then); new.recorder()
                        assert not new.sent and not new.order and new.chip == had
                        assert new.filters() == (first != STANDARD)
                        new.step(source, level); assert new.order and new.chip == want[first], (source, level, first, then)
                        new.start(source, level); assert new.chip == want[first]
                        # The screen's own sign of a recording stays set. It must not matter.
                        if late:                            # the end was not seen, the next message arrives
                            new.recorder(lambda: new.record(0, 2))
                        else:
                            new.record(0, 2); new.recorder()
                        assert len(new.sent) == 1; new.deliver()
                        assert new.chip == want[then] and new.filters() == (then != STANDARD)
                        new.recorder(); assert not new.sent
                        clips += 1
                    # Chosen just before a clip, and the audio task comes to it only after the clip has opened.
                    new.choose(first); new.deliver(); new.choose(then); new.recorder(); new.record(1)
                    new.deliver(); assert new.chip == want[then], (source, level, first, then)
                    new.step(source, level); assert new.chip == want[then] and new.filters() == (then != STANDARD)
                    new.record(0); new.recorder(); assert not new.sent
                    new.choose(STANDARD); new.deliver()
            assert new.chip == stock.chip
            new.quiet()
    print(f"slot {slot}: {values} chip values as stock (STANDARD, LOW CUT)" + (" and as before (LIMIT, VOICE)" if old else "")
          + f", {instant} choices take effect at once, {clips} clips keep the choice they started with and hand over the new one after it, parameter copy never written")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--before", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        for slot in "ab":
            run(lib, a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), a.card, a.before, slot)


if __name__ == "__main__":
    main()
