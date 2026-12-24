"""Replay the live Ultra HDR JPEG path with a real RAF and JPEG pair, offline."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))


def lens_table(raf):
    """Rebuild the 31 live words from the nine the RAF keeps (every third knot)."""
    with open(raf, "rb") as f:
        f.seek(0x64)
        f.seek(struct.unpack(">I", f.read(4))[0])
        tiff = f.read(4096)
    for i in range(struct.unpack_from("<H", tiff, 26)[0]):
        tag, _, count, at = struct.unpack_from("<HHII", tiff, 28+12*i)
        if tag == 0xF00B:
            num = [struct.unpack_from("<i", tiff, at+8*k)[0] for k in range(count)]
            knots = [0]+[n/65536/100 for n in num[10:19]]
            out = []
            for k in range(31):
                a, f = divmod(k, 3)
                a = min(a, 9)
                b = min(a+1, 9)
                out.append(round(65536*(1+knots[a]+(knots[b]-knots[a])*f/3)))
            return out
    raise SystemExit("RAF has no lens table")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("ram", type=Path)
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--include", type=Path, required=True)
    p.add_argument("--lib", type=Path, required=True)
    p.add_argument("--raf", type=Path, required=True)
    p.add_argument("--jpeg", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True, help="Folder for the two replayed files")
    p.add_argument("--quick", action="store_true", help="Only the normal case")
    p.add_argument("--low", action="store_true", help="Only the cases in low memory")
    a = p.parse_args()
    import rawpy
    import features
    from packer.build_payload import read_elf_syms
    from packer.hyb2_sd_pack import _arm_branch
    if hashlib.sha256(a.ram.read_bytes()).hexdigest() != (
            "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"):
        p.error("Unexpected RAM fingerprint")
    ram = a.ram.read_bytes()
    includes = []
    for key, hook_name in (("HOOK_RAW", "uhdr_raw_release"), ("HOOK_SAVE", "uhdr_save")):
        h = next(h for h in features.HOOK_SPECS if h.name == hook_name)
        assert struct.unpack_from("<I", ram, h.addr)[0] == h.exp_orig and h.is_bl
        includes.append(f"-D{key}={_arm_branch(h.addr, features.TRAMP_ADDR+8*features.AAPCS_SYM_ORDER.index(h.target), True):#x}")
        if key == "HOOK_RAW":
            includes.append(f"-DTRAMP_RAW={features.AAPCS_SYM_ORDER.index(h.target)}")
    syms = [read_elf_syms(a.build/f"gfx100s_pro_slot_{s}.elf") for s in "ab"]
    state = syms[0]["g_pro_menu_state"]
    assert syms[1]["g_pro_menu_state"] == state
    a.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        probe = tmp/"probe.c"
        probe.write_text('#include <stddef.h>\n#include <stdio.h>\n#include "pro_native_menus.h"\n'
                         'int main(void){printf("%zu",offsetof(ProNativeMenuState,values)+'
                         'PRO_MENU_PRO_JPEG_HDR*sizeof(((ProNativeMenuState*)0)->values[0]));}')
        subprocess.run(["clang", "-I", HERE.parent/"payload/src", probe, "-o", tmp/"probe"], check=True)
        menu = state+int(subprocess.run([tmp/"probe"], check=True, capture_output=True, text=True).stdout)
        with rawpy.imread(str(a.raf)) as r:
            rows = r.raw_image[1:8750]
            assert rows.shape == (8749, 11808)
            (tmp/"raw.bin").write_bytes(rows.tobytes())
            black = [round(v) for v in r.black_level_per_channel]
        # Flags as recorded after eight real shots, plus the lens and black tables.
        fields = [(0x2c, 4, 1), (0x30, 4, 0), (0x34, 4, 4), (0x8cc, 1, 0x23), (0x8ce, 1, 0x1e), (0x906, 1, 2), (0x959, 1, 1),
                  (0xc87, 1, 1), (0xe8c, 4, 1), (0xe90, 1, 1), (0x3fd4, 4, 0x2a6b0000), (0x53f4, 4, 1),
                  (0x5424, 1, 1), (0x5e6a, 1, 5), (0xd45, 1, 1), (0x4172, 1, 1), (0x8da, 1, 0), (0x8e1, 1, 2), (0xd46, 1, 0)]
        fields += [(0xed0+4*i, 4, v << 9) for i, v in enumerate(black)]
        fields += [(0x3814+4*i, 4, v) for i, v in enumerate(lens_table(a.raf))]
        stem = b"B:\\DCIM\\103_FUJI\\DSCF0001".ljust(48, b"\0")
        fields += [(0x5141+i, 1, b) for i, b in enumerate(stem)]
        (tmp/"fields.bin").write_bytes(b"".join(struct.pack("<3I", *f) for f in fields))
        subprocess.run(["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", *includes, "-I", a.include, "-I", HERE.parent/"payload/src",
                        HERE/"replay_uhdr_live.c", a.lib, "-o", tmp/"replay"], check=True)
        out = [a.out/f"{a.jpeg.stem}-slot-{s}.JPG" for s in "ab"]
        subprocess.run([tmp/"replay", a.ram, a.build/"gfx100s_pro_trampolines.bin", a.build/"gfx100s_pro_dispatch_ab.bin",
                        a.build/"gfx100s_pro_slot_a.bin", a.build/"gfx100s_pro_slot_b.bin", hex(menu),
                        tmp/"fields.bin", tmp/"raw.bin", a.jpeg, *out, str(2 if a.low else int(a.quick)), *(hex(s.get("g_pro_uhdr_log", 0)) for s in syms)], check=True)
        assert out[0].read_bytes() == out[1].read_bytes()


if __name__ == "__main__":
    main()
