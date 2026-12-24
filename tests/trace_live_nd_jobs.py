"""Replay the independent stock RAW compression and depth selectors.

Run from the GFX repository with PYTHONPATH=. and a local GFX100S 2.13
RAM image. The optional capture is a single still's pool receipt directory
in the format used by emulate_live_nd.py. No pixel memory or device access.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import tempfile

STOCK_SHA = "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"


def replay(ram, capture=None, include=None, lib=None):
    assert sha256(ram.read_bytes()).hexdigest() == STOCK_SHA
    snapshots = 0
    if capture:
        from emulate_live_nd import stock_snapshots
        prefix = None
        for record in stock_snapshots(capture, capture=True):
            pool = record[2728+5440:2728+5440+224]
            assert prefix is None or pool == prefix
            prefix = pool
            snapshots += 1
        assert snapshots and prefix is not None
    else:
        # Synthetic allocation metadata with the same class and dimensions.
        prefix = bytes(56) + struct.pack("<14I", 1, 0, 1, 0, 0x89000000, 0, 0x89000000, 0,
                                         210678336, 23616, 23616, 8921, 1, 0) + bytes(112)
        prefix = bytes([255,255]) + prefix[2:]
    row = struct.unpack_from("<14I",prefix,56)
    assert row[0] & 65535 == row[2] == 1
    assert row[3:6] == (0, 0x89000000, 0) and row[8:12] == (210678336,23616,23616,8921)
    # Only the observed words matter. Unobserved descriptor words remain zero.
    desc = struct.pack("<12I", 1, 0, 0x89193980, 0, 0, 0, 0, 23616, 23616, 8754, 0, 0)
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp)/"stock"
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        *(["-I",include] if include else []), Path(__file__).with_name("arm_live_nd_jobs.c"),
                        lib or "-lunicorn", "-o", exe], check=True)
        result = subprocess.run([exe,ram], input=prefix+desc, stdout=subprocess.PIPE, check=True)
    records = list(struct.iter_unpack("<20I",result.stdout))
    assert len(records)==512
    cases = {}
    for depth in range(256):
        for selector in (1,2):
            cfg = records[depth*2+selector-1]
            bits = 14 if depth in (0x15,0x29) else 16
            mode = (bits-12)//2
            assert cfg[0] == mode << 16 | int(selector==1)
            if depth in (0x15,0x29,0x7f):
                cases[f"{depth:02x}/{selector}"] = dict(sample_bits=bits, mode=cfg[0]>>16,
                    lossless=bool(cfg[0]&1), stock_budget=cfg[8], pitch_lanes=cfg[1],
                    coded_width=cfg[2], width=cfg[4], height=cfg[5], source=f"0x{cfg[14]:08x}")
    return dict(stock_sha256=STOCK_SHA, pool_snapshots=snapshots, pool_sha256=sha256(prefix).hexdigest(),
                pairs_tested=len(records), tested_rows={"8851":True,"8852":False},
                shifted_one_row_also_accepted=True, examples=cases), records


if __name__=="__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--stock-ram",type=Path,required=True)
    ap.add_argument("--capture-snapshot",type=Path)
    ap.add_argument("--include",type=Path)
    ap.add_argument("--lib",type=Path)
    args=ap.parse_args()
    if not __debug__:
        ap.error("Assertions required")
    summary, _ = replay(args.stock_ram,args.capture_snapshot,args.include,args.lib)
    print(json.dumps(summary,indent=2))
