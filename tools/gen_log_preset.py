#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Generate local SD `/LOG/*.flog` v1 profiles for GFX100S Pro (`pro_cinema_log_luts.c`).

Strictly open-standard built-in presets (zero third-party trademarks in repo).
Users can pass their own parametric coefficients (`--kind param`) or raw
1,024-entry CSV/JSON LUTs (`--kind lut10|lut12`) to generate local `.flog` files
for their own SD card.

Binary format ("FLOG" v1, little-endian):
  Header (32 B):
    0x00  4B  magic "FLOG" (0x474F4C46)
    0x04  1B  version (1)
    0x05  1B  kind (1=PARAM 56B, 2=LUT1D_10B 2048B, 3=LUT1D_12B 2048B)
    0x06  1B  vui_primaries
    0x07  1B  vui_transfer
    0x08  1B  vui_matrix
    0x09  1B  flags (bit0 = enforce monotonic)
    0x0A  2B  reserved (0)
    0x0C  4B  payload_len
    0x10  4B  payload_crc32 (IEEE 802.3)
    0x14  4B  linear_max (f32)
    0x18  2B  mid_grey_10b (u16)
    0x1A  2B  black_code_10b (u16)
    0x1C  4B  header_crc32 (IEEE 802.3 over bytes 0x00..0x1B)
  Payload (kind=1, 56 B):
    7 x f32 (a, b, c, d, cut, gain, offset) + 24 B ASCII name + u32 log_base
    (0=log10, 1=log2, 2=ln)
  Payload (kind=2/3, 2,048 B):
    1,024 x u16 LE ([0..1023] for kind=2, [0..4095] for kind=3)
