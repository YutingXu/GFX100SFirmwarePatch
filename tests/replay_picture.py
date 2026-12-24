"""Replay DR800, area D-range, smooth skin and recipes in the stock 2.13 parameter builder.

  python3 tests/replay_picture.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

CARD_DIR is a patch.py output made with --keep-build --sd-cube. CFGDATA is the camera's own
parameter area (256 KiB at *0x018C3CF0), for example from an emulator boot snapshot.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import hashlib
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library, PC  # noqa: E402
from tests.card_files import mount  # noqa: E402

CFG, OUT, OUT_SIZE = 0x8000000, 0x8100000, 0x19CC
LIVE = 0x02D6CD18
DR_MODE = 20 + 55 + 4      # pro_dr_mode in ProNativeMenuState
INFO, KEYS = 0x01C97EB8, 0x01CBF518
FALL = (204, 196, 226, 223, 225, 233, 205, 231, 231, 216, 221, 229, 215, 222, 230, 209, 221, 231, 210,
        222, 230, 212, 211, 231, 194, 207, 221, 218, 226, 231, 228, 235, 236, 217, 226, 231, 229, 234, 235)
FILMS = (0, 1, 2, 3, 5, 8, 12, 14, 18)


def build(g, at=CFG, **fields):
    """Stock defaults, still JPEG stage list, then the stock dispatcher."""
    g.put(at, bytes(0x400))
    g.put(0x7FFF0000, bytes(0x8000))    # the stock defaults copy some unwritten stack bytes
    g.call(0x021A430C, at)
    g.call(0x021A516C, at)
    base = {0x59: 1, 0x86: 2, 0x5A: 1}
    base.update({int(k[1:], 16): v for k, v in fields.items()})
    for off, v in base.items():
        g.u8(at + off, v)
    g.call(0x021A4298, at, 4)
    before = g.get(at, 0x320)
    g.put(OUT, b"\xA5" * OUT_SIZE)
    g.call(0x0218D9A8, OUT, at)
    return g.get(OUT, OUT_SIZE), before, g.get(at, 0x320)


def gain(o): return struct.unpack_from("<40H", o, 0x78)
def detail(o): return [struct.unpack_from("<10h", o, 0x1192 + 0x88 + 24 * b + 4) for b in range(4)]


def differs(a, b, allowed):
    bad = [i for i in range(len(a)) if a[i] != b[i] and not any(lo <= i < hi for lo, hi in allowed)]
    assert not bad, f"unexpected change at {[hex(i) for i in bad[:8]]}"


def rising(g, stock):
    for k in range(39):
        # Rounding of one count is stock behaviour too.
        assert g[k + 1] * 256 + 512 >= g[k] * FALL[k] or stock[k + 1] * 256 < stock[k] * FALL[k], (k, g[k], g[k + 1])
    assert max(g) <= 16383 and g[39] == stock[39]


def menu(g, group, value):
    """Press OK on a menu value. Returns the value stock goes on to store, or None."""
    g.reg(PC, 0)
    try:
        g.run(0x0215DEBC, 0x0215DECC, (group, value))
    except RuntimeError:
        if g.reg(PC) == 0x7FF00000:
            return None
        raise
    return g.reg(66 + 1)


def pred(g, group, value): return g.run(0x02170F44, 0x7FF00000, (group, value))


def run_slot(lib, ram, cfgdata, card, slot):
    stock, g = Guest(lib, ram, cfgdata), Guest(lib, ram, cfgdata, card, slot)
    g.call(g.sym["gfx_pro_native_menus_get_val"], 0)   # first use fills the menu state
    count = 0

    # 1. Everything off: the same bytes as stock.
    for film in FILMS:
        for dr in range(3):
            for f in ({}, {"x79": 1}, {"x14E": 2}, {"x142": 1}):
                f = dict(f, x78=dr, x5A=film)
                a, b = build(stock, **f), build(g, **f)
                assert a == b, f      # output, and the block before and after
                count += 1
    for step in range(3):
        for prio in ((0, 0), (1, 0), (0, 1)):
            assert stock.call(0x0239BE34, step, *prio) == g.call(0x0239BE34, step, *prio)
    print(f"slot {slot}: switches off, {count} parameter blocks and 9 exposure offsets match stock")

    # 2. DR800: menu, exposure offset, frame tag. Left out of a kit, its row is hidden and a value left in memory does nothing.
    dr800 = "dr800" in json.loads((Path(card) / "manifest.json").read_bytes())["features"]
    if not dr800:
        mode = g.sym["g_pro_menu_state"] + DR_MODE
        for iso in (0, 19, 20, 35):
            g.u8(INFO + 0x78, iso)
            assert pred(g, 0x469, 0x20) == pred(g, 0x469, 0x21) == 3 and pred(g, 0x469, 2) == pred(stock, 0x469, 2)
            for left in (0, 0x20, 0x21):
                g.u8(mode, left)
                assert menu(g, 0x469, 0x20) is None and g.r8(mode) == left
                assert g.call(0x0239BE34, 2, 0, 0) == stock.call(0x0239BE34, 2, 0, 0) == 200, (iso, left)
                assert g.run(0x021697E4, 0x7FF00000, (0x469,)) != 0x20, (iso, left)
                assert build(g, at=LIVE, x78=2)[0] == build(stock, at=LIVE, x78=2)[0], (iso, left)
            g.u8(mode, 0x20); assert menu(g, 0x469, 1) == 1 and g.r8(mode) == 0      # a stock choice clears it
        print(f"slot {slot}: DR800 is not in this kit: hidden, refused, and a value left in memory changes nothing")
    if dr800:
        g.u8(INFO + 0x78, 19)
        assert pred(g, 0x469, 0x20) == 1 and menu(g, 0x469, 0x20) is None   # ISO 640: greyed, refused
        assert g.call(0x0239BE34, 2, 0, 0) == 200
        g.u8(INFO + 0x78, 20)
        assert pred(g, 0x469, 0x20) == 0 and pred(g, 0x469, 0x21) == 3
        assert menu(g, 0x469, 0x20) == 3        # stock stores its own DR400
        for iso, movie, want in ((20, 0, 300), (35, 0, 300), (19, 0, 200), (0, 0, 200), (3, 0, 200), (20, 1, 200)):
            g.u8(INFO + 0x78, iso)
            g.u32(KEYS, 0x04000000 if movie else 0)
            assert g.call(0x0239BE34, 2, 0, 0) == want, (iso, movie)
            assert (g.run(0x021697E4, 0x7FF00000, (0x469,)) == 0x20 if want == 300 else True)
        g.u32(KEYS, 0)
        g.u8(INFO + 0x78, 23)
        for step in (0, 1):
            assert g.call(0x0239BE34, step, 0, 0) == stock.call(0x0239BE34, step, 0, 0)
        for prio in ((1, 0), (0, 1)):
            assert g.call(0x0239BE34, 2, *prio) == stock.call(0x0239BE34, 2, *prio)
    assert g.call(0x0239BE34, 3, 0, 0) == 300
    frame, ae = 0x8200000, 0x8210000
    for code, ev, want in ((3, 300, 4), (3, 200, 3), (2, 100, 2), (3, -1, 3)):
        g.put(frame, bytes(0x6000)); g.put(ae, bytes(0x60))
        g.u8(ae + 0x1E, code); g.put(ae + 0x1C, struct.pack("<h", ev))
        g.u8(frame + 0xE1C, code); g.u8(frame + 0x401D, code)
        g.reg(66 + 11, STACK_ARGS); g.u32(STACK_ARGS + 8, ae); g.reg(66 + 4, frame)
        g.run(0x02314EEC, 0x02314EF0, (code,))
        assert (g.r8(frame + 0xE1C), g.r8(frame + 0x401D), g.r8(frame + 0xEE4)) == (want, want, code)
        assert g.reg(66 + 4) == frame and g.reg(66 + 11) == STACK_ARGS

    if dr800:
        # The light meter undoes whatever the sensor gain was lowered by, or exposure moves with the setting.
        rec = 0x8220000
        for ev, factor in ((0, 1), (100, 2), (200, 4), (300, 8)):
            for more in (0, 100):
                one, s, got = (x.call(0x02499288, more, e, 0, 0) for x, e in ((stock, 0), (stock, ev), (g, ev)))
                assert abs(got - factor * one) <= factor, (more, ev, got, one)
                assert ev == 300 or got == s
            for flags in ((1, 0), (0, 1)):
                assert g.call(0x02499288, 0, ev, *flags) == stock.call(0x02499288, 0, ev, *flags)
            for base in (0, 600):       # low sensitivity has one fixed factor of its own
                for flags in ((0, 0), (1, 0), (0, 1)):
                    out = []
                    for x, e in ((stock, 0), (stock, ev), (g, ev)):
                        x.put(rec, bytes(0x100)); x.put(rec + 0x8A, struct.pack("<h", base)); x.put(rec + 0x8E, struct.pack("<h", e))
                        out.append(x.call(0x024DD904, rec, *flags))
                    assert out[2] == (factor * out[0] if base and flags == (0, 0) else out[1]), (base, flags, ev, out)
                    assert ev == 300 or out[2] == out[1]

        # Same light, every D-Range step, in P, S, A and M (0x21..0x24): the meter has to come out the same, with ISO fixed and with
        # ISO AUTO, where DR800 is off and stock's DR400 stays.
        assert menu(g, 0x469, 0x20) == 3
        for mode in (0x21, 0x22, 0x23, 0x24):
            g.u8(INFO, mode)
            for iso, top in ((23, 300), (20, 300), (0, 200), (3, 200)):
                g.u8(INFO + 0x78, iso)
                for step in (0, 1, 2):
                    ev = g.call(0x0239BE34, step, 0, 0)
                    assert ev == (top if step == 2 else 100 * step), (hex(mode), iso, step, ev)
                    level = 2 ** (-ev / 100) * g.call(0x02499288, 0, ev, 0, 0) / stock.call(0x02499288, 0, 0, 0, 0)
                    assert abs(level - 1) < 0.01, (hex(mode), iso, step, level)
        g.u8(INFO, 0); g.u8(INFO + 0x78, 23)

    # 3. DR800 tone, still frame. Every other parameter equals stock DR400.
    for film in FILMS:
        a, _, ref = build(stock, x78=2, x5A=film)
        b, _, after = build(g, x78=3, x5A=film)
        assert after[0x78] == 3 and after[:0x78] == ref[:0x78] and after[0x79:] == ref[0x79:]
        differs(a, b, [(0x78, 0x78 + 80)])
        if not a[0x74]:
            continue
        s, t = gain(a), gain(b)
        rising(t, s)
        assert all(abs(t[k] - 2 * s[k]) <= 0.005 * t[k] + 1 for k in range(13)), film
    # The setting alone must not touch an ordinary DR400 photo. Live View follows it.
    if dr800:
        assert build(g, x78=2)[0] == build(stock, x78=2)[0]
        assert gain(build(g, at=LIVE, x78=2)[0]) == gain(build(g, x78=3)[0])
        g.u8(INFO + 0x78, 17)
        assert build(g, at=LIVE, x78=2)[0] == build(stock, at=LIVE, x78=2)[0]
    print(f"slot {slot}: DR800 {'menu, ISO and movie limits, ' if dr800 else ''}frame tag and tone passed")
    assert menu(g, 0x469, 1) == 1 and g.call(0x0239BE34, 2, 0, 0) == 200

    # 4. Area D-range.
    peak = {}
    for value in (0x20, 0x21):
        assert menu(g, 0x473, value) == 4   # stock stores D RANGE PRIORITY OFF
        for film in FILMS:
            for dr in range(4):
                a = build(stock, x78=min(dr, 2), x5A=film)[0]
                b = build(g, x78=dr, x5A=film)[0]
                differs(a, b, [(0x78, 0x78 + 80)])
                if a[0x74]:
                    rising(gain(b), gain(a))
                    if dr < 3:
                        assert gain(b)[21:] == gain(a)[21:]
                        peak[value] = max(peak.get(value, 0), gain(b)[0] / gain(a)[0])
        for f in ({"x79": 1}, {"x142": 1}):
            assert build(g, **f)[0] == build(stock, **f)[0]
    assert 1.4 < peak[0x20] < 1.8 < 2.2 < peak[0x21] < 2.6, peak
    assert menu(g, 0x473, 4) == 4 and build(g)[0] == build(stock)[0]
    print(f"slot {slot}: area D-range passed, deepest shadows x{peak[0x20]:.2f} and x{peak[0x21]:.2f}")

    # 5. Smooth skin above stock STRONG.
    assert menu(g, 0xFF, 0x20) == 2
    for iso in (0, 4, 9, 14):
        a, b = (build(x, x14E=2, x51=iso, x52=iso)[0] for x in (stock, g))
        differs(a, b, [(0x1192 + 0x88, 0x1192 + 0x88 + 96)])
        assert [r[1::2] for r in detail(a)] == [(128,) * 5, (96,) * 5, (32,) * 5, (32,) * 5]
        assert [r[1::2] for r in detail(b)] == [(112,) * 5, (56,) * 5, (0,) * 5, (0,) * 5]
        assert [x[:4] for x in (a[0x121A:], a[0x1232:])] == [x[:4] for x in (b[0x121A:], b[0x1232:])]
    assert build(g)[0] == build(stock)[0]
    assert menu(g, 0xFF, 1) == 1 and build(g, x14E=1)[0] == build(stock, x14E=1)[0]
    print(f"slot {slot}: smooth skin passed")

    # 6. Recipes, including a real read through the card calls.
    files = mount(g)
    val = g.sym["gfx_pro_native_menus_get_val"]
    group = 0x7DA
    tone0, ccm0 = {}, {}
    # The tone and matrix builders write through one block pointer.
    def stages(x, **f):
        x.put(CFG, bytes(0x400)); x.call(0x021A430C, CFG); x.call(0x021A516C, CFG)
        for k, v in dict({"x59": 1, "x86": 2, "x5A": 1}, **f).items():
            x.u8(CFG + int(k[1:], 16), v)
        x.put(OUT, bytes(0x400)); x.call(0x0219B05C, CFG, OUT)
        x.put(OUT + 0x200, bytes(0x40)); x.call(0x0219A7C4, OUT + 0x200, CFG)
        return x.get(OUT, 0xE0), x.get(OUT + 0x200, 0x20)
    base = {f: stages(stock, x5A=f) for f in FILMS}
    for f in FILMS:
        assert stages(g, x5A=f) == base[f]
    def rgb(t): return [struct.unpack_from("<31H", t, 62 * c) for c in range(3)]
    def check(want):
        for f in FILMS:
            t, m = stages(g, x5A=f)
            a, b = rgb(base[f][0]), rgb(t)
            for c in range(3):
                assert all(b[c][i] <= b[c][i + 1] for i in range(30))
                assert b[c][0] == a[c][0] and b[c][30] == a[c][30]
            assert t[186:] == base[f][0][186:]
            if want == 0:
                assert t == base[f][0]; continue
            mid = [b[c][10] - a[c][10] for c in range(3)]
            assert (mid[0] - mid[2]) * want > 0, (f, mid)
            x, y = (struct.unpack_from("<9h", z, 2) for z in (base[f][1], m))
            assert all(abs(sum(x[3 * r:3 * r + 3]) - sum(y[3 * r:3 * r + 3])) <= 3 for r in range(3))
        # Log keeps its own curve.
        assert stages(g, x142=1) == stages(stock, x142=1)
    for option, want in ((1, 1), (2, -1), (0, 0)):
        assert menu(g, group, option) is None and g.call(val, 5) == option
        check(want)
    assert menu(g, group, 1) is None
    for bad in (None, b"", b"WARMTH=101", b"WARMTH", b"GLOW=5", b"WARMTH=5 6", b"TINT=1\nTINT=2", b"# only a note\n", b"COLOR=1" + b"\n" * 600):
        files.clear()
        if bad is not None:
            files["A:\\RECIPES\\RECIPE.TXT"] = bad
        assert menu(g, group, 3) is None and g.call(val, 5) == 1, bad      # keeps the old choice
        files.finish()
        assert g.call(val, 5) == 1, bad
    files.clear()
    files["B:\\RECIPES\\RECIPE.TXT"] = b"\xef\xbb\xbf# evening\r\nwarmth = -40\r\nColor=20 # more\r\nHIGHLIGHT=-100\r\nshadow=100"
    assert menu(g, group, 3) is None and g.call(val, 5) == 1               # still the old one
    files.finish()
    assert g.call(val, 5) == 3
    check(-1)
    assert menu(g, group, 0) is None
    check(0)
    print(f"slot {slot}: recipes passed, nine refused files kept the previous choice")


STACK_ARGS = 0x7FFF9000


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram = a.stock_ram.read_bytes()
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        for slot in "ab":
            run_slot(lib, ram, a.cfgdata.read_bytes(), a.card, slot)


if __name__ == "__main__":
    main()
