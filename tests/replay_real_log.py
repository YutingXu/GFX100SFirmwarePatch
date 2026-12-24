"""The log profiles in place of the camera's own F-Log, in the packaged slots and stock 2.13's builders.

  python3 tests/replay_real_log.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock builds matrix and tone curve of a picture. Without a profile, on a film or HLG picture, a photo or a RAW
conversion, every byte must be stock's. On F-Log in a movie only the matrix, the curve's points and its section sizes
may differ, and the curve must be the profile's formula, worked out here again in Python from the light that stock's
own F-Log curve gives. Also: a clip keeps its profile, NATURAL and a profile never act together, and a .flog file from
the card in the menu's own path. SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.card_files import mount  # noqa: E402
from tests.isp_guest import STACK, Guest, library  # noqa: E402
from tools.gen_log_preset import BASE_MAP, KIND_LUT10, KIND_PARAM, OPEN_PRESETS, eval_param, pack_flog  # noqa: E402

CFG, OUT, OUT2, KEYS, ROUTE, CLIP, MODE = 0x8000000, 0x8100000, 0x8100400, 0x01CBF518, 0x01C9843C, 0x02F3BDEC, 0x01CBFC98
MOVIE, LOG, LUT, FILM, ROW = 1 << 26, 27, 4, 0x451, 0x7D5
STORE, GET, GATE, STOP = 0x0215DEBC, 0x021697E4, 0x0215B650, 0x7FF00000
NEEDS_F_LOG, HLG_ON, NO_CARD, NO_FILE, BAD_SIZE, BAD_FILE, LOADING = 0x7D, 0x7F, 0x81, 0x82, 0x83, 0x84, 0x88
# menu value: formula, most that the curve may be off in codes of 1023, ProCinemaLogProfile
P = {1: ("acescct", 4.0, 1), 2: ("openlog-14", .6, 3), 3: ("openlog-15", 1.6, 4), 5: ("openlog-12", .5, 5), 6: ("parametric", .5, 6)}
SPEC_MATRIX = 16                                    # ccm_q10 in ProCinemaLogSpec
SIZES = (2, 2, 3, 4, 5, 6, 6, 6, 7, 7)


def formula(name):
    c = OPEN_PRESETS[name]
    return lambda x: eval_param(x, BASE_MAP[c["base"]], c["a"], c["b"], c["c"], c["d"], c["cut"], c["gain"], c["offset"])


def flog_light(y):
    return max(0.0, (10 ** ((y - .790453) / .344676) - .009468) / .555556 if y >= .100537775 else (y - .092864) / 8.735631)


def curve(points, sizes):
    out = []
    for s, n in enumerate(sizes):
        n = 16 << n; p = points[3 * s:3 * s + 4]
        out += [((1 - u) ** 3 * p[0] + 3 * u * (1 - u) ** 2 * p[1] + 3 * u * u * (1 - u) * p[2] + u ** 3 * p[3]) / 16383 for u in (i / n for i in range(n))]
    return out + [points[30] / 16383]


def stage(g, **fields):
    """Stock's settings for a picture, then its two builders. Returns the matrix block and the tone block."""
    g.put(CFG, bytes(0x400)); g.put(0x7FFF0000, bytes(0x8000))
    g.call(0x021A430C, CFG); g.call(0x021A516C, CFG)
    for k, v in {"x59": 1, "x86": 2, "x5A": 1, **fields}.items(): g.u8(CFG + int(k[1:], 16), v)
    g.put(OUT, b"\xA5" * 0x100); g.put(OUT2, b"\xA5" * 0x40)
    g.call(0x0219B05C, CFG, OUT); g.call(0x0219A7C4, OUT2, CFG)
    return g.get(OUT2, 0x40), g.get(OUT, 0x100)


def depth(g, **fields):
    """Bytes of stack for a whole Live View picture's settings, and for each of the two builders in it."""
    stage(g, **fields); g.call(0x021A4298, CFG, 9); out = []
    for pc, args in ((0x0218D9A8, (OUT + 0x1000, CFG)), (0x0219B05C, (CFG, OUT)), (0x0219A7C4, (OUT2, CFG))):
        g.put(STACK - 0x4000, b"\xA5" * 0x4000); g.call(pc, *args)
        left = g.get(STACK - 0x4000, 0x4000); out.append(0x4000 - (len(left) - len(left.lstrip(b"\xA5"))))
    return out


def param(name, **change):
    c = {**OPEN_PRESETS[name], **change}
    f = lambda x: eval_param(x, BASE_MAP[c["base"]], c["a"], c["b"], c["c"], c["d"], c["cut"], c["gain"], c["offset"])
    payload = struct.pack("<7f24sI", *(c[k] for k in ("a", "b", "c", "d", "cut", "gain", "offset")), b"TEST", BASE_MAP[c["base"]])
    return pack_flog(KIND_PARAM, payload, c["vui"], c["lin_max"], c.get("grey", round(f(.18) * 1023)), round(f(0) * 1023))


