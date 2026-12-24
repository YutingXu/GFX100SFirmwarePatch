"""Power-off arriving at every instruction around an overlay's own frame, on both slots.

PYTHONPATH=.:tests python3 tests/replay_overlay_poweroff.py RAM BUILD/_build [--include DIR] [--lib FILE] [--must-hang | --colour 6]
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from packer.build_payload import read_elf_syms
from trace_live_assist import segments

def state_range(sym):
    """All state of pro_live_assist.c that a run changes: every run starts with it as it was."""
    at = [sym[n] for n in ("Q", "R", "V", "AY", "g_pro_assist", "pro_assist_own") if n in sym]
    if len(at) < 5 or max(at) - min(at) > 0xE000:
        raise SystemExit("FAIL overlay power-off: the overlay state was renamed or lies too far apart for this replay")
    return hex(min(at)), hex(max(at) + 0x1000)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ram", type=Path)
    p.add_argument("build", type=Path)
    p.add_argument("--include", type=Path)
    p.add_argument("--lib", type=Path)
    p.add_argument("--must-hang", action="store_true", help="for an image without the fix")
    p.add_argument("--slot", choices=("a", "b", "ab"), default="ab", help="one slot, to run both side by side")
    p.add_argument("--colour", type=int, choices=(6, 7), help="only with FALSE COLOR (6) or EV ZONES (7) on")
    a = p.parse_args()
    words = json.loads((a.build.parent / "manifest.json").read_text())["words"]
    dispatch = (a.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "replay"
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *(["-I", a.include] if a.include else []),
                        Path(__file__).with_suffix(".c"), a.lib or "-lunicorn", "-o", exe], check=True)
        for i, slot in enumerate("ab"):
            if slot not in a.slot:
                continue
            elf = a.build / f"gfx100s_pro_slot_{slot}.elf"
            sym = read_elf_syms(elf)
            image = Path(tmp) / slot
            parts = [*segments(elf), (0x898000, (a.build / "gfx100s_pro_trampolines.bin").read_bytes()), (0x899000, dispatch),
                     (0x898FF8, struct.pack("<I", 0x899000 + i * 1024))]
            parts += [(int(w["address"], 0), struct.pack("<I", int(w["new"], 0))) for w in words if w["name"].startswith("assist_")]
            with image.open("wb") as f:
                for va, data in parts:
                    f.write(struct.pack("<II", va, len(data)) + data)
            print("Slot", slot.upper(), flush=True)
            first, end = state_range(sym)
            state = [first, hex(sym["g_pro_menu_state"]), hex(sym["gfx_pro_assist_refresh"])]
            fail = f"FAIL overlay power-off, slot {slot.upper()}: "
            if a.colour:
                at = [sym[n] for n in ("g_pro_zones", "s_block", "s_build")]
                zones = sym["gfx_pro_zones_draw"], sym["gfx_pro_zones_update"], sym["g_pro_zones"], max(at) + 64
                assert sym["g_pro_zones"] - min(at) < 0x1000 and min(at) >> 12 == sym["g_pro_zones"] >> 12
                if subprocess.run([exe, a.ram.resolve(), image, *state, "0", end, str(a.colour), *map(hex, zones)]).returncode:
                    raise SystemExit(fail + "coloured picture")
                continue
            if not a.must_hang:
                if subprocess.run([exe, a.ram.resolve(), image, *state, "3", end]).returncode:
                    raise SystemExit(fail + "messages")
                none = Path(tmp) / "stock"             # no code of ours at all
                none.write_bytes(b"")
                same = [subprocess.run([exe, a.ram.resolve(), x, *state, "2", end], check=True, capture_output=True, text=True) for x in (none, image)]
                for name, r in zip(("stock firmware:", "this kit:"), same):
                    print(" ", name, (r.stdout + r.stderr).strip(), flush=True)
                at = [int(r.stderr.split(": ")[1].split()[0]) for r in same]
                if same[0].stdout != same[1].stdout or at[0] != at[1]:
                    raise SystemExit(fail + "with overlays off this kit differs from stock")
            if subprocess.run([exe, a.ram.resolve(), image, *state, str(int(a.must_hang)), end]).returncode:
                raise SystemExit(fail + "replay")
    if a.colour:
        raise SystemExit(print("PASS no hang, every lock taken given back once, with the picture coloured in the wait"))
    print("PASS", "power-off hangs, as expected without the fix" if a.must_hang else "no hang of ours, every lock taken given back once, no stock frame overtaken outside the gap, overlays off as in stock")
