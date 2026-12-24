"""EV ZONES and FALSE COLOR against the stock 2.13 picture tables, on both ARM slots.

  python3 tests/replay_zones.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

The stock parameter builder makes the Live View tables for each film, D-range, F-Log and HLG
setting. Known light levels, whole stops from middle grey, are run through those tables here in
floating point. The linked ARM code must put each resulting level in the zone of that stop.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import math
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402
from tools.gen_log_preset import BASE_MAP, OPEN_PRESETS, eval_param  # noqa: E402

CFG, OUT, OUT_SIZE = 0x8000000, 0x8100000, 0x19CC
LIVE, SECT, CUBE = 0x02D6CD18, 0x02D6E544, 0x029152E0
EV = (0x1C1638, 0x3A2470, 0x3F3FB4, 0x2A70D6, 0x2A98C0, 0x2C9682, 0x60C850,
      0xB4CC3C, 0xEAD03A, 0xF09C2C, 0xE86A34, 0xD8324E, 0xE070C0)
MORE = 0x7FFE0000
GAIN = (64, 64, 128, 256, 512, 512, 512, 1024, 1024, 1024, 1024, 1024, 1024)
# Signal of 18 percent grey, from the formulas of tools/gen_log_preset.py.
LOG_GREY = {n: eval_param(.18, BASE_MAP[c["base"]], c["a"], c["b"], c["c"], c["d"], c["cut"], c["gain"], c["offset"]) for n, c in
            ((n, OPEN_PRESETS[k]) for n, k in {1: "acescct", 2: "openlog-14", 3: "openlog-15", 5: "openlog-12", 6: "parametric"}.items())}
CASES = [(f"film {f} DR{100 << d}", {"x5A": f, "x78": d}) for f in (0, 1, 2, 3, 5, 8, 12, 14, 18) for d in range(3)]
CASES += [("movie film", {"x6F": 3}), ("F-Log", {"x142": 1}), ("movie F-Log", {"x142": 1, "x6F": 3}),
          ("HLG", {"x142": 2}), ("movie HLG", {"x142": 2, "x6F": 3}), ("movie HLG DR400", {"x142": 2, "x6F": 3, "x78": 2})]


def live(g, fields):
    """The stock Live View stage list (9), left where the camera keeps the finished tables."""
    g.put(CFG, bytes(0x400))
    g.put(0x7FFF0000, bytes(0x8000))
    g.call(0x021A430C, CFG)
    g.call(0x021A516C, CFG)
    for off, v in {0x59: 1, 0x86: 2, 0x5A: 1, **{int(k[1:], 16): v for k, v in fields.items()}}.items():
        g.u8(CFG + off, v)
    g.call(0x021A4298, CFG, 9)
    g.put(OUT, bytes(OUT_SIZE))
    g.call(0x0218D9A8, OUT, CFG)
    s = g.get(OUT, OUT_SIZE)[0x1518:]
    g.put(SECT, s)
    g.put(LIVE, g.get(CFG, 0x314))
    return s


def curve(knots, widths, x):
    for i, w in enumerate(widths):
        if x <= w or i == len(widths) - 1:
            t = min(x / w, 1)
            a, b, c, d = knots[3 * i:3 * i + 4]
            return a * (1 - t) ** 3 + 3 * b * t * (1 - t) ** 2 + 3 * c * t * t * (1 - t) + d * t ** 3
        x -= w


def shown(s, cube, light):
    gain = curve(struct.unpack_from("<40H", s, 0x34), GAIN, light) / 512 if s[5] else 1
    widths = [16 << w for w in s[0xAE:0xB8]]
    y = 0
    for c, at, weight in ((0, 0xB8, .299), (1, 0xF8, .587), (2, 0x138, .114)):
        v = curve(struct.unpack_from("<31H", s, at), widths, min(8192, light * gain)) / 16383
        if s[0x17]:
            p = v * 15
            i = min(int(p), 14)
            v = (cube[i][c] * (1 - p + i) + cube[i + 1][c] * (p - i)) / 4095
        y += v * weight
    return y * 255


def state(g): return dict(zip(("frames", "sum", "builds", "mode", "known", "floor", "grey", "top", "curve", "grey_in"),
                              struct.unpack("<10I", g.get(g.sym["g_pro_zones"], 40))))


def heap(g):
    """Stock's own heap for its mailboxes, made by stock's code. The tables live in a block from there."""
    assert g.call(0x00040F50, 0x0007C130, 0x0007C164, 0x01B232BC, 768000) == 0
    g.u32(0x0007BD00, 0x0007C130)
    g.u32(0x01B232BC + 0xBB800, 1)
    g.u32(0x0005B610, 16)
    g.put(MORE, struct.pack("<2I", 0xE3A00001, 0xE12FFF1E))     # mov r0, #1; bx lr: go on
    assert g.call(g.sym["gfx_pro_zones_open"]) == 2 and g.call(g.sym["gfx_pro_zones_open"]) == 1


def update(g):
    assert g.call(g.sym["gfx_pro_zones_update"], 7, MORE) == 1


def check(g, name, s, cube, grey):
    update(g)
    z = state(g)
    rgb = [g.call(g.sym["gfx_pro_zones_rgb"], y) for y in range(256)]
    assert z["known"] == 1, (name, z)
    assert grey is None or abs(z["grey"] - grey) <= 2, (name, z)
    seen, worst = [], 0
    for quarter in range(-24, 21):
        light = z["grey_in"] * 2 ** (quarter / 4)
        y = shown(s, cube, min(light, 8192))
        got = rgb[min(255, int(y + .5))]
        if got in (0xFFFFFF, 0x050508):
            # Full sensor or crushed black: only where the picture has run out of levels.
            assert y >= z["top"] - 2 if got == 0xFFFFFF else y <= z["floor"] + 2, (name, quarter, y, z)
            continue
        zone = EV.index(got) - 6
        step = abs(shown(s, cube, min(light * 2 ** .25, 8192)) - y)
        if step >= 2:                       # below that, 8 bits cannot tell quarter stops apart
            worst = max(worst, abs(zone - quarter / 4))
            if quarter % 4 == 0:
                assert zone == quarter // 4, (name, quarter / 4, y, zone, z)
        seen.append(zone)
    assert worst <= 0.75, (name, worst)
    assert seen == sorted(seen), (name, seen)
    before = z["builds"]
    update(g)
    assert state(g)["builds"] == before     # same tables, no second build
    return z, min(seen), max(seen)


def profiles(g, straight):
    """A log profile in place of F-Log: middle grey sits at the profile's own level, and the stops around it."""
    said = []
    state_at = g.sym["g_pro_menu_state"] + 20 + 27
    g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
    g.u8(0x01C9843C, 1); g.u32(0x02F3BDEC, 0); g.u32(0x01CBF518, g.w32(0x01CBF518) | 1 << 26)      # F-LOG RECORDING on, in a movie
    for value in (0, 1, 2, 3, 5, 6, 4):
        g.u8(state_at, value)
        for name, fields in CASES:
            if "F-Log" not in name: continue
            s = live(g, fields)
            for i, node in enumerate(straight): g.put(CUBE + i * 273 * 8, struct.pack("<4H", *node, 0))
            z, lo, hi = check(g, f"profile {value}, {name}", s, straight, 117 if value in (0, 4) else LOG_GREY[value] * 255)
        said.append(z["grey"])
    g.u8(state_at, 0); g.u8(0x01C9843C, 0); g.u32(0x01CBF518, g.w32(0x01CBF518) & ~(1 << 26))
    return said


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("card", type=Path)
    ap.add_argument("--stock-ram", type=Path, required=True)
    ap.add_argument("--cfgdata", type=Path, required=True)
    ap.add_argument("--lib", type=Path, required=True)
    args = ap.parse_args()
    ram, cfgdata = args.stock_ram.read_bytes(), args.cfgdata.read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(args.lib, tmp)
        for slot in "ab":
            g = Guest(lib, ram, cfgdata, args.card, slot)
            heap(g)
            straight = [(i * 273,) * 3 for i in range(16)]
            # A colour table that lifts shadows, lowers white and tints the greys.
            look = [(int(4095 * (.04 + .9 * (i / 15) ** .8)), int(4095 * (.05 + .88 * (i / 15) ** .8)),
                     int(4095 * (.07 + .85 * (i / 15) ** .8))) for i in range(16)]
            greys, count = {}, 0
            for name, fields in CASES:
                s = live(g, fields)
                for i, node in enumerate(straight):
                    g.put(CUBE + i * 273 * 8, struct.pack("<4H", *node, 0))
                log = fields.get("x142", 0)
                z, lo, hi = check(g, name, s, straight, {0: None, 1: 117, 2: 97}[log])
                greys[name] = z["grey_in"]
                count += 1
                if fields.get("x78", 0) == 0:
                    s = bytearray(s)
                    s[0x17] = 1
                    g.put(SECT, bytes(s))
                    for i, node in enumerate(look):
                        g.put(CUBE + i * 273 * 8, struct.pack("<4H", *node, 0))
                    check(g, name + " + colour table", s, look, None)
                    count += 1
                if name in ("film 0 DR100", "F-Log", "movie F-Log", "HLG"):
                    print(f"  {name}: grey at level {z['grey']}, light {z['grey_in']}, zones {lo:+d} to {hi:+d}")
            print("  grey levels with OFF, the five log profiles and HLG on F-Log:", *profiles(g, straight))
            # Stock exposes DR200 and DR400 one and two stops lower. The light at grey must follow.
            for f in (0, 1, 2, 3, 5, 8, 12, 14, 18):
                a, b, c = (greys[f"film {f} DR{100 << d}"] for d in range(3))
                assert abs(math.log2(a / b) - 1) < .1 and abs(math.log2(a / c) - 2) < .1, (f, a, b, c)
            # Tables that make no sense: no stops, and the picture is left as it is.
            g.u8(SECT + 0xAE, 11)
            update(g)
            assert not state(g)["known"]
            assert all(g.call(g.sym["gfx_pro_zones_rgb"], y) == y * 0x010101 for y in range(256))
            print(f"slot {slot}: {count} stock pictures, every whole stop in its own zone")


if __name__ == "__main__":
    main()
