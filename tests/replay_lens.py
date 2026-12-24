"""Replay ADAPTED LENSES through the stock 2.13 correction builders on both packaged slots.

  python3 tests/replay_lens.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

CFGDATA needs the range up to 0x7D0000 here: the correction tables are above 0x700000.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import hashlib
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library, STACK  # noqa: E402
from tests.card_files import mount  # noqa: E402

FRAME, OUT, ARGS = 0x8000000, 0x8010000, 0x7FFF9000
GRID, GRID_SIZE = 0x03295000, 0x1200
ADAPTER = slice(0x5D68, 0x5D73)


def frame(g, **fields):
    """A plain still. In stock the last twelve bytes come from its own adapter setting."""
    g.put(FRAME, bytes(0x8000))
    base = {"xE10": 1, "x944": 1, "xE94": 2}
    base.update(fields)
    for k, v in base.items():
        g.u8(FRAME + int(k[1:], 16), v)
    g.u32(ARGS - 0x2C, FRAME)
    g.reg(66 + 11, ARGS)
    for r, v in ((4, 0x44), (5, 0x55), (6, 0x66)):
        g.reg(66 + r, v)
    g.run(0x022D81CC, 0x022D81D0)
    assert g.reg(66 + 3) == FRAME and [g.reg(66 + r) for r in (4, 5, 6, 11)] == [0x44, 0x55, 0x66, ARGS]
    return g.get(FRAME, 0x8000)


def light(g):
    """Stock falloff builder. Returns (stage wanted, 28 gains, 2048 = 1.0)."""
    g.put(OUT, bytes(0x400))
    on = g.call(0x022B0E70, FRAME, OUT, 0)
    return on, struct.unpack_from("<28H", g.get(OUT, 0x80), 16)


def colour(g):
    g.put(GRID, bytes(GRID_SIZE)); g.put(OUT, bytes(0x400)); g.u32(STACK, 0)
    assert g.call(0x022AC360, FRAME, 0, OUT, 0) == 1
    return g.get(GRID, GRID_SIZE)


def radial(g, preset, mode=0):
    g.put(OUT, bytes(144)); g.u32(STACK, OUT)
    g.call(0x021D05E4, preset, 0, 0, mode)
    v = g.get(OUT, 144)
    return struct.unpack_from("<8H", v), struct.unpack_from("<31I", v, 20)


def hardware(g):
    """Stock loader for the resize engine: the job names preset 6, the result is its register block."""
    job, src, reg = 0x8020000, 0x8021000, 0x8022000
    for page in (job, src, reg):
        g.put(page, bytes(0x400))
    g.u32(job + 0xC, 6)
    g.u32(job + 0x28, 0)
    g.call(0x022AD700, job, src, reg, 0)
    return struct.unpack("<35I", g.get(reg, 140))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    assert len(cfg) >= 0x7D0000, "CFGDATA is too short"
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        stock = Guest(lib, ram, cfg)
        for slot in "ab":
            g = Guest(lib, ram, cfg, a.card, slot)
            files = mount(g)
            val = g.sym["gfx_pro_native_menus_get_val"]
            g.call(val, 0)

            def choose(v):
                old = g.call(val, 22)
                g.run(0x0215DEBC, 0x7FF00000, (0x7EB, v))
                if v:
                    assert g.call(val, 22) == old           # until the file is complete
                    files.finish()
                return g.call(val, 22)

            # OFF: record, gates, tables and grids equal stock.
            for f in ({}, {"x944": 0}, {"x5D68": 1, "x5D72": 3, "x5D6A": 4}):
                assert frame(stock, **f) == frame(g, **f)
                assert light(stock) == light(g) and colour(stock) == colour(g)
                assert stock.call(0x022AD9C0, FRAME, 0) == g.call(0x022AD9C0, FRAME, 0)
            for mode in range(9):
                assert radial(stock, 0, mode) == radial(g, 0, mode)
            plain = radial(stock, 0)
            assert set(plain[1]) == {65536}

            # Missing or wrong files keep OFF.
            for bad in (None, b"", b"LIGHT=6", b"RED1=10", b"DISTORTION=101", b"RED5=1", b"LIGHT=1\nLIGHT=1"):
                files.clear()
                if bad is not None:
                    files["A:\\LENSES\\LENS1.TXT"] = bad
                assert choose(1) == 0, bad
            files["A:\\LENSES\\LENS1.TXT"] = b"# 35mm\r\nLIGHT = 5\r\n"
            files["B:\\LENSES\\LENS2.TXT"] = b"DISTORTION=100\nLIGHT=-5\nRED1=9\nBLUE4=-9\n"
            files["A:\\LENSES\\LENS3.TXT"] = b"distortion=-100"

            assert choose(1) == 1
            got = frame(g)
            assert got[ADAPTER] == bytes([1, 0, *[0] * 8, 5])
            on, gains = light(g)
            assert on == 1 and gains[0] == 2048 and gains[27] == 4493
            assert all(x <= y for x, y in zip(gains, gains[1:]))
            assert g.call(0x022AD9C0, FRAME, 0) == 0            # no distortion stage for this profile
            neutral = colour(g)
            # A lens with contacts, or an adapter set up in the stock menu, is left alone.
            for f in ({"x944": 0}, {"x5D68": 2, "x5D72": 1}):
                assert frame(g, **f) == frame(stock, **f)

            assert choose(2) == 2
            frame(g)
            on, gains = light(g)
            assert on == 1 and gains[0] == 2048 and gains[27] == 889
            assert colour(g) != neutral
            assert g.call(0x022AD9C0, FRAME, 0) == 1
            for mode in range(9):
                head, scale = radial(g, 6, mode)
                assert head == plain[0]
                assert scale[0] == 65536 and all(x > y for x, y in zip(scale, scale[1:]))
                assert 0.950 < scale[30] / 65536 < 0.955
            assert hardware(g) == (162, 162, 4096, 4096) + radial(g, 6)[1]
            assert radial(g, 0) == plain

            assert choose(3) == 3
            head, scale = radial(g, 6)
            assert head == plain[0] and all(x < y for x, y in zip(scale, scale[1:])) and max(scale) <= 65536
            assert 0.948 < scale[0] / 65536 < 0.951
            assert choose(0) == 0
            assert min(radial(g, 6)[1]) > 60000                 # a photo still in the queue
            assert frame(g) == frame(stock)
            print(f"slot {slot}: lens profiles passed, falloff, colour and distortion")


if __name__ == "__main__":
    main()
