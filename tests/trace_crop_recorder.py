"""Replay GFX100S 2.13 S03 geometry and a private native UHD crop in Unicorn."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from trace_open_gate import check_capture


def capture(directory, ram):
    manifest = json.loads((directory / "manifest.json").read_bytes())
    rows = {row["name"]: row for row in manifest["receipts"]}

    def read(name, address, size):
        row = rows[name]
        data = (directory / f"{name}.bin").read_bytes()
        if (row["file"] != f"{name}.bin" or int(row["address"], 0) != address
                or row["length"] != size or len(data) != size
                or sha256(data).hexdigest() != row["sha256"]):
            raise ValueError(f"invalid {name} receipt")
        return data

    def pair(prefixes, name, address, size):
        a, b = (read(p+name, address, size) for p in prefixes)
        if a != b:
            raise ValueError(f"{name} differs between snapshots")
        return a

    if manifest["phase"] == "mode_tables":
        for name, address, size in (
            ("s03_table", 0x28E1434, 2040), ("s05_table", 0x28E2424, 2040),
            ("selectors", 0x28DE98C, 2508), ("geometry", 0x275B60C, 1856),
            ("modes", 0x283EE98, 836), ("isp_index", 0x274BBB4, 2508),
            ("rec_map", 0x2296420, 208),
        ):
            if read(name, address, size) != ram[address:address+size]:
                raise ValueError(f"{name} differs from 2.13")
        ab = ("a_", "b_")
        if pair(ab, "mirror_base", 0x18C3CF0, 4) != struct.pack("<I", 0x4E08000):
            raise ValueError("unexpected correction base")
        correction = pair(ab, "correction", 0x4E2DF40, 196)
        print(f"{directory.name} verified S03/S05 tables, geometry, selectors, "
              "recorder mapping and repeated correction mirror", flush=True)
        return correction, None

    if manifest["phase"] == "cinema_uhd" and "rec1_first_ctx_raw" in rows:
        late = ("rec1_", "rec2_")
        for name, address, data in (
            ("request", 0x35059E4, b"\x5b"), ("pool_state", 0x2FECD64, b"\x06"),
            ("ctx", 0x2FA30C8, struct.pack("<I", 0x78FC6000)),
            ("pending", 0x35106F0, struct.pack("<7I", 91, 2, 16, 8, 0, 0, 0x100009)),
            ("secondary_geometry", 0x2D9309C, struct.pack("<4H", 16, 3852, 51, 2166)),
        ):
            if pair(late, name, address, len(data)) != data:
                raise ValueError(f"unexpected {name}")
        for prefix in late:
            shadow = read(prefix+"full_shadow", 0x2FEDED0, 2040)
            if shadow[:72] != ram[0x28E2424:0x28E2424+72]:
                raise ValueError("active control differs from the first nine S05 registers")
            row = read(prefix+"first_ctx_row", 0x78FC6E80, 48)
            if struct.unpack_from("<3I", row, 12) != (4, 91, 12):
                raise ValueError("unexpected recorder row, request or correction case")
        notice = pair(late, "notice", 0x02F3CDC8, 32)
        if struct.unpack("<2IQ4H2I", notice) != (
                0, 0, 0xBAF9C000+0x84080, 1104, 1104, 1943, 1943, 8192, 2204*8192):
            raise ValueError("unexpected RAW notice")
        raw = pair(late, "first_ctx_raw", 0x78FC6038, 48)
        print(f"{directory.name} verified two completed UHD snapshots, "
              "request 91, pool 6, S05, notice and RAW descriptor", flush=True)
        return None, notice+raw

    # Older complete captures contain rotating frame clones with resize
    # steps, unlike the newer stable first-session snapshots.
    return check_capture(directory, ram), None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path)
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    parser.add_argument("--capture", type=Path, action="append", default=[],
                        help="Saved mode_tables or cinema_uhd directory, repeatable")
    args = parser.parse_args()
    ram = args.ram.read_bytes()
    if sha256(ram).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Expected unmodified GFX100S 2.13 RAM image based at zero")
    mirror = frame = None
    for directory in args.capture:
        try:
            correction, control = capture(directory, ram)
            if correction and mirror and correction != mirror:
                raise ValueError("correction mirror mismatch")
            if control and frame and control != frame:
                raise ValueError("UHD notice or RAW descriptor mismatch")
            mirror, frame = correction or mirror, control or frame
        except (ValueError, OSError, KeyError) as exc:
            parser.error(f"{directory} failed verification ({exc})")
    del ram
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "trace_crop_recorder"
        includes = ["-I", args.include] if args.include else []
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        Path(__file__).with_suffix(".c"), args.lib or "-lunicorn",
                        "-lm", "-o", exe], check=True)
        command = [exe, args.ram]
        if mirror or frame:
            path = Path(tmp) / "mirror.bin"
            path.write_bytes(mirror or b"")
            command.append(path)
        if frame:
            path = Path(tmp) / "frame.bin"
            path.write_bytes(frame)
            command.append(path)
        subprocess.run(command, check=True)


if __name__ == "__main__":
    main()
