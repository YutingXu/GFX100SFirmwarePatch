"""Packaged row loops of the multi-frame modes against the plain loops they replace. Offline.

SPDX-License-Identifier: GPL-2.0-only

  python3 tests/replay_mf_fast.py BUILD_FOLDER        needs GFX_STOCK_RAM and GFX_UNICORN_LIB

Both slots run as ARM code. The reference is written here from the definition of each mode, with every
sample value from 0 to 65535, the possible black levels, both ends and a spread of the graduated filter's gains.
"""
import random, struct, sys
from pathlib import Path
from arm_guest import C, E, L
from packer.build_payload import read_elf_syms

A, N = 0x05000000, 65536
LEVELS = (4096, 3900, 4400, 0); rng = random.Random(461)
pack = lambda v: struct.pack(f"<{len(v)}H", *v); every = list(range(N))


class Guest(E):
    def __init__(s, kit, slot):
        super().__init__(); s.sym = read_elf_syms(kit/f"_build/gfx100s_pro_slot_{slot}.elf"); a = slot == "a"
        for base, part in ((0x00E80000 if a else 0x00F80000, "slot"), (0x00DA0000 if a else 0x00DE0000, "room")):
            s.w(base, (kit/f"_build/gfx100s_pro_{part}_{slot}.bin").read_bytes())
        s.flush()
    def go(s, name, *a):
        keep = [0xC0DE0000 + i for i in range(8)]
        for i, v in enumerate(keep): s.reg(f"r{4 + i}", v)
        r = s.call(s.sym[name], *a, count=9000000); assert [s.reg(f"r{4 + i}") for i in range(8)] == keep and s.reg("sp") == 0x7E00000; return r
    def row(s, a, n=N): return list(struct.unpack(f"<{n}H", s.r(a, n * 2)))


def gnd(g):
    n = 0
    for ob in LEVELS:
        for k in sorted({4096, 8192, 16384, 16383, 16385, 32767, 1, *(rng.randrange(4096, 32768) for _ in range(40))}):
            g.w(A, pack(every)); g.go("pro_mf_gnd_row", A, N, ob, k)
            assert g.row(A) == [ob + ((v - ob) * k + 16384 >> 15) if v > ob else v for v in every], (ob, k); n += 1
    return n


def fade(g, height=8754):
    """The gain of every row of the five filters, as the slot computes it, and each of these gains in the row loop."""
    n, some = 0, sorted({0, 1, 4095, 4096, 4097, 4098, 65534, 65535, *(rng.randrange(65536) for _ in range(200))})[:64]
    for option, (least, half) in enumerate(((16384, height * 3 // 10), (8192, height * 3 // 10), (4096, height * 3 // 10), (8192, height // 20), (4096, height // 20)), 1):
        lo, band, last, worst = height // 2 - half, 2 * half, least, 1
        for y in range(height):
            k = g.go("pro_live_gnd_gain_q15_for_row", y, height, option)
            t = min(max(y - lo, 0), band) * 4096 // band; want = least + ((32768 - least) * (t * t * (12288 - 2 * t) >> 21) + 16384 >> 15)
            assert last <= k <= 32768 and abs(k - want) <= 1, (option, y, k, want)
            if k != last:
                g.w(A, pack(some)); g.go("pro_mf_gnd_row", A, len(some), 4096, k)
                assert g.row(A, len(some)) == [4096 + ((v - 4096) * k + 16384 >> 15) if v > 4096 else v for v in some], (option, y, k); n += 1
            worst = max(worst, k / last); last = k
        assert last == 32768 and worst < (1.0013 if option < 4 else 1.0092), (option, worst)
    return n


if __name__ == "__main__":
    for slot in "ab":
        g = Guest(Path(sys.argv[1]), slot)
        print(f"slot {slot.upper()}: graduated {gnd(g)} cases equal, fade exact in every row, {fade(g)} different steps", flush=True)
    print("PASS multi-frame row loops")
