"""Trace the stock GFX100S 2.13 sensor and geometry paths in Unicorn 2."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile


TABLES = {
    "ogpath": {
        "isp_family": (0x0274BBB4, 2508),
        "request_index": (0x0283EE98, 836),
        "scale_params": (0x028DF358, 224),
        "isp_setup": (0x0274CB34, 504),
        "transition": (0x0283CEFC, 529),
    },
    "prevnext": {
        "rec_rows": (0x02736868, 1728),
        "rec_bases": (0x02744568, 160),
    },
    "pbusb": {},
    "movie_static": {},
    "cinema_control": {},
    "cinema_uhd": {},
    "cinema_dci": {},
    "rest": {},
    "lvroutes": {
        "movie_dirs": (0x027350B8, 1584),
        "movie_raw": (0x02725320, 1536),
        "movie_proc": (0x02727FC0, 384),
    },
}


def check_frame(read, ram, prefix, dci):
    """Check stable relationships in one asynchronous recorder snapshot."""
    aspect, width, height = (7, 4096, 2040) if dci else (2, 3840, 2176)
    secondary = (16, 3852, 114, 2039) if dci else (16, 3852, 51, 2166)

    def match(name, address, length, offset, fmt, *values):
        got = struct.unpack_from("<"+fmt, read(prefix+name, address, length), offset)
        if got != values:
            raise ValueError(f"{prefix}{name}+{offset:#x} expected {values}, got {got}")

    match("request", 0x035059E4, 1, 0, "B", 91)
    match("pool_state", 0x02FECD64, 1, 0, "B", 6)
    match("pending", 0x035106F0, 28, 0, "7I", 91, 2, 16, 8, 0, 0, 0x110009 if dci else 0x100009)
    match("secondary_geometry", 0x02D9309C, 8, 0, "4H", *secondary)
    match("first", 0x02FA30C8, 4, 0, "I", 0x78FC6000)
    match("cfg", 0x02F3C878, 64, 20, "3H2xI", width, 2160, 2997, 406847488)
    ctx, = struct.unpack("<I", read(prefix+"message", 0x02D6A994, 4))
    if ctx not in range(0x78C06000, 0x78FC6000, 65536):
        raise ValueError(f"{prefix}invalid clone {ctx:#x}")
    match("f_ctx_config", ctx+0x7670, 16, 0, "I", 0x02F3BDF8)
    match("f_ctx_row", ctx+0xE80, 48, 12, "3I", 4, 91, 12)
    match("f_ctx_selectors", ctx+0x8C0, 64, 12, "B11x3B7x2B", 44, 0, 8, aspect, 4, 4)
    match("f_ctx_format", ctx+0xCD0, 128, 12, "B", 3)
    match("f_ctx_enc", ctx+0xC8C0, 28, 0, "3B", 8, aspect, 1)
    match("f_ctx_margin", ctx+0x830, 128, 0, "6I", 3868, 2176, 3868,
          2901 if dci else 2175, 3860, 2895 if dci else 2171)
    match("f_ctx_margin", ctx+0x830, 128, 56, "6I", 3868, 2901, 3860, 2895, 3860, 2895)
    match("f_ctx_resize", ctx+0xC430, 192, 8, "2I", 3867*4096//(width-1), (height-1)*4096//2159)
    match("f_ctx_resize", ctx+0xC430, 192, 80, "8I8x2I", 3887, 2207, 0, 0,
          3887, 2207, width-1, 2159, 2*18432, 2*11008)
    match("f_ctx_picture", ctx+0x128, 48, 24, "4I", 11008*2160, 11008, 2*width, 2160)
    bases = struct.unpack_from("<10Q", ram, 0x027445B8)
    for i, base in enumerate(bases):
        match(f"notice{i}", 0x02F3CDC8+0x7FE0*i, 32, 0, "I4xQ4H2I",
              i, base+0x84080, 1104, 1104, 1943, 1943, 8192, 2204*8192)
    frame = read(prefix+"f_ctx_raw", ctx+0x38, 48)
    base, = struct.unpack_from("<Q", frame, 16)
    if base not in bases:
        raise ValueError(f"{prefix}RAW address outside the type 25 directory")
    match("f_ctx_raw", ctx+0x38, 48, 8, "2Q5I", base+0x84080, base,
          2208*8192, 8192, 3887*2, 2208, 0x20001)
    return read(prefix+"correction", 0x04E2DF40, 196)


def check_capture(directory, ram):
    """Verify individual receipts, including those in a partial session."""
    manifest = json.loads((directory / "manifest.json").read_bytes())
    phase = manifest["phase"]
    if phase not in TABLES:
        raise ValueError(f"Unsupported capture phase {phase}")
    rows = manifest.get("receipts", manifest.get("ranges", []))
    receipts = {row["name"]: row for row in rows}

    def read(name, address, length):
        row = receipts[name]
        data = (directory / f"{name}.bin").read_bytes()
        if (row["file"] != f"{name}.bin" or int(row["address"], 0) != address
                or row["length"] != length or len(data) != length
                or hashlib.sha256(data).hexdigest() != row["sha256"]):
            raise ValueError(f"{name} receipt mismatch")
        return data

    for name, (address, length) in TABLES[phase].items():
        if read(name, address, length) != ram[address:address+length]:
            raise ValueError(f"{name} differs from the 2.13 image")

    checks = list(TABLES[phase])
    correction = None
    if phase == "rest":
        if read("bitrate_lut", 0x04E10E86, 24)[:3] != bytes.fromhex("001006"):
            raise ValueError("Unexpected 400M rate")
        checks.append("stock primary 400M mirror entry")
    if phase == "cinema_control":
        # The DCI session was interrupted after the second capture. Only
        # compare the individual receipts used by recorder_context in C.
        q16 = struct.pack("<7I", 0x1DF851, 3, 406847488, 1, 70000000, 0, 2)
        if (read("pre_recorder", 0x02F3BDEC, 4) != bytes(4)
                or read("rec0_q16", 0x02A4482C, 32) != bytes(32)
                or read("rec1_q16", 0x02A4482C, 32)[:28] != q16):
            raise ValueError("Unexpected DCI recorder transition")
        for prefix in ("rec0_", "rec1_"):
            if (read(prefix+"recorder", 0x02F3BDEC, 4) != struct.pack("<I", 0x02F3BDF0)
                    or read(prefix+"pool_state", 0x02FECD64, 1) != b"\x06"
                    or read(prefix+"ctx_config", 0x02A37EA0+0x7670, 16) != bytes(16)
                    or read(prefix+"request", 0x035059E4, 1) != b"\x72"
                    or read(prefix+"aspect", 0x03515B5A, 4) != struct.pack("<I", 0x110009)):
                raise ValueError(f"{prefix}missing stock DCI evidence")
        checks.append("DCI request 114, mode 6, session, fallback and rate control")
    if phase == "cinema_dci" or (phase == "cinema_uhd" and "rec1_f_ctx_raw" in receipts):
        correction = check_frame(read, ram, "rec1_", phase == "cinema_dci")
        if check_frame(read, ram, "rec2_", phase == "cinema_dci") != correction:
            raise ValueError("Correction changed between late snapshots")
        checks.append("two request 91 contexts, 20 RAW notices, selectors and driver geometry")
    elif phase == "cinema_uhd":
        def same(name, address, expected):
            if read("rec1_"+name, address, len(expected)) != expected:
                raise ValueError(f"UHD {name} differs from the ARM fixture")

        pointers = {
            "recorder": (0x02F3BDEC, 0x02F3BDF0), "session_ptr": (0x02F8CC8C, 0x02F8CC98),
            "frame_ptr": (0x02FDB750, 0x02FDB760), "first": (0x02FA30C8, 0x78FC6000),
            "tail": (0x02FDB7B8, 0x78C06000), "head": (0x02FDB820, 0x78C16000),
            "message": (0x02D6A994, 0x78C16000),
        }
        for name, (address, pointer) in pointers.items():
            same(name, address, struct.pack("<I", pointer))
        same("request", 0x035059E4, b"\x5b")
        same("pool_state", 0x02FECD64, b"\x06")
        same("secondary", 0x02D6CCE4, b"\x15")
        same("secondary_geometry", 0x02D9309C, struct.pack("<4H", 16, 3852, 51, 2166))
        params = struct.pack("<6I", 2, 16, 8, 0, 0, 0x100009)
        same("pending", 0x035106F0, struct.pack("<I", 91)+params)
        image = read("rec1_isp_image", 0x033CF4E8, 180)
        if image[0] != 91 or image[20:44] != params:
            raise ValueError("UHD ISP image mismatch")
        same("source", 0x02A1D1E0, struct.pack(
            "<IIQQ6I", 2, 0xD3000000, 0x101084080, 0x101000000,
            8192*2208, 8192, 3887*2, 2208, 0x20001, 0))
        assembly = read("rec1_assembly", 0x02F3CDC8, 192)
        if struct.unpack_from("<Q4HII", assembly, 8) != (
                0xBAF9C000 + 66*8192 + 128, 1104, 1104, 1943, 1943, 8192, 2204*8192):
            raise ValueError("Unexpected UHD assembly fields")
        cfg = read("rec1_cfg", 0x02F3C878, 64)
        if cfg[13] or struct.unpack_from("<3H2xI", cfg, 20) != (3840, 2160, 2997, 406847488):
            raise ValueError("Unexpected UHD encoder fields")
        q16 = read("rec1_q16", 0x02A4482C, 32)
        if (q16[:28] != struct.pack("<7I", 0x1DF851, 3, 406847488, 1, 70000000, 0, 2)
                or read("pre_q16", 0x02A4482C, 32) != q16
                or read("pre_recorder", 0x02F3BDEC, 4) != bytes.fromhex("ffffffff")):
            raise ValueError("UHD retained rate-control state differs")
        correction = read("rec1_correction", 0x04E2DF40, 196)
        checks.append("UHD session and frame addresses, request 91, RAW source, ISP and encoder")
    if phase == "movie_static":
        base, = struct.unpack("<I", read("cfgbase", 0x018C3CF0, 4))
        if base != 0x04E08000:
            raise ValueError("Unexpected playback mirror base")
        correction = read("correction", base + 0x25F40, 196)
        if correction[:2] != b"\x01\x03" or any(correction[2:6] + correction[168:172]):
            raise ValueError("Unexpected correction control values")
        checks.append("playback correction mirror")
    if phase in ("pbusb", "lvroutes"):
        # Match the control case in trace_open_gate.c. The remaining bytes
        # include changing exposure data and are not used in the replay.
        params = struct.pack("<6I", 7, 16, 8, 0, 0, 0x30002)
        for prefix in ("a_", "b_"):
            image = read(prefix+"isp_image", 0x033CF4E8, 180)
            pending = read(prefix+"pending", 0x035106F0, 28)
            state = read(prefix+"sensor_state", 0x0337A4E0, 4)
            if not (
                read(prefix+"request", 0x035059E4, 1)
                == read(prefix+"mirror", 0x03510458, 1)
                == state[2:3] == image[:1] == pending[:1] == b"\x7f"
                and read(prefix+"aspect", 0x03515B5A, 4) == params[-4:]
                and image[0x14:0x2c] == pending[4:28] == params
                and read(prefix+"secondary", 0x02D6CCE4, 1) == b"\0"
                and read(prefix+"secondary_geometry", 0x02D9309C, 8)
                == struct.pack("<4H", 8, 1278, 73, 853)
                and read(prefix+"recorder", 0x02F3BDEC, 4) == bytes(4)
            ):
                raise ValueError(f"{prefix}snapshot differs from request 127 control")
        checks.append("two idle ISP snapshots")
    status = "complete" if manifest.get("complete") else "partial, individual receipts only"
    print(f"{directory.name} ({status}) verified {', '.join(checks)}", flush=True)
    return correction


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path, help="Unmodified 2.13 RAM image based at zero")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--capture", type=Path, action="append", default=[],
                        help="Check saved ogpath, prevnext, pbusb, lvroutes, rest, "
                             "movie_static, cinema_control, cinema_uhd or cinema_dci. Repeatable.")
    args = parser.parse_args()
    ram = args.ram.read_bytes()
    if hashlib.sha256(ram).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Unexpected RAM fingerprint. See docs/JPEG_WRITER.md")
    correction = None
    for directory in args.capture:
        try:
            mirror = check_capture(directory, ram)
            if mirror and correction and mirror != correction:
                raise ValueError("Correction mirrors differ between captures")
            correction = mirror or correction
        except (KeyError, OSError, ValueError) as exc:
            parser.error(f"{directory} failed capture verification ({exc})")
    del ram
    includes = ["-I", args.include] if args.include else []
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "trace_open_gate"
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        Path(__file__).with_suffix(".c"), args.lib or "-lunicorn",
                        "-lm", "-o", exe], check=True)
        cmd = [exe, args.ram]
        if correction:
            probe = Path(tmp) / "correction.bin"
            probe.write_bytes(correction)
            cmd.append(probe)
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
