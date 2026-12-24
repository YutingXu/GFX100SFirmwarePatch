"""Replay Live ND through the 2.13 stock compression task on both ARM slots.

PYTHONPATH=. python3 tests/emulate_live_nd.py --stock-ram RAM [BUILD/_build] [--full-frame]
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import time

import features
from packer.build_payload import build_dual_slot_payload, read_elf_syms


def stock_snapshots(directory, *, capture=False):
    """Accept only the known RAM ranges from each complete receipt set."""
    ranges = {0x34e1768: 2728, 0x122180: 5440, 0x399fbd0: 224}
    if capture:
        ranges[0x2a1d6a8] = 40
    pending = {}
    group = None
    seen = 0
    for row in json.loads((directory / "manifest.json").read_text())["receipts"]:
        if capture and not re.fullmatch(r"job[0-9]+_(map_slots|map_sections|pool_rows|raw)", row["name"]):
            continue
        address = int(row["address"], 0)
        if address not in ranges or row["length"] != ranges[address]:
            continue
        prefix = row["name"].split("_", 1)[0]
        if pending and prefix != group:
            raise ValueError("Stock snapshot receipts must come from the same sampling group")
        group = prefix
        file = directory / row["file"]
        if file.resolve().parent != directory.resolve() or address in pending:
            raise ValueError("Invalid stock mapping receipt set")
        data = file.read_bytes()
        if len(data) != ranges[address] or hashlib.sha256(data).hexdigest() != row["sha256"]:
            raise ValueError(f"Unexpected snapshot bytes in {file.name}")
        pending[address] = data
        if pending.keys() == ranges.keys():
            seen += 1
            yield b"".join(pending[a] for a in ranges)
            pending.clear()
    if not seen or pending:
        raise ValueError("Missing or incomplete stock mapping snapshot")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", nargs="?", type=Path, help="Linked slot, trampoline and dispatch files")
    parser.add_argument("--stock-ram", type=Path, required=True)
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--full-frame", action="store_true", help="Add ND2/8/64 at 11808 x 8754")
    parser.add_argument("--slot", choices=("a", "b"), help="Run just one slot")
    parser.add_argument("--stock-snapshot", type=Path, action="append", default=[],
                        help="Directory with manifest.json and idle stock mapping and pool reads")
    parser.add_argument("--capture-snapshot", type=Path, action="append", default=[],
                        help="Directory with manifest.json and jobNN reads from the control exposure")
    parser.add_argument("--raw-trace-dir", type=Path,
                        help="Write synthetic 52-byte pre-compression diagnostics from both ARM slots")
    args = parser.parse_args()
    if args.raw_trace_dir:
        args.raw_trace_dir.mkdir(parents=True, exist_ok=True)
    if hashlib.sha256(args.stock_ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Unexpected 2.13 stock RAM fingerprint. See docs/ISP.md")
    site = next(h for h in features.HOOK_SPECS if h.name == "recbf_compress_raw")
    assert site.is_bl and site.addr == 0x22f7b08 and site.exp_orig == 0xebfe8273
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
        exe = Path(tmp) / "arm_live_nd"
        snapshots = Path(tmp) / "idle.bin"
        snapshots.write_bytes(b"".join(data for d in args.stock_snapshot for data in stock_snapshots(d)))
        shots = Path(tmp) / "shots.bin"
        shots.write_bytes(b"".join(data for d in args.capture_snapshot
                                   for data in stock_snapshots(d, capture=True)))
        includes = ["-I", args.include] if args.include else []
        subprocess.run(["cc", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        Path(__file__).with_name("arm_live_nd.c"), args.lib or "-lunicorn", "-o", exe],
                       check=True)
        dispatch = (args.build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
        names = ("gfx_pro_lnd_dgo_init", "gfx_pro_lnd_dgo_arm_live_nd", "gfx_pro_lnd_dgo_disarm",
                 "gfx_pro_live_nd_bind", "gfx_pro_live_nd_publish", "gfx_pro_live_nd_scratch_words",
                 "g_pro_lnd_dgo_state", "g_pro_live_nd_trace", "gfx_pro_live_nd_publish_stock",
                 "g_pro_raw_job_trace_v2", site.target, "gfx_pro_hook_recbf_compress_raw")
        for i, slot in enumerate("ab"):
            if args.slot and args.slot != slot:
                continue
            symbols = read_elf_syms(args.build / f"gfx100s_pro_slot_{slot}.elf")
            table = struct.unpack_from("<256I", dispatch, i * 1024)
            target = features.TRAMP_ADDR + 8 * table.index(symbols[site.target])
            print(f"Live ND slot {slot.upper()}", flush=True)
            start = time.monotonic()
            subprocess.run([exe, args.stock_ram.resolve(), slot, str(int(args.full_frame)),
                            hex(target), *(hex(symbols[name]) for name in names), snapshots, shots,
                            str(args.raw_trace_dir.resolve()) if args.raw_trace_dir else ""],
                           cwd=args.build, check=True)
            print(f"Slot {slot.upper()} passed in {time.monotonic() - start:.1f}s of host time", flush=True)


if __name__ == "__main__":
    main()
