"""Replay GFX100S 2.13 movie setup under Unicorn 2. See docs/CINEMA_FORMATS.md."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

import features
from kit_table import rows_flag
from packer.build_payload import read_elf_syms


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path, help="Unmodified 2.13 RAM image based at zero")
    parser.add_argument("build", type=Path, help="Directory containing both linked ARM slots")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--legacy", action="store_true",
                        help="Require the pre-fix split clocks and sensor substitutions")
    args = parser.parse_args()
    if hashlib.sha256(args.ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Unexpected RAM fingerprint. See docs/ISP.md")
    src = Path(__file__).resolve()
    includes = ["-I", args.include] if args.include else []
    hooks = [h for h in features.HOOK_SPECS if h.feature == "cinema" and h.kind == "branch" and not h.is_bl]
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "trace_cinema"
        payload = src.parents[1] / "payload/src"
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes, rows_flag(args.build.parent),
                        "-I", payload, src.with_suffix(".c"), payload / "pro_format_hooks.c",
                        args.lib or "-lunicorn", "-lm", "-o", exe], check=True)
        dispatch = (args.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
        for i, slot in enumerate("ab"):
            path = args.build / f"gfx100s_pro_slot_{slot}"
            symbols = read_elf_syms(path.with_suffix(".elf"))
            branches = []
            table = struct.unpack_from("<256I", dispatch, i * 1024)
            for h in hooks:
                # Find the matching indirection in this build, including older payloads.
                index = table.index(symbols[h.target])
                assert not h.is_bl and table.count(symbols[h.target]) == 1
                target = (features.TRAMP_ADDR + 8 * index if index < 240 else
                          features.ZCLOB_AB_TRAMP_VA + 32 * (index - 240))
                branches += [hex(h.addr), hex(h.exp_orig), hex(target)]
            subprocess.run([exe, args.ram.resolve(), slot, str(int(args.legacy)),
                            hex(symbols["gfx_pro_hook_menu_commit"]), hex(symbols["g_pro_menu_state"]), *branches],
                           cwd=args.build, check=True)


if __name__ == "__main__":
    main()
