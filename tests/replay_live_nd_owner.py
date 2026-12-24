"""Isolated task 22 and Live ND pin lifetime regression on both ARM slots.

PYTHONPATH=. python3 tests/replay_live_nd_owner.py --stock-ram "$RAM" [--build "$CARD/_build"]
Optionally add --jobs jobs.json --raf first.RAF second.RAF [--full-frame].
Use --fixed-snapshot "$PLAYBACK" to exercise both stock allocation checks
against a saved mode 0 address map and modeled active allocation records.
The saved stills supply pixels and a negative zero-VA job. The positive
control uses a simulated ordered exposure contract and a private CPU view.
The two files need not be from a burst. No file or camera is changed.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
import mmap
from pathlib import Path
import struct
import subprocess
import tempfile

import features
from packer.build_payload import build_dual_slot_payload, read_elf_syms
from trace_live_nd_jobs import STOCK_SHA

OWNER = ("pro_nd_owner_bind", "pro_nd_owner_handoff", "pro_nd_owner_return", "pro_nd_owner_collect")
OBSERVED = (1, 1, 0, 0x89193980, 23616, 8754, 23616, 1)


def evidence(report, files):
    from replay_lsraw_files import inspect
    rows = json.loads(report.read_bytes())["jobs"]
    digests = set()
    for path in files:
        [job] = [j for j in rows if j["file"] == path.name]
        with path.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as image:
            info, _ = inspect(image)
            digest = hashlib.sha256(image).hexdigest()
        if digest in digests or digest != job["sha256"]:
            raise ValueError("Duplicate or mismatched RAF")
        digests.add(digest)
        observed = (job["tag"], job["descriptor_class"], int(job["cpu_va"], 0),
                    int(job["input_pa"], 0), job["pitch_bytes"], job["rows"],
                    job["active_bytes"], job["selector"])
        if observed != OBSERVED or not info["lossless"] or info["bit_depth"] != 16 or (
                info["width"], info["height"], info["strip_bytes"]) != (
                11808, 8754, job["strip_bytes"]):
            raise ValueError("Expected the lossless 16-bit zero-VA still control")
    return observed


def inputs(stream, files, full, observed, fixed):
    pitch, rows = (23616, 8754) if full else (512, 96)
    stream.write(struct.pack("<11I", *observed, pitch, rows, bool(fixed)))
    if fixed:
        stream.write(fixed)
    if not files:
        for idx in (0, 1):
            for y in range(rows):
                stream.write(struct.pack("<256H", *((x*229+y*31+idx*733)&65535 for x in range(256))))
        return
    import rawpy
    for path in files:
        with rawpy.imread(str(path)) as raw:
            image = raw.raw_image
            if image.shape != (8754, 11808) or image.dtype.str != "<u2":
                raise ValueError("Unexpected decoded layout")
            # Consume one image at a time. Keep the Bayer phase in the tile.
            if not full:
                image = image[4328:4424, 5776:6032].copy()
            stream.write(memoryview(image).cast("B"))


def packaged_target(build, site):
    """Match packaged A/B bytes and the actual compression branch."""
    manifest = json.loads((build.parent / "manifest.json").read_bytes())
    pair = json.loads((build.parent / "ab_manifest.json").read_bytes())
    if pair["firmware_sha256"] != manifest["firmware_sha256"]:
        raise ValueError("A/B manifest and firmware manifest differ")
    rows = {r["file"]: r for r in manifest["regions"]}
    for row, name, addr in (
            (pair["slot_a"], "gfx100s_pro_slot_a.bin", 0xe80000),
            (pair["slot_b"], "gfx100s_pro_slot_b.bin", 0xf80000),
            (rows["gfx100s_pro_dispatch_ab.bin"], "gfx100s_pro_dispatch_ab.bin", 0x899000),
            (rows["gfx100s_pro_trampolines.bin"], "gfx100s_pro_trampolines.bin", 0x898000)):
        blob = (build / name).read_bytes()
        if (row["file"] != name or int(row["address"], 0) != addr or row["size"] != len(blob)
                or row["sha256"] != hashlib.sha256(blob).hexdigest()):
            raise ValueError(f"Package mismatch for {name}")
    [branch] = [w for w in manifest["words"] if w["name"] == site.name]
    if int(branch["address"], 0) != site.addr or int(branch["old"], 0) != site.exp_orig:
        raise ValueError("Incorrect stock compression site")
    return int(branch["new"], 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stock-ram", required=True, type=Path)
    parser.add_argument("--build", type=Path, help="Use packaged _build and adjacent manifests")
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    parser.add_argument("--jobs", type=Path, help="Earlier validated job reconciliation report")
    parser.add_argument("--fixed-snapshot", type=Path, help="Saved idle Playback pool and L1 receipts")
    parser.add_argument("--raf", nargs=2, type=Path)
    parser.add_argument("--full-frame", action="store_true")
    args = parser.parse_args()
    if bool(args.raf) != bool(args.jobs) or (args.full_frame and not args.raf):
        parser.error("Supply --jobs and --raf together for the saved data replay")
    if hashlib.sha256(args.stock_ram.read_bytes()).hexdigest() != STOCK_SHA:
        parser.error("Unexpected stock 2.13 RAM image")
    observed = evidence(args.jobs, args.raf) if args.raf else OBSERVED
    fixed = None
    if args.fixed_snapshot:
        from emulate_live_nd import stock_snapshots
        records = list(stock_snapshots(args.fixed_snapshot))
        fixed = records[0]
        if len(set(records)) != 1 or fixed[0] or any(fixed[8168:]):
            parser.error("Expected identical fixed-mode Playback tables and empty idle pool")
        print(f"Verified {len(records)} fixed Playback maps. Active leases simulated.", flush=True)
    print("Numerical input from", args.raf or "synthetic private tiles",
          "with simulated leases, exposure metadata and hardware completion", flush=True)
    site = next(h for h in features.HOOK_SPECS if h.name == "recbf_compress_raw")
    with tempfile.TemporaryDirectory() as temp:
        build = args.build.resolve() if args.build else Path(temp)
        branch = None
        if args.build:
            branch = packaged_target(build, site)
        else:
            name = "pro_live_nd_owner.c"
            build_dual_slot_payload(
                build_dir=build, os_sources=(*features.OS_SOURCES, name),
                o3_sources=features.O3_SOURCES, asm_sources=features.ASM_SOURCES,
                exported_syms=(*features.EXPORTED_SYMS, *OWNER),
                shared_state_syms=features.SHARED_STATE_SYMS, immutable_syms=features.IMMUTABLE_SYMS,
                aapcs_sym_order=features.AAPCS_SYM_ORDER, zclob_sym_order=features.ZCLOB_SYM_ORDER,
                extra_defines={**features.SOURCE_DEFINES, name: ("-mno-unaligned-access", "-Oz")})
        exe = Path(temp) / "arm_live_nd_owner"
        subprocess.run(["clang", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *(["-I", args.include] if args.include else []),
                        Path(__file__).with_name("arm_live_nd_owner.c"),
                        args.lib or "-lunicorn", "-o", exe], check=True)
        names = ("gfx_pro_lnd_dgo_init", "gfx_pro_lnd_dgo_arm_live_nd", "gfx_pro_lnd_dgo_disarm",
                 "gfx_pro_live_nd_bind", "gfx_pro_live_nd_publish", "gfx_pro_live_nd_scratch_words",
                 "g_pro_lnd_dgo_state", "g_pro_live_nd_trace", "gfx_pro_live_nd_publish_stock",
                 "g_pro_raw_job_trace_v2", site.target, "gfx_pro_hook_recbf_compress_raw", *OWNER)
        dispatch = (build / "gfx100s_pro_dispatch_ab.bin").read_bytes()
        for idx, slot in enumerate("ab"):
            syms = read_elf_syms(build / f"gfx100s_pro_slot_{slot}.elf")
            table = struct.unpack_from("<256I", dispatch, idx * 1024)
            target = features.TRAMP_ADDR + 8*table.index(syms[site.target])
            if branch is not None and branch != (0xeb000000 | (((target-site.addr-8)>>2)&0xffffff)):
                parser.error("The package branch does not point at this slot's RAW trampoline")
            missing = [name for name in names if name not in syms]
            if missing:
                parser.error("Missing required Live ND symbols " + ", ".join(missing))
            cmd = [exe, args.stock_ram.resolve(), slot, hex(target), *(hex(syms[n]) for n in names)]
            with subprocess.Popen(cmd, cwd=build, stdin=subprocess.PIPE) as child:
                inputs(child.stdin, args.raf, args.full_frame, observed, fixed)
                child.stdin.close()
                if child.wait():
                    raise subprocess.CalledProcessError(child.returncode, cmd)


if __name__ == "__main__":
    main()
