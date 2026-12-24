# SPDX-License-Identifier: GPL-2.0-only
"""Offline RAF crop to RAW12 route replay. All three destinations are local test files."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

import numpy as np
import rawpy


ROOT = Path(__file__).resolve().parent.parent
W, H = 3840, 2160
PAYLOAD = W * H * 3 // 2
LABELS = ("sd-test", "usb-host-test", "ssd-test")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as fp:
        return hashlib.file_digest(fp, "sha256").hexdigest()


def cfa(raw):
    y, x = raw.sizes.top_margin, raw.sizes.left_margin
    ids = [[raw.raw_color(y + i, x + j) for j in range(2)] for i in range(2)]
    order = "".join(chr(raw.color_desc[c]) for row in ids for c in row)
    require(order == "RGGB", f"Expected visible RGGB, received {order}")
    return ids


def source_crops(path):
    crops = []
    with rawpy.imread(str(path)) as raw:
        src = raw.raw_image_visible
        hh, ww = src.shape
        white = int(raw.white_level)
        require(ww >= 3*W and hh >= H, "Need three disjoint UHD crops")
        require(white == 65535 and src.dtype == np.uint16, "Expected a 16-bit RAF signal")
        ids = cfa(raw)
        black = [[int(raw.black_level_per_channel[c]) for c in row] for row in ids]
        info = {
            "file": path.name, "sha256": digest(path), "visible_wh": [ww, hh],
            "visible_origin_in_raw": [raw.sizes.left_margin, raw.sizes.top_margin],
            "assumed_bits": 16, "white": white, "black_rggb": black,
            "quantization": "Subtract per-site black, clamp at zero, scale to 4095 at white, round nearest.",
        }
        top = ((hh-H)//2) & ~1
        start = ((ww-3*W)//2) & ~1
        for index in range(3):
            left = start + index*W
            roi = src[top:top+H, left:left+W]
            image = np.empty((H, W), dtype="<u2")
            for i in range(2):
                for j in range(2):
                    b = black[i][j]
                    require(0 <= b < white, "Invalid black level")
                    scale = white - b
                    site = roi[i::2, j::2].astype(np.uint32)
                    signal = np.maximum(site, b) - b
                    image[i::2, j::2] = (signal*4095 + scale//2) // scale
            crops.append(([left, top, W, H], image))
    return info, crops


def verify(path, expected, header):
    data = path.read_bytes()
    require(len(data) == header + PAYLOAD and data[:4] == b"II*\0", "DNG extent or signature")
    offset, = struct.unpack_from("<I", data, 4)
    count, = struct.unpack_from("<H", data, offset)
    tags = {}
    for i in range(count):
        tag, _, _, value = struct.unpack_from("<HHII", data, offset + 2 + 12*i)
        tags[tag] = value
    for tag, value in {256: W, 257: H, 258: 12, 259: 1, 262: 32803, 273: header,
                       278: H, 279: PAYLOAD, 33422: 0x02010100, 50717: 4095}.items():
        require(tags.get(tag) == value, f"Incorrect DNG tag {tag}")
    # Verify the exact 24-bit concatenation of each pair separately from LibRaw.
    triplets = np.frombuffer(data, dtype=np.uint8, offset=header).reshape(H, W//2, 3)
    pairs = expected[:, 0::2].astype(np.uint32)*4096 + expected[:, 1::2]
    for lane, shift in enumerate((16, 8, 0)):
        require(np.array_equal(triplets[:, :, lane], (pairs >> shift).astype(np.uint8)),
                f"Incorrect packed byte lane {lane}")
    with rawpy.imread(str(path)) as dng:
        cfa(dng)
        decoded = dng.raw_image_visible
        require(dng.white_level == 4095, "Incorrect LibRaw white level")
        require(decoded.shape == expected.shape, "LibRaw returned a different image size")
        mismatch = int(np.count_nonzero(decoded != expected))
        require(mismatch == 0, f"LibRaw sample mismatches {mismatch}")
    return {"sha256": digest(path), "dng_bytes": len(data),
            "payload_bytes_compared": PAYLOAD, "samples_compared": W*H,
            "sample_mismatches": mismatch, "min_code": int(expected.min()),
            "max_code": int(expected.max())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("raf", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    report = {
        "scope": "Local transaction sinks only. No live HDMI, SD, USB or SSD access.",
        "calibration": "Trial RGGB12 DNG uses the test color matrix. Source quantization loses precision.",
        "libraw": rawpy.libraw_version, "rawpy": rawpy.__version__, "frames": [],
    }
    report["source"], crops = source_crops(args.raf)
    with tempfile.TemporaryDirectory(dir=args.output) as tmp:
        work = Path(tmp).resolve()
        exe = work / "replay"
        src = ROOT / "payload/src"
        opts = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if args.sanitize else []
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", *opts,
                        "-I", src, ROOT / "tests/replay_raw_route.c", src / "pro_trial_stack.c",
                        "-o", exe], check=True)
        for num, (label, (crop, pixels)) in enumerate(zip(LABELS, crops), 1):
            staged = work / (label + ".dng")
            frame = pixels.tobytes()
            cmd = [exe, str(num), staged]
            trial = json.loads(subprocess.check_output([*cmd, "interrupt"], input=frame))
            require(trial["result"] == 7 and trial["accepted_bytes"] == 65537 and
                    not trial["committed_bytes"] and not staged.exists() and not list(work.glob("*.part.*")),
                    "Interrupted sink leaked an incomplete frame")
            result = json.loads(subprocess.check_output(cmd, input=frame))
            require(result["route"] == num and result["result"] == 1 and
                    result["committed_bytes"] == PAYLOAD, "Route did not commit one frame")
            result.update(verify(staged, pixels, result["header_bytes"]))
            result.update(file=staged.name, crop_xywh_visible=crop, interrupted=trial)
            report["frames"].append(result)
        require(len({f["sha256"] for f in report["frames"]}) == 3, "Duplicate test frames")
        summary = work / "replay.json"
        summary.write_text(json.dumps(report, indent=2) + "\n")
        for path in [*(work / f["file"] for f in report["frames"]), summary]:
            target = args.output / path.name
            if target.exists():
                require(digest(target) == digest(path), f"Output exists with different contents {target}")
            else:
                os.link(path, target)
        print(summary.read_text(), end="")


if __name__ == "__main__":
    main()
