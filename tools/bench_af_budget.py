# SPDX-License-Identifier: GPL-3.0-only
"""Count A32 instructions on deterministic synthetic inputs. No weights or camera required."""
import hashlib
import json
from pathlib import Path
from random import Random
import re
import struct
import subprocess
import tempfile
import zlib

from packer.build_payload import discover_toolchain, _audit_disasm_d16
from tools.bench_subject_cnn import Detector, SOURCE

BASE, IMAGE, PARAMS, ARENA, OUTPUT, CTX, SP, STOP = range(0x4000000, 0x4800000, 0x100000)
FLAGS = ["--target=armv7-none-eabi", "-mcpu=cortex-a7", "-marm", "-mfpu=vfpv4-d16",
         "-mfloat-abi=softfp", "-mno-unaligned-access", "-ffreestanding", "-fno-builtin", "-fno-stack-protector"]
EYE = Path(__file__).with_name("af_eye_kernel.c")


def compile_arm(tc, work, src, flags, entry):
    obj, elf, raw = (work / name for name in ("case.o", "case.elf", "case.bin"))
    subprocess.run([tc.clang, *FLAGS, *flags, "-c", src, "-o", obj], check=True)
    subprocess.run([tc.lld, "-flavor", "gnu", "-m", "armelf", f"-Ttext={BASE:#x}",
                    f"--entry={entry}", obj, "-o", elf], check=True)
    _audit_disasm_d16(tc, elf, entry, False)
    dis = subprocess.check_output([tc.objdump, "-d", "--mcpu=cortex-a7", elf], text=True)
    symbols = {s: int(a, 16) for a, s in re.findall(r"^([0-9a-f]+) <(\w+)>:", dis, re.M)}
    smlad = {int(a, 16) for a in re.findall(r"^\s*([0-9a-f]+):.*?\bsmlad\b", dis, re.M)}
    scalar = "-DSCALAR" in flags or "-U__ARM_FEATURE_DSP" in flags
    if bool(smlad) == scalar:
        raise ValueError("Unexpected SMLAD code generation")
    subprocess.run([tc.objcopy, "-O", "binary", "--only-section=.text",
                    "--only-section=.rodata", elf, raw], check=True)
    return raw.read_bytes(), symbols, smlad


class Trial:
    """Only the linked test image runs here. The numbers are guest instruction slots."""
    def __init__(self, code, symbols, smlad, image, params):
        import unicorn as u
        self.symbols = symbols
        self.smlad = smlad
        self.blocks = {}
        self.sha = hashlib.sha256(code).hexdigest()
        cpu = self.cpu = u.Uc(u.UC_ARCH_ARM, u.UC_MODE_ARM)
        cpu.ctl_set_cpu_model(u.arm_const.UC_CPU_ARM_CORTEX_A7)
        # Clang may use D0-D15 for copies even with integer-only arithmetic.
        cpu.reg_write(u.arm_const.UC_ARM_REG_C1_C0_2, 0xf << 20)
        cpu.reg_write(u.arm_const.UC_ARM_REG_FPEXC, 1 << 30)
        cpu.mem_map(BASE, STOP-BASE+4096)
        cpu.mem_write(BASE, code)
        cpu.mem_write(IMAGE, image)
        cpu.mem_write(PARAMS, params)
        cpu.hook_add(u.UC_HOOK_BLOCK, self.count)

    def count(self, cpu, address, size, data):
        key = address, size
        if key not in self.blocks:
            self.blocks[key] = sum(pc in self.smlad for pc in range(address, address+size, 4))
        self.dual += self.blocks[key]
        self.instructions += size // 4

    def call(self, name, *args):
        from unicorn import arm_const as arm
        cpu = self.cpu
        for i, value in enumerate(args[:4]):
            cpu.reg_write(arm.UC_ARM_REG_R0+i, value)
        if len(args) > 4:
            cpu.mem_write(SP, struct.pack(f"<{len(args)-4}I", *args[4:]))
        cpu.reg_write(arm.UC_ARM_REG_SP, SP)
        cpu.reg_write(arm.UC_ARM_REG_LR, STOP)
        self.instructions = self.dual = 0
        cpu.emu_start(self.symbols[name], STOP, timeout=30_000_000)
        if cpu.reg_read(arm.UC_ARM_REG_PC) != STOP:
            raise TimeoutError(name)
        return cpu.reg_read(arm.UC_ARM_REG_R0)


