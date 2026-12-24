"""A frame that would pass the end of its one-second buffer ends the open clip, and writes nothing without one.

SPDX-License-Identifier: GPL-2.0-only

  python3 tests/replay_clip_end.py BUILD_FOLDER        needs GFX_STOCK_RAM and GFX_UNICORN_LIB

Runs pro_movie_chunk_bound from both slots of the build together with stock's own stop flag code at 0x0232FF00,
and compares all memory before and after. Offline.
"""
import json, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from arm_guest import E
from packer.build_payload import read_elf_syms

REC, CTL, LIST, DROPPED, CLIP = 0x07C00000, 0x07C10000, 0x07C20000, 0x07C20100, 0x07C30000
OPEN, FLAG, BASE, SIZE, STOCK_FLAG = 0x02F3BDEC, 0xF7C, 0x10000000, 135557120, 0x0232FF00
STACK = 0x07DFF000, 0x07E00000


def main():
    kit = Path(sys.argv[1]); m = json.loads((kit/"manifest.json").read_text()); g = E(); bad = 0
    for r in m["regions"]:
        f = kit/"_build"/r["file"]
        if f.exists(): g.w(int(r["address"], 16), f.read_bytes()[:r["size"]])
    calls = []; g.hook(lambda u, pc, n, c: calls.append(pc), STOCK_FLAG, STOCK_FLAG)
    for slot in "ab":
        to = read_elf_syms(kit/"_build"/f"gfx100s_pro_slot_{slot}.elf")["pro_movie_chunk_bound"]
        for clip, name in ((CLIP, "a clip is open"), (0xFFFFFFFF, "no clip is open"), (0, "the word is still 0")):
            for at, length, fits in ((0, 4096, True), (SIZE-4096, 4096, True), (SIZE-4096, 4097, False), (SIZE+1, 1, False), (-1, 1, False)):
                g.w32(REC+0x7678, CTL); g.w32(CTL+0x90, BASE); g.w32(CTL+0xA0, SIZE); g.w32(OPEN, clip)
                g.w(CLIP, bytes(0x2000)); g.w32(LIST, 0x1234, BASE+at); g.w32(DROPPED, 7); calls.clear()
                before = bytearray(g.r(0, 0x08000000)); got = g.call(to, REC, LIST, length, DROPPED); after = bytearray(g.r(0, 0x08000000))
                want = bytearray(before)
                if not fits:
                    want[LIST:LIST+4] = bytes(4); want[DROPPED] = 8
                    if clip == CLIP: want[CLIP+FLAG] = 1
                for b in (want, after): b[STACK[0]:STACK[1]] = bytes(0x1000)
                ok = got == (length if fits else 0) and after == want and len(calls) == (not fits and clip == CLIP)
                if not ok:
                    bad += 1; where = [hex(i) for i in range(0, len(want), 4096) if want[i:i+4096] != after[i:i+4096]]
                    print(f"FAIL slot {slot}, {name}, frame at {at} with {length} bytes: returned {got}, {len(calls)} stop calls, wrong pages {where}")
        print(f"slot {slot}: 15 cases")
    print("FAIL" if bad else "PASS: only an open clip gets the stop flag, and nothing else is written")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
