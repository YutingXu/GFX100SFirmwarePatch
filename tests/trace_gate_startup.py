"""Offline GFX100S movie startup replay with optional stock UHD camera controls."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from trace_movie_pools import build_notice_check

FIELDS = (0x01B1E245, 0x01B1E24E, 0x01B1E634, 0x01B1E64A, 0x01B1DEF2)
CONTROL = bytes((8, 4, 3, 0, 1))


def selectors(folder):
    manifest = json.loads((folder / "manifest.json").read_bytes())
    if not manifest["complete"] or manifest["phase"] != "cinema_uhd":
        raise ValueError("Expected a completed UHD recording")
    entries = {r["name"]: r for r in manifest["receipts"]}

    def get(label, addr):
        r = entries[label]
        data = (folder / f"{label}.bin").read_bytes()
        if (r["file"] != f"{label}.bin" or int(r["address"], 0) != addr or
                len(data) != 1 or r["length"] != 1 or hashlib.sha256(data).hexdigest() != r["sha256"]):
            raise ValueError(f"Bad receipt for {label}")
        return data[0]

    for prefix, expected in (("pre_", 114), ("rec0_", 114), ("rec1_", 91),
                             ("rec2_", 91), ("post_", 114)):
        actual = bytes(get(prefix + hex(addr), addr) for addr in FIELDS)
        if (get(prefix + "selected", 0x035059E4) != expected or
                get(prefix + "pool_state", 0x02FECD64) != 6 or actual != CONTROL):
            raise ValueError(f"Unsupported recorder setup in {prefix}")
    print(f"{folder.name} 5 measured selector sets, pool 6, requests 114/114/91/91/114",
          flush=True)
    return actual


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path)
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    parser.add_argument("--capture", type=Path)
    parser.add_argument("--tables", type=Path, help="Camera calibration receipts from Playback")
    args = parser.parse_args()
    if hashlib.sha256(args.ram.read_bytes()).hexdigest() != (
            "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"):
        parser.error("Expected zero-based GFX100S 2.13 RAM image")
    control = selectors(args.capture) if args.capture else CONTROL
    mirror = None
    if args.tables:
        from trace_crop_recorder import capture
        mirror, _ = capture(args.tables, args.ram.read_bytes())
        if not mirror:
            parser.error("Missing correction data")
    print("Five startup selectors", list(control), flush=True)
    with tempfile.TemporaryDirectory() as tmp:
        def compile_replay(name):
            exe = Path(tmp) / name
            subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            *(["-I", args.include] if args.include else []),
                            Path(__file__).with_name(name + ".c"), args.lib or "-lunicorn",
                            "-lm", "-o", exe], check=True)
            return exe

        exe = compile_replay("trace_gate_startup")
        check = build_notice_check(Path(tmp))
        env = {k:v for k,v in os.environ.items() if not k.startswith("GFX_OPEN_GATE_")}
        handoff = Path(tmp) / "descriptors.bin"
        if os.environ.get("GFX_OPEN_GATE_EXPORT"):
            env["GFX_OPEN_GATE_EXPORT"] = os.environ["GFX_OPEN_GATE_EXPORT"]
        subprocess.run([exe, args.ram, handoff], input=control + struct.pack("<I", len(check)) + check,
                       check=True, env=env)
        if mirror:
            (Path(tmp) / "mirror.bin").write_bytes(mirror)
        recorder = compile_replay("trace_open_gate")
        command = [recorder, args.ram, Path(tmp)/"mirror.bin" if mirror else "-", handoff]
        subprocess.run(command, check=True, env=env)


if __name__ == "__main__":
    main()
