# SPDX-License-Identifier: GPL-3.0-only
"""Check GFX100S 2.13 AF call sites and replay isolated arithmetic in gfx100s_af_bench."""
import argparse
import hashlib
import json
import struct
import subprocess
import tempfile
from pathlib import Path

RAM_SHA256 = "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
CALLS = {
    0x023E08B0: 0x02554210, 0x023E09E0: 0x0133088C, 0x023E09F4: 0x0132ECEC,
    0x0132ED08: 0x0129D578, 0x0255B420: 0x0129D578,
    0x02401810: 0x02554210, 0x02554218: 0x0256005C, 0x02562984: 0x0255F580,
    0x0255FB3C: 0x02559BB0, 0x0255FBA8: 0x02559BB0,
    0x0255FA28: 0x0255F490, 0x0255F524: 0x0255B798, 0x0255BB48: 0x02559430,
    0x0255BF5C: 0x0255B36C, 0x0255B3E4: 0x02558E94,
    0x02536F48: 0x02544358, 0x02544434: 0x0253CB10,
    0x0254445C: 0x0253CFD0, 0x02544808: 0x0253DA40,
}
CTX, DATA, AUX = 0x04800000, 0x04810000, 0x04820000
COEFF = 0x02AB3948
RETURN = struct.pack("<I", 0xE12FFF1E)


def audit(ram):
    image = ram.read_bytes()
    if hashlib.sha256(image).hexdigest() != RAM_SHA256:
        raise ValueError("Expected the documented flat 2.13 research fixture")
    for site, target in CALLS.items():
        word, = struct.unpack_from("<I", image, site)
        delta = ((word & 0xFFFFFF) ^ 0x800000) - 0x800000
        if word >> 24 != 0xEB or site + 8 + delta * 4 != target:
            raise ValueError(f"Wrong A32 call at {site:#x}")
    if struct.unpack_from("<I", image, 0x02536FB0)[0] != 0x02DB5E40 + 0x4B8:
        raise ValueError("Unexpected tracker center pointer")
    return dict(sha256=RAM_SHA256, calls={hex(k): hex(v) for k, v in CALLS.items()})