"""

from __future__ import annotations

import argparse
import math
import pathlib
import struct
import sys
import zlib

MAGIC = 0x474F4C46  # "FLOG" LE
VERSION = 1
KIND_PARAM = 1
KIND_LUT10 = 2
KIND_LUT12 = 3
FLAG_MONOTONIC = 0x01

BASE_MAP = {"log10": 0, "log2": 1, "ln": 2}

OPEN_PRESETS = {
    "acescct": dict(
        name="ACEScct",
        base="log2",
        a=1.0, b=0.0, c=1.0 / 17.52, d=9.72 / 17.52,
        cut=0.0078125, gain=10.5402377416545, offset=0.0729055341958355,
        lin_max=32.0, vui=(2, 2, 2),
    ),
    "openlog-14": dict(
        name="OpenLog-14",
        base="log10",
        a=5.5, b=0.06, c=0.245, d=0.391,
        cut=0.01, gain=5.088798, offset=0.109983,
        lin_max=16.0, vui=(9, 2, 9),
    ),
    "openlog-15": dict(
        name="OpenLog-15",
        base="log2",
        a=16.0, b=0.25, c=0.088, d=0.200,
        cut=0.005, gain=6.155499, offset=0.028470,
        lin_max=32.0, vui=(2, 2, 2),
    ),
    "openlog-12": dict(
        name="OpenLog-12 (Rec709-Knee)",
        base="log10",
        a=8.0, b=0.125, c=0.255, d=0.405,
        cut=0.01, gain=4.321760, offset=0.186280,
        lin_max=8.0, vui=(1, 2, 1),
    ),
    "parametric": dict(
        name="Parametric CineLog",
        base="log10",
        a=6.0, b=0.08, c=0.240, d=0.392,
        cut=0.01, gain=4.467029, offset=0.142400,
        lin_max=16.0, vui=(9, 2, 9),
    ),
}


def eval_param(x: float, base: int, a: float, b: float, c: float, d: float,
               cut: float, gain: float, offset: float) -> float:
    x = max(0.0, x)
    if x >= cut:
        arg = a * x + b
        if base == 1:
            lg = math.log2(arg)
        elif base == 2:
            lg = math.log(arg)
        else:
            lg = math.log10(arg)
        y = c * lg + d
    else:
        y = gain * x + offset
    return min(1.0, max(0.0, y))


def eval_hlg(x: float) -> float:
    x = max(0.0, x)
    if x <= 1.0 / 12.0:
        y = math.sqrt(3.0 * x)
    else:
        y = 0.17883277 * math.log(12.0 * x - 0.28466892) + 0.55991073
    return min(1.0, max(0.0, y))


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def pack_flog(kind: int, payload: bytes, vui: tuple[int, int, int],
              lin_max: float, mid_grey_10b: int, black_code_10b: int,
              monotonic: bool = True) -> bytes:
    flags = FLAG_MONOTONIC if monotonic else 0
    hdr_wo_crc = struct.pack(
        "<IBBBBBBHIIfHH",
        MAGIC, VERSION, kind,
        vui[0], vui[1], vui[2],
        flags, 0,
        len(payload), crc32(payload),
        float(lin_max),
        int(mid_grey_10b), int(black_code_10b),
    )
    assert len(hdr_wo_crc) == 28
    return hdr_wo_crc + struct.pack("<I", crc32(hdr_wo_crc)) + payload


def verify_flog(blob: bytes) -> None:
    if len(blob) < 32:
        raise ValueError("blob too short")
    magic, ver, kind, p, t, m, flags, _rsv, plen, pcrc, lin_max, mid_g, blk, hcrc = (
        struct.unpack("<IBBBBBBHIIfHHI", blob[:32])
    )
    assert magic == MAGIC, f"bad magic {magic:#x}"
    assert ver == VERSION, f"bad version {ver}"
    assert crc32(blob[:28]) == hcrc, "header CRC mismatch"
    payload = blob[32:32 + plen]
    assert len(payload) == plen and crc32(payload) == pcrc, "payload CRC mismatch"
    print(f"[OK] kind={kind} len={len(blob)}B vui=({p},{t},{m}) lin_max={lin_max:g} "
          f"blk={blk} g18={mid_g} flags={flags:#x}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate local GFX100S Pro /LOG/*.flog v1 profiles")
    ap.add_argument("--preset", choices=sorted(list(OPEN_PRESETS.keys()) + ["hlg-bt2020"]))
    ap.add_argument("--kind", choices=["param", "lut10", "lut12"], default="param")
    ap.add_argument("--name", default="Custom Log")
    ap.add_argument("--base", choices=["log10", "log2", "ln"], default="log10")
    ap.add_argument("--a", type=float, default=5.5)
    ap.add_argument("--b", type=float, default=0.06)
    ap.add_argument("--c", type=float, default=0.245)
    ap.add_argument("--d", type=float, default=0.391)
    ap.add_argument("--cut", type=float, default=0.01)
    ap.add_argument("--gain", type=float, default=6.2)
    ap.add_argument("--offset", type=float, default=0.092864)
    ap.add_argument("--lin-max", type=float, default=16.0)
    ap.add_argument("--vui", default="9,2,9", help="primaries,transfer,matrix")
    ap.add_argument("--out", required=True, help="Output .flog file path")
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()

    if args.preset == "hlg-bt2020":
        vals = [int(round(eval_hlg(i / 1023.0) * (4095.0 if args.kind == "lut12" else 1023.0)))
                for i in range(1024)]
        kind = KIND_LUT12 if args.kind == "lut12" else KIND_LUT10
        payload = struct.pack("<1024H", *vals)
        blob = pack_flog(kind, payload, (9, 18, 9), 1.0,
                         int(round(eval_hlg(0.18) * 1023.0)), 0)
    else:
        if args.preset:
            cfg = OPEN_PRESETS[args.preset]
            name = cfg["name"]
            base_id = BASE_MAP[cfg["base"]]
            a, b, c, d = cfg["a"], cfg["b"], cfg["c"], cfg["d"]
            cut, gain, offset = cfg["cut"], cfg["gain"], cfg["offset"]
            lin_max = cfg["lin_max"]
            vui = cfg["vui"]
        else:
            name = args.name
            base_id = BASE_MAP[args.base]
            a, b, c, d = args.a, args.b, args.c, args.d
            cut, gain, offset = args.cut, args.gain, args.offset
            lin_max = args.lin_max
            vui_parts = [int(x.strip()) for x in args.vui.split(",")]
            if len(vui_parts) != 3:
                sys.exit("error: --vui must be P,T,M")
            vui = (vui_parts[0], vui_parts[1], vui_parts[2])

        mid_g = int(round(eval_param(0.18, base_id, a, b, c, d, cut, gain, offset) * 1023.0))
        blk = int(round(eval_param(0.0, base_id, a, b, c, d, cut, gain, offset) * 1023.0))

        if args.kind == "param":
            name_b = name.encode("ascii", "replace")[:23].ljust(24, b"\x00")
            payload = struct.pack("<7f24sI", a, b, c, d, cut, gain, offset, name_b, base_id)
            assert len(payload) == 56
            blob = pack_flog(KIND_PARAM, payload, vui, lin_max, mid_g, blk)
        else:
            scale = 4095.0 if args.kind == "lut12" else 1023.0
            vals = [int(round(eval_param(i * lin_max / 1023.0, base_id, a, b, c, d, cut, gain, offset) * scale))
                    for i in range(1024)]
            kind = KIND_LUT12 if args.kind == "lut12" else KIND_LUT10
            payload = struct.pack("<1024H", *vals)
            blob = pack_flog(kind, payload, vui, lin_max, mid_g, blk)

    out_path = pathlib.Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)
    if args.verify:
        verify_flog(blob)
    else:
        print(f"Wrote {out_path} ({len(blob)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