class Slot:
    def __init__(self, lib, ram, cfgdata, card, slot):
        self.g = g = Guest(lib, ram, cfgdata, card, slot)
        self.files = mount(g)
        g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
        self.keys = g.w32(KEYS) & ~MOVIE
        g.u8(MODE, 5)
        self.set(1, 1)

    def set(self, route, movie, clip=0):
        self.g.u8(ROUTE, route); self.g.u32(KEYS, self.keys | (MOVIE if movie else 0)); self.g.u32(CLIP, clip)

    def choose(self, v, group=ROW + LOG):
        if group == FILM and v in (0x24, 0x25) and "pro_bank_pipeline" in self.g.sym: group, v = 0x80C, v - 0x23
        self.g.run(STORE, STOP, (group, v), 20_000_000)
        if hasattr(self.files, "check"): self.files.check()

    def value(self, row=LOG): return self.g.call(self.g.sym["gfx_pro_native_menus_get_val"], row)
    def shown(self): return self.g.run(GET, STOP, (ROW + LOG,), 20_000_000)
    def can(self, v): return self.g.run(GATE, STOP, (1, ROW + LOG, v), 8_000_000) == 1


def run(lib, ram, cfgdata, card, slot):
    stock, s = Guest(lib, ram, cfgdata), Slot(lib, ram, cfgdata, card, slot)
    g = s.g
    kinds = [{"x142": k, **v} for k in (0, 1, 2) for v in ({}, {"x6F": 3}, {"x49": 1}, {"x5A": 8}, {"x59": 0})]
    plain = [stage(stock, **k) for k in kinds]
    flog = [i for i, k in enumerate(kinds) if k["x142"] == 1 and k.get("x59", 1)]

    def all_stock(what, only=range(len(kinds))):
        for i in only: assert stage(g, **kinds[i]) == plain[i], (slot, what, kinds[i])
    for route in (0, 1, 2):
        for movie in (0, 1): s.set(route, movie); all_stock(("no profile", route, movie))

    # The row: HLG works without F-LOG, all others only with it.
    for route, kind in ((0, 0), (1, 1), (2, 2), (5, 0)):
        s.set(1, 1); s.choose(2); s.set(route, 1)
        assert s.shown() == (NEEDS_F_LOG, 2, HLG_ON)[kind], (route, hex(s.shown()))
        for v in (1, 2, 3, 5, 6): assert s.can(v) == (kind == 1), (route, v)
        assert s.can(4) == (kind == 0) and s.can(0)
    s.set(1, 1)

    def check(v, light_of, most, own):
        worst = 0
        for i in flog:
            m, t = stage(g, **kinds[i]); m0, t0 = plain[i]
            assert m[:1] == m0[:1] and m[20:] == m0[20:] and t[196:] == t0[196:], (slot, v, kinds[i], "other bytes")
            assert tuple(t[186:196]) == SIZES and t[:62] == t[62:124] == t[124:186] and t[:62] != t0[:62]
            x0, x1 = curve(struct.unpack("<31H", t0[:62]), t0[186:196]), curve(struct.unpack("<31H", t[:62]), SIZES)
            worst = max(worst, max(abs(b - light_of(flog_light(a))) * 1023 for a, b in zip(x0, x1)))
            assert all(a <= b for a, b in zip(x1, x1[1:]))
            a, b = struct.unpack("<9h", m0[2:20]), struct.unpack("<9h", m[2:20])
            if not own: assert a == b
            assert all(sum(b[r:r + 3]) == 1024 for r in (0, 3, 6)) and all(-4096 <= q <= 4095 for q in b)
            if own:
                want = [sum(own[3 * r + k] * a[3 * k + c] for k in range(3)) / 1024 for r in range(3) for c in range(3)]
                assert all(abs(p - q) < 1.6 for p, q in zip(b, want)), (b, want)
        assert worst < most, (slot, v, worst)
        return worst

    film = [i for i in range(len(kinds)) if i not in flog]
    said = []
    for v, (name, most, number) in P.items():
        s.choose(v); assert s.value() == v
        own = struct.unpack("<9h", g.get(g.call(g.sym["pro_log_get_spec"], number) + SPEC_MATRIX, 18))
        said.append(f"{name} {check(v, formula(name), most, own):.2f}")
        all_stock("film and HLG pictures", film)
        for route, movie in ((0, 1), (2, 1), (1, 0), (0, 0)): s.set(route, movie); all_stock(("F-LOG off or a photo", v, route, movie))
        s.set(1, 1)
        for mark in (0x80, 0x81, 0x82): stage(g, x142=mark)     # a conversion: must not stop, checked by its own replays
    s.choose(4); all_stock("HLG profile on F-Log")
    s.choose(0); all_stock("off again")

    s.choose(1); deep = depth(g, **kinds[flog[0]]), depth(stock, **kinds[flog[0]])
    print(f"slot {slot}: stack for a picture, its curve and its matrix: {deep[0]} bytes, stock {deep[1]}")
    s.choose(0)

    # A clip keeps what it began with, also OFF.
    i = flog[0]
    s.choose(2); two = stage(g, **kinds[i]); s.choose(5); five = stage(g, **kinds[i]); assert two != five
    s.set(1, 1, 0x4000); assert stage(g, **kinds[i]) == five
    for v in (2, 0, 1): s.choose(v); assert stage(g, **kinds[i]) == five, v
    # Chosen before the clip but not yet in a picture: the clip keeps what the last picture had.
    s.set(1, 1, 0xFFFFFFFF); s.choose(5); assert stage(g, **kinds[i]) == five; s.choose(2); s.set(1, 1, 0x4000); assert stage(g, **kinds[i]) == five
    s.set(1, 1, 0xFFFFFFFF); assert stage(g, **kinds[i]) != five
    s.choose(0); s.set(1, 1, 0); all_stock("no clip", [i]); s.set(1, 1, 0x4000); all_stock("clip without a profile", [i])
    s.choose(2); all_stock("chosen during the clip", [i]); s.set(1, 1, 0); assert stage(g, **kinds[i]) == two

    # NATURAL and a profile: the last choice switches the other one off. F-Log pictures never get NATURAL.
    s.choose(0); look = {}
    for v in (0x24, 0x25):
        s.set(0, 0); s.choose(v, FILM); look[v] = stage(g, **kinds[0]); assert look[v] != plain[0], "NATURAL did nothing"
        s.set(1, 1); all_stock("NATURAL on F-Log", flog)
        s.choose(2); assert stage(g, **kinds[i]) == two; all_stock("the profile took NATURAL's place", film)
        s.choose(v, FILM); assert not s.value(); all_stock("NATURAL took the profile's place", flog)
    s.choose(0, FILM)
    # Both set, which no menu does: F-Log gets the profile alone, a film picture none of the two.
    at = g.sym["g_pro_menu_state"]
    s.choose(2); a = g.get(at, 128); s.choose(0); b = g.get(at, 128)
    word = [k for k in range(20, 128) if a[k] == 2 and b[k] == 0]; assert len(word) == 1, word
    s.choose(0x24, FILM); g.u8(at + word[0], 2); assert s.value() == 2
    assert stage(g, **kinds[i]) == two; all_stock("both set", film)
    s.choose(0); s.choose(0, FILM)

    # A curve from the card.
    if "gfx_pro_card_event" in g.sym:
        f = s.files; f.drives = "A"; f.map()
        assert s.can(7)
        s.choose(2)

        def load(why):
            s.choose(7); assert s.shown() == LOADING and s.value() == 2 and stage(g, **kinds[i]) == two
            f.finish(); assert s.shown() == why, (hex(s.shown()), hex(why))
        load(NO_FILE)
        good = param("parametric")
        bad = bytearray(good); bad[40] ^= 1
        table = pack_flog(KIND_LUT10, struct.pack("<1024H", *range(1024)), (9, 2, 9), 16.0, 12, 0)
        for data, why in ((bytes(bad), BAD_FILE), (good[:-1], BAD_FILE), (good + b"\0", BAD_FILE), (table, BAD_SIZE), (b"LOG", BAD_FILE),
                          (param("parametric", a=-6.0, cut=5.0, grey=500), BAD_FILE), (param("parametric", gain=9.0), BAD_FILE),
                          (param("parametric", grey=700), BAD_FILE), (param("parametric", c=-.24), BAD_FILE)):
            f.clear(); f["A:\\LOG\\MINE.FLO"] = data; load(why)
            assert s.value() == 2 and stage(g, **kinds[i]) == two
        g.u32(0x0005C104, g.w32(0x0005C104) + 2100); assert s.shown() == 2      # the reason goes after 20 s
        f.clear(); f["A:\\LOG\\._MINE.FLO"] = b"x" * 88; f["A:\\LOG\\BIG.FLO"] = table; f["A:\\LOG\\MINE.FLOG"] = good
        load(7); assert s.value() == 7
        said.append(f"from the card {check(7, formula('parametric'), .5, None):.2f}")
        mine = stage(g, **kinds[i])
        # Chosen again with the card out: the old curve stays.
        f.drives = ""; f.map(); s.choose(7); f.finish(); assert s.shown() == NO_CARD and s.value() == 7 and stage(g, **kinds[i]) == mine
        # Another file replaces it only when it is complete.
        f.drives = "A"; f.map(); f["A:\\LOG\\MINE.FLOG"] = param("openlog-12")
        s.choose(7); assert stage(g, **kinds[i]) == mine; f.finish(); assert stage(g, **kinds[i]) != mine
        check(7, formula("openlog-12"), .5, None)
        assert all(n[0] == "A" for n in f) and not f.lost
        # A LUT chosen while the curve is read: the curve no longer counts.
        s.choose(2); s.choose(7); s.choose(0); f.finish(); assert s.value() == 0; all_stock("dropped")
    print(f"slot {slot}: F-Log, HLG, film, photo as stock without a profile; largest error of 1023 with one: {', '.join(said)}", flush=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("card", type=Path); p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True); p.add_argument("--lib", type=Path, required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(a.lib, work)
        for slot in "ab":
            run(lib, a.stock_ram.read_bytes(), a.cfgdata.read_bytes(), a.card, slot)


if __name__ == "__main__":
    main()
