"""Run the optional offline GFX100S 2.13 JPEG writer trace under Unicorn 2."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ram", type=Path, help="Raw GFX100S 2.13 ARM RAM image based at zero")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--build", type=Path, help="Also replay both linked ARM writer adapters")
    parser.add_argument("--handoff", action="store_true",
                        help="Require the upstream gain producer and four-argument JPEG writer")
    parser.add_argument("--hdr-job", type=Path,
                        help="Replay saved post-capture job flags in a separate stock fallback test")
    parser.add_argument("--jpeg", type=Path, help="Optional stock JPEG to replay with a synthetic map")
    sources = parser.add_mutually_exclusive_group()
    sources.add_argument("--hdr-pair", type=Path, nargs=3, metavar=("RAF", "JPEG", "FIT"),
                         help="Run the ARM Bayer provider with a registered local capture")
    sources.add_argument("--hdr-card", type=Path, nargs=3, metavar=("RAF", "JPEG", "RECEIPTS"),
                         help="Register a saved pair from the card exporter and verify each USB chunk")
    parser.add_argument("--hdr-white", type=int, help="Explicit reference in black-subtracted green units")
    parser.add_argument("--expect-hdr", type=Path, help="Compare the actual ARM submissions with an existing desktop export")
    args = parser.parse_args()
    if args.jpeg and not args.build:
        parser.error("--jpeg requires --build")
    if args.handoff and (not args.build or args.jpeg):
        parser.error("--handoff requires --build with a paired or synthetic Bayer source")
    if args.hdr_job and not args.handoff:
        parser.error("--hdr-job requires --handoff")
    has_pair = bool(args.hdr_pair or args.hdr_card)
    if args.expect_hdr and (not has_pair or not args.expect_hdr.is_file()):
        parser.error("--expect-hdr requires --hdr-pair or --hdr-card and a local reference file")
    if (has_pair or args.hdr_white is not None) and not (
            args.build and not args.jpeg and has_pair and 0 < (args.hdr_white or 0) < 65536):
        parser.error("Use --build, one HDR pair and --hdr-white 1..65535 without --jpeg")
    if hashlib.sha256(args.ram.read_bytes()).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        parser.error("Unexpected RAM fingerprint. See docs/JPEG_WRITER.md")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "trace_jpeg_writer"
        includes = ["-I", args.include] if args.include else []
        if args.hdr_job:
            from hdr_job_receipt import receipt
            job = receipt(args.hdr_job)
            if not job["complete"]:
                parser.error("Incomplete diagnostic fields in saved job")
            includes.append("-DHDR_RECEIPT=" + ",".join(
                f"{{{off:#x},{val}}}" for off, val in job["flags"]))
            print("Verified post-save route", job["sequence"], "JPEG bytes", job["jpeg_bytes"],
                  "RAW strip bytes", job["strip_bytes"], flush=True)
        src = Path(__file__).resolve().parents[1] / "payload/src"
        command = [exe, args.ram]
        if args.build:
            sys.path.insert(0, str(src.parents[1]))
            from packer.build_payload import read_elf_syms
            from packer.hyb2_sd_pack import _arm_branch
            import features
            hooks = {h.name: h for h in features.HOOK_SPECS}
            for name, key, address, word, order, base, size, link in (
                    ("jpeg_rc_param_get", "PROFILE_BRANCH", 0x0229CF8C, 0xEB02146D,
                     features.AAPCS_SYM_ORDER, features.TRAMP_ADDR, 8, True),
                    ("jpeg_hard_cap", "CAP_BRANCH", 0x0233C7DC, 0xE1A03083,
                     features.ZCLOB_SYM_ORDER, features.ZCLOB_AB_TRAMP_VA, 32, False)):
                hook = hooks[name]
                if (hook.addr, hook.exp_orig, hook.is_bl) != (address, word, link):
                    parser.error(f"Unexpected JPEG hook {name}")
                target = base + size * order.index(hook.target)
                includes.append(f"-D{key}={_arm_branch(address, target, link):#x}")
            shared = {}
            entry = ("gfx_pro_tramp_uhdr_save", "gfx_pro_uhdr_save_job")
            handoff = ("gfx_pro_uhdr_produce", "gfx_pro_uhdr_writer_offer",
                       "gfx_pro_uhdr_writer_cancel", "gfx_pro_uhdr_writer_acquire")
            producers = {}
            command += [args.build / "gfx100s_pro_trampolines.bin",
                        args.build / "gfx100s_pro_dispatch_ab.bin",
                        *(str(features.AAPCS_SYM_ORDER.index(name)) for name in entry)]
            for slot, base in (("a", features.SLOT_A_BASE), ("b", features.SLOT_B_BASE)):
                path = args.build / f"gfx100s_pro_slot_{slot}"
                symbols = read_elf_syms(path.with_suffix(".elf"))
                for name in ("g_pro_menu_state", "g_fmt_telem", "g_fmt_jpeg_cow", "g_fmt_manual_cfg"):
                    if shared.setdefault(name, symbols[name]) != symbols[name]:
                        parser.error(f"Slot {slot} moved {name}")
                for name in (*entry, "gfx_pro_uhdr_bayer_grid", "gfx_pro_uhdr_prepare", "gfx_pro_uhdr_finish"):
                    if name not in symbols:
                        parser.error(f"Slot {slot} does not contain {name}. Rebuild with the HDR save entry.")
                if all(name in symbols for name in handoff):
                    addresses = [symbols[name] for name in handoff]
                    spans = [(base, path.with_suffix(".bin"))]
                    room = args.build / f"gfx100s_pro_room_{slot}.bin"
                    if room.exists():
                        spans.append((features.ROOM_A_BASE if slot == "a" else features.ROOM_B_BASE, room))
                    if not all(any(at <= addr < at+f.stat().st_size for at, f in spans) and
                               not addr % 4 for addr in addresses):
                        parser.error(f"Invalid slot {slot} handoff entry")
                    producers[slot] = ",".join(hex(addr) for addr in addresses)
                command += [path.with_suffix(".bin"), hex(base), *(hex(symbols[name]) for name in entry)]
            if args.handoff and len(producers) != 2:
                parser.error("Both slots need the upstream HDR producer and writer handoff")
            if len(producers) == 2:
                target = features.TRAMP_ADDR + 8 * features.AAPCS_SYM_ORDER.index(entry[0])
                includes.extend((f"-DHDR_A={producers['a']}", f"-DHDR_B={producers['b']}",
                                 f"-DHDR_CALL={_arm_branch(0x022FA6F4, target, True):#x}"))
                if args.handoff:
                    includes.append("-DHDR_PAIR_HANDOFF=1")
            includes += [f"-DADDR_{key}={value:#x}" for key, value in shared.items()]
            if args.jpeg:
                command.append(args.jpeg)
            if args.hdr_card:
                from hdr_card_pair import prepare
                args.hdr_pair = prepare(Path(tmp) / "pair", *args.hdr_card)
            if args.hdr_pair:
                from hdr_bayer_pair import verify_gain, write_fixture
                fixture = Path(tmp) / "bayer.bin"
                gain = Path(tmp) / "gain.bin"
                reference = write_fixture(fixture, *args.hdr_pair, args.hdr_white)
                command += [args.hdr_pair[1], fixture, gain]
                if args.expect_hdr:
                    command.append(args.expect_hdr)
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", *includes,
                        "-I", src, Path(__file__).with_suffix(".c"),
                        src / "pro_still_export.c", src / "pro_hdr_heif_neon.c",
                        args.lib or "-lunicorn",
                        "-lm", "-o", exe], check=True)
        subprocess.run(command, check=True)
        if args.hdr_pair:
            verify_gain(gain, reference, args.hdr_white)


if __name__ == "__main__":
    main()
