# SPDX-License-Identifier: GPL-2.0-only
"""The merge of LIVE ND, STAR TRAILS and HDR during capture, on both packaged slots and with real photos.

  replay_capture_merge.py KIT --stock-ram RAM --include INC --lib LIB --photos DIR DIR [--tests ...] [--slots ab]

DIR hold uncompressed RAFs DSCF1063 to 1089 (your own, a bracket, 8 equal and 16 equal photos). They are only read. See arm_capture_merge.c.
"""
import argparse, os, hashlib, json, mmap, struct, subprocess, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
from packer.build_payload import read_elf_syms

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("out", type=Path)
p.add_argument("--stock-ram", type=Path, required=True); p.add_argument("--include", required=True); p.add_argument("--lib", required=True)
p.add_argument("--photos", nargs=2, required=True)
p.add_argument("--tests", default="good,hdr,depth,release,stop,refuse,mapper,hang"); p.add_argument("--slots", default="ab")
a = p.parse_args()
ram = a.stock_ram.read_bytes()
assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
manifest, build, args = json.loads((a.out / "manifest.json").read_bytes()), a.out / "_build", []
for r in manifest["regions"]:
    f = build / r["file"]
    if f.exists():
        assert hashlib.sha256(f.read_bytes()).hexdigest() == r["sha256"], f
        args.append(f"{f}@{r['address']}")
for w in manifest["words"]:
    at = int(w["address"], 0); assert int.from_bytes(ram[at:at + 4], "little") == int(w["old"], 0)
    args.append(f"{at:#x}={int(w['new'], 0):#x}")
with tempfile.TemporaryDirectory() as td:
    exe, plane, src = Path(td) / "cap", Path(td) / "plane", HERE.parent / "payload/src"
    subprocess.run(["cc", "-std=gnu11", "-DPRO_CAPTURE_MERGE=1", "-O2", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable", "-I", a.include, "-I", src, HERE / "arm_capture_merge.c",
                    src / "pro_stack_merge.c", src / "pro_stk_pair.c", a.lib, "-lm", "-o", exe], check=True)
    with open(Path(a.photos[1]) / "DSCF1068.RAF", "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        s = struct.unpack_from(">I", m, 0x64)[0] + 2048
        plane.write_bytes(m[s:s + 8754 * 23616])
    for slot in a.slots:
        s = read_elf_syms(build / f"gfx100s_pro_slot_{slot}.elf"); print("Slot", slot.upper(), flush=True)
        r = subprocess.run([exe, a.stock_ram, plane, a.tests, *(hex(s[n]) for n in ("g_pro_mf_trace", "gfx_pro_hook_menu_commit", "gfx_pro_native_menus_get_val")), *a.photos,
                            *(hex(s[n]) for n in ("g_pro_cap", "pro_ser_select", "pro_cap_start", "pro_cap_arm", "gfx_pro_tramp_uhdr_save")), *args],
                           env={**os.environ, "CAP_UI": "0x899000" if slot == "a" else "0x899400", "CAP_GATE": hex(s["gfx_pro_shoot_ui_event"]), "CAP_SG": hex(s["g_shoot_gate"]), "CAP_SS": hex(s["g_ss_state"])})
        if r.returncode: raise SystemExit(f"FAIL slot {slot} exit {r.returncode}")
print("PASS capture merge", a.tests)
