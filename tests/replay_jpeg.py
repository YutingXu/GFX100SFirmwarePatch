"""Run the stock 2.13 full-size still encode with JPEG QUALITY 98 and 99 on both packaged slots.

  python3 tests/replay_jpeg.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Only the JPEG hardware start, the lock and the completion event are replaced. The quantisation
tables come from stock code in the buffer it hands to the hardware and to the file header.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import hashlib
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library, PC, SP, STACK  # noqa: E402

FRAME, MODE, SRC, DST, STATUS, SIZE = (0x8000000 + i * 0x10000 for i in range(6))
JOB, LINK = 0x8100000, 0x8101000
LUMA, CHROMA, DONE = 0x3ADFD38, 0x3ADF2BC, 0x2C0EFF4
ANNEX_K = 0x2706228
SHAPES = {(11648, 8736): 2, (11648, 7768): 5, (11648, 6552): 8, (8736, 8736): 11, (11648, 4304): 14,
          (10928, 8736): 17, (10192, 8736): 20, (8256, 6192): 3}


class Camera:
    def __init__(self, *a, **k):
        self.g = g = Guest(*a, **k)
        self.passes = []
        g.call(0x042F4A84)                          # stock fills the records from its settings
        g.on(0x012C8910, lambda *_: 0)              # lock
        g.on(0x0229A4C4, lambda *_: 0)              # encoder free
        g.on(0x012B6094, lambda *_: 1)              # event id
        g.on(0x012B64BC, self.wait)
        for hw in (0x021E15FC, 0x021E1AF0, 0x021E16D8, 0x021E1AFC):
            g.on(hw, lambda *_: 0)
        g.jump(0x042F24EC, self.start)

    def start(self, _mode, ctx, _done, _parts):
        """Skip the hardware scheduler and enter its first step for the full-size image."""
        g = self.g
        g.u32(JOB + 0x14, LINK)
        g.u32(LINK + 0x20, ctx + 80)
        return 0x042F37F8, JOB

    def wait(self, *_):
        table = tuple(self.g.get(LUMA, 64)), tuple(self.g.get(CHROMA, 64))
        self.passes.append(table)
        self.g.u8(DONE, 0)
        return 0

    def shoot(self, size, quality):
        g = self.g
        for page in (FRAME, MODE, SRC, DST, STATUS, SIZE):
            g.put(page, bytes(0x2000))
        g.u8(FRAME + 0x8E0, 1); g.u8(FRAME + 0x8E1, quality); g.u8(FRAME + 0x8E4, quality)
        g.u8(MODE + 1, 0)
        # 4:2:2, two bytes per pixel: row pitch, row bytes, rows.
        g.u32(SRC + 4, 0x40000000); g.u32(SRC + 8, 2 * size[0] * size[1])
        g.u32(SRC + 0x1C, 2 * size[0]); g.u32(SRC + 0x20, 2 * size[0]); g.u32(SRC + 0x24, size[1])
        self.passes = []
        g.u32(STACK, STATUS); g.u32(STACK + 4, SIZE)
        result = g.call(0x0229CCAC, FRAME, MODE, SRC, DST)
        assert g.reg(SP) == STACK
        return result, g.r8(STATUS), list(self.passes)


def ijg(base, quality):
    scale = 200 - 2 * quality
    return [max(1, min(255, (b * scale + 50) // 100)) for b in base]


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
        stock = Camera(lib, ram, cfg)
        for slot in "ab":
            cam = Camera(lib, ram, cfg, a.card, slot)
            g = cam.g
            g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
            def choose(v): g.run(0x0215DEBC, 0x7FF00000, (0x7D7, v))
            for size in SHAPES:
                for quality in (2, 1, 0):       # SUPER FINE, FINE, NORMAL
                    want = stock.shoot(size, quality)
                    assert want[:2] == (1, 0) and len(want[2]) == 1, (size, quality, want[:2])
                    choose(0)
                    assert cam.shoot(size, quality) == want
                    for option in (1, 2):
                        choose(option)
                        got = cam.shoot(size, quality)
                        assert got[:2] == (1, 0) and len(got[2]) == 1
                        luma, was = got[2][0][0], want[2][0][0]
                        if option == 1 and quality == 2:
                            assert got == want          # SUPER FINE is already finer than 98
                            continue
                        base, zigzag = g.get(ANNEX_K, 64), g.get(0x2706169, 63)
                        ideal = ijg([base[0]] + [base[i] for i in zigzag], 97 + option)
                        assert all(0 <= y - x <= 1 for x, y in zip(luma, ideal)), (luma, ideal)
                        assert all(x <= y for x, y in zip(luma, was)) and sum(luma) < sum(was)
                        # File over the limit: stock starts again by itself with coarser tables.
                        ctx = g.w32(LINK + 0x20)
                        g.u32(ctx + 0xF0, 0)
                        g.u8(ctx + 0xF4, 1)
                        assert g.call(0x042F3938, ctx) == 1
                        assert sum(g.get(LUMA, 64)) > sum(luma)
            choose(0)
            print(f"slot {slot}: {len(SHAPES)} picture shapes, OFF equal to stock, "
                  "98 and 99 tables and the over-limit retry passed")


if __name__ == "__main__":
    main()
