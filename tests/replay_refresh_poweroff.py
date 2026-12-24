"""The overlay power-off replay again, with LCD REFRESH on, on both slots.

PYTHONPATH=.:tests python3 tests/replay_refresh_poweroff.py RAM BUILD/_build [--include DIR] [--lib FILE]

Runs tests/replay_overlay_poweroff.c as it is. Only the image differs: the refresh hooks are in
place and the menu state says 60.00 or 59.94 Hz. What a request holds while the camera switches
off is checked in tests/replay_display.py.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from packer.build_payload import read_elf_syms
from replay_overlay_poweroff import state_range
from trace_live_assist import segments

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ram", type=Path)
    p.add_argument("build", type=Path)
    p.add_argument("--include", type=Path)
    p.add_argument("--lib", type=Path)
    p.add_argument("--slot", choices=("a", "b", "ab"), default="ab", help="one slot, to run both side by side")
    p.add_argument("--mode", type=int, choices=(1, 2), help="only 60.00 Hz (1) or 59.94 Hz (2)")
    a = p.parse_args()
    words = json.loads((a.build.parent / "manifest.json").read_text())["words"]
    names = [w["name"] for w in words if w["name"].startswith("assist_") or w["name"].startswith("lcd_refresh_")]
    assert {"lcd_refresh_pick", "lcd_refresh_class", "lcd_refresh_line"} <= set(names) and "assist_frame_lock" in names
    dispatch = (a.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "replay"
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *(["-I", a.include] if a.include else []),
                        Path(__file__).with_name("replay_overlay_poweroff.c"), a.lib or "-lunicorn", "-o", exe], check=True)
        for i, slot in enumerate("ab"):
            if slot not in a.slot: continue
            elf = a.build / f"gfx100s_pro_slot_{slot}.elf"
            sym = read_elf_syms(elf)
            menu = sym["g_pro_menu_state"]
            for mode in ((a.mode,) if a.mode else (1, 2)):
                image = Path(tmp) / f"{slot}{mode}"
                parts = [*segments(elf), (0x898000, (a.build / "gfx100s_pro_trampolines.bin").read_bytes()), (0x899000, dispatch),
                         (0x898FF8, struct.pack("<I", 0x899000 + i * 1024)),
                         (menu, struct.pack("<I", 0x47465839)), (menu + 20 + 37, bytes([mode]))]
                parts += [(int(w["address"], 0), struct.pack("<I", int(w["new"], 0))) for w in words if w["name"] in names]
                with image.open("wb") as f:
                    for va, data in parts:
                        f.write(struct.pack("<II", va, len(data)) + data)
                first, end = state_range(sym)
                state = [first, hex(menu), hex(sym["gfx_pro_assist_refresh"])]
                for case in ("3", "0"):
                    if subprocess.run([exe, a.ram.resolve(), image, *state, case, end]).returncode:
                        raise SystemExit(f"FAIL power-off with LCD REFRESH {mode}, slot {slot.upper()}, case {case}")
                print(f"slot {slot.upper()}, LCD REFRESH {mode}: no hang", flush=True)
