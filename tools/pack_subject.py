#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Make a GSC2 model file for MODELS/ on the card. Standard library only.

  pack_subject.py PARAMS OUT --layers STEM w,k,s ... --kinds bird --cutoff 1234 [--sha256 HEX]

PARAMS are raw little-endian words as the project's bird finder uses them. The camera
code reads the layer list from the file, so replacing a model needs no new code."""
import argparse, hashlib, struct, sys, zlib
from pathlib import Path
KIND = {"none": 0, "person": 2, "bird": 3, "animal": 4, "vehicle": 5}
CREDIT = "Trained on Open Images V7. Annotations by Google LLC, CC BY 4.0. Images listed as CC BY 2.0. GPL-2.0-only."
M3 = (16, [(24,3,2),(24,3,1),(24,3,1),(80,3,2),(80,5,1),(80,3,1),(80,5,1),(80,3,1),(96,5,1)])
def words(stem, layers, outputs):
    c = stem; n = 2*c+18*c
    for o, k, s in layers: n += c//2*(4+k*k)+2*o+o*c//2; c = o
    return n+outputs*(2+c//2)
def pack(params, stem, layers, kinds, cutoff, outputs, credit=CREDIT):
    if len(params) != 4*words(stem, layers, outputs): raise ValueError(f"Expected {4*words(stem, layers, outputs)} parameter bytes, got {len(params)}")
    if len(kinds) != len(cutoff) or not 1 <= len(kinds) <= 4 or outputs not in (len(kinds)+2, len(kinds)+4): raise ValueError("Bad class list")
    k = [KIND[q] for q in kinds]+[0]*(4-len(kinds)); cut = list(cutoff)+[32767]*(4-len(cutoff)); l = b"".join(bytes([*q, 0]) for q in layers).ljust(48, b"\0")
    body = struct.pack("<2H8B4i", 256, 144, stem, len(layers), outputs, len(kinds), *k, *cut)+l+credit.encode("ascii").ljust(164, b"\0")
    assert len(body) == 240; body += params
    return struct.pack("<4sIII", b"GSC2", 2, len(body)+16, zlib.crc32(body))+body
if __name__ == "__main__":
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("params", type=Path); a.add_argument("out", type=Path); a.add_argument("--stem", type=int, default=M3[0])
    a.add_argument("--layer", action="append", help="channels,kernel,stride (repeat). Default: the project's m3 layout")
    a.add_argument("--kinds", default="bird"); a.add_argument("--cutoff", required=True, help="one whole number per kind, 1/256 logit"); a.add_argument("--box", action="store_true", help="the head also gives box size")
    a.add_argument("--sha256", help="refuse any other parameter file"); a = a.parse_args(); p = a.params.read_bytes()
    if a.sha256 and hashlib.sha256(p).hexdigest() != a.sha256.lower(): sys.exit("Parameter file does not match the given SHA-256")
    kinds = a.kinds.split(","); layers = [tuple(map(int, q.split(","))) for q in a.layer] if a.layer else M3[1]
    f = pack(p, a.stem, layers, kinds, [int(q) for q in a.cutoff.split(",")], len(kinds)+(4 if a.box else 2))
    a.out.write_bytes(f); print(a.out, len(f), "bytes, SHA-256", hashlib.sha256(f).hexdigest())
