"""Replay the 2.13 LCDC1 call and the next stock register write on both ARM slots.

PYTHONPATH=. python3 tests/trace_lcdc1.py RAM BUILD/_build [--baseline]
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path, help="Unmodified GFX100S 2.13 RAM image")
    parser.add_argument("build", type=Path, help="Linked A/B slots, trampoline and dispatch files")
    parser.add_argument("--baseline", action="store_true", help="Require the old alignment warning")
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    args = parser.parse_args()
    if hashlib.sha256(args.ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Unexpected 2.13 stock RAM fingerprint. See docs/ISP.md")
    site = next(h for h in features.HOOK_SPECS if h.name == "lcdc1_live_osd_abgr")
    assert site.is_bl and site.addr == 0x126946c and site.exp_orig == 0xebb7c6c7
    dispatch = (args.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
    includes = ["-I", args.include] if args.include else []
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "trace_lcdc1"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        Path(__file__).with_suffix(".c"), args.lib or "-lunicorn", "-o", exe], check=True)
        for i, slot in enumerate("ab"):
            path = args.build / f"gfx100s_pro_slot_{slot}.elf"
            symbols = read_elf_syms(path)
            table = struct.unpack_from("<256I", dispatch, i * 1024)
            target = features.TRAMP_ADDR + 8 * table.index(symbols[site.target])
            subprocess.run([exe, args.ram.resolve(), slot, str(int(args.baseline)), hex(target),
                            hex(symbols["gfx_pro_osd_hook_from_lcdc1"]),
                            hex(symbols["gfx_pro_guard_hook_enter"]),
                            hex(symbols["g_pro_live_hook_hits"]),
                            hex(symbols.get("gfx_pro_guard_lcdc1_realign", 0)),
                            hex(symbols["gfx_pro_guard_hook_exit"])], cwd=args.build, check=True)


if __name__ == "__main__":
    main()
