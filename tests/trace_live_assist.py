"""Replay the three Live View assist hooks on both ARM slots.

PYTHONPATH=. python3 tests/trace_live_assist.py RAM BUILD/_build [--include DIR] [--lib FILE]
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

import features
from packer.build_payload import read_elf_syms

SITES = {"assist_osd_clear": 0x01281408, "assist_video_geometry": 0x0126961C, "assist_osd_wait": 0x01281780,
         "assist_frame_lock": 0x01281D8C}


def segments(path):
    data = path.read_bytes()
    off, = struct.unpack_from("<I", data, 28)
    size, count = struct.unpack_from("<HH", data, 42)
    for i in range(count):
        kind, pos, va, _, n, *_ = struct.unpack_from("<8I", data, off + i * size)
        if kind == 1 and n:
            yield va, data[pos:pos + n]


def functions(path, name):
    """Every copy of a local function: each source has its own."""
    data = path.read_bytes()
    off, = struct.unpack_from("<I", data, 32)
    size, count = struct.unpack_from("<HH", data, 46)
    sections = [struct.unpack_from("<10I", data, off + i * size) for i in range(count)]
    found = set()
    for s in sections:
        if s[1] == 2:
            names = sections[s[6]][4]
            for at in range(s[4], s[4] + s[5], 16):
                n, value, _, info, _, _ = struct.unpack_from("<IIIBBH", data, at)
                if info & 15 == 2 and data[names + n:data.index(0, names + n)] == name:
                    found.add(value & ~1)
    return sorted(found)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    args = parser.parse_args()
    ram = args.ram.read_bytes()
    if hashlib.sha256(ram).hexdigest() != "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48":
        parser.error("Unexpected 2.13 stock RAM fingerprint")
    hooks = {h.name: h for h in features.HOOK_SPECS}
    for name, addr in SITES.items():
        assert hooks[name].is_bl and hooks[name].addr == addr
        assert struct.unpack_from("<I", ram, addr)[0] == hooks[name].exp_orig
    dispatch = (args.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "trace_live_assist"
        subprocess.run(["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                        *(["-I", args.include] if args.include else []),
                        Path(__file__).with_suffix(".c"), args.lib or "-lunicorn", "-o", exe], check=True)
        for i, slot in enumerate("ab"):
            elf = args.build / f"gfx100s_pro_slot_{slot}.elf"
            symbols = read_elf_syms(elf)
            table = struct.unpack_from("<256I", dispatch, i * 1024)
            image = Path(tmp) / f"{slot}.bin"
            with image.open("wb") as f:
                parts = [*segments(elf), (0x898000, (args.build / "gfx100s_pro_trampolines.bin").read_bytes()),
                         (0x899000, dispatch), (0x898FF8, struct.pack("<I", 0x899000 + i * 1024))]
                for name in SITES:
                    h = hooks[name]
                    to = features.TRAMP_ADDR + 8 * table.index(symbols[h.target])
                    parts.append((h.addr, struct.pack("<I", 0xEB000000 | (to - h.addr - 8) >> 2 & 0xFFFFFF)))
                for va, data in parts:
                    f.write(struct.pack("<II", va, len(data)) + data)
            subprocess.run([exe, args.ram.resolve(), image, slot, hex(symbols["g_pro_menu_state"]),
                            hex(symbols["g_pro_assist"]),
                            hex(symbols["g_pro_zones"]), hex(symbols["g_pro_ui_theme"]),
                            hex(symbols["gfx_pro_assist_refresh"]),
                            hex(symbols["g_pro_movie_raw"] if "pro_movie_raw_line" in symbols else 0),
                            *map(hex, functions(elf, b"pro_live_tint"))], check=True)


if __name__ == "__main__":
    main()
