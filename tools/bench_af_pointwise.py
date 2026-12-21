# SPDX-License-Identifier: GPL-3.0-only
"""Estimate the 1x1 dot-product portion of an ONNX detector on XP4 using real DSP code."""
import argparse
from collections import Counter
import json
from pathlib import Path
import struct
import subprocess
import tempfile

from tools.bench_subject_cnn import SOURCE

HARNESS = r"""
#include "pro_subject_cnn.c"
#ifdef PACKED
/* Four filters interleaved per input pair. Operands are sign-extended
 * before the timed region. Inference would have to pay for activation packing. */
void profile(const uint32_t *a, const uint32_t *w, int32_t *dst, uint32_t width) {
    for (unsigned j = 0; j < 128; j += 4) {
        int x0 = 0, x1 = 0, x2 = 0, x3 = 0;
        #pragma clang loop unroll_count(4)
        for (unsigned i = 0; i < width; ++i) {
            uint32_t v = a[i];
            x0 = __builtin_arm_smlad(v, w[0], x0);
            x1 = __builtin_arm_smlad(v, w[1], x1);
            x2 = __builtin_arm_smlad(v, w[2], x2);
            x3 = __builtin_arm_smlad(v, w[3], x3);
            w += 4;
        }
        dst[j] = x0; dst[j+1] = x1; dst[j+2] = x2; dst[j+3] = x3;
    }
}
#else
/* Test 64 consecutive pairs. A fixed cost for returning is included in the count. */
void profile(const int8_t *a, const int8_t *w, int32_t *dst, uint32_t width) {
    for (unsigned j = 0; j < 128; j += 2) {
        pw_dot2_i8(a, w+j*width, w+(j+1)*width, width, dst+j, dst+j+1);
    }
}
#endif
"""


