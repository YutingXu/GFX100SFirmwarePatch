"""Replay the HDR HEIF feature of both linked slots on the stock 2.13 RAM image.
macOS only: VideoToolbox makes the HEVC pictures and ImageIO opens the files.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from packer.build_payload import read_elf_syms


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ram", type=Path)
    p.add_argument("card", type=Path, help="Output folder of patch.py --keep-build")
    p.add_argument("--include", type=Path, required=True, help="Directory containing unicorn/unicorn.h")
    p.add_argument("--lib", type=Path, nargs="+", required=True, help="Unicorn static libraries")
    p.add_argument("--mode", choices=("cases", "full", "align", "down", "share"), default="cases")
    p.add_argument("--slot", choices=("a", "b", "ab"), default="ab")
    args = p.parse_args()
    words = json.loads((args.card / "manifest.json").read_text())["words"]
    names = [w["name"] for w in words]
    assert all(f"hdr_still_{n}" in names for n in ("convert", "mark", "rgb", "save"))
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "words").write_text("\n".join(f"{w['address']} {w['old']} {w['new']}" for w in words))
        subprocess.run(["clang", "-O2", "-fobjc-arc", "-Wall", "-Wno-unused-function", "-I", args.include,
                        Path(__file__).with_suffix(".m"), *args.lib, "-framework", "Foundation", "-framework", "ImageIO",
                        "-framework", "CoreGraphics", "-framework", "VideoToolbox", "-framework", "CoreMedia",
                        "-framework", "CoreVideo", "-o", tmp / "replay"], check=True)
        for slot in args.slot:
            elf = args.card / f"_build/gfx100s_pro_slot_{slot}.elf"
            syms = read_elf_syms(elf)
            print(f"Slot {slot.upper()}", flush=True)
            subprocess.run([tmp / "replay", args.ram, elf, tmp / "words", hex(syms["g_pro_hdr_still"]),
                            hex(syms["gfx_pro_native_menus_get_val"]), args.mode,
                            hex(syms["gfx_pro_hdr_still_rgb"]),
                            args.card / "_build/gfx100s_pro_dispatch_ab.bin",
                            hex(syms["gfx_pro_hook_menu_commit"])], check=True)
            print(f"Slot {slot.upper()} passed", flush=True)


if __name__ == "__main__":
    main()
