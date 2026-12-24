"""The photo on screen while PLAY waits for Clarity, on both packaged slots, with stock 2.13 code.

  python3 tests/replay_play_preview.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock's own step 89 runs, takes and frees memory from stock's pools, and reports its small copy. The scaler is a
model: the small copy is a test picture put where stock would have the scaler write it. The display registers are
set through stock's own commit call at 0x0126961C. See docs/PLAY_PREVIEW.md.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import ctypes as C
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import SP, library  # noqa: E402
from tests.replay_clarity import CTX, PHOTOS, STRIDE  # noqa: E402
from tests.profile_clarity import picture  # noqa: E402
from tests import replay_clarity_pair as pair  # noqa: E402

MODE, NEXT, MENU, NEWEST = 0x01CBFC98, 0x01CBFC9B, 0x01B08A24, 0x038E721C
PANEL, LCDC = 0x01CB1D2C, 0xFFFA9000
W, H, SW, SH, PITCH = 1024, 768, 1536, 1152, 0xC80
WINDOW = 0x90000000
# final width and height at size L: 4:3, 3:2, 16:9, 1:1, 65:24, 5:4, 7:6
SHAPES = ((11648, 8736), (11648, 7768), (11648, 6552), (8736, 8736), (11648, 4304), (10928, 8736), (10192, 8736))


def source():
    """Whole small copy. Luma and colour change along both axes, with a sharp edge every 48 pixels."""
    rows = []
    for y in range(SH + 64):
        r = bytearray(PITCH)
        for x in range(0, SW + 64, 2):
            r[2 * x:2 * x + 4] = bytes((luma(x, y), luma(x + 1, y), *colour(x, y)))
        rows.append(bytes(r))
    return b"".join(rows)


def luma(x, y): return (x // 7 + y // 5 + (90 if (x // 48 + y // 48) & 1 else 0)) & 0xFF if x < SW and y < SH else 0xEE
def colour(x, y): return (40 + x // 10) & 0xFF, (200 - y // 8) & 0xFF


class Shot(pair.Pair):
    """Stock's memory windows with real memory behind them."""

    def __init__(self, *a, **kw):
        self.seen, self.open, self.flushes, self.small = set(), 0, 0, None
        super().__init__(*a, **kw)
        self.on(0x02312128, self.flush)
        self.on(0x022918AC, lambda *_: 1)                   # the developed photo has its place, not modelled here

    def on(self, address, fn):                              # the first one at an address counts
        super().on(address, self.unmap if address == 0x02313520 else fn)

    def flush(self, *_):
        self.flushes += 1
        return 0

    def unmap(self, _handle, va, *_):
        self.open -= self.g.w32(va) >= 0x10000000           # Clarity's own windows are at 0x9000000
        return 0

    def back(self, at, size):
        for page in range(at >> 20, (at + size - 1 >> 20) + 1):
            if page not in self.seen and page >= 0x100:
                self.g.ok(self.g.lib.uc_mem_map(self.g.uc, page << 20, 1 << 20, 3))
                self.seen.add(page)

    def map(self, owner, r1, lo, hi):
        g, sp = self.g, self.g.reg(SP)
        size = g.w32(sp)
        if owner != 0x13: return super().map(owner, r1, lo, hi)
        va = lo if not hi else WINDOW + (lo & 0x0FFFFFFF)
        self.back(va, size)
        if hi:
            assert size == PITCH * (SH + 64) and self.small in (None, (hi, lo)), "not the small copy"
            g.put(va, SOURCE)
        else:
            g.put(va, b"\xA5" * size)                       # old content of the block
        g.u32(g.w32(sp + 8), va); g.u32(g.w32(sp + 12), 0x77)
        self.open += 1
        return 0


def camera(lib, ram, cfg, card, slot, mode=3, coming=0):
    real, pair.Pair = pair.Pair, Shot
    try: p = pair.fresh(lib, ram, cfg, card, slot)
    finally: pair.Pair = real
    g = p.g
    g.u8(MODE, mode); g.u8(NEXT, coming); g.u8(MENU, 0)
    g.u8(0x02FECD64, 9); g.u8(0x0399B348, 0)                # stock's memory layout for shooting
    g.u32(PANEL, H << 16 | W)
    g.call(0x022DDB34)                                      # no unfinished photo
    return p


