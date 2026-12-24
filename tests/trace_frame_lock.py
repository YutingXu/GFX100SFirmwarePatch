"""The lock call of every frame, stock against installed, on both slots.

PYTHONPATH=.:tests python3 tests/trace_frame_lock.py RAM BUILD/_build [--include DIR] [--lib FILE]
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

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ram", type=Path)
    p.add_argument("build", type=Path)
    p.add_argument("--include", type=Path)
    p.add_argument("--lib", type=Path)
    a = p.parse_args()
    words = json.loads((a.build.parent / "manifest.json").read_text())["words"]
    dispatch = (a.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "replay"
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *(["-I", a.include] if a.include else []),
                        Path(__file__).with_suffix(".c"), a.lib or "-lunicorn", "-o", exe], check=True)
        for i, slot in enumerate("ab"):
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
            word = next(w["new"] for w in words if w["name"] == "assist_frame_lock")
            if subprocess.run([exe, a.ram.resolve(), image, hex(sym["g_pro_menu_state"]), hex(sym["pro_assist_own"]), word]).returncode:
                raise SystemExit("FAIL frame lock, slot " + slot.upper())
    print("PASS frames that are not ours take the lock exactly as in stock")
