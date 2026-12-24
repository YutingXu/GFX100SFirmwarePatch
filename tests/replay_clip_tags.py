"""The colour tags of a clip, as stock 2.13 code writes them, both slots.

  python3 tests/replay_clip_tags.py CARD_DIR [--before OLD_CARD_DIR] --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock fills the encoder's tags and the 'colr' box of the clip header, for every recording class and gamut setting.
Without the HLG profile both must equal stock without our hooks. With it, they must equal OLD_CARD_DIR, a build
that still wrote the tags into stock's parameter copy. Here that copy must never be written, not even with the
bytes it already holds. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

COPY, SIZE, TAGS = 0x04E08000, 0x72000, 0x8EB3
CTX, BOX, ENCODER, STOP = 0x0A000000, 0x0A100000, 0x02A44848, 0x7FF00000
R4, MOVIE = 70, 0x454
LUT, LOG, BITRATE, PIPELINE = 0x7D5 + 4, 0x7D5 + 27, 0x40B, 0x80C
EXPECTED = {4: (9, 18, 9)}                          # HLG. The other profiles work on F-Log, with stock's tags


class Clip:
    def __init__(self, lib, ram, cfgdata, card, slot):
        self.g = g = Guest(lib, ram, cfgdata, card, slot)
        self.original = g.get(COPY, SIZE)
        self.writes = g.watch_writes(COPY, SIZE)
        if card:
            g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
            self.commit = g.sym["gfx_pro_hook_menu_commit"]
            self.user = g.w32(g.sym["g_pro_user_flog_size"]) != 0

    def tags(self):
        """Encoder words and the whole 20-byte box, for every recording class and gamut setting."""
        g, out = self.g, []
        for gamut in range(9):
            for code in range(12):
                g.u8(CTX + 0xC8C0, code); g.u8(CTX + 0xCDA, gamut)
                g.put(ENCODER, bytes(12)); g.put(BOX, b"\xa5" * 32)
                g.reg(R4, CTX)
                g.run(0x0233B4C4, 0x0233B4F8, (0, 0, 0, 0x02A44824))
                g.call(0x0233E3A8, CTX, BOX)
                out.append((struct.unpack("<3I", g.get(ENCODER, 12)), g.get(BOX, 32)))
        return out


def run(lib, ram, cfgdata, card, before, slot):
    stock = Clip(lib, ram, cfgdata, None, slot).tags()
    new = Clip(lib, ram, cfgdata, card, slot)
    old = Clip(lib, ram, cfgdata, before, slot) if before else None
    logs = range(1, 8 if new.user else 7)
    steps = [()] + [(LOG, n) for n in (*logs, 0)] + [(LOG, 4), (MOVIE, 0x20), (LOG, 2), (PIPELINE, 1), (LOG, 6), (MOVIE, 1),
             (LOG, 3), (LUT, 1), (LUT, 0), (LOG, 5), (BITRATE, 0x21), (BITRATE, 0), (LOG, 1), (LOG, 0)]
    on = clips = 0
    changed = set()
    for step in steps:
        for x in (new, old):
            if x and step:
                x.g.call(x.commit, *step)
                x.g.u8(0x01C9843C, 0)       # stock takes its settings into use, and the empty ones here mean F-Log
        log = new.g.call(new.g.sym["gfx_pro_native_menus_get_val"], 27)
        got = new.tags()
        clips += len(got)
        if old:
            assert log not in (0, 4) or got == old.tags(), (slot, step, log)
            if old.g.get(COPY, SIZE) != old.original: changed.add(log)
        if log != 4:
            assert got == stock, (slot, step)
        for i, (encoder, box) in enumerate(got):
            gamut, code = divmod(i, 12)
            if log in EXPECTED and gamut not in (2, 7):
                assert encoder == EXPECTED[log], (step, gamut, code)
                if code in (5, 7, 8, 9):
                    assert struct.unpack_from("<3H", box, 12) == EXPECTED[log], (step, gamut, code)
            if gamut in (2, 7):
                assert (encoder, box) == stock[i], (step, gamut, code)
        on += bool(log)
        assert not new.writes and new.g.get(COPY, SIZE) == new.original, (slot, step, new.writes[:4])
    if old:
        assert changed, "the older build should have written the copy"
    print(f"slot {slot}: {len(steps)} settings, {on} with a log curve, {clips} clips. Tags and header box as "
          f"{'before and as ' if old else ''}stock without a curve, parameter copy never written"
          + (f" (the older build changed it for logs {sorted(changed)})" if old else ""))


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