def jump(site, target):
    return 0xEA000000 | (((target - site - 8) // 4) & 0xFFFFFF)


def replay(runner, ram):
    def run(entry, args, inputs, addr=None, layout=None):
        cmd = [str(runner), "--ram", str(ram), "--max-insns", "2000000", "--entry", hex(entry)]
        for at, data in inputs.items():
            cmd += ["--patch", f"{at:#x}:{data.hex()}"]
        for value in args:
            cmd += ["--arg", str(value)]
        if addr is None:
            return json.loads(subprocess.check_output(cmd))["r0"]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "output"
            cmd += ["--dump", f"{addr:#x}:{struct.calcsize(layout)}:{path}"]
            subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
            return struct.unpack(layout, path.read_bytes())

    fits = []
    for terms in (2, 3):
        samples = [(t, 1000 + 2*t + (t*t//16 if terms == 3 else 0)) for t in range(64, -1, -8)]
        for mode in (0, 1):
            # Constant configuration read, no timer side effects, identity conversion.
            inputs = {
                0x0129D568: struct.pack("<I", 0xE3A00007) + RETURN,
                0x0132A438: RETURN, 0x0132A464: RETURN, 0x02559430: RETURN,
                0x02B399FC: bytes([3, 10, 0, 10, 5, 4, 40]),
                0x02B39A08: struct.pack("<dBB", 120., 2, 90),
                AUX + 52: struct.pack("<H", 10),
                DATA: b"".join(struct.pack("<IHhIII", t, y, y, 10, 0, AUX) for t, y in samples),
            }
            a, b, c, valid = run(0x02559BB0, [CTX, len(samples), DATA, terms, mode],
                                 inputs, CTX, "<ddi10xB")
            if (a, b, c, valid) != (1/16 if terms == 3 else 0, 2, 1000, 1):
                raise ValueError(f"Unexpected fit {a, b, c, valid}")
            fits.append(dict(terms=terms, mode=mode, coefficients=[a, b, c], valid=valid))

    projections = []
    directional = []
    direction_case = None
    for elapsed in (0, 64, 80, 96):
        # Enter the valid-fit block with r4 = coefficients, r7 = reference.
        inputs = {
            0x0255F590: struct.pack("<III", 0xE1A04000, 0xE1A07001, jump(0x0255F598, 0x0255F964)),
            0x0255F9F8: struct.pack("<I", jump(0x0255F9F8, 0x0255F874)),
            COEFF: struct.pack("<ddi", *fits[2]["coefficients"]),
            0x02AB3600: struct.pack("<I", CTX),
            CTX + 0xA9C: struct.pack("<I", 1000 + elapsed),
        }
        abc = run(0x0255F580, [COEFF, 1000], inputs, COEFF, "<ddi")
        if abc != (1/16, 2 + elapsed/8, 1000 + 2*elapsed + elapsed*elapsed//16):
            raise ValueError(f"Unexpected time shift {abc}")
        for horizon in (-16, 0, 16, 32):
            # Isolate the timestamp difference with zero ancillary delays.
            zero = struct.pack("<I", 0xE3A00000) + RETURN
            inputs = {
                0x0129D568: zero, 0x0129D5E8: zero, 0x0129D5C4: zero, 0x0129D578: zero,
                0x02B39988: bytes([1]), CTX + 4: bytes([1]), CTX + 0xA43: bytes([3]),
                CTX + 0xA58: struct.pack("<I", 1000 + elapsed + horizon),
                0x02559430: RETURN, CTX + 0x44: struct.pack("<h", 1100),
                CTX + 0xA46: struct.pack("<h", 28), CTX + 0xA48: struct.pack("<h", -1),
            }
            args = [CTX, 1000 + elapsed, *struct.unpack("<5I", struct.pack("<ddi", *abc)), 0, 0, 0, 0]
            if (elapsed, horizon) == (96, 32):
                direction_case = args, inputs.copy()
            delta, = run(0x0255B798, args, inputs, CTX + 0xA48, "<h")
            t = elapsed + max(horizon, 0)
            if delta != 1000 + 2*t + t*t//16 - 1100 - 28:
                raise ValueError(f"Unexpected adjustment {elapsed, horizon, delta}")
            projections.append(dict(elapsed=elapsed, coefficients=abc, horizon=horizon, delta=delta))

    args, inputs = direction_case
    # Repeat the 96 + 32 case with a controlled conversion table substitute.
    # Gain 64/64 and a 1000-unit test offset become one extra horizon tick.
    inputs.update({
        0x02B3998A: bytes([1, 64]),
        0x0129D578: struct.pack("<I", 0xE3A00FFA) + RETURN,  # mov r0, #1000
        0x02558E94: RETURN,
    })
    for signed in (-28, 28):
        inputs[CTX + 0xA46] = struct.pack("<h", signed)
        for state in (0, 1):
            inputs[CTX + 0xAA9] = bytes([state])
            delta, = run(0x0255B798, args, inputs, CTX + 0xA48, "<h")
            tick = int((signed < 0 and state == 0) or (signed > 0 and state == 1))
            if delta != 2280 + 18*tick - 1100 - signed:
                raise ValueError(f"Unexpected sign/state result {signed, state, delta}")
            directional.append(dict(signed=signed, state=state, delta=delta))

    offsets = []
    for source in (0, 1):
        for target in (0, 1):
            result = run(0x0132ECEC, [2000, source, target], {0x0129D578: inputs[0x0129D578]})
            if result != 2000 + (source-target)*1000:
                raise ValueError(f"Unexpected state conversion {source, target, result}")
            offsets.append(dict(first=source, second=target, result=result))

    peaks = []
    workspace, xy = 0x04900000, CTX + 0x1000
    for x, y, score, sx, sy in [(0, 0, 1000, 160, 120), (3, -2, 1000, 160, 120),
                                (3, -2, 100, 160, 120), (15, 15, 1000, 300, 220)]:
        # Preserve bounds setup. Inject a synthetic post-IFFT grid, r4 = workspace.
        inputs = {
            0x025443C8: struct.pack("<II", 0xE51B4050, jump(0x025443CC, 0x0254480C)),
            CTX: struct.pack("<HH", 320, 240), CTX + 14: struct.pack("<H", 100),
            CTX + 0x18: struct.pack("<III", xy, xy + 8, xy + 10),
            xy: struct.pack("<iiHB", sx*256, sy*256, 0, 0),
            workspace + 0x4842A + 2*(32*(y % 32) + x % 32): struct.pack("<h", score),
        }
        u, v, peak, flag = run(0x02544358, [CTX, workspace], inputs, xy, "<iiHB")
        # Feed each result through the separate bounds callback at unity scale.
        chase = 0x02DB5E40
        bounds_inputs = {
            0x025341E0: RETURN, 0x025345A4: RETURN,
            chase + 0x4AC: bytes([4]), chase + 0x4B4: bytes([1]),
            chase + 0x4B8: struct.pack("<iiii", u, v, 20, 32),
            chase + 0x4CC: bytes([flag]),
        }
        bounds = run(0x02537198, [], bounds_inputs, chase + 0x434, "<4I")
        if bounds != (u//256-16, v//256-10, u//256+16, v//256+10):
            raise ValueError(f"Unexpected bounds {bounds}")
        peaks.append(dict(bounds=bounds, bin=[x, y], input=score, start=[sx, sy], end=[u/256, v/256],
                          peak=peak, flag=flag))
    if [(p["end"], p["flag"]) for p in peaks] != [
            ([162.5, 122.5], 0), ([174.5, 114.5], 0), ([160, 120], 1), ([303, 223], 0)]:
        raise ValueError(f"Unexpected tracker response {peaks}")
    return dict(fits=fits, projections=projections, directional=directional,
                offsets=offsets, tracking=peaks)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path)
    parser.add_argument("--runner", type=Path, help="Optional local gfx100s_af_bench executable")
    args = parser.parse_args()
    report = audit(args.ram)
    if args.runner:
        report["isolated_synthetic_replay"] = replay(args.runner.resolve(), args.ram)
    print(json.dumps(report, indent=2))