def dense_layers(width):
    # Output positions, input channels, useful outputs, tap count.
    if width:
        return [(9216, 3, width//2, 9), (2304, width//2, width, 9),
                *[(2304, width, width, 9)]*3, (2304, width, 5, 1)]
    return [(1600, 3, 12, 9), (400, 12, 20, 9), (400, 20, 24, 9), (400, 24, 24, 9),
            (100, 24, 32, 9), (100, 32, 32, 9), (100, 32, 32, 9), (100, 32, 24, 1),
            (400, 24, 24, 9), (400, 24, 2, 1)]


def dense_fixture(width):
    rng = Random(42)
    image = rng.randbytes(256*144*3 if width else 80*80*3)
    params = bytearray()
    macs = 0
    for i, (pixels, ci, co, taps) in enumerate(dense_layers(width)):
        if i == 8:
            params.extend(rng.randbytes(4096))  # Exercise the merge lookup.
        macs += pixels*ci*co*taps
        channels = 8 if co == 5 else co
        params.extend(struct.pack(f"<{channels*2}i", *([0]*channels + [1 << 26]*channels)))
        for group in range(0, channels, 4):
            for pair in range(0, ci*taps, 2):
                for lane in range(group, group+4):
                    for k in (pair, pair+1):
                        w = rng.randint(-8, 8) if k < ci*taps and lane < co else 0
                        params.extend(struct.pack("<h", w))
    return image, bytes(params), macs


def dense(tc, work, width):
    image, params, macs = dense_fixture(width)
    entry = "flight_run" if width else "eye_run"
    flags = ["-O3"] + ([f"-DFLIGHT_WIDTH={width}"] if width else [])
    rows = {}
    for variant, extra in [("scalar", ["-DSCALAR"]), ("packed", [])]:
        run = Trial(*compile_arm(tc, work, EYE, flags+extra, entry), image, params)
        run.call(entry, IMAGE, ARENA, PARAMS, OUTPUT)
        result = run.cpu.mem_read(OUTPUT, 18432 if width else 800)
        if variant == "scalar":
            expected = result
        if result != expected or len(set(result)) < 2:
            raise ValueError(f"Invalid {entry} output")
        rows[variant] = dict(instructions=run.instructions, smlad=run.dual, sha256=run.sha)
    return dict(macs=macs, **rows)


def subject_fixture(small):
    rng = Random(73)
    widths, head = ([8, 16, 32, 48, 64, 64], 5) if small else ([16, 32, 64, 96, 128, 128], 11)
    layers = [(48, 9, widths[0])]
    for side, ci, co in zip([24, 12, 6, 6, 6], widths[:-1], widths[1:]):
        layers.extend([(side, 9, ci), (side, ci, co)])
    layers.append((6, widths[-1], head))
    macs = sum(n*n*k*c for n, k, c in layers)
    weights = sum(k*c for _, k, c in layers)
    channels = sum(c for _, _, c in layers)
    blob = bytearray(64)
    blob.extend(rng.randint(-8, 8) & 255 for _ in range(weights))
    blob.extend(bytes(channels*4))
    blob.extend(struct.pack("<I", 1 << 26)*channels)
    blob.extend(bytes((channels+3) & ~3))
    struct.pack_into("<4sIIIHH4B6BbBI", blob, 0, b"GSCS" if small else b"GSC1", 1, len(blob),
                     0, 96, 96, 6, 6, 1 if small else 6, head, *widths, 24, 45, 3 if small else 0)
    struct.pack_into("<I", blob, 12, zlib.crc32(blob[16:]))
    return rng.randbytes(96*96), bytes(blob), macs


def subject(tc, work, small):
    image, blob, macs = subject_fixture(small)
    host = Detector(blob, "bird" if small else None)
    boxes = host.run(image)
    head = bytes(host.arena)[host.head_offset:host.head_offset+host.head_bytes]
    prefix = "gfx_pro_subject_cnn_"
    variants = {"scalar": ["-O3", "-U__ARM_FEATURE_DSP"], "dsp": ["-O3"]}
    if small:
        variants["packed"] = ["-O3", "-DGFX_SUBJECT_PACKED_BENCH"]
    else:
        variants["size"] = ["-Os"]
    rows = {}
    for variant, flags in variants.items():
        run = Trial(*compile_arm(tc, work, SOURCE, [*host.defines, *flags], prefix+"detect"), image, blob)
        run.call(prefix+"init", CTX)
        if run.call(prefix+"load_model", CTX, PARAMS, len(blob)):
            raise ValueError("ARM loader rejected synthetic fixture")
        count = run.call(prefix+"detect", CTX, IMAGE, 96, 96, 96, ARENA, host.arena_bytes, OUTPUT, 8)
        if (count*12 != len(boxes) or (count and run.cpu.mem_read(OUTPUT, len(boxes)) != boxes)
                or run.cpu.mem_read(ARENA+host.head_offset, len(head)) != head):
            raise ValueError(f"Host/ARM mismatch for {variant}")
        rows[variant] = dict(instructions=run.instructions, smlad=run.dual, sha256=run.sha)
    return dict(macs=macs, **rows)


def main():
    import unicorn
    tc = discover_toolchain()
    report = dict(clang=subprocess.check_output([tc.clang, "--version"], text=True).splitlines()[0],
                  unicorn=unicorn.__version__, flags=FLAGS)
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        for width in (0, 8, 16):
            report[f"motion{width}" if width else "eye"] = dense(tc, work, width)
        for small in (True, False):
            report["gscs" if small else "gsc1"] = subject(tc, work, small)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
