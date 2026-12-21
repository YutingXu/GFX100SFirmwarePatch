# SPDX-License-Identifier: GPL-3.0-only
"""Isolated ARMv7 replay helpers. Uses scratch RAM in FujiMod's AF runner only."""
import argparse
import json
from pathlib import Path
import statistics
import subprocess
import tempfile

from tools.bench_subject_cnn import SOURCE, Detector, DETECTION, MODES, image_pairs, sample

BASE, MODEL, STATE, INPUT, ARENA, OUTPUT = (0x4000000+i*0x200000 for i in range(6))


def compile_arm(folder, names, flags=()):
    from packer.build_payload import discover_toolchain, _audit_disasm_d16
    tc = discover_toolchain()
    objects = []
    for name in names:
        obj = folder / (Path(name).stem+".o")
        subprocess.run([tc.clang, "--target=armv7-none-eabi", "-mcpu=cortex-a7", "-marm",
                        "-mfpu=vfpv4-d16", "-mfloat-abi=softfp", "-O3", "-munaligned-access",
                        "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-Wall",
                        "-Werror", *flags, "-I", SOURCE.parent, "-c", SOURCE.parent / name,
                        "-o", obj], check=True)
        objects.append(obj)
    elf = folder / "bench.elf"
    script = folder / "layout.ld"
    script.write_text("SECTIONS { . = 0x4000000; .text : { *(.text*) *(.rodata*) } }")
    subprocess.run([tc.lld, "-flavor", "gnu", "-m", "armelf", "-T", script, "--entry=0",
                    *objects, "-o", elf], check=True)
    _audit_disasm_d16(tc, elf, "bench", False)
    subprocess.run([tc.objcopy, "-O", "binary", elf, folder / "bench.bin"], check=True)
    table = subprocess.check_output([tc.objdump, "-t", elf], text=True)
    return {line.split()[-1]: int(line.split()[0], 16) for line in table.splitlines()
            if " F " in line and ".text" in line}


def run_arm(runner, folder, entry, args, inputs, dumps, limit=100000000):
    cmd = [runner, "--no-neon", "--entry", hex(entry), "--max-insns", str(limit)]
    for addr, file in [(BASE, "bench.bin"), *inputs]:
        cmd.extend(["--overlay", f"{addr}:{folder / file}"])
    for arg in args:
        cmd.extend(["--arg", str(arg)])
    for addr, size, file in dumps:
        cmd.extend(["--dump", f"{addr}:{size}:{folder / file}"])
    return json.loads(subprocess.check_output(cmd))


def benchmark(folder, runner, model, mode, frames, packed):
    blob = model.read_bytes()
    host = Detector(blob, mode)
    if not host.specialist:
        raise ValueError("Expected a GSCS file")
    opts = [*host.defines]
    if packed:
        opts.append("-DGFX_SUBJECT_PACKED_BENCH")
    entries = compile_arm(folder, [SOURCE.name], opts)
    size = 20 + (22496 if packed else 0)
    (folder / "model").write_bytes(blob)
    run_arm(runner, folder, entries["gfx_pro_subject_cnn_init"], [STATE], [],
            [(STATE, size, "empty")])
    loaded = run_arm(runner, folder, entries["gfx_pro_subject_cnn_load_model"],
                     [STATE, MODEL, len(blob)], [(STATE, "empty"), (MODEL, "model")],
                     [(STATE, size, "loaded")])
    if loaded["r0"]:
        raise RuntimeError("ARM model load failed")
    counts = []
    for frame in frames:
        (folder / "input").write_bytes(frame)
        expected = host.run(frame)
        result = run_arm(runner, folder, entries["gfx_pro_subject_cnn_detect"],
                         [STATE, INPUT, 96, 96, 96, ARENA, host.arena_bytes, OUTPUT, 8],
                         [(MODEL, "model"), (STATE, "loaded"), (INPUT, "input")],
                         [(OUTPUT, 8*DETECTION.size, "boxes"),
                          (ARENA+host.head_offset, host.head_bytes, "head")])
        head = bytes(host.arena)[host.head_offset:host.head_offset+host.head_bytes]
        if (result["r0"]*DETECTION.size != len(expected) or
                (folder / "boxes").read_bytes()[:len(expected)] != expected or
                (folder / "head").read_bytes() != head):
            raise RuntimeError(f"Mismatch on frame {len(counts)}")
        counts.append(result["avg_instructions"])
    return dict(frames=len(counts), context=size, load=loaded["avg_instructions"],
                mean=statistics.mean(counts), peak=max(counts))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", required=True, type=Path)
    parser.add_argument("--model", required=True, type=Path)
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--coco128", type=Path, required=True)
    args = parser.parse_args()
    frames = [sample(im) for im, _ in image_pairs(args.coco128)]
    with tempfile.TemporaryDirectory() as tmp:
        print(json.dumps({key: benchmark(Path(tmp), args.runner, args.model, args.mode, frames,
                                         key == "packed") for key in ("baseline", "packed")}, indent=2))
