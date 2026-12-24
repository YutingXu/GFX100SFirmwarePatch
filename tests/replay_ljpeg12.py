"""Lossless SOF3 DNG replay on local UHD crops and a seeded noise control."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import ctypes as c
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import callback_errors  # noqa: F401  an error in a callback fails the test
import numpy as np
import rawpy
from replay_raw_route import H, W, LABELS, PAYLOAD, ROOT, require, source_crops, verify

SINK = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_uint)
UINT = c.c_uint


def library(tmp):
    path = tmp/"encoder.so"
    subprocess.run(["clang", "-O2", "-fPIC", "-shared", "-std=c11", "-Wall", "-Werror",
                    "-Ipayload/src", "payload/src/pro_trial_stack.c",
                    "payload/src/pro_ljpeg12.c", "-o", path], check=True, cwd=ROOT)
    lib = c.CDLL(str(path))
    lib.pro_ljpeg12_strip.argtypes = [c.c_void_p, UINT, UINT, UINT, UINT, SINK, c.c_void_p]
    lib.pro_ljpeg12_header.argtypes = [UINT, UINT, UINT, SINK, c.c_void_p]
    return lib


def encode(lib, image):
    height, width = image.shape
    require(image.dtype == np.dtype("<u2") and image.flags.c_contiguous, "Invalid Bayer plane")
    data = bytearray(416)
    @SINK
    def append(_, block, n):
        data.extend(c.string_at(block, n))
        return 1
    n = lib.pro_ljpeg12_strip(image.ctypes.data, image.size, width, height, width, append, None)
    require(n > 0 and len(data) == 416+n, "Invalid strip length")
    pos = 0
    @SINK
    def header(_, block, count):
        nonlocal pos
        data[pos:pos+count] = c.string_at(block,count)
        pos += count
        return int(pos <= 416)
    header_bytes = lib.pro_ljpeg12_header(width,height,n,header,None)
    require(pos == header_bytes == 416, "Invalid DNG header")
    require(data[416:420] == b"\xff\xd8\xff\xc4" and data[-2:] == b"\xff\xd9", "SOF3 framing")
    return data


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("raf", type=Path)
    ap.add_argument("out", type=Path)
    a = ap.parse_args()
    a.out.mkdir(parents=True,exist_ok=True)
    meta, crops = source_crops(a.raf)
    noise = np.random.default_rng(213).integers(0,4096,(H,W),dtype="<u2")
    report = dict(source=meta, rawpy=rawpy.__version__, libraw=rawpy.libraw_version, frames=[],
                  scope="Offline DNG byte budgets from one still and a stress control. No clock or transport measurement.")
    with tempfile.TemporaryDirectory(dir=a.out) as directory:
        tmp = Path(directory)
        lib = library(tmp)
        packed_exe = tmp/"packed"
        subprocess.run(["clang", "-O2", "-std=c11", "-Wall", "-Werror", "-Ipayload/src",
                        "tests/replay_raw_route.c", "payload/src/pro_trial_stack.c", "-o", packed_exe],
                       check=True, cwd=ROOT)
        for label,(rect,image) in zip((*LABELS,"noise"),[*crops,(None,noise)],strict=True):
            data = encode(lib,image)
            path = tmp/(label+"-lossless.dng")
            path.write_bytes(data)
            with rawpy.imread(str(path)) as raw:
                decoded = raw.raw_image_visible
                require((H,W)==decoded.shape and raw.white_level==4095, "Unexpected DNG dimensions or depth")
                errors = int(np.count_nonzero(decoded != image))
                require(not errors, f"LibRaw found {errors} differences in {label}")
            size = len(data)
            # The desktop receiver keeps the smaller valid file. A large
            # compressed strip must not displace the packed representation.
            chosen = "lossless"
            committed = size
            if size >= 416+PAYLOAD:
                packed = tmp/(label+"-fallback.dng")
                result = json.loads(subprocess.check_output([packed_exe, "1", packed],
                                                             input=image.tobytes()))
                require(result["result"] == 1, "Packed fallback failed")
                check = verify(packed, image, result["header_bytes"])
                committed = check["dng_bytes"]
                chosen = "packed"
            require(committed <= 416+PAYLOAD, "Packed frame budget exceeded")
            if rect:
                output = a.out/path.name
                if output.exists():
                    require(output.read_bytes()==data, "An earlier frame differs")
                else:
                    output.hardlink_to(path)
            rates = {name: (size*n + d-1)//d for name,n,d in
                     (("23.976",24000,1001),("24",24,1),("25",25,1),("29.97",30000,1001))}
            report["frames"].append(dict(label=label, crop_xywh_visible=rect, dng_bytes=size,
                    local_selection=chosen, selected_bytes=committed,
                    packed_bytes=PAYLOAD, sample_mismatches=errors, samples_compared=image.size,
                    sha256=hashlib.sha256(data).hexdigest(), required_bytes_per_second=rates))
            print(f"{label:16} {size:10} bytes, {rates['29.97']/1e6:.2f} MB/s at 29.97, {errors} mismatches, selected {chosen}")
    (a.out/"lossless.json").write_text(json.dumps(report,indent=2)+"\n")


if __name__=="__main__":
    main()
