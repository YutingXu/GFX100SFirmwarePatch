# SPDX-License-Identifier: GPL-2.0-only
"""Offline Cortex-A7 prototype tests. Run with PYTHONPATH=. python3 tests/research_arm.py --help."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from packer.build_payload import discover_toolchain, read_elf_syms

HERE = Path(__file__).resolve().parent
GROUPS = {
    "PIXEL": [9, 10],
    "BRACKET": [13],
    "STACK": [14],
    "COLOR": [23, 27, 28],
    "CINEMA": [24, 30],
    "LCD": [26],
    "FORMAT": [31],
    "EVF": [],
    "FN": [68, 74],
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("src", type=Path, help="Directory containing the external research C sources")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn")
    args = parser.parse_args()
    tool = discover_toolchain()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        objects = []
        for group in GROUPS:
            obj = root / (group + ".o")
            subprocess.run([tool.clang, "--target=arm-none-eabi", "-mcpu=cortex-a7", "-marm", "-mno-unaligned-access", "-fno-inline-functions",
                            "-mfpu=vfpv4-d16", "-mfloat-abi=softfp", "-O2", "-ffreestanding",
                            "-ffunction-sections", "-fdata-sections", "-I", args.src, "-DCASE_" + group,
                            "-c", HERE / "research_cases.c", "-o", obj], check=True)
            objects.append(obj)
        elf, binary = root / "guest.elf", root / "guest.bin"
        cases = sorted(n for group in GROUPS.values() for n in group)
        entries = [f"test_{n}" for n in cases]
        subprocess.run([tool.lld, "-flavor", "gnu", "-Ttext=0x100000", "--gc-sections",
                        "-e", entries[0], *["--undefined=" + name for name in entries],
                        *objects, "-o", elf], check=True)
        subprocess.run([tool.objcopy, "-O", "binary", elf, binary], check=True)
        symbols = read_elf_syms(elf)
        runner = root / "runner"
        includes = ["-I", args.include] if args.include else []
        subprocess.run(["clang", "-Wall", "-Wextra", *includes, HERE / "research_runner.c",
                        args.lib or "-lunicorn", "-lm", "-o", runner], check=True)
        subprocess.run([runner, binary, *(f"{n}={symbols[name]:x}" for n, name in zip(cases, entries))],
                       check=True)


if __name__ == "__main__":
    main()
