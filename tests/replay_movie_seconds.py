# SPDX-License-Identifier: GPL-2.0-only
"""Remaining recording time with every movie bitrate, in both payload slots: stock 2.13 code with the kit's hooks.

GFX_UNICORN_LIB, GFX_STOCK_RAM and a built card folder (argument 1) are needed, as for replay_shoot_gate.py.
The table of seconds is made up. Each case runs with stock's one-second buffers and with the larger ones of
packer/movie_buffers.py, because those decide if Full HD records 600 and 720 Mb/s or falls back to 500.
"""
import os
from pathlib import Path

import replay_shoot_gate as gate
from packer.movie_buffers import fhd_buffer_words

UI, ROW, INFO = 0x01C97EB8, 0x0089E100, 0x01A3D230
PICK, READ = 0x01F396D0, 0x010B1438
DRAW, DRAWN = 0x03C4E18C, 0x03C4E140       # the drawing step that reads the table itself, and where it goes on
KEPT = {"r4": 0x44444444, "r5": 0x55555555, "r11": 0x04E80000, "sp": 0x04EFF000}
RATES = {0: 0, 0x20: 500, 0x21: 600, 0x22: 720, 0x23: 50, 0x24: 75}
WORDS = fhd_buffer_words(Path(os.environ["GFX_STOCK_RAM"]).read_bytes())


def table(card, entry):
    return 0x01A3D230 + 0x4D8 + 0xD8 * card + 4 * entry


def seconds(card, entry):
    return (1268 << entry % 3) + 7 * entry + 3000 * card


def drawn(e, entry):
    for reg, v in {**KEPT, "r3": INFO + 4 * entry, "r6": entry, "r7": 0, "r8": 0}.items():
        e.reg(reg, v)
    e.start(DRAW, DRAWN, 5000)
    assert e.reg("r6") == entry and all(e.reg(reg) == v for reg, v in KEPT.items()), (entry, "registers")
    return e.reg("r7"), e.reg("r8")


def main():
    for slot in "ab":
        e = gate.Cam(slot, False).e
        for card in (0, 1):
            for entry in range(54):
                e.w32(table(card, entry), seconds(card, entry))
        cases = 0
        for large in (0, 1):
            for _, address, old, new in WORDS:
                e.w32(address, new if large else old)
            # size, output setting: 4K with the output setting at 1 is recorded in Full HD
            for size, out in ((7, 3), (7, 1), (8, 3), (8, 1)):
                full_hd = size == 7 or out == 1
                for fps in range(1, 7):
                    for stock in ((2, 1, 0) if size == 7 else (3, 2, 1, 0) if out == 1 else (3, 2, 1)):
                        for at, v in ((0x6C, size), (0x6E, fps), (0x573, out), (0x587, stock)):
                            e.w(UI + at, bytes([v]))
                        entry = e.call(PICK, size, fps, stock)
                        below = (200 if entry < 18 else 400) >> entry % 3
                        assert (entry < 18) == (size == 7 or stock == 0) and entry < 36, (size, out, fps, stock, entry)
                        assert below == {3: 400, 2: 200, 1: 100, 0: 50}[stock]
                        for row, rate in RATES.items():
                            e.w(ROW, bytes([row]))
                            real = min(rate, 500) if full_hd and not large else rate
                            want = tuple(seconds(c, entry) * below // real if rate else seconds(c, entry) for c in (0, 1))
                            for got in (tuple(e.call(READ, INFO, entry, c) for c in (0, 1)), drawn(e, entry)):
                                assert got == want, (slot, large, size, out, fps, stock, hex(row), got, want)
                                cases += 2
        for entry in range(36, 54):                              # high speed keeps the stock rate
            for row in RATES:
                e.w(ROW, bytes([row]))
                want = seconds(0, entry), seconds(1, entry)
                assert (e.call(READ, INFO, entry, 0), e.call(READ, INFO, entry, 1)) == want == drawn(e, entry)
                cases += 4
        e.w(ROW, b"\x22"); e.w32(table(0, 20), 0); assert e.call(READ, INFO, 20, 0) == 0     # full card
        e.w32(table(0, 20), 1); assert e.call(READ, INFO, 20, 0) == 1                       # not full
        print(f"slot {slot}: {cases} cases passed, 720 Mb/s in Full HD with stock and with the larger buffers")


if __name__ == "__main__":
    main()
