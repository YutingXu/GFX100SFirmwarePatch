#!/usr/bin/env python3
"""Boot a built card in an offline ARM guest, with a sound and a damaged room.

SPDX-License-Identifier: GPL-2.0-only
trace_room_boot.py STOCK_RAM CARD_DIR --include UNICORN/include --lib libunicorn.a
"""
import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import verify  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("ram", type=Path)
ap.add_argument("card", type=Path)
ap.add_argument("--include", required=True)
ap.add_argument("--lib", required=True)
ap.add_argument("--noise", nargs=2, type=Path, metavar=("ROOM", "SHARED"),
                help="power-on contents read from a camera: 0x00DA0000 + 512 KiB and 0x00F00000 + 128 KiB")
args = ap.parse_args()
noise = b"".join(p.read_bytes() for p in args.noise) if args.noise else b""
if len(noise) not in (0, 0xA0000):
    raise SystemExit("Noise files must be 512 KiB and 128 KiB")
kinds = 4 if noise else 3
stock = args.ram.read_bytes()
errors, notes = verify.verify_card_dir(args.card)
if errors:
    raise SystemExit("\n".join(errors))
payload = (args.card / "ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
h = struct.unpack_from("<24I", payload)
images = verify.hyb2_images(payload)
if not images[2]:
    raise SystemExit("This card has no room")
plain = bytearray(stock)
for i in range(h[18]):
    a, n = struct.unpack_from("<2I", payload, h[19] + 8 * i)
    plain[a:a + n] = bytes(n)
modded = bytearray(plain)
for a in (0xE80000, 0xF80000, 0xDA0000):
    plain[a:a + 0x80000] = bytes(0x80000)
for i in range(h[4]):
    a, old, new = struct.unpack_from("<3I", payload, h[16] + 12 * i)
    if struct.unpack_from("<I", stock, a)[0] != old:
        raise SystemExit(f"Old word differs at {a:#x}")
    struct.pack_into("<I", modded, a, new)
for i in range(h[5]):
    a, n, o = struct.unpack_from("<3I", payload, h[17] + 12 * i)
    if a < verify.SLOT_B_BASE:
        modded[a:a + n] = payload[o:o + n]
for base, data in zip((verify.SLOT_A_BASE, verify.SLOT_B_BASE, *verify.ROOM_BASES), images):
    modded[base:base + len(data)] = data
A, B = verify.ROOM_BASES
na, nb = len(images[2]), len(images[3])
cases = [("room A first bit flipped", A, 1, 0), ("room A last word changed", A + na - 4, 4, 0),
         ("room B middle bit flipped", B + (nb // 8) * 4 + 3, 1, 0), ("room B erased", B, nb, 0),
         ("two room A words swapped", A, 0, A + 8)]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "room"
    subprocess.run(["clang", "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", args.include,
                    Path(__file__).with_suffix(".c"), args.lib, "-o", exe], check=True)
    argv = [str(v) for case in cases for v in case]
    subprocess.run([exe, args.card / "ffboot.bin", str(kinds), *argv], input=stock + modded + plain + noise, check=True)
print(f"PASS room boot: {kinds * (1 + len(cases))} runs, {kinds} kinds of power-on memory, room A {na:,} B, room B {nb:,} B")
