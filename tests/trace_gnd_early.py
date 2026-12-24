"""Replay saved stock owner 12 and pre-compressor metadata through both test slots.

Use the observed 710-byte owner snapshots and an independent local lossless
RAF for the private pixel backing. No camera, DMA, JPEG or file writer.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from packer.build_payload import read_elf_syms
from emulate_live_gnd import prepare_plane
from hdr_job_receipt import receipt
from room_image import room_image
from trace_gate_lifetime import observer_image


def snapshots(path):
    """Check the pulse series. Descriptors and map records are separate reads."""
    receipt(path)
    prefix = path.name.removesuffix("-jobfields.json")
    load = lambda suffix: path.with_name(prefix + "-" + suffix).read_bytes()
    series = json.loads(load("pulse.json"))
    tables = [load(name + ".bin") for name in ("owners", "leases", "fulltable")]
    strides = (710, 2728, 1536)
    if not all(len(data) == len(series) * n for data, n in zip(tables, strides)):
        raise ValueError("Incomplete pulse series or wrong sample stride")
    snapshots = {}
    for n in range(len(series)):
        owner, lease, pt = [data[n*s:(n+1)*s] for data, s in zip(tables, strides)]
        desc = struct.unpack_from("<12I", owner, 582)
        who, ident, va = struct.unpack_from("<3I", lease, 8)
        if who not in (10, 12) and (who or desc[2] != 0x89193980 or desc[0] != 1):
            continue
        if who and (va != 0x86000000 or ident != struct.unpack_from("<I", owner)[0]):
            continue  # Do not merge snapshots straddling a transition.
        if not who and (ident or desc[1]):
            continue
        if who in snapshots:
            continue
        if desc[2] != {10: 0x89268f70, 12: 0x891995c0, 0: 0x89193980}[who]:
            continue
        print(f"pulse[{n}] owner={who} handle={ident:#x} PA={desc[2]:08x} "
              f"sha256={hashlib.sha256(owner+lease+pt).hexdigest()}")
        snapshots[who] = owner + lease + pt
    if list(snapshots) != [10, 12, 0]:
        raise ValueError("Missing ordered owner 10, owner 12 or pre-compressor controls")
    return b"".join(snapshots.values())


def package(build, slot):
    """Use the kit's actual stubs, dispatch words, patched BLs and slot image."""
    image = observer_image(build, slot)
    settings = json.loads((build.parent / "manifest.json").read_bytes())
    syms = read_elf_syms(build / f"gfx100s_pro_slot_{slot}.elf")
    words = [syms[name] for name in ("gfx_pro_hook_menu_commit", "g_pro_lnd_dgo_state",
                                      "g_pro_mf_trace", "g_pro_gnd_map_trace",
                                      "g_pro_raw_job_trace_v2")]
    for pc, old in ((0x02304658, 0xebfe5f71), (0x022f7b08, 0xebfe8273)):
        r, = [w for w in settings["words"] if int(w["address"], 0) == pc]
        new = int(r["new"], 0)
        if int(r["old"], 0) != old or new >> 24 != 0xeb or new == old:
            raise ValueError(f"Bad packaged call at {pc:#x}")
        words.append(new)
    ui_bl = 0
    if "gfx_pro_soft_sleep_ui_event_hook" in syms:
        row, = [w for w in settings["words"] if w["name"] == "soft_sleep_ui_event"]
        ui_bl = int(row["new"], 0)
        if ((int(row["address"], 0), int(row["old"], 0)) != (0x020acb0c, 0xebfffeb9)
                or ui_bl >> 24 != 0xeb or ui_bl == 0xebfffeb9):
            raise ValueError("Bad UI event dispatch")
    ui = (ui_bl, syms["g_child_tables"]+32, syms.get("g_ss_state", 0),
          int("pro_mf_ui" in syms))
    base, room = room_image(build, slot)
    return struct.pack("<4I7I", *ui, *words) + image + struct.pack("<2I", base, len(room)) + room


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build", type=Path, help="Packaged _build folder")
    p.add_argument("fields", type=Path, help="710-byte stride ...-jobfields.json")
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--include", type=Path)
    p.add_argument("--lib", type=Path)
    p.add_argument("--lossless-raf", type=Path, help="Optional independent full-plane sample")
    p.add_argument("--preset", type=int, choices=range(1, 6), default=1)
    args = p.parse_args()
    if hashlib.sha256(args.stock_ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        p.error("Unexpected stock RAM fingerprint")
    data = snapshots(args.fields)
    with tempfile.TemporaryDirectory() as td:
        exe = Path(td) / "gnd_early"
        inc = ["-I", args.include] if args.include else []
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", *inc,
                        HERE / "trace_gnd_early.c", args.lib or "-lunicorn", "-o", exe],
                       check=True)
        extra = []
        if args.lossless_raf:
            plane = Path(td) / "plane.bin"
            prepare_plane(args.lossless_raf, plane)
            extra = [plane, str(args.preset)]
        for slot in ("a", "b"):
            subprocess.run([exe, args.stock_ram, *extra], input=package(args.build, slot) + data,
                           check=True)


if __name__ == "__main__":
    main()
