"""Replay stock GFX100S 2.13 LSRAW parameter setup on saved UHD and DCI controls."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
from dataclasses import dataclass
import hashlib
from io import BytesIO
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from trace_movie_pools import SHA256, receipt_reader, verify_recording


@dataclass(frozen=True)
class Case:
    name: str
    width: int
    height: int
    x: int = 0
    y: int = 0
    mode: int = 0xffffffff  # Preserve the builder's mode unless explicitly overridden.
    budget: int = 0


CASES = (
    Case("raw", 3887, 2208),
    Case("width_aligned", 3840, 2208, 24),
    Case("center", 3840, 2160, 24, 24),
    Case("notice_height", 3840, 2204, 24),
    Case("offset_unaligned", 3840, 2160, 22, 24),
    Case("12_candidate", 3840, 2160, 24, 24, 0, 2304),
    Case("14_control", 3840, 2160, 24, 24, 1, 2688),
    Case("bad_mode", 3840, 2160, 24, 24, 3, 2304),
    Case("center_1080", 1920, 1080, 984, 564),
    Case("padded_only", 3888, 2208),
)
# This active area fits both the published source and its shorter notice.
# The six 768-column coding blocks are wider than the 4096-lane row.
PITCH_CONTROL = Case("pitch_control", 3864, 2160, 8, 24)
# Stock setup can report an error after emitting partial register intents.
OMITTED = {
    "raw": (0xfffa2090,),
    "bad_mode": (0xfffa2080,),
    "notice_height": (0xfffa2088,),
    "offset_unaligned": (0xfff4a750, 0xfffa2144),
}


def controls(ram, path, phase):
    blob = (path / "manifest.json").read_bytes()
    manifest = json.loads(blob)
    if manifest["phase"] != phase or manifest.get("complete") is not True:
        raise ValueError(f"Expected a complete {phase} control")
    if len(verify_recording(ram, path, phase)) != 640:
        raise ValueError(f"Expected 20 notices in {phase}")
    for stage in (1, 2):
        get = receipt_reader(path, manifest, f"rec{stage}_")
        context, = struct.unpack("<I", get("message", 0x02d6a994, 4))
        selector = get("f_ctx_selectors", context + 0x8c0, 64)[24]
        request = get("f_ctx_row", context + 0xe80, 48)[16]
        if (selector, request) != (0, 91):
            raise ValueError(f"{phase} rec{stage} does not select request 91")
        for name, raw in (("published", get("source", 0x02a1d1e0, 48)),
                          ("frame", get("f_ctx_raw", context + 0x38, 48))):
            desc = struct.unpack("<12I", raw)
            if desc[6:10] != (8192*2208, 8192, 7774, 2208):
                raise ValueError(f"Unexpected {phase} rec{stage} {name} geometry")
            yield (stage, name, desc, selector, request)


def make_jobs(ram, folders, pitch_control=False):
    # Only three stock code pages and private parameter records reach the worker.
    data = bytearray()
    for address in (0x02297000, 0x021e7000, 0x021e6000):
        data.extend(ram[address:address+4096])
    jobs = []
    cases = CASES + (PITCH_CONTROL,) if pitch_control else CASES
    for phase, path in folders:
        for stage, source, original, selector, request in controls(ram, path, phase):
            pitch = original[7]
            for case in cases:
                w, h, x, y = case.width, case.height, case.x, case.y
                if (x+w)*2 > pitch or y+h > original[9]:
                    raise ValueError(f"Active area exceeds storage for {case.name}")
                desc = list(original)
                pa = (desc[2] | (desc[3] << 32)) + x*2 + y*pitch
                desc[2], desc[3] = pa & 0xffffffff, pa >> 32
                desc[6], desc[8], desc[9] = h*pitch, 2*w, h
                if case.name == "raw" and tuple(desc) != original:
                    raise ValueError("Unmodified descriptor does not match its receipt")
                for rate in (0, 1):
                    jobs.append((phase, stage, source, case, rate, pa, pitch))
                    data.extend(struct.pack("<17I", *desc, selector, request, rate,
                                            case.mode, case.budget*rate))
    if len(jobs) != (176 if pitch_control else 160):
        raise ValueError("Expected both policies for every case across eight descriptors")
    return jobs, data


def read_result(stream, job):
    phase, stage, source, case, rate, pa, pitch = job
    label = f"{phase} rec{stage} {source} {case.name} rate={rate}"
    cfg = struct.unpack("<20I", stream.read(80))
    result, count = struct.unpack("<iI", stream.read(8))
    if count > 16:
        raise ValueError(f"{label} invalid writer call count {count}")
    writes = [struct.unpack("<II", stream.read(8)) for _ in range(count)]
    w, h = case.width, case.height
    aligned = (w+767)//768*768
    selected = (cfg[0] >> 16) & 255
    if (selected != 2 or (cfg[0] & 255) != 1-rate or cfg[8:10] != (3072*rate,)*2
            or cfg[1:6] != (pitch//2, aligned, h, w, h)
            or (cfg[14] | cfg[15] << 32) != pa or cfg[16] != 0x40000000):
        raise ValueError(f"{label} unexpected builder result {cfg}")
    override = case.mode != 0xffffffff
    mode = case.mode if override else selected
    budget = (case.budget if override else 3072)*rate
    expected = {
        0xfffa2104: 1, 0xfff4a754: 0, 0xfffa2140: 0x40000000,
        0xfff4a750: pa >> 32, 0xfffa2144: pa & 0xffffffff,
        0xfffa2080: ((1-rate) << 8) | mode, 0xfffa2084: pitch//2,
        0xfffa2088: (h << 16) | aligned,
        0xfffa208c: ((h//6-1) << 16) | (aligned//768-1),
        0xfffa2090: (h << 16) | w, 0xfffa2094: 0,
        0xfffa2098: budget*0x10001, 0xfffa209c: 32 << 20, 0xfffa20a0: 0,
    }
    for register in OMITTED.get(case.name, ()):
        del expected[register]
    if result != (-30 if case.name in OMITTED else 0):
        raise ValueError(f"{label} unexpected setup return {result}")
    if writes != list(expected.items()):
        raise ValueError(f"{label} unexpected register sequence {writes}")
    # Coded extent is a geometry comparison only. Bound the last active
    # sample independently against the shorter verified 2204-row notice.
    end = (case.y+h-1)*pitch + 2*(case.x+w)
    within_notice = end <= 2204*pitch
    within_active = case.x+w <= 3887
    if case == PITCH_CONTROL and not (within_active and within_notice and
                                     case.x+aligned > pitch//2 and not (pa & 15)):
        raise ValueError(f"{label} does not isolate coding padding")
    return dict(control=phase, stage=stage, source=source, case=case.name,
                lossless=not rate, width=w, height=h, x=case.x, y=case.y,
                mode_selected=selected, mode_tested=mode, mode_overridden=override,
                aligned_width=aligned, row_pitch_samples=pitch//2,
                padded_fits_row=case.x+aligned <= pitch//2,
                within_active_width=within_active, within_notice_span=within_notice,
                setup_rc=result,
                register_intents={hex(k): hex(v) for k, v in writes})


def run(args):
    ram = args.ram.read_bytes()
    if hashlib.sha256(ram).hexdigest() != SHA256:
        raise ValueError("Expected unmodified GFX100S 2.13 RAM. See docs/JPEG_WRITER.md")
    folders = (("cinema_uhd", args.uhd), ("cinema_dci", args.dci))
    jobs, data = make_jobs(ram, folders, args.pitch_control)
    with tempfile.TemporaryDirectory() as tmp:
        worker = Path(tmp) / "lsraw"
        includes = ["-I", args.include] if args.include else []
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        Path(__file__).with_suffix(".c"), args.lib or "-lunicorn", "-o", worker],
                       check=True)
        command = [worker, "--pitch-control"] if args.pitch_control else [worker]
        output = subprocess.run(command, input=data, stdout=subprocess.PIPE,
                                check=True, timeout=30).stdout
    stream = BytesIO(output)
    records = [read_result(stream, job) for job in jobs]
    if stream.read(1):
        raise ValueError("Unexpected trailing replay output")
    counts = dict(captures=4, descriptors=8, jobs=len(records),
                  accepted=sum(r["setup_rc"] == 0 for r in records),
                  rejected=sum(r["setup_rc"] == -30 for r in records),
                  accepted_past_pitch=sum(r["setup_rc"] == 0 and not r["padded_fits_row"]
                                          for r in records))
    expected = (112, 64, 32) if args.pitch_control else (96, 64, 16)
    if (counts["accepted"], counts["rejected"], counts["accepted_past_pitch"]) != expected:
        raise ValueError(f"Unexpected setup totals {counts}")
    if args.json:
        report = {
            "stock_ram_sha256": SHA256,
            "manifest_sha256": {name: hashlib.sha256((p/"manifest.json").read_bytes()).hexdigest()
                                for name, p in folders},
            "scope": ("Stock request 91 builder and parameter validation only. Register writes "
                      "are intercepted in Unicorn. No driver, pixels, camera or throughput test. "
                      "Mode overrides do not establish sensor precision. accepted_past_pitch "
                      "counts cases where x plus coded width exceeds input pitch. This does "
                      "not establish the hardware read extent."),
            "counts": counts, "records": records,
        }
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"LSRAW setup PASS: {counts['jobs']} cases, {counts['accepted']} accepted, "
          f"{counts['rejected']} expected rejections")
    print("3840x2160 at (24,24) passed all 16 original-mode checks. Builder selected mode 2.")
    print("Exclude the 16 accepted 3888x2208 cases. They exceed the active row by one "
          "sample and the notice by four rows.")
    if args.pitch_control:
        print("3864x2160 at (8,24) passed both policies on all eight descriptors. "
              "4608 coded columns exceed 4096 pitch lanes while the active window fits.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path, help="Unpacked stock GFX100S 2.13 RAM")
    parser.add_argument("--uhd", required=True, type=Path, help="Saved cinema_uhd control folder")
    parser.add_argument("--dci", required=True, type=Path, help="Saved cinema_dci control folder")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--pitch-control", action="store_true",
                        help="Add 16 checks of 3864x2160 at (8,24) to the default 160 cases")
    parser.add_argument("--json", type=Path, help="Optional report with all parameter traces")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O to enable the stock receipt checks")
    try:
        run(args)
    except (AssertionError, KeyError, OSError, TypeError, ValueError, struct.error,
            subprocess.SubprocessError) as exc:
        sys.exit(f"LSRAW replay failed: {exc or 'saved recording metadata mismatch'}")


if __name__ == "__main__":
    main()
