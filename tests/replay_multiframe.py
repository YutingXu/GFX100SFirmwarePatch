"""Replay the multi-frame capture modes on both packaged slots.

The stock frame pool and window mapper run as ARM code from the 2.13 RAM
image. Pixels come from one local 16-bit lossless RAF. No camera access.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
from packer.build_payload import read_elf_syms
from emulate_live_gnd import prepare_plane

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("out", type=Path, help="Packaged output folder with _build")
p.add_argument("--stock-ram", type=Path, required=True)
p.add_argument("--raf", type=Path, required=True)
p.add_argument("--include", type=Path, required=True)
p.add_argument("--lib", type=Path, required=True)
p.add_argument("--tests", default="off,gnd,series,low,nd1,nd2,star,dgo,focus,es,hdr,rules,giveback,modes,stages,late")
p.add_argument("--slots", default="ab")
p.add_argument("--plane", type=Path, help="Keep the decoded plane here")
a = p.parse_args()
if hashlib.sha256(a.stock_ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"):
    p.error("Unexpected stock RAM fingerprint")
ram = a.stock_ram.read_bytes()
manifest = json.loads((a.out / "manifest.json").read_bytes())
build = a.out / "_build"
groups = manifest["features"]
if "series_focus" in groups:
    raise SystemExit("series_focus: this test does not cover its row yet")
words = []
for w in manifest["words"]:
    at, old = int(w["address"], 0), int(w["old"], 0)
    if int.from_bytes(ram[at:at + 4], "little") != old:
        raise SystemExit(f"{w['name']} at {at:#x} does not match the stock image")
    words.append(f"{at:#x}={int(w['new'], 0):#x}")
regions = []
for r in manifest["regions"]:
    if not (build / r["file"]).exists() and r["file"] in (
            "gfx100s_pro_menu_arena.bin", "gfx100s_pro_shared_state.bin"):
        print("Not kept by the build, left at stock bytes:", r["file"])
        continue
    data = (build / r["file"]).read_bytes()
    assert hashlib.sha256(data).hexdigest() == r["sha256"], r["file"]
    regions.append(f"{build / r['file']}@{r['address']}")
with tempfile.TemporaryDirectory() as td:
    exe, plane = Path(td) / "mf", a.plane or Path(td) / "plane.bin"
    subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", a.include,
                    HERE / "arm_multiframe.c", a.lib, "-lm", "-o", exe], check=True)
    if not plane.exists():
        prepare_plane(a.raf, plane)
    for slot in a.slots:
        s = read_elf_syms(build / f"gfx100s_pro_slot_{slot}.elf")
        print("Slot", slot.upper(), flush=True)
        run = subprocess.run([exe, a.stock_ram, plane, a.tests, hex(s["gfx_pro_hook_menu_commit"]),
                        hex(s["gfx_pro_native_menus_get_val"]), hex(s["g_pro_mf_trace"]),
                        "0x899000" if slot == "a" else "0x899400", *regions, *words],
                       env={**os.environ, "MF_HELD": str(int("held_frames" in groups)), "MF_SERIES": str(int("series" in groups)), "MF_ND": str(int("series_nd" in groups)), "MF_FOCUS": str(int("series_focus" in groups)), "MF_TRAILS": str(int("series_trails" in groups)), "MF_HDR": str(int("series_hdr" in groups)), "MF_STATE": hex(s["g_pro_menu_state"]), "MF_ARMED": hex(s.get("pro_mf_gnd_armed", 0)), "MF_UI": hex(s["pro_mf_ui"]) if set(a.tests.split(",")) & {"late", "giveback"} else "none"})
        if run.returncode:
            raise SystemExit(f"FAIL slot {slot} exit {run.returncode}")
print("PASS multi-frame", a.tests)
