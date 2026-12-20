# SPDX-License-Identifier: GPL-3.0-only
"""Cross-check the subject kernel with FujiMod's offline gfx100s_af_bench runner."""
import argparse
import json
from pathlib import Path
import statistics
import subprocess
import tempfile

import features
from packer.build_payload import build_dual_slot_payload, SLOT_A_BASE
from tools.bench_subject_cnn import DETECTION, Detector, image_pairs, sample

# Addresses within the runner's scratch RAM, independent of the camera memory map.
MODEL, CTX, INPUT, ARENA, OUTPUT = (0x4000000, 0x4100000, 0x4200000, 0x4300000, 0x4400000)


def compare(runner, model, root, work, optimize):
    blob = model.read_bytes()
    host = Detector(blob)
    small, fast = features.OS_SOURCES, features.O3_SOURCES
    if optimize:
        small = tuple(name for name in small if name != "pro_subject_cnn.c")
        fast = (*fast, "pro_subject_cnn.c")
    payload = build_dual_slot_payload(
        build_dir=work, extra_defines=features.SOURCE_DEFINES,
        os_sources=small, o3_sources=fast, asm_sources=features.ASM_SOURCES,
        exported_syms=features.EXPORTED_SYMS, shared_state_syms=features.SHARED_STATE_SYMS,
        immutable_syms=features.IMMUTABLE_SYMS, aapcs_sym_order=features.AAPCS_SYM_ORDER,
        zclob_sym_order=features.ZCLOB_SYM_ORDER)
    (work / "model").write_bytes(blob)

    def call(name, args, overlays, dumps):
        entry = payload.syms_a["gfx_pro_subject_cnn_" + name]
        cmd = [runner, "--no-neon", "--entry", hex(entry)]
        for addr, path in [(SLOT_A_BASE, "gfx100s_pro_slot_a.bin"), (MODEL, "model"), *overlays]:
            cmd.extend(["--overlay", f"{addr}:{work / path}"])
        for arg in args:
            cmd.extend(["--arg", str(arg)])
        for addr, size, path in dumps:
            cmd.extend(["--dump", f"{addr}:{size}:{work / path}"])
        return json.loads(subprocess.check_output(cmd))

    # 32-bit ProSubjCnnCtx is 20 bytes. Restore the loaded state for each frame.
    call("init", [CTX], [], [(CTX, 20, "initial")])
    loaded = call("load_model", [CTX, MODEL, len(blob)], [(CTX, "initial")], [(CTX, 20, "loaded")])
    if loaded["r0"]:
        raise RuntimeError(f"ARM loader returned {loaded['r0']}")
    instructions = []
    for image, _ in image_pairs(root):
        frame = sample(image)
        (work / "frame").write_bytes(frame)
        raw = host.run(frame)
        # After NMS, buffer B still contains the full 6 x 6 x 11 INT8 output.
        head = bytes(host.arena)[36864:36864 + 396]
        result = call("detect", [CTX, INPUT, 96, 96, 96, ARENA, 55296, OUTPUT, 8],
                      [(CTX, "loaded"), (INPUT, "frame")],
                      [(OUTPUT, 8 * DETECTION.size, "boxes"), (ARENA + 36864, 396, "head")])
        if (result["r0"] * DETECTION.size != len(raw) or
                (work / "head").read_bytes() != head or
                (work / "boxes").read_bytes()[:len(raw)] != raw):
            raise RuntimeError(f"Host/ARM mismatch on {image.name}")
        instructions.append(result["avg_instructions"])
    return dict(slot_bytes=len(payload.slot_a_bytes), frames=len(instructions),
                load_instructions=loaded["avg_instructions"], minimum=min(instructions),
                mean=statistics.mean(instructions), maximum=max(instructions))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--coco128", type=Path, required=True)
    parser.add_argument("--o3", action="store_true", help="Compile just the CNN at -O3 instead of -Os")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        print(json.dumps(compare(args.runner, args.model, args.coco128, Path(tmp), args.o3), indent=2))