def aggregate(layers):
    pairs, packed_pairs = Counter(), Counter()
    macs = 0
    for depth, out, pixels in layers:
        macs += pixels*depth*out
        pairs[depth] += pixels*((out+1)//2)
        packed_pairs[depth] += pixels*((out+3)//4)*2
    if not pairs:
        raise ValueError("No pointwise layers")
    return pairs, packed_pairs, macs


def student_shapes(mode):
    # Aggregate spatial positions from the static 128 graphs by (input, output).
    head = {"bird": 33, "animal": 41, "vehicle": 36}[mode]
    return aggregate([(24, 58, 1280), (58, 58, 1792), (96, head, 340), (96, 48, 400),
                      (96, 96, 768), (116, 96, 256), (116, 116, 1280), (192, 48, 400),
                      (192, 96, 400), (232, 96, 64), (232, 232, 192), (464, 96, 16)])


def pointwise_shapes(model):
    """Count logical MACs separately from filters padded to pairs and groups of four."""
    import onnx
    graph = onnx.shape_inference.infer_shapes(model).graph
    dims = {v.name: tuple(d.dim_value for d in v.type.tensor_type.shape.dim)
            for v in list(graph.value_info) + list(graph.output)}
    weights = {v.name: tuple(v.dims) for v in graph.initializer}
    layers = []
    for node in graph.node:
        if node.op_type != "Conv":
            continue
        out, depth, h, w = weights[node.input[1]]
        if (h, w) != (1, 1):
            continue
        batch, channels, rows, cols = dims[node.output[0]]
        group = next((attr.i for attr in node.attribute if attr.name == "group"), 1)
        if (group != 1 or batch != 1 or out != channels or out <= 0 or
                min(rows, cols, depth) <= 0 or depth > 4096):
            raise ValueError("Unsupported pointwise layer")
        layers.append((depth, out, rows*cols))
    return aggregate(layers)


def build(work, packed=False):
    from packer.build_payload import discover_toolchain, _audit_disasm_d16
    tc = discover_toolchain()
    src, obj, elf = (work / name for name in ("profile.c", "profile.o", "profile.elf"))
    src.write_text(("#define PACKED\n" if packed else "") + HARNESS)
    subprocess.run([tc.clang, "--target=armv7-none-eabi", "-mcpu=cortex-a7",
                    "-mfpu=vfpv4-d16", "-mfloat-abi=softfp", "-marm", "-O3",
                    "-ffunction-sections", "-ffreestanding", "-fno-stack-protector",
                    "-fno-builtin", "-I", SOURCE.parent, "-c", src, "-o", obj], check=True)
    subprocess.run([tc.lld, "-flavor", "gnu", "-m", "armelf", "-Ttext=0x4000000",
                    "--gc-sections", "--entry=profile", obj, "-o", elf], check=True)
    _audit_disasm_d16(tc, elf, "profile", False)
    subprocess.run([tc.objcopy, "--only-section=.text", "-O", "binary", elf,
                    work / "profile.bin"], check=True)


def measure(work, runner, depth, stride, packed=False):
    import numpy as np
    rng = np.random.default_rng(89+depth)
    values = rng.integers(-127, 128, (129, depth), dtype=np.int8)
    data = np.zeros((129, stride), dtype=np.int8)
    data[:, :depth] = values
    if packed:
        if not 0 < depth <= 4096 or stride % 2:
            raise ValueError("Unsupported packed depth")
        activations = data[0].astype("<i2")
        weights = data[1:].astype("<i2").reshape(32, 4, -1, 2).transpose(0, 2, 1, 3)
        (work / "inputs").write_bytes(activations.tobytes() + weights.tobytes())
        offset, width = 2*stride, stride//2
    else:
        (work / "inputs").write_bytes(data.tobytes())
        offset, width = stride, stride
    if runner:
        command = [runner, "--no-neon", "--entry", "0x4000000",
                   "--overlay", f"0x4000000:{work}/profile.bin",
                   "--overlay", f"0x4100000:{work}/inputs",
                   "--arg", "0x4100000", "--arg", hex(0x4100000+offset),
                   "--arg", "0x4200000", "--arg", str(width),
                   "--dump", f"0x4200000:512:{work}/out"]
        instructions = json.loads(subprocess.check_output(command))["avg_instructions"]
        raw = (work / "out").read_bytes()
    else:
        from tools.bench_af_budget import Trial, BASE, IMAGE, OUTPUT
        cpu = Trial((work / "profile.bin").read_bytes(), {"profile": BASE}, set(),
                    (work / "inputs").read_bytes(), b"")
        cpu.call("profile", IMAGE, IMAGE+offset, OUTPUT, width)
        instructions = cpu.instructions
        raw = cpu.cpu.mem_read(OUTPUT, 512)
    dots = struct.unpack("<128i", raw)
    if not np.array_equal(dots, values[1:].astype("i4") @ values[0].astype("i4")):
        raise RuntimeError(f"ARM dot product mismatch at {depth}/{stride}")
    return instructions/64


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", type=Path, help="FujiMod runner (default uses Unicorn)")
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--model", type=Path)
    src.add_argument("--student128", choices=("bird", "animal", "vehicle"))
    args = parser.parse_args()
    if args.model:
        import onnx
        pairs, packed_pairs, macs = pointwise_shapes(onnx.load(args.model))
    else:
        pairs, packed_pairs, macs = student_shapes(args.student128)
    rows = []
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        build(work)
        for depth, count in sorted(pairs.items()):
            padded = (depth+3) & ~3
            plain = measure(work, args.runner, depth, depth)
            aligned = plain if padded == depth else measure(work, args.runner, depth, padded)
            rows.append(dict(depth=depth, pairs=count, packed_pairs=packed_pairs[depth],
                             plain=plain, padded=aligned))
        build(work, packed=True)
        for row in rows:
            depth = row["depth"]
            row["packed"] = measure(work, args.runner, depth, (depth+7) & ~7, packed=True)
    print(json.dumps(dict(rows=rows, macs=macs,
                          estimates={k: round(sum(r[k]*r["packed_pairs" if k == "packed" else "pairs"] for r in rows))
                                     for k in ("plain", "padded", "packed")}), indent=2))


if __name__ == "__main__":
    main()
