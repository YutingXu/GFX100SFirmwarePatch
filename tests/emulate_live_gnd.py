# SPDX-License-Identifier: GPL-2.0-only
"""Replay the GND mapper against a local 2.13 RAM image and linked ARM slots.

PYTHONPATH=. python3 tests/emulate_live_gnd.py --stock-ram RAM [BUILD/_build]
Use --baseline with the pre-diagnostic build to reproduce busy-window bypasses.
"""
import argparse
import hashlib
import mmap
from pathlib import Path
import subprocess
import tempfile

import features
from packer.build_payload import build_dual_slot_payload, read_elf_syms, SLOT_A_BASE, SLOT_B_BASE


def prepare_plane(raf, path):
    """Decode the complete stored raster including the optical margins."""
    from replay_lsraw_files import inspect, rawpy
    with raf.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        header, _ = inspect(data)
        if not header["lossless"] or header["bit_depth"] != 16:
            raise ValueError("Expected a 16-bit lossless RAF")
        print("RAF SHA-256", hashlib.sha256(data).hexdigest(), flush=True)
        with rawpy.imread(f) as image:
            plane = image.raw_image
            if plane.shape != (8754, 11808) or plane.dtype != "<u2":
                raise ValueError("Expected the full 11,808 × 8,754 Bayer plane")
            plane.tofile(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", nargs="?", type=Path, help="Directory containing both .elf and .bin slots")
    parser.add_argument("--stock-ram", type=Path, required=True)
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--baseline", action="store_true")
    parser.add_argument("--lossless-raf", type=Path,
                        help="Replay a 16-bit GND2 exposure through the linked compressor trampoline")
    parser.add_argument("--reproduce-old-depth", action="store_true",
                        help="Require the incorrect 14-bit result on the pre-fix trace build")
    parser.add_argument("--trace-dir", type=Path,
                        help="Save each emulated ProGndMapTrace as a separate binary")
    args = parser.parse_args()
    if args.reproduce_old_depth and not args.lossless_raf:
        parser.error("--reproduce-old-depth needs --lossless-raf")
    if args.lossless_raf and (args.baseline or args.trace_dir):
        parser.error("Use --lossless-raf separately from the synthetic layout tests")
    if args.trace_dir:
        if args.baseline:
            parser.error("pre-diagnostic builds have no mapping trace")
        args.trace_dir.mkdir(parents=True, exist_ok=True)
    if hashlib.sha256(args.stock_ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Unexpected 2.13 stock RAM fingerprint. See docs/ISP.md")
    here = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory() as tmp:
        if not args.build:
            args.build = Path(tmp) / "slots"
            build_dual_slot_payload(
                build_dir=args.build, os_sources=features.OS_SOURCES, o3_sources=features.O3_SOURCES,
                asm_sources=features.ASM_SOURCES, exported_syms=features.EXPORTED_SYMS,
                shared_state_syms=features.SHARED_STATE_SYMS, immutable_syms=features.IMMUTABLE_SYMS,
                aapcs_sym_order=features.AAPCS_SYM_ORDER, zclob_sym_order=features.ZCLOB_SYM_ORDER,
                extra_defines=features.SOURCE_DEFINES,
            )
        exe = Path(tmp) / "arm_live_gnd"
        plane = Path(tmp) / "plane.bin"
        if args.lossless_raf:
            prepare_plane(args.lossless_raf, plane)
        includes = ["-I", args.include] if args.include else []
        subprocess.run(["cc", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        here / "arm_live_gnd.c", args.lib or "-lunicorn", "-o", exe], check=True)
        for slot, base in (("a", SLOT_A_BASE), ("b", SLOT_B_BASE)):
            path = args.build / f"gfx100s_pro_slot_{slot}"
            symbols = read_elf_syms(path.with_suffix(".elf"))
            if args.baseline == ("g_pro_gnd_map_trace" in symbols):
                parser.error("--baseline applies only to pre-diagnostic builds")
            names = ("gfx_pro_lnd_dgo_arm_live_gnd", "gfx_pro_hook_recbf_compress_raw",
                     "g_pro_lnd_dgo_state", "lnd_mapped_pa")
            print(f"Live GND slot {slot.upper()}", flush=True)
            stream = Path(tmp) / f"{slot}.bin"
            pixel_args = []
            if args.lossless_raf:
                expected = "g_pro_raw_job_trace" if args.reproduce_old_depth else "g_pro_raw_job_trace_v2"
                if expected not in symbols:
                    parser.error(f"Trace build must provide {expected}")
                pixel_args = [plane, hex(symbols["gfx_pro_tramp_recbf_compress_raw"]),
                              str(int(args.reproduce_old_depth))]
            subprocess.run([exe, args.stock_ram, path.with_suffix(".bin"), hex(base),
                            *(hex(symbols[n]) for n in names),
                            hex(symbols.get("g_pro_gnd_map_trace", 0)),
                            *([stream] if args.trace_dir else []), *pixel_args], check=True)
            if args.trace_dir:
                data = stream.read_bytes()
                assert data and len(data) % 172 == 0
                for i in range(0, len(data), 172):
                    path = args.trace_dir / f"gnd-{slot}-{i // 172:02d}.bin"
                    path.write_bytes(data[i:i + 172])


if __name__ == "__main__":
    main()
