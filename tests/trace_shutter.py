"""Replay packaged shutter hooks and compare 2.13 recording plans under Unicorn 2.

PYTHONPATH=. python3 tests/trace_shutter.py RAM CARD [--include PATH --lib PATH]
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import features
import verify
from packer.build_payload import read_elf_syms


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ram", type=Path)
    p.add_argument("card", type=Path, help="Full profile built with --keep-build")
    p.add_argument("--include", type=Path)
    p.add_argument("--lib", type=Path)
    args = p.parse_args()
    ram = bytearray(args.ram.read_bytes())
    if hashlib.sha256(ram).hexdigest() != "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48":
        p.error("Expected zero-based stock GFX100S 2.13 RAM")
    errors, _ = verify.verify_card_dir(args.card)
    if errors:
        p.error(str(errors))
    manifest = json.loads((args.card / "manifest.json").read_text())
    trace = bool(manifest.get("shutter_trace"))
    accelerated = "shutter_lag" in manifest["features"]
    payload = (args.card / "ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
    h = struct.unpack_from("<20I", payload)
    for i in range(h[18]):
        base, size = struct.unpack_from("<II", payload, h[19] + 8*i)
        ram[base:base+size] = bytes(size)
    for i in range(h[5]):
        base, size, off = struct.unpack_from("<III", payload, h[17] + 12*i)
        if 0x860000 <= base < 0x8a0000:
            ram[base:base+size] = payload[off:off+size]
    defines = []
    for slot, base, data in zip("ab", (0xe80000, 0xf80000), verify.hyb2_slots(payload)):
        path = args.card / "_build" / f"gfx100s_pro_slot_{slot}"
        assert data == path.with_suffix(".bin").read_bytes()
        ram[base:base+len(data)] = data
        room = args.card / "_build" / f"gfx100s_pro_room_{slot}.bin"
        if room.exists():
            at = features.ROOM_A_BASE if slot == "a" else features.ROOM_B_BASE
            ram[at:at+room.stat().st_size] = room.read_bytes()
        syms = read_elf_syms(path.with_suffix(".elf"))
        assert not {"gfx_pro_shutter_rail_s1_press_hw", "gfx_pro_shutter_rail_tick_hw",
                    "gfx_pro_rail_on_s1_press", "gfx_pro_spi4_send_filtered"} & syms.keys()
        defines.append(f"-DSET_SLEEP_{slot}={syms['gfx_pro_soft_sleep_set_enabled']:#x}")
        if trace:
            assert manifest["shutter_trace"] == {"address": hex(syms["g_pro_shutter_trace"]), "size": 40}
    defines.extend((f"-DTRACE_ADDR={manifest.get('shutter_trace', {}).get('address', 0)}",
                    f"-DACCELERATED={int(accelerated)}"))
    edits = {}
    for i in range(h[4]):
        pc, old, new = struct.unpack_from("<III", payload, h[16] + 12*i)
        assert struct.unpack_from("<I", ram, pc)[0] == old, hex(pc)
        edits[pc] = new
        struct.pack_into("<I", ram, pc, new)
    assert not edits.keys() & {0x24dbe34, 0x24dc720, 0x22087dc, 0x2208a44}
    assert 0x20acb0c in edits
    for site in (*features.SHUTTER_TIMING_HOOKS, *features.HOOK_SPECS):
        if site.feature == "shutter_lag":
            assert (site.addr in edits) == accelerated
        if site in features.SHUTTER_TIMING_HOOKS:
            assert (site.addr in edits) == trace
    here = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory() as tmp:
        image = Path(tmp) / "ram.bin"
        image.write_bytes(ram)
        exe = Path(tmp) / "trace_shutter"
        includes = ["-I", args.include] if args.include else []
        subprocess.run(["cc", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *includes, "-I", here.parent / "payload/src", *defines,
                        here / "trace_shutter.c", args.lib or "-lunicorn", "-lm", "-o", exe],
                       check=True)
        subprocess.run([exe, image], check=True, timeout=90)


if __name__ == "__main__":
    main()
