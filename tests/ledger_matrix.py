# SPDX-License-Identifier: GPL-2.0-only
"""Offline matrix keyed by the line numbers of the 48-entry feature ledger.

Run from the repository root with PYTHONPATH=. Requires a full --keep-build
package, stock 2.13 RAM and Unicorn 2. Optional --research replays the
separate prototype sources. A --feature-tests card has its own test routes.
All results describe components. No camera connection or deployment.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROWS = {*range(7, 33), *range(40, 48), *range(55, 58), *range(65, 76)}
CONTROL_AND_STACK = {66, 67, 69, 70, 71, 72, 73}
RESEARCH = {9, 10, 13, 14, 23, 24, 26, 27, 28, 30, 31, 68, 74}
OFFLINE = {7, 8, 11, 15, 17, 18}
GUARD_ONLY = {25}
PACKAGED = ROWS - CONTROL_AND_STACK - RESEARCH - OFFLINE - GUARD_ONLY - {75}

# Short labels in the packaged Playback tables. One test can cover a part of
# a multi-part item. The separate hardware and saved-file checks stay open.
PLAYBACK = {
    7: ("IMAGE", "HDR MIRROR"), 8: ("IMAGE", "HEIF"), 9: ("STACK", "SHIFT4"),
    10: ("STACK", "DRIZZLE"), 11: ("RAW", "ND2 ND4 ND8 ND16 ND32 ND64"),
    12: ("RAW", "GND"), 13: ("STACK", "BRACKET"), 14: ("STACK", "FOCUS TRAILS"),
    15: ("RAW", "DGO"), 16: ("IMAGE", "RECIPE"), 17: ("IMAGE", "I.Q."), 18: ("IMAGE", "I.Q."),
    19: ("MEDIA", "LOG"), 20: ("ASSIST", "EYE"), 23: ("ASSIST", "BLINK"),
    24: ("MOVIE", "SYNC"), 25: ("MOVIE", "2.9K"), 26: ("MOVIE", "SQUEEZE"),
    27: ("MOVIE", "BREATH"), 28: ("MEDIA", "SCOPES"), 29: ("MEDIA", "PIP"),
    30: ("ASSIST", "LEVEL+"), 31: ("MEDIA", "PRE"), 32: ("SYSTEM", "USB MTP"),
    42: ("SYSTEM", "SLOTS FOCUS"), 47: ("SYSTEM", "WAKE"), 55: ("CONTROL", "FLASH"),
    56: ("MEDIA", "DNG RAW MJPEG LOG AUDIO"), 66: ("CONTROL", "TRAP"),
    67: ("CONTROL", "RACK"), 68: ("CONTROL", "BULB"), 69: ("CONTROL", "RECALL"),
    70: ("CONTROL", "DUAL"), 71: ("CONTROL", "STAR"), 72: ("STACK", "HDR+"),
    73: ("STACK", "ASTRO"), 74: ("CONTROL", "SNAP"),
}
EXTRA = {
    9: (("ASSIST","SHIFT"),), 15: (("STACK","NR"),("EXTRA","GAIN")), 24: (("ASSIST","ANGLE"),),
    25: (("MOVIE","4K 4:3"),), 27: (("IMAGE","LENS"),), 29: (("ASSIST","FRAME"),),
    30: (("ASSIST","LEVEL"),("EXTRA","IBIS")), 31: (("MOVIE","75P"),("MOVIE","120P"),("EXTRA","SHUTTER"),("EXTRA","ES"),
        *(("BURST", n) for n in ("C30","S03","S02","EARLY","CANCEL","DROP","BUSY","C30 DNG"))),
    42: (("EXTRA","PREVIEW"),), 47: (("EXTRA","POWER"),("EXTRA","CLEAN")),
    74: (("EXTRA","MF"),),
    56: (("MOVIE","4K 1:1"),("ASSIST","LTC"),
         *(("ROUTE", n) for n in "RAW12 SD USB SSD INVALID FULL ABORT RATE".split()),
         *(("CODEC", n) for n in "FR10 UNPACK CDNG SEQ HD60 UHD24 SHORT LOSS".split()),
         *(("LSRAW", n) for n in ("SOURCE","4K LOSS","4K RATE","DEPTH","PITCH","OFFSET","1080P","CADENCE"))),
}


def require(test, message):
    if not test:
        raise ValueError(message)


def playback_routes(result, digest):
    require(result["slots"] == ["a", "b"] and result["ffboot_sha256"] == digest,
            "Playback report belongs to a different build")
    entries = {(t["group"], t["name"]): t for t in result["tests"]}
    require(len(entries) == len(result["tests"]) == 99, "Playback coverage changed")
    require(all(t["status"] == "pass" and len(t["detail"]) == 8 for t in entries.values()),
            "Missing action result")
    routes, used = {}, set()
    for n, (group, labels) in PLAYBACK.items():
        pairs = [(group, label) for label in labels.split()] + list(EXTRA.get(n, ()))
        keys = [(g+" TEST", label) for g,label in pairs]
        used.update(keys)
        routes[n] = [f"{group} / {label}" for group,label in keys]
    require(used == set(entries), f"Unmapped Playback actions {used ^ set(entries)}")
    require(set(routes) | PACKAGED | {75} == ROWS, "Missing Playback hooks")
    return routes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, action="append", required=True,
                        help="Full profile package directory. Repeat for variants.")
    parser.add_argument("--research", type=Path)
    parser.add_argument("--stock-ram", type=Path, required=True)
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    parser.add_argument("--out", type=Path, required=True, help="New results directory")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    options = []
    for key in ("include", "lib"):
        if getattr(args, key):
            options.extend(["--" + key, getattr(args, key).resolve()])

    def run(name, script, *params):
        log = args.out / (name + ".log")
        with log.open("x") as output:
            subprocess.run([sys.executable, HERE / script, *params, *options],
                           stdout=output, stderr=subprocess.STDOUT, check=True)
        return log.read_text()

    stock = ["--stock-ram", args.stock_ram.resolve()]
    packages = {}
    playback = {}
    for path in args.package:
        path = path.resolve()
        manifest = json.loads((path / "manifest.json").read_bytes())
        require(manifest["profile"] == "full", f"Expected full feature set in {path}")
        require(path.name not in packages, f"Duplicate package label {path.name}")
        log = run(path.name + "-arm", "emulate_wiring.py", path / "_build", *stock)
        require("L75 packaged slot bytes A and B verified" in log, "Missing package check")
        require("ARM slots A and B passed" in log, "Missing A/B results")
        for n in PACKAGED | GUARD_ONLY:
            require(len(re.findall(rf"^L{n} .*passed$", log, re.M)) >= 2, f"Missing L{n}")
        if manifest["user_cube"]:
            require(log.count("L16 embedded cube") == 2, "Missing embedded LUT tests")
        packages[path.name] = hashlib.sha256((path / "ffboot.bin").read_bytes()).hexdigest()
        if manifest.get("feature_tests"):
            out = args.out / (path.name + "-playback")
            run(out.name, "emulate_playback_tests.py", args.stock_ram.resolve(),
                path / "_build", "--out", out)
            playback[path.name] = playback_routes(json.loads((out / "trials.json").read_bytes()),
                                                  packages[path.name])

    offline = run("arm", "emulate_wiring.py", "--full-frame", *stock)
    for slot in "AB":
        for mode in ("ND2", "DGO14", "DGO16"):
            require(f"Slot {slot} full 11648x8736 {mode} passed" in offline, mode)
        require(f"Slot {slot} HDR 102 MP grid" in offline, "Missing HDR grid")
    require(offline.count("Clarity, HDR, extended IQ, wake cache and MTP simulations passed") == 2
            and offline.count("L17/18 mask") == 4 and "ARM slots A and B passed" in offline,
            "Incomplete offline processing run")
    if args.research:
        research = run("research", "research_arm.py", args.research.resolve())
        require({int(n) for n in re.findall(r"^research (\d+) PASS$", research, re.M)} == RESEARCH,
                "Research case set changed")
    results = {}
    via_menu = set(PLAYBACK) if playback else set()
    categories = (
        ("Playback and packaged ARM component", via_menu & PACKAGED),
        ("Playback software test", via_menu - PACKAGED),
        ("ARM packaged component", PACKAGED - via_menu),
        ("ARM rejection only", GUARD_ONLY - via_menu),
        ("ARM simulation", OFFLINE - via_menu),
        ("ARM prototype" if args.research else "Needs --research or --feature-tests", RESEARCH - via_menu),
        ("Host package", {75}), ("Needs --feature-tests", CONTROL_AND_STACK - via_menu))
    for kind, entries in categories:
        for n in entries:
            require(n not in results, f"Duplicate ledger line {n}")
            results[n] = kind
        print(f"{len(entries):2}  {kind}")
    require(set(results) == ROWS and len(results) == 48, "Ledger coverage changed")
    report = {"ffboot_sha256": packages, "rows": dict(sorted(results.items())),
              "camera_access": False, "playback_by_package": playback,
              "research_replayed": bool(args.research)}
    (args.out / "matrix.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
