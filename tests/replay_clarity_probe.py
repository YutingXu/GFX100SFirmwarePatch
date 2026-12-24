"""The Clarity probe on both packaged slots, with the stock stage handlers 89 to 102.

  python3 tests/replay_clarity_probe.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Large memory is modelled as 16 MB blocks behind CPU windows, filled with noise. Stock's signal processor is replaced
by a known mix. The probe must hand out exactly what lies at the chosen places and must not change a byte of it.
Not modelled: the real mix, engine times, caches.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import random
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import STACK, STOP, Guest, library  # noqa: E402
from tests.profile_clarity import CTX, HANDLERS, Profile, picture  # noqa: E402
from tests.replay_clarity import PHOTOS, STRIDE  # noqa: E402

BLOCK, LINE, LINES = 1 << 24, 0x6000, 9216
MAGIC, ARM = 0x32594C43, 0x4F474C43
TABLE, PLACES, OUT, PIECES, WORDS = 84, 340, 468, 32, 256
DONE, SIZE, MAP, PLACE = 1, 2, 3, 5
FRAMES = 0x14F000000, 0x1C0000000, 0x140000000               # photo, blur, result, as on the camera
M = 0xFFFFFFFF
WHERE = [(0, 0), (LINES - 1, LINE // 4 - WORDS)] + [(random.Random(k).randrange(LINES), random.Random(k + 99).randrange(LINE // 4 - WORDS + 1)) for k in range(200)]
WHERE = [(a, b) for a, b in WHERE if (a * LINE + b * 4) % BLOCK + WORDS * 4 <= BLOCK][:PIECES]


def xor(*parts):
    v = 0
    for p in parts: v ^= int.from_bytes(p, "little")
    return bytearray(v.to_bytes(len(parts[0]), "little"))


class Memory(Profile):
    """Blocks of 16 MB with noise."""

    def __init__(self, g, refuse=0):
        super().__init__(g)
        self.blocks, self.windows, self.refuse, self.maps = {}, {}, refuse, 0
        g.on(0x02313520, self.unmap)

    def block(self, pa):
        assert not pa % BLOCK
        if pa not in self.blocks: self.blocks[pa] = bytearray(random.Random(pa).randbytes(65537 * 8) * 33)[:BLOCK]
        return self.blocks[pa]

    def flush(self):
        """What stock's cache cleaning does: open windows reach the memory behind them."""
        for handle, (base, off, size) in self.windows.items(): self.block(base)[off:off + size] = self.g.get(handle, size)

    def map(self, _owner, _r1, lo, hi):
        g, sp = self.g, self.g.reg(12)
        size, va, handle = g.w32(sp), g.w32(sp + 8), g.w32(sp + 12)
        pa = lo | hi << 32
        self.maps += 1
        if self.maps == self.refuse: return 13
        self.flush()
        at = next(a for a in range(0x9000000, 0xF000000, BLOCK) if a not in self.windows)
        base, off = pa & ~(BLOCK - 1), pa % BLOCK
        assert off + size <= BLOCK, "a window of more than one block"
        g.put(at, self.block(base)[off:off + size])
        self.windows[at] = base, off, size
        g.u32(va, at); g.u32(handle, at)
        return 0

    def unmap(self, _handle, va, *_):                        # Profile's own stub has already cleared r0
        handle = self.g.w32(va)
        base, off, size = self.windows.pop(handle)
        self.block(base)[off:off + size] = self.g.get(handle, size)
        return 0

    def dsp(self, cmd, size, *_):
        super().dsp(cmd, size)
        if size == 28:
            self.flush()
            self.open_during, self.asked = len(self.windows), [int(x, 16) for x in self.jobs[-1]["words"]]
            t = self.block(0x14E000000)[0x400:0x500]
            for k in range(14):
                self.blocks[FRAMES[2] + k * BLOCK] = xor(self.block(FRAMES[0] + k * BLOCK), self.block(FRAMES[1] + k * BLOCK), t * (BLOCK // 256))
        return 0


def one(lib, ram, cfg, card, slot, clarity, where, **k):
    m = Memory(Guest(lib, ram, cfg, card, slot) if slot else Guest(lib, ram, cfg), **k); g = m.g
    g.call(0x022912A4, 0)
    probe = g.sym["g_pro_clarity_probe"] if slot else 0
    if slot:
        assert [g.w32(probe + 4 * i) for i in range(4)] == [MAGIC, OUT + PIECES * 3 * WORDS * 4, 0, 0]
        if where:
            g.put(probe + PLACES, b"".join(struct.pack("<2H", *x) for x in where))
            g.u32(probe + 8, ARM)
    picture(m, 2, clarity & 255, 11808, 8754)
    for op in range(89, 102): assert g.call(HANDLERS[op], CTX + 0x200, op) == 0
    maps = m.maps
    assert g.run(HANDLERS[102], STOP, (CTX + 0x200, 102), limit=400_000_000) == 0
    assert not m.windows, "a window stayed open"
    return m, probe, m.maps - maps


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    for o in ("--stock-ram", "--cfgdata"): p.add_argument(o, type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        want = {}
        for clarity in (5, -5, 1):
            m, _, maps = one(lib, ram, cfg, a.card, None, clarity, None)
            want[clarity] = m.jobs, maps, m.maps, m.open_during
        pictures = {k: bytes(v) for k, v in m.blocks.items()}   # after a stock run: the table's block holds stock's table for +1
        for slot in "ab":
            m, probe, maps = one(lib, ram, cfg, a.card, slot, 5, None)
            assert (m.jobs, maps) == want[5][:2] and m.g.get(probe + 12, 456) == bytes(456), "not armed must be stock"
            for clarity in (5, -5, 1):
                m, probe, maps = one(lib, ram, cfg, a.card, slot, clarity, WHERE); g = m.g
                assert [g.w32(probe + 4 * i) for i in (2, 3, 4)] == [0, DONE, 1] and g.w32(probe + 24) == clarity & 255
                assert m.jobs == want[clarity][0], "stock's own jobs must not change"
                assert maps == want[clarity][1] + 1 + 3 * PIECES, (maps, want[clarity][1])
                assert m.open_during == want[clarity][3], "a window of ours is open while the engine runs"
                assert g.get(probe + TABLE, 256) == bytes(m.block(0x14E000000)[0x400:0x500])
                for k, (line, word) in enumerate(WHERE):
                    at = line * LINE + word * 4
                    for i, base in enumerate(FRAMES):
                        got = g.get(probe + OUT + (3 * k + i) * WORDS * 4, WORDS * 4)
                        assert got == bytes(m.block(base + at // BLOCK * BLOCK)[at % BLOCK:][:WORDS * 4]), (k, i)
                if clarity == 1: assert {k: bytes(m.blocks[k]) for k in pictures if k in m.blocks} == pictures, "picture memory changed"
            for refuse in (1, 2, 97):
                m, probe, _ = one(lib, ram, cfg, a.card, slot, 1, WHERE, refuse=want[1][2] + refuse)
                assert m.g.w32(probe + 12) == MAP and m.jobs == want[1][0] and {k: bytes(m.blocks[k]) for k in pictures} == pictures
            for bad in ((LINES, 0), (0, LINE // 4 - WORDS + 1), next((n, w) for n in range(LINES) for w in (1900,) if (n * LINE + w * 4) % BLOCK > BLOCK - WORDS * 4)):
                m, probe, _ = one(lib, ram, cfg, a.card, slot, 1, [bad] * PIECES)
                assert m.g.w32(probe + 12) == PLACE and m.jobs == want[1][0], bad
            m, probe, _ = one(lib, ram, cfg, a.card, slot, 5, None); g = m.g
            calls, maps = [], m.maps
            g.on(0x022BA47C, lambda *args: calls.append(args) or 77)     # only counted here
            for which in range(3):                              # another crop, stride or place: nothing is read
                for at, value in ((7, 0x5000), (8, 0x5C40), (9, 8754), (2, 0x4000)):
                    d = [[0, 0, pa & M, pa >> 32, 0, 0, 0, LINE, LINE, LINES, 0, 0] for pa in FRAMES]
                    d[which][at] = d[which][at] + value if at == 2 else value
                    for i, x in enumerate(d): g.put(STOP + 0x800 + i * 64, struct.pack("<12I", *x))
                    g.u32(probe + 8, ARM)
                    g.put(STACK, struct.pack("<I", 0x4E000400))
                    args = PHOTOS + 2 * STRIDE, *(STOP + 0x800 + i * 64 for i in range(3))
                    assert g.run(g.sym["gfx_pro_clarity_probe"], STOP, args) == 77 and calls == [args], "stock's step runs once with its own arguments"
                    calls.clear()
                    assert g.w32(probe + 12) == SIZE and g.w32(probe + 8) == 0 and m.maps == maps
            print(f"slot {slot}: not armed = stock. Armed: {PIECES} places read exactly for Clarity +5, -5 and +1, no byte of picture memory changed. "
                  "Refused: 3 faults in memory, 3 wrong places, 12 other frame shapes")


if __name__ == "__main__":
    main()
