"""Run temporary or prebuilt ARM payload slots under Unicorn 2.
From the repository root, run PYTHONPATH=. python3 tests/emulate_wiring.py --help.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path
import subprocess
import sys
import tempfile

import features
import verify
from kit_table import rows_flag
from packer.build_payload import build_dual_slot_payload, read_elf_syms
from packer.menu_builder import Elf32Image, MENU_ARENA_BASE, MENU_ARENA_LIMIT


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", nargs="?", type=Path,
                        help="Existing linked slots. Omit for a temporary build with offline processing tests.")
    parser.add_argument("--include", type=Path, help="Directory containing unicorn/unicorn.h")
    parser.add_argument("--lib", type=Path, help="Path to libunicorn, defaults to -lunicorn")
    parser.add_argument("--full-frame", action="store_true",
                        help="Run additional 102 MP RAW dispatcher tests (about 600 MiB guest memory)")
    parser.add_argument("--stock-ram", type=Path, help="Check stock 2.13 film tables, ISP and JPEG writer too")
    parser.add_argument("--hdr-pair", type=Path, nargs=3, metavar=("RAF", "JPEG", "FIT"),
                        help="Replay a verified local Bayer pair through the linked ARM save entry")
    parser.add_argument("--hdr-white", type=int, help="Explicit reference in black-subtracted green units")
    parser.add_argument("--suite", choices=("all", "core", "focus", "system"), default="all",
                        help="Run core cases plus any selected extended payload cases")
    args = parser.parse_args()
    if (args.hdr_pair or args.hdr_white is not None) and not (
            args.stock_ram and args.hdr_pair and 0 < (args.hdr_white or 0) < 65536):
        parser.error("Bayer replay requires --stock-ram, --hdr-pair RAF JPEG FIT and --hdr-white 1..65535")
    here = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        if not args.build:
            from test_heif_mux import FIXTURES
            samples = work / "heif_samples.c"
            samples.write_text("".join(
                f"const unsigned char {name}_{label}[] = {{{','.join(map(str, blob))}}};\n"
                f"const unsigned {name}_{label}_len = {len(blob)};\n"
                for name, (_, config, item) in FIXTURES.items()
                for label, blob in (("cfg", config), ("item", item))
            ))
            args.build = work / "arm"
            payload = build_dual_slot_payload(
                build_dir=args.build,
                os_sources=(*features.OS_SOURCES, "pro_extended_iq.c", str(samples),
                            str(here / "arm_processing.c")),
                o3_sources=features.O3_SOURCES,
                asm_sources=features.ASM_SOURCES,
                exported_syms=(*features.EXPORTED_SYMS, "test_arm_processing", "test_arm_hdr_grid"),
                shared_state_syms=features.SHARED_STATE_SYMS,
                immutable_syms=features.IMMUTABLE_SYMS,
                aapcs_sym_order=features.AAPCS_SYM_ORDER,
                zclob_sym_order=features.ZCLOB_SYM_ORDER,
                menu_source_syms=features.MENU_SOURCE_SYMS,
                extra_defines=features.SOURCE_DEFINES,
            )
            print(f"Offline ARM build: {payload.audited_a}/{payload.audited_b} audited symbols", flush=True)
        card = args.build.parent
        if (card / "ffboot.bin").exists():
            check_package(card, args.build)
        run_test(args, here, work / "arm_wiring")
        if args.stock_ram:
            run_stock(args, here, work / "isp")


def check_package(card, build):
    errors, _ = verify.verify_card_dir(card)
    if errors:
        raise ValueError(errors)
    data = (card / "ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
    for slot, image in zip("ab", verify.hyb2_slots(data)):
        if not image or image != (build / f"gfx100s_pro_slot_{slot}.bin").read_bytes():
            raise ValueError(f"Packaged slot {slot} differs from emulator input")
    print("L75 packaged slot bytes A and B verified", flush=True)
    manifest = json.loads((card / "manifest.json").read_text())
    trace = manifest.get("usb_trace")
    hook = any(w["name"] == "usb_device_event" for w in manifest["words"])
    if manifest.get("test_twin") and not hook:
        trace = None                      # a twin only reserves the trace, see patch.py
    elif hook != bool(trace):
        raise ValueError("USB event hook and trace manifest disagree")
    if trace:
        for slot in "ab":
            syms = read_elf_syms(build / f"gfx100s_pro_slot_{slot}.elf")
            if trace != {"address": hex(syms["g_pro_usb_trace"]), "size": 256}:
                raise ValueError(f"USB trace differs from slot {slot}")
        header = struct.unpack_from("<20I", data)
        for i in range(header[5]):
            base, size, off = struct.unpack_from("<3I", data, header[17] + i * 12)
            if base == MENU_ARENA_BASE:
                arena = data[off:off+size]
                child = syms["g_child_tables"] + 48 * 32
                rows = struct.pack("<4I", 0x20, child, 0x21, child+32)
                if not all(s in arena for s in (rows, b"USB-C DIAGNOSTICS", b"ARM TEST", b"HOLD LOG")):
                    raise ValueError("Missing USB diagnostics or USB Burst menu")
                break
        else:
            raise ValueError("Missing diagnostic menu arena")


def shared_cube(build, addresses):
    """Load exactly the bytes copied by HYB2, cross-checking both slot ELFs."""
    if not any(MENU_ARENA_BASE <= va < MENU_ARENA_LIMIT for va in addresses):
        return None
    va, other = addresses
    size = 32768
    if va != other or va % 64 or va + size > MENU_ARENA_LIMIT:
        raise ValueError("Shared USER .CUBE address mismatch")
    nodes = None
    package = build.parent / "ffboot.bin"
    if package.exists():
        data = package.read_bytes()[verify.HYB2_OFFSET:]
        header = struct.unpack_from("<20I", data)
        for i in range(header[5]):
            base, region_size, off = struct.unpack_from("<3I", data, header[17] + i * 12)
            if base == MENU_ARENA_BASE and va + size <= base + region_size:
                start = off + va - base
                nodes = data[start:start + size]
                break
        if nodes is None:
            raise ValueError("Packaged USER .CUBE missing from menu arena")
    for slot in "ab":
        elf = Elf32Image(build / f"gfx100s_pro_slot_{slot}.elf")
        image = elf.read_va(va, size)
        if (elf.sym_sizes["g_pro_user_cube"] != size or len(image) != size or
                (nodes is not None and nodes != image)):
            raise ValueError(f"Shared USER .CUBE differs from slot {slot}")
        if nodes is None:  # Standalone linked build without a card package.
            nodes = image
    return nodes


def run_stock(args, here, exe):
    from check_movie_films import check_movie_films
    ram = args.stock_ram.read_bytes()
    if hashlib.sha256(ram).hexdigest() != (
        "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ):
        raise ValueError("Unexpected stock RAM fingerprint. See docs/ISP.md")
    includes = ["-I", args.include] if args.include else []
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", *includes, here / "arm_stock_isp.c",
                    args.lib or "-lunicorn", "-lm", "-o", exe], check=True)
    targets = {h.name: h.target for h in features.HOOK_SPECS}
    table = [targets[name] for name in ("hwlut_film_sim_route", "hwlut_get_count",
                                        "hwlut_get_ptr", "hwlut_enable")]
    writer_adapter = True
    for slot in "ab":
        path = args.build / f"gfx100s_pro_slot_{slot}"
        # Older prebuilt slots still carry the option text themselves.
        source = args.build / "gfx100s_pro_menu_source.elf"
        check_movie_films(ram, source if source.exists() else path.with_suffix(".elf"))
        symbols = read_elf_syms(path.with_suffix(".elf"))
        writer_adapter &= "gfx_pro_uhdr_save_job" in symbols
        names = ("g_pro_user_cube_present", "g_pro_user_cube", "gfx_pro_hook_menu_commit")
        guard = targets["pdaf_row_guard"]
        # Older prebuilt camera slots predate the row guard.
        pdaf = [hex(features.ZCLOB_AB_TRAMP_VA + 32 * features.ZCLOB_SYM_ORDER.index(guard))] if guard in symbols else []
        subprocess.run([exe, args.stock_ram, path.with_suffix(".bin"),
                        *(hex(symbols[name]) for name in names),
                        *(hex(features.TRAMP_ADDR + 8*features.AAPCS_SYM_ORDER.index(name)) for name in table),
                        args.build / "gfx100s_pro_trampolines.bin",
                        args.build / "gfx100s_pro_dispatch_ab.bin", *pdaf], check=True)
    subprocess.run([sys.executable, here / "trace_jpeg_writer.py", args.stock_ram,
                    *(["--build", args.build] if writer_adapter else []),
                    *(["--hdr-pair", *args.hdr_pair, "--hdr-white", str(args.hdr_white)] if args.hdr_pair else []),
                    *(["--include", args.include] if args.include else []),
                    *(["--lib", args.lib] if args.lib else [])], check=True)


def run_test(args, here, exe):
    defines = ["-DFULL_FRAME"] if args.full_frame else []
    cube_addresses = []
    extra = {"gfx_pro_hil_service_with_ops", "pro_log_build_hw_3dlut_12b"}
    for suite in ("focus", "system"):
        if args.suite in ("all", suite):
            defines.append(f"-DTEST_{suite.upper()}")
            extra.update((here / f"{suite}_symbols.txt").read_text().split())
    for slot in "ab":
        symbols = read_elf_syms(args.build / f"gfx100s_pro_slot_{slot}.elf")
        cube_addresses.append(symbols["g_pro_user_cube"])
        if "gfx_pro_tramp_usb_event" in symbols:
            extra.update(("gfx_pro_tramp_usb_event", "g_pro_usb_trace", "gfx_pro_osd_draw_live_abgr"))
        if "s_due" in symbols:                          # the loader itself. gfx_pro_card_receive is in every kit
            defines.append(f"-DTEST_SD_{slot}")
        for name in sorted(extra):
            defines.append(f"-D{name}_{slot}={symbols[name]:#x}")
        if "pro_bank_rest" in symbols:
            defines.append(f"-Dpro_bank_rest_{slot}={symbols['pro_bank_rest']:#x}")
        if "pro_iq_render_rgb8" in symbols:
            defines.append(f"-Dpro_iq_render_rgb8_{slot}={symbols['pro_iq_render_rgb8']:#x}")
        if "test_arm_processing" in symbols:
            defines.append(f"-Dtest_arm_processing_{slot}={symbols['test_arm_processing']:#x}")
        if "test_arm_hdr_grid" in symbols:
            defines.append(f"-Dtest_arm_hdr_grid_{slot}={symbols['test_arm_hdr_grid']:#x}")
        for name in ("gfx_pro_hook_menu_commit", "gfx_pro_hook_menu_get", "g_pro_menu_state",
                     "gfx_pro_hook_menu_gate", "gfx_pro_tramp_menu_commit",
                     "gfx_pro_native_menus_get_film_sim_pro", "gfx_pro_native_menus_get_val",
                     "gfx_pro_hwlut_live_film_sim_to_lut", "gfx_pro_hwlut_live_get_ptr",
                     "gfx_pro_mov_row_lookup_hook", "gfx_pro_imx461_mode_set_hook",
                     "gfx_pro_lnd_dgo_set_ops", "gfx_pro_hook_recbf_compress_raw",
                     "gfx_pro_lnd_dgo_arm_live_nd", "gfx_pro_lnd_dgo_arm_sw_dgo",
                     "gfx_pro_lnd_dgo_arm_live_gnd", "gfx_pro_lnd_dgo_disarm",
                     "gfx_pro_hook_menu_pred", "gfx_pro_psms_settle_eep_hook",
                     "gfx_pro_tramp_mtp_dcfg_init", "pro_dgo_fuse_bayer16", "pro_dgo_shadow_weight",
                     "g_pro_lnd_dgo_state", "g_pro_user_cube_present", "g_pro_user_cube",
                     "g_pro_user_flog_size", "g_pro_user_flog",
                     "gfx_pro_clip_tags_encoder", "gfx_pro_clip_tags_header"):
            defines.append(f"-D{name}_{slot}={symbols[name]:#x}")
    kit = args.build.parent / "manifest.json"
    groups = json.loads(kit.read_text())["features"] if kit.exists() else ()
    defines += [flag for group, flag in (("held_frames", "-DHELD_FRAMES"), ("multiframe", "-DLIVE_GND"), ("mjpeg", "-DMJPEG_ROW"), ("movie_raw", "-DRAW_ROWS"),
                                       ("series", "-DSERIES"), ("series_nd", "-DSERIES_ND"), ("series_trails", "-DSERIES_TRAILS"), ("series_hdr", "-DSERIES_HDR"), ("series_focus", "-DSERIES_FOCUS")) if group in groups]
    defines.append(rows_flag(args.build.parent))
    includes = ["-I", args.build, *(["-I", args.include] if args.include else [])]
    subprocess.run(["clang", "-std=c11", *includes, *defines, here / "arm_wiring.c",
                    args.lib or "-lunicorn", "-lm", "-o", exe], check=True)
    command = [exe]
    nodes = shared_cube(args.build, cube_addresses)
    if nodes is not None:
        path = exe.parent / "user_cube.bin"
        path.write_bytes(nodes)
        command.append(path)
    subprocess.run(command, cwd=args.build, check=True)


if __name__ == "__main__":
    main()