def press(p, n, shape=0, newest=True, size=0):
    """One photo up to the end of step 89."""
    g = p.g
    # +0xD46 is the size, +0x8DA the shape. The helper calls them the other way round.
    at = picture(p.c, n, 3, pair.WIDTH, pair.LINES, size, shape)
    g.u32(at + 296 + 8, pair.INPUT)
    if newest: assert g.call(0x022E0034, n, 0) == 0         # stock adds the photo to its list
    w = pair.Worker(n, n, 0)
    w.ops = [89]
    p.run([w])
    return at, w


def shown(p):
    """What the display unit gets from one stock commit. None: stock's own live picture."""
    g = p.g
    stock = {0x164: 0, 0x168: 0x3D99A000, 0x16C: 0x140, 0x170: 0x3000400, 0x174: 0, 0x178: 0x3000400, 0x17C: 0x10001000,
             8: 0x11010}
    for a, v in stock.items(): g.u32(LCDC + a, v)
    g.run(0x0126961C, 0x01269620, (LCDC + 0x17C, 0x10001000))
    now = {a: g.w32(LCDC + a) for a in stock}
    return None if now == stock else now


def expect(x, y, shape):
    """The same reduction in plain arithmetic, from the middle of each output pixel."""
    w, h = SHAPES[shape]
    left, top = (W - w * W / 11664) / 2, (H - h * H / 8749) / 2
    if left < 4: left = 0
    if top < 4: top = 0
    if y < top - 1 or y > H - top or x < left - 4 or x > W - left + 4: return "black"
    if y < top + 1 or y > H - top - 1.5 or x < left + 4 or x > W - left - 5: return None    # on the edge
    def weights(v): return ((v // 2 * 3, 2), (v // 2 * 3 + 1, 1)) if not v & 1 else ((v // 2 * 3 + 2, 2), (v // 2 * 3 + 1, 1))
    return sum(luma(a, b) * i * j for a, i in weights(x) for b, j in weights(y)) / 9


def check_picture(p, regs, shape):
    assert regs[0x164] == 0 and regs[0x16C] == W * 2 // 8 and regs[0x170] == H << 16 | W and regs[8] & 0x10, regs
    raw = p.g.get(regs[0x168], W * H * 2)
    worst = 0
    for y in range(0, H, 5):
        for x in range(y % 3, W, 11):
            want, at = expect(x, y, shape), (y * W + x) * 2
            pix = raw[y * W * 2 + x // 2 * 4: y * W * 2 + x // 2 * 4 + 4]
            if want == "black": assert pix == b"\0\0\x80\x80", (shape, x, y, pix.hex())
            elif want is not None:
                worst = max(worst, abs(pix[x & 1] - want))
                a = x // 4 * 6 + (0 if x % 4 < 2 else 4)
                for got, ref in zip(pix[2:], colour(a, y * 3 // 2)):
                    assert abs(got - ref) <= 2, (shape, x, y, got, ref)
    assert worst <= 1.6, (shape, worst)
    return worst


def free(p): return [p.g.call(0x0229347C, c, lane, 0) for c, lane in ((83, 4), (43, 0))]


def one_slot(lib, ram, cfg, card, slot):
    def new(**kw): return camera(lib, ram, cfg, card, slot, **kw)
    for shape in range(7):
        p = new()
        before = free(p)
        at, w = press(p, 5, shape)
        held = free(p)
        assert shown(p) is None, "live view changed although PLAY was not pressed"
        p.g.u8(NEXT, 4)
        regs = shown(p)
        assert regs, "PLAY waits, and the photo is not on screen"
        worst = check_picture(p, regs, shape)
        assert p.open == 0 and p.flushes >= 3, "a memory window or cache content stayed behind"
        assert before[1] - held[1] == 1, held
        if shape == 0:
            stock = pair.fresh(lib, ram, cfg)
            sat = picture(stock.c, 5, 3, pair.WIDTH, pair.LINES, 0, 0)
            stock.g.u32(sat + 296 + 8, pair.INPUT)
            sw = pair.Worker(5, 5, 0); sw.ops = [89]
            stock.run([sw])
            assert w.jobs == sw.jobs, "step 89 gave the engines other jobs than stock"
            assert held[0] == free(stock)[0], "Clarity's own store lost a block"
            pair.close(stock)
            p.g.u32(PANEL, 960 << 16 | 1280)                # viewfinder
            eye = shown(p)
            assert eye[0x178] == 960 << 16 | 1280 and eye[0x17C] == 0xCCC0CCC, eye
            p.g.u32(PANEL, H << 16 | W)
            for a, v, why in ((NEXT, 0, "PLAY taken back"), (NEXT, 5, "Setup"), (NEXT, 13, "sleep"), (NEXT, 14, "power-off"),
                              (MODE, 4, "Playback is there"), (MENU, 1, "a menu is open")):
                old = p.g.r8(a)
                p.g.u8(a, v)
                assert shown(p) is None, why
                p.g.u8(a, old)
            assert shown(p)
            assert p.g.call(0x022E0034, 6, 0) == 0          # a newer photo
            assert shown(p) is None, "an older photo is on screen"
            assert p.g.call(0x022E011C, 6) == 0
            assert shown(p)
            for full in ((0x01878010, 7), (0x03B9FDE7, 1)): p.g.u8(*full)
            assert shown(p) is None, "Playback has the memory"
            p.g.u8(0x01878010, 1)
        p.g.call(0x022C2D34, 5)                             # stock frees the photo
        assert free(p) == before, (free(p), before)
        assert shown(p) is None, "a freed picture is on screen"
        pair.close(p)
        print(f"  slot {slot} shape {shape}: picture right, largest error {worst:.1f} of 255")

    for size in (1, 2):
        p = new()
        press(p, 5, 1, size=size)
        p.g.u8(NEXT, 4)
        check_picture(p, shown(p), 1)
        pair.close(p)
    # A second photo: its picture replaces the first, and there is never more than one of ours per photo.
    p = new()
    press(p, 5)
    press(p, 6)
    p.g.u8(NEXT, 4)
    assert shown(p) and p.g.w32(p.g.sym["g_pro_play_preview"] + 8) == 6
    p.g.call(0x022C2D34, 5)
    assert shown(p), "the newest photo's picture went with the older photo"
    p.g.call(0x022C2D34, 6)
    assert shown(p) is None
    pair.close(p)

    def none(why, **kw):
        p = new(**{k: v for k, v in kw.items() if k in ("mode", "coming")})
        if "taken" in kw:
            for i in range(kw["taken"]):
                tag = 0x0BFF0000 + i * 32
                p.g.call(0x022939E0, tag, 4)
                p.g.put(0x7FFF8000, struct.pack("<3I", 1, 0, 0))
                assert p.g.call(0x02293644, tag, 43, 0x22, 1 << 24) == 1
        before = free(p)
        if kw.get("other"): assert p.g.call(0x022E0034, 9, 0) == 0
        press(p, 5, kw.get("shape", 0), newest=not kw.get("other"), size=kw.get("size", 0))
        p.g.u8(MODE, 3); p.g.u8(NEXT, 4)
        assert shown(p) is None, why
        assert free(p)[1] == before[1] and p.open == 0, why
        assert p.g.w32(p.g.sym["g_pro_play_preview"] + 28) == kw["code"], (why, p.g.w32(p.g.sym["g_pro_play_preview"] + 28))
        pair.close(p)
        print(f"  slot {slot} {why}: stock's screen stays")
    none("RAW conversion in Playback", mode=4, code=1)
    none("camera going to sleep", coming=13, code=1)
    none("a newer photo is on its way", other=True, code=2)
    none("an unknown shape", shape=7, code=4)
    none("the 35 mm format", size=4, code=4)
    none("little memory left", taken=20, code=5)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("card", type=Path)
    a.add_argument("--stock-ram", type=Path, required=True)
    a.add_argument("--cfgdata", type=Path, required=True)
    a.add_argument("--lib", required=True)
    a = a.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    global SOURCE
    SOURCE = source()
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        for slot in "ab": one_slot(lib, ram, cfg, a.card, slot)
    print("OK: the photo is on screen while PLAY waits for Clarity")


if __name__ == "__main__":
    main()
