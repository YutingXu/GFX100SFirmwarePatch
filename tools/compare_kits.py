#!/usr/bin/env python3
"""List every byte range of camera memory that differs between two card folders, SPDX-License-Identifier: GPL-2.0-only

compare_kits.py RELEASE TWIN [--json OUT]
Reads both card files the way the boot stub does: words, copied regions, slots and extra room. No build folder is needed.
Exits 1 when the second kit changes anything outside the places a test twin may change.
"""
import argparse
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import verify


def memory(card: Path) -> tuple[dict[int, bytes], dict[int, str]]:
    errors = verify.verify_card_dir(card)[0]
    if errors:
        raise SystemExit(f"{card}: {errors}")
    data = (card / "ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
    head = struct.unpack_from("<20I", data)
    labels = {int(w["address"], 0): w["name"] for w in json.loads((card / "manifest.json").read_text())["words"]}
    image, names = {}, {}
    for i in range(head[4]):
        address, _old, new = struct.unpack_from("<3I", data, head[16] + 12 * i)
        image[address], names[address] = struct.pack("<I", new), "patch word " + labels[address]
    for i in range(head[5]):
        address, size, at = struct.unpack_from("<3I", data, head[17] + 12 * i)
        if 0x00860000 <= address < 0x008A0000:
            image[address], names[address] = data[at:at + size], "shared tables"
    for address, name, code in zip((0xE80000, 0xF80000, 0xDA0000, 0xDE0000),
                                   ("slot A", "slot B", "room A", "room B"), verify.hyb2_images(data)):
        if code:
            image[address], names[address] = code, name
    return image, names


def cells(image: dict[int, bytes]) -> dict[int, int]:
    return {a + i: b for a, data in image.items() for i, b in enumerate(data)}


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("release", type=Path)
    p.add_argument("twin", type=Path)
    p.add_argument("--json", type=Path)
    args = p.parse_args()
    (a, na), (b, nb) = memory(args.release), memory(args.twin)
    ca, cb = cells(a), cells(b)
    changed = sorted(x for x in ca.keys() | cb.keys() if ca.get(x) != cb.get(x))
    spans: list[list[int]] = []
    for x in changed:
        if spans and x == spans[-1][1]:
            spans[-1][1] = x + 1
        else:
            spans.append([x, x + 1])
    starts = sorted({**na, **nb}.items())
    probes = {int(w["address"], 0) for w in json.loads((args.twin / "manifest.json").read_text())["words"]
              if w["name"] == "cfg_f7_usb_debug_gate" or w["name"].startswith("af_observe_")}
    rows, bad = [], 0
    for lo, hi in spans:
        base, name = max((s for s in starts if s[0] <= lo), default=(lo, "?"))
        only = "added" if not any(x in ca for x in range(lo, hi)) else "changed" if lo in cb else "removed"
        ok = (lo & ~3) in probes or 0x00899000 <= lo < 0x00899C00 or only == "added" and "room" in name
        bad += not ok
        rows.append({"from": hex(lo), "to": hex(hi - 1), "bytes": hi - lo, "what": only, "where": name,
                     "offset": lo - base, "expected": ok})
        print(f"{lo:#010x}..{hi - 1:#010x} {hi - lo:6d} B {only:8s} {name} +{lo - base:#x}{'' if ok else '   UNEXPECTED'}")
    print(f"{'FAIL' if bad else 'PASS'} {len(rows)} ranges, {len(changed)} bytes differ, {bad} unexpected")
    if args.json:
        args.json.write_text(json.dumps(rows, indent=1) + "\n")
    return bool(bad)


if __name__ == "__main__":
    raise SystemExit(main())
