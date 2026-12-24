"""Replay the Playback line of the saved series in the display interrupt, on both packaged slots.

  python3 tests/replay_series_note.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

From stock's call at 0x0126946C through our whole hook and back to stock's next register writes.
Modelled: the display registers, the clock and the picture. The menu contents are made up: which places
stock's own RAW CONVERSION screens leave empty is not shown here. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import hashlib
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

SITE, LCDC, CONTEXT, SP_AT = 0x0126946C, 0xFFFA9000, 0x04010000, 0x88E00
UI, PENDING, MENU, CLOCK = 0x01CBFC98, 0x01CBFC9B, 0x01B08A24, 0x0005C104
FB, OTHER, BOX_W, BOX_H = 0x06000000, 0x06800000, 462, 34
SHOW, WAIT, RESTART = 600, 12000, 9
COUNT = "#include <stdint.h>\nuint64_t n; void count(void *u, uint64_t a, uint32_t s, void *d) { ++n; }"


class Screen:
    def __init__(self, g, w, h, stride):
        self.g, self.w, self.h, self.stride, self.now = g, w, h, stride, 5000
        self.show(FB)
        for at in (FB, OTHER):
            g.put(at, bytes(stride * h * 4))
        g.u8(PENDING, 0)
        self.rows = (h - h // 6, h // 6 - BOX_H, (h - BOX_H) // 2)

    def show(self, at):
        for reg, v in ((0x08, 0x11010), (0x40, 0), (0x44, at), (0x50, 0x10000 | self.stride), (0x54, self.h << 16 | self.w)):
            self.g.u32(LCDC + reg, v)
        self.at = at

    def refresh(self, steps=2):
        g = self.g
        self.now += steps
        g.u32(CLOCK, self.now)
        g.u32(CONTEXT + 0x44, self.h << 16 | self.w); g.u32(CONTEXT + 0x48, 0)      # what stock writes next
        for i in range(4, 12):
            g.reg(66 + i, CONTEXT + i - 4)
        g.reg(3, 0x53); g.reg(12, SP_AT)
        g.ok(g.lib.uc_emu_start(g.uc, SITE - 12, SITE + 20, 0, 4_000_000))
        assert g.reg(11) == SITE + 20 and g.reg(12) == SP_AT, hex(g.reg(11))
        assert [g.reg(66 + i) for i in range(4, 12)] == [CONTEXT + i - 4 for i in range(4, 12)]

    def pixels(self, at=None):
        return self.g.get(at or self.at, self.stride * self.h * 4)

    def box(self, at=None):
        """Which place holds something. Everything else must be empty."""
        data, left = self.pixels(at), (self.w - BOX_W) // 2
        used = {i // 4 // self.stride for i in range(0, len(data), 4 * 1) if data[i:i + 4] != b"\0\0\0\0"} if any(data) else set()
        if not used:
            return None
        k = self.rows.index(min(used))
        assert used == set(range(self.rows[k], self.rows[k] + BOX_H))
        for y in used:
            row = data[y * self.stride * 4:(y + 1) * self.stride * 4]
            assert not any(row[:left * 4]) and not any(row[(left + BOX_W) * 4:])
        return k

    def fill(self, y, rows, value=0xFF202020):
        self.g.put(self.at + y * self.stride * 4, struct.pack("<I", value) * (self.stride * rows))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        source, helper = Path(tmp) / "count.c", Path(tmp) / "count.dylib"
        source.write_text(COUNT)
        subprocess.run(["clang", "-O2", "-dynamiclib", "-o", helper, source], check=True)
        helper = C.CDLL(str(helper)); total = C.c_uint64.in_dll(helper, "n")
        for slot in "ab":
            g = Guest(lib, ram, cfg, a.card, slot)
            h = C.c_size_t()
            g.ok(lib.uc_hook_add(g.uc, C.byref(h), 4, C.cast(helper.count, C.c_void_p), None, 0xDA0000, 0x1080000))
            trace, notice = g.sym["g_pro_ser_trace"], [0]
            g.on(g.sym["pro_ser_notice"], lambda *_: notice[0])
            g.u32(g.sym["g_pro_live_hook_hits"], 1)
            sequence = 0

            def say(reason):
                nonlocal sequence
                sequence += 2
                g.u32(trace, sequence); notice[0] = reason

            def spent(fn):
                total.value = 0
                fn()
                return total.value
            for w, hh, stride in ((1024, 768, 1024), (1280, 960, 1280)):
                for ui in (4, 6):
                    for menu in (0, 1):
                        s = Screen(g, w, hh, stride)
                        g.u8(UI, ui); g.u8(MENU, menu)
                        say(0); s.refresh(); assert s.box() is None, "nothing to say"
                        base = spent(s.refresh)
                        shown = {}
                        for reason in range(1, RESTART):
                            say(reason); s.refresh(); assert s.box() == 0, (ui, menu, reason)
                            shown[reason] = s.pixels()
                        assert len(set(shown.values())) == RESTART - 1, "each reason has its own text"
                        draw = spent(lambda: (say(1), s.refresh()))
                        kept = s.pixels(); still = spent(s.refresh); assert s.pixels() == kept
                        s.refresh(SHOW); assert s.box() is None, "gone after its time"
                        # stock's own things are never touched, and the line takes another place
                        s.fill(s.rows[0] - 10, 60); before = s.pixels()
                        say(2); s.refresh(); assert s.pixels() == before
                        s.refresh(); s.fill(s.rows[0] - 10, 60, 0); assert s.box() == 1
                        say(0); s.refresh(); assert s.box() is None
                        # the whole screen is full: search, give up, and come back
                        s.fill(0, hh); before = s.pixels(); say(3)
                        full = max(spent(s.refresh) for _ in range(20)); assert s.pixels() == before
                        # worst search: all empty but the last pixel of each place
                        s.fill(0, hh, 0)
                        for y in s.rows:
                            g.u32(s.at + ((y + BOX_H - 1) * stride + (w - BOX_W) // 2 + BOX_W - 1) * 4, 0xFF00FF00)
                        before = s.pixels(); s.refresh(100)
                        worst = max(spent(lambda: s.refresh(60)) for _ in range(8)); assert s.pixels() == before
                        s.fill(0, hh, 0); s.refresh(60); s.refresh(60); assert s.box() is not None
                        say(0); s.refresh(); assert s.box() is None
                        # two picture memories, one after the other
                        say(4); s.refresh(); one = s.box(); s.show(OTHER); s.refresh(); assert s.box() == one
                        s.refresh(SHOW); assert s.box() is None; s.show(FB); s.refresh(); assert s.box() is None
                        # restart: no end, back after shooting mode
                        say(RESTART); s.refresh(); s.refresh(WAIT); s.refresh(WAIT); assert s.box() is not None
                        g.u8(UI, 3); g.u8(MENU, 1); s.refresh(); assert s.box() is None
                        g.u8(UI, ui); g.u8(MENU, menu); s.refresh(); assert s.box() is not None
                        g.u8(PENDING, 14); before = s.pixels(); s.refresh(WAIT); assert s.pixels() == before, "mode change: hands off"
                        g.u8(PENDING, 0); say(0); s.refresh(); assert s.box() is None
                        print(f"slot {slot}, {w} x {hh}, mode {ui}, menu flag {menu}: passed. Instructions more than without a line: "
                              f"first drawing {draw - base}, standing {still - base}, full screen {full - base}, longest search {worst - base}", flush=True)


if __name__ == "__main__":
    main()
