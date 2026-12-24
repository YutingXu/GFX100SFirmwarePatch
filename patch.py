#!/usr/bin/env python3
"""Standalone RAM-only Hybrid NOR (HYB2) firmware patcher for GFX100S v2.13.

SPDX-License-Identifier: GPL-2.0-only

Pure Python 3.10+ standard library CLI driving ``packer/``:
  1. Verifies and unpacks the user's official ``FWUP0026.DAT`` in memory.
  2. Verifies all 7 IMX461 sensor slots in the unpacked RAM image.
  3. Compiles and audits both Dual-Slot A/B payloads strictly for VFPv4-D16
     (0 NEON, 0 D16..D31, 0 *UND*, 0 64-bit EABI division helpers).
  4. Builds the 51-table native menu arena (pure Python, 0 Slot A/B pointers).
  5. Encodes feature-selected RAM hook words with stock-opcode validation.
  6. Enforces zero overlap with identity checks, BKUP NVRAM, staging, NOR/MMIO.
  7. Packs compact ``ffinit.bin`` + ``ffboot.bin`` (``HYB2``) plus manifests.
"""

from __future__ import annotations

import sys

if sys.version_info < (3, 10):
    sys.exit("This needs Python 3.10 or newer. You have %d.%d." % sys.version_info[:2])

import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile
from typing import Dict, List

import features as feat
from packer import loader_files
from packer.build_payload import (
    DEFAULT_PAYLOAD_SRC_DIR,
    DISPATCH_AB_ADDR,
    DISPATCH_A_ADDR,
    DISPATCH_B_ADDR,
    FSIM_LUT_ADDR,
    ICON_DESCS_ADDR,
    IMMUTABLE_ADDR,
    MENU_ARENA_ADDR,
    SHARED_STATE_ADDR,
    SLOT_A_BASE,
    SLOT_B_BASE,
    STAGING_BASE_ADDR,
    TRAMP_ADDR,
    ACTIVE_TBL_PTR_VA,
    AB_HEADER_ADDR,
    build_dual_slot_payload,
)
from packer.font_widths import font_width_flags, letter_widths
from packer.ui_rules import check as check_ui
from packer.shutter_index import shutter_index_flags
from packer.dat_unpack import load_ram_from_dat, read_and_verify_dat
from packer import memory_areas, space
from packer.hyb2_sd_pack import BOOT_FILE_MAX, ModOverlay, OverlayRegion, PatchWord, pack_hybrid_nor_sd_card
from packer.menu_builder import build_menu_arena, check_menu_wiring, verify_imx461_slots
from packer.look_guard import check as check_looks
from packer.look_copies import check as check_look_copies
from packer.memory_guard import check_busy_memory
from packer.movie_buffers import fhd_buffer_words
from packer.movie_guard import check_movie_limits


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _enc_arm_branch(src: int, dst: int, *, link: bool = False) -> int:
    delta = (dst - (src + 8)) >> 2
    if not (-(1 << 23) <= delta < (1 << 23)):
        raise ValueError(f"ARM branch out of +/-32 MiB range: 0x{src:08x} -> 0x{dst:08x}")
    op = 0xEB00_0000 if link else 0xEA00_0000
    return op | (delta & 0x00FF_FFFF)


def _encode_hooks(
    ram: bytes,
    tramp_va: Dict[str, int],
    enabled_features: List[str],
    *,
    debug_gate: bool,
    debug_gate_va: int,
    eye_retry: bool = False,
    eye_window: int = 40,
    usb_diagnostics: bool = False,
    feature_tests: bool = False,
    af_observe: bool = False,
    test_twin: bool = False,
    mem_watch: bool = False,
    clarity_probe: bool = False,
) -> List[PatchWord]:
    edits: List[PatchWord] = []
    enabled_set = set(enabled_features)

    hooks = list(feat.HOOK_SPECS)
    if usb_diagnostics:
        hooks.append(feat.USB_EVENT_HOOK)
    if feature_tests:
        hooks.append(feat.LSRAW_TIMING_HOOK)
        hooks.extend(feat.SHUTTER_TIMING_HOOKS)
    if af_observe or test_twin:
        if not (feature_tests or test_twin) or "af_capture" not in enabled_set:
            raise ValueError("AF observation requires --feature-tests and af_capture")
        hooks.extend(feat.AF_OBSERVE_HOOKS)
    if mem_watch:
        if not (debug_gate or test_twin) or "stills" not in enabled_set:
            raise ValueError("Memory counters need a developer build with --debug-gate or --test-twin, and stills")
        hooks.extend(feat.MEM_WATCH_HOOKS)
    if clarity_probe:
        if not test_twin or "stills" not in enabled_set:
            raise ValueError("The Clarity probe needs --test-twin and stills")
        hooks.append(feat.CLARITY_PROBE_HOOK)
    if eye_window not in (36, 40):
        raise ValueError("Expected a 36 or 40 pixel eye window")
    if (eye_retry or eye_window != 40) and "af_capture" not in enabled_set:
        raise ValueError("Eye experiments require af_capture (stills or full profile)")
    if eye_retry:
        # The flag forces the retry on, in place of the menu-controlled call.
        hooks = [h for h in hooks if h.addr != feat.EYE_RETRY_HOOK.addr] + [feat.EYE_RETRY_HOOK]
    if eye_window == 36:
        hooks.append(feat.EYE_WINDOW36_HOOK)
    for spec in hooks:
        if not feat.hook_allowed_for_features(spec, enabled_set):
            continue
        needs, plain = feat.SHARED_HOOKS.get(spec.name, ((spec.feature,), ""))
        target_name = spec.target if enabled_set.intersection(needs) else plain
        feat.check_addr_safe(spec.addr, spec.name)
        orig = struct.unpack_from("<I", ram, spec.addr)[0]
        if orig != spec.exp_orig:
            raise ValueError(
                f"Stock opcode mismatch for '{spec.name}' @ 0x{spec.addr:08x}: "
                f"got 0x{orig:08x}, expected 0x{spec.exp_orig:08x}"
            )
        if spec.kind == "word":
            new_w = spec.word_val
        elif spec.kind == "ptr":
            new_w = tramp_va[target_name]
        elif spec.kind == "branch":
            target = tramp_va[target_name]
            diff = (target - (spec.addr + 8)) >> 2
            if -(1 << 23) <= diff < (1 << 23):
                new_w = _enc_arm_branch(spec.addr, target, link=spec.is_bl)
            else:
                if spec.is_bl:
                    raise ValueError(f"Out-of-range BL hook not supported: '{spec.name}' @ 0x{spec.addr:08x}")
                orig2 = struct.unpack_from("<I", ram, spec.addr + 4)[0]
                edits.append(PatchWord(spec.name, spec.addr, orig, 0xE51F_F004))
                edits.append(PatchWord(f"{spec.name}_target", spec.addr + 4, orig2, target))
                continue
        else:
            raise ValueError(f"Unknown hook kind '{spec.kind}' for '{spec.name}'")
        edits.append(PatchWord(spec.name, spec.addr, orig, new_w))

    if debug_gate:
        feat.check_addr_safe(feat.DEBUG_GATE_ADDR, "cfg_f7_usb_debug_gate")
        f7_orig = struct.unpack_from("<I", ram, feat.DEBUG_GATE_ADDR)[0]
        if f7_orig != feat.DEBUG_GATE_EXP_ORIG:
            raise ValueError(
                f"Stock opcode mismatch for debug gate @ 0x{feat.DEBUG_GATE_ADDR:08x}: "
                f"got 0x{f7_orig:08x}, expected 0x{feat.DEBUG_GATE_EXP_ORIG:08x}"
            )
        f7_new = _enc_arm_branch(feat.DEBUG_GATE_ADDR, debug_gate_va, link=False)
        edits.append(PatchWord("cfg_f7_usb_debug_gate", feat.DEBUG_GATE_ADDR, f7_orig, f7_new))

    return edits


def _write_sha256sums(out_dir: Path, names: List[str]) -> None:
    lines = []
    for name in names:
        p = out_dir / name
        lines.append(f"{_sha256_hex(p.read_bytes())}  {name}")
    (out_dir / "SHA256SUMS.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")


def _build_image(args: argparse.Namespace) -> int:
    enabled = feat.resolve_features(args.profile, args.features, args.without)
    args.sd_cube = args.sd_cube or "card_files" in enabled
    if args.test_twin:
        if args.feature_tests or "af_capture" not in enabled:
            raise ValueError("--test-twin needs af_capture and excludes --feature-tests")
        args.debug_gate = True
    if args.start_marks and (not args.test_twin or args.boot_trace):
        raise ValueError("--start-marks is for --test-twin only and excludes --boot-trace")
    if args.af_observe and not args.feature_tests:
        raise ValueError("AF observation requires --feature-tests")
    if args.usb_diagnostics and not {"menus", "comms_diag"} <= set(enabled):
        raise ValueError("USB diagnostics require menus and comms_diag (full profile)")
    if args.feature_tests and not {"menus","stills","cinema","audio_tc","hwlut",
                                   "af_capture","comms_diag","touch_exif","turbo"} <= set(enabled):
        raise ValueError("Playback feature tests need the full profile")
    if args.sd_cube and "card_files" not in enabled:
        raise ValueError("--sd-cube needs the feature card_files")
    if args.cube or args.flog or args.sd_cube:
        required = {"menus", "hwlut"}
        if args.flog:
            from packer.user_looks import load_flog
            required.add("cinema")
            if load_flog(Path(args.flog))[5] != 1:
                raise ValueError("--flog needs a curve given as a formula (gen_log_preset.py --kind param)")
        if not required.issubset(enabled):
            raise ValueError("User looks require " + ", ".join(sorted(required)))
    dat_path = Path(args.input).expanduser().resolve()
    out_dir = Path(args.output).expanduser().resolve()
    src_dir = Path(args.payload_dir).expanduser().resolve() if args.payload_dir else DEFAULT_PAYLOAD_SRC_DIR
    toolchain_dir = Path(args.toolchain_dir).expanduser().resolve() if args.toolchain_dir else None

    print(f"[1/6] Unpacking & verifying {dat_path.name} in memory...")
    inverted_dat, stock_ram, dat_info = load_ram_from_dat(dat_path)
    print(f"      OK: {dat_info.size:,} B, SHA-256={dat_info.sha256}")

    print("[2/6] Verifying 7 IMX461 sensor slots in stock RAM...")
    if not verify_imx461_slots(stock_ram):
        raise ValueError("IMX461 sensor slot verification failed on unpacked RAM")
    print("      OK: 7/7 IMX461 slots verified")

    def _run_with_build_dir(build_dir: Path) -> int:
        looks = check_looks(Path(__file__).resolve().parent / "payload/src")
        print(f"      OK: film looks and log profiles are the original ones ({looks} tables)")
        copies = check_look_copies(Path(__file__).resolve().parent / "payload/src")
        print(f"      OK: the looks of RAW conversions are compiled from the same file ({copies[:12]})")
        print("[3/6] Compiling Dual-Slot A/B payload (ARMv7 Cortex-A7, VFPv4-D16 strict)...")
        os_sources = feat.OS_SOURCES
        if args.cube or args.flog or args.feature_tests:
            from packer.user_looks import write_user_looks
            build_dir.mkdir(parents=True, exist_ok=True)
            source = build_dir.resolve() / "pro_user_cube.c"
            write_user_looks(source, args.cube, args.flog, compact_empty=args.feature_tests)
            os_sources = tuple(str(source) if n == source.name else n for n in os_sources)
        defines = dict(feat.SOURCE_DEFINES)
        for group in enabled:
            for name, flag in feat.GROUP_DEFINES.get(group, {}).items():
                defines[name] = (flag, *defines.get(name, ()))
        defines["pro_shutter_release.c"] = shutter_index_flags(stock_ram, build_dir)
        defines["pro_ui_font_icons.c"] = (*defines.get("pro_ui_font_icons.c", ()),
                                          *font_width_flags(inverted_dat, build_dir))
        aapcs = feat.AAPCS_SYM_ORDER
        zclob = feat.ZCLOB_SYM_ORDER
        shared = feat.SHARED_STATE_SYMS
        exports = feat.EXPORTED_SYMS
        shutter_trace = args.feature_tests and "sleep_rail" in enabled
        if shutter_trace:
            probes = tuple(h.target for h in feat.SHUTTER_TIMING_HOOKS)
            aapcs += probes
            exports += probes
            for name in ("pro_soft_sleep.c", "pro_shutter_release.c"):
                defines[name] = (*defines.get(name, ()), "-DPRO_SHUTTER_TRACE=1")
        if args.usb_diagnostics:
            os_sources += ("pro_usb_diag.c",)
            zclob += (feat.USB_EVENT_HOOK.target,)
            shared += ("g_pro_usb_trace",)
            exports += (feat.USB_EVENT_HOOK.target, "g_pro_usb_trace")
            for name in ("pro_native_menus.c", "pro_osd_abgr_hook.c", "pro_usb_mtp_fast.c"):
                defines[name] = (*defines.get(name, ()), "-DPRO_USB_DIAGNOSTICS=1")
        if args.feature_tests:
            os_sources += feat.TRIAL_SOURCES
            zclob += (feat.LSRAW_TIMING_HOOK.target,)
            exports += (feat.LSRAW_TIMING_HOOK.target, "g_pro_lsraw_watch")
            defines["pro_osd_abgr_hook.c"] = (*defines.get("pro_osd_abgr_hook.c", ()),
                                                "-DPRO_FEATURE_TESTS=1")
            for name in (*feat.TRIAL_SOURCES, "pro_format_hooks.c", "pro_native_menus.c"):
                defines[name] = (*defines.get(name, ()), "-DPRO_FEATURE_TESTS=1")
            for name in feat.TRIAL_SOURCES:
                defines[name] += ("-Oz", "-mno-unaligned-access")
            os_sources += ("pro_live_nd_owner.c",)
            exports += ("gfx_pro_uhdr_writer_offer",
                        "gfx_pro_uhdr_writer_cancel", "pro_nd_owner_bind",
                        "pro_nd_owner_handoff", "pro_nd_owner_return", "pro_nd_owner_collect")
            defines["pro_live_nd_owner.c"] = ("-Oz", "-mno-unaligned-access")
            defines["pro_fn_bulb_snap.c"] += ("-DPRO_FEATURE_TESTS=1",)
        if args.af_observe or args.test_twin:
            probes = tuple(h.target for h in feat.AF_OBSERVE_HOOKS)
            os_sources += ("pro_af_observe.c",)
            zclob += probes
            exports += (*probes, "g_pro_af_observe")
        if args.subject_bench:
            os_sources += ("pro_subject_bench.c",)
            exports += ("g_pro_subject_bench",)
            for name in ("pro_subject.c", "pro_native_menus.c"):
                defines[name] = (*defines.get(name, ()), "-DPRO_SUBJECT_BENCH=1")
        if "second_look" in enabled:
            exports += ("g_pro_subj_look",)
        if "people" in enabled:
            os_sources += ("pro_eye.c",)
            if args.test_twin:
                # The tests run over USB, so a connected computer must not hold HUMAN back there.
                defines["pro_subject.c"] = (*defines.get("pro_subject.c", ()), "-DPRO_USB_RUNNER=1")
        if args.mem_watch:
            probes = tuple(dict.fromkeys(h.target for h in feat.MEM_WATCH_HOOKS))
            os_sources += ("pro_mem_watch.c",)
            aapcs += probes
            exports += (*probes, "g_pro_mem_watch")
            defines["pro_mem_watch.c"] = ("-Oz", "-mno-unaligned-access")
        if args.test_twin and not args.usb_diagnostics:
            # Live update needs the shared USB trace at its usual place. Without the event hook it
            # stays empty. Its place is reserved in every build, so nothing else moves.
            os_sources += ("pro_usb_diag.c",)
            shared += ("g_pro_usb_trace",)
            exports += ("g_pro_usb_trace",)
        if args.sd_cube:
            defines["pro_hw_lut_rawconv.c"] += ("-DPRO_HWLUT_ENABLE_FILEX",)
            defines["pro_card_load.c"] += ("-DPRO_CARD_FILES=1",)
        os_sources, exports, shared, immutable, aapcs, zclob = feat.without_left_out(
            enabled, os_sources, exports, shared, feat.IMMUTABLE_SYMS, aapcs, zclob)
        if args.clarity_probe:
            os_sources += ("pro_clarity_probe.c",)
            aapcs += (feat.CLARITY_PROBE_HOOK.target,)
            exports += (feat.CLARITY_PROBE_HOOK.target, "g_pro_clarity_probe")
            defines["pro_clarity_probe.c"] = ("-Oz", "-mno-unaligned-access")
        if "usb_ssd" in enabled:
            defines["pro_native_menus.c"] = (*defines.get("pro_native_menus.c", ()), "-DPRO_USB_SSD=1")
        payload = build_dual_slot_payload(
            build_dir=build_dir,
            os_sources=os_sources,
            o3_sources=feat.O3_SOURCES,
            asm_sources=feat.ASM_SOURCES,
            exported_syms=exports,
            shared_state_syms=shared,
            immutable_syms=immutable,
            aapcs_sym_order=aapcs,
            zclob_sym_order=zclob,
            menu_source_syms=feat.MENU_SOURCE_SYMS,
            src_dir=src_dir,
            extra_defines=defines,
            toolchain_dir=toolchain_dir,
            room_sources=tuple(n for n in feat.ROOM_SOURCES if "people" not in enabled or n != "pro_subject.c"),
            probe_sources=("pro_af_observe.c",
                           *(() if args.usb_diagnostics else ("pro_usb_diag.c",))) if args.test_twin else (),
            last_section=".pro_clarity_probe*" if args.clarity_probe else "",
        )
        if payload.room_a_bytes:
            print(f"      Room: {len(payload.room_a_bytes):,} B stored, {payload.room_used:,} of "
                  f"{feat.ROOM_CAP_BYTES:,} B used per slot, {payload.room_shared_used:,} B shared")
        print(
            f"      OK: slot_a={len(payload.slot_a_bytes):,} B ({payload.audited_a} syms), "
            f"slot_b={len(payload.slot_b_bytes):,} B ({payload.audited_b} syms), "
            "0 NEON / 0 D16..D31 / 0 *UND* / 0 div64"
        )

        print("[4/6] Building profile-specific native menu arena (pure Python, A/B isolated)...")
        menu = build_menu_arena(
            stock_ram,
            payload.elf_menu,
            payload.menu_arena_size,
            payload.shared_state_size,
            enabled_features=enabled, has_cube=bool(args.cube or args.sd_cube), has_flog=bool(args.flog),
            feature_tests=args.feature_tests,
        )
        print(
            f"      OK: arena={len(menu.menu_arena):,} B, shared={len(menu.shared_state):,} B, "
            f"tables={menu.parent_count}, table_patches={len(menu.table_patches)}, "
            f"str_pool={menu.str_pool_used:,} B"
        )

        print("      OK: " + check_ui(src_dir, stock_ram, payload.elf_menu, None if args.feature_tests else menu,
                                     letter_widths(inverted_dat)))

        print(f"[5/6] Encoding hooks (profile={args.profile}, features={','.join(enabled)})...")
        edits = _encode_hooks(
            stock_ram,
            payload.tramp_va,
            enabled,
            debug_gate=args.debug_gate,
            debug_gate_va=payload.syms_a["gfx_pro_cfg_f7_debug_gate"],
            eye_retry=args.eye_retry,
            eye_window=args.eye_window,
            usb_diagnostics=args.usb_diagnostics,
            feature_tests=args.feature_tests,
            af_observe=args.af_observe,
            test_twin=args.test_twin,
            mem_watch=args.mem_watch,
            clarity_probe=args.clarity_probe,
        )
        rows = check_menu_wiring(enabled, {e.name for e in edits}, usb_diagnostics=args.usb_diagnostics)
        if rows:
            print(f"      OK: {rows} menu rows shown, each with its hooks installed")
        if "menus" in enabled:
            for tp in menu.table_patches:
                addr = int(tp["address"], 16)
                feat.check_addr_safe(addr, tp["name"])
                edits.append(
                    PatchWord(tp["name"], addr, int(tp["old"], 16), int(tp["new"], 16))
                )
        if "movie_buffers" in enabled:
            for name, addr, old, new in fhd_buffer_words(stock_ram):
                feat.check_addr_safe(addr, name)
                edits.append(PatchWord(name, addr, old, new))
        print(f"      OK: {len(edits)} verified RAM patch words (0 flash / 0 BKUP / 0 identity overlap)")

        regions = [
            OverlayRegion("gfx100s_pro_menu_arena.bin", MENU_ARENA_ADDR, menu.menu_arena),
            OverlayRegion("gfx100s_pro_trampolines.bin", TRAMP_ADDR, payload.tramp_bytes),
            OverlayRegion("gfx100s_pro_dispatch_ab.bin", DISPATCH_AB_ADDR, payload.disp_bytes),
            OverlayRegion("gfx100s_pro_icon_descs.bin", ICON_DESCS_ADDR, payload.icon_descs_bytes),
            OverlayRegion("gfx100s_pro_shared_state.bin", SHARED_STATE_ADDR, menu.shared_state),
            OverlayRegion("gfx100s_pro_immutable.bin", IMMUTABLE_ADDR, payload.imm_bytes),
            OverlayRegion("gfx100s_pro_slot_a.bin", SLOT_A_BASE, payload.slot_a_bytes),
            OverlayRegion("gfx100s_pro_slot_b.bin", SLOT_B_BASE, payload.slot_b_bytes),
        ]
        if payload.room_a_bytes:
            regions += [
                OverlayRegion("gfx100s_pro_room_a.bin", feat.ROOM_A_BASE, payload.room_a_bytes),
                OverlayRegion("gfx100s_pro_room_b.bin", feat.ROOM_B_BASE, payload.room_b_bytes),
            ]
        print(f"      OK: {memory_areas.check_fixed_addresses(regions, edits, payload.elf_a, payload.elf_b)}")
        limits = check_movie_limits(stock_ram, regions, edits, payload.syms_a, payload.syms_b)
        print(f"      OK: {limits}")
        print(f"      OK: {check_busy_memory(regions, edits)}")
        overlay = ModOverlay(regions=regions, edits=edits)

        fast_read = args.read_mode == "fast"
        print(f"[6/6] Packing HYB2 SD card image ({'fast CMD18+SDMA' if fast_read else 'stock ROM read'}) -> {out_dir}")
        pack_summary = pack_hybrid_nor_sd_card(
            inverted_dat,
            stock_ram,
            overlay,
            out_dir,
            fast_read=fast_read,
            quick_boot=args.quick_boot,
            boot_trace=args.boot_trace,
            loader_icache=args.loader_icache,
            start_marks=args.start_marks,
            toolchain_dir=toolchain_dir,
        )

        rows = space.table({
            "slot": max(len(payload.slot_a_bytes), len(payload.slot_b_bytes)),
            "room": payload.room_used, "shared room": payload.room_shared_used,
            "menu tables": payload.menu_arena_size, "shared state": payload.shared_state_size,
            "fixed code": len(payload.imm_bytes), "call table": len(aapcs),
            "boot file": pack_summary["ffboot"]["size"],
        }, BOOT_FILE_MAX)
        print("      Space, per slot where there are two (packer/space.py says what each area is for):\n" + space.show(rows))

        manifest = {
            "version": feat.VERSION,
            "target": feat.TARGET_ID,
            "arch": "arm32",
            "abi": "aapcs32-le",
            "firmware_sha256": dat_info.sha256,
            "profile": args.profile,
            "features": enabled,
            "user_cube": bool(args.cube),
            "sd_cube": args.sd_cube,
            "user_flog": bool(args.flog),
            "debug_gate": bool(args.debug_gate),
            **({"feature_tests": True} if args.feature_tests else {}),
            **({"af_observe": True} if args.af_observe or args.test_twin else {}),
            **({"test_twin": True} if args.test_twin else {}),
            **({"mem_watch": {"address": [hex(s["g_pro_mem_watch"]) for s in (payload.syms_a, payload.syms_b)], "size": 292}}
               if args.mem_watch else {}),
            **({"clarity_probe": [hex(s["g_pro_clarity_probe"]) for s in (payload.syms_a, payload.syms_b)]} if args.clarity_probe else {}),
            **({"subject_bench": True} if args.subject_bench else {}),
            "eye_retry": args.eye_retry,
            "eye_window": args.eye_window,
            "read_mode": pack_summary["read_mode"],
            **({"quick_boot": True} if args.quick_boot else {}),
            **({"boot_trace": True} if args.boot_trace else {}),
            **({"loader_icache": True} if args.loader_icache else {}),
            **({"start_marks": True} if args.start_marks else {}),
            "flash_writes": 0,
            "bkup_writes": 0,
            "identity_checks_preserved": True,
            "fsim_lut_addr": hex(FSIM_LUT_ADDR),
            "fsim_lut_size": payload.fsim_lut_size,
            "aapcs_trampolines": len(aapcs),
            "zclob_trampolines": len(zclob),
            **({"shutter_trace": {"address": hex(payload.syms_a["g_pro_shutter_trace"]), "size": 40}}
               if shutter_trace else {}),
            **({"usb_trace": {"address": hex(payload.syms_a["g_pro_usb_trace"]), "size": 256}}
               if args.usb_diagnostics or args.test_twin else {}),
            "regions": [
                {
                    "file": r.name,
                    "address": hex(r.address),
                    "size": len(r.data),
                    "sha256": _sha256_hex(r.data),
                }
                for r in regions
            ],
            "words": [
                {"name": e.name, "address": hex(e.address), "old": hex(e.old), "new": hex(e.new)}
                for e in edits
            ],
            "immutable": [
                {"name": lbl, "address": hex(addr), "size": sz, "sha256": sha}
                for lbl, addr, sz, sha in feat.IDENTITY_CHECKS
            ],
            "space": rows,
            "sd_artifacts": {
                "ffinit": pack_summary["ffinit"],
                "ffboot": pack_summary["ffboot"],
            },
        }
        ab_manifest = {
            "firmware_sha256": dat_info.sha256,
            "slot_a": {
                "file": "gfx100s_pro_slot_a.bin",
                "address": hex(SLOT_A_BASE),
                "size": len(payload.slot_a_bytes),
                "sha256": payload.slot_a_sha256,
                "dispatch": payload.dispatch_a_hex,
            },
            "slot_b": {
                "file": "gfx100s_pro_slot_b.bin",
                "address": hex(SLOT_B_BASE),
                "size": len(payload.slot_b_bytes),
                "sha256": payload.slot_b_sha256,
                "dispatch": payload.dispatch_b_hex,
            },
            "commit_cb": hex(payload.syms_a["gfx_pro_ab_commit_cb"]),
            "patch_ro_cb": hex(payload.syms_a["gfx_pro_imm_patch_ro_word_cb"]),
            "sync_cb": hex(payload.syms_a["gfx_pro_sync_icache_cb"]),
            "active_tbl_ptr": hex(ACTIVE_TBL_PTR_VA),
            "dispatch_a_addr": hex(DISPATCH_A_ADDR),
            "dispatch_b_addr": hex(DISPATCH_B_ADDR),
            "ab_header_addr": hex(AB_HEADER_ADDR),
            "icon_descs_addr": hex(ICON_DESCS_ADDR),
            "icon_descs_sha256": _sha256_hex(payload.icon_descs_bytes),
            "staging_addr": hex(STAGING_BASE_ADDR),
            **({"room": {
                "a": {"address": hex(feat.ROOM_A_BASE), "size": len(payload.room_a_bytes),
                      "sha256": _sha256_hex(payload.room_a_bytes)},
                "b": {"address": hex(feat.ROOM_B_BASE), "size": len(payload.room_b_bytes),
                      "sha256": _sha256_hex(payload.room_b_bytes)},
                "used": payload.room_used,
                "shared": {"address": hex(feat.ROOM_SHARED_BASE), "size": payload.room_shared_used},
            }} if payload.room_a_bytes else {}),
        }
        (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        (out_dir / "ab_manifest.json").write_text(json.dumps(ab_manifest, indent=2) + "\n", encoding="utf-8")
        _write_sha256sums(out_dir, ["ffinit.bin", "ffboot.bin", "manifest.json", "ab_manifest.json"])

        ffinit = pack_summary["ffinit"]
        ffboot = pack_summary["ffboot"]
        print(
            f"DONE: ffinit.bin ({ffinit['size']:,} B, {ffinit['crc32']}), "
            f"ffboot.bin ({ffboot['size']:,} B, {ffboot['crc32']})"
        )
        print(f"      Run `python3 verify.py {out_dir}` to independently audit the output.")
        return 0

    if args.keep_build:
        build_dir = out_dir / "_build"
        return _run_with_build_dir(build_dir)
    with tempfile.TemporaryDirectory(prefix="gfx100s_patch_build_") as tmp:
        return _run_with_build_dir(Path(tmp))


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description=f"GFX100S v{feat.TARGET_FW_VERSION} standalone RAM-only HYB2 firmware patcher (v{feat.VERSION}).",
        allow_abbrev=False,  # "--with x" would silently mean "--without x" and build the opposite kit
    )
    p.add_argument("--input", "-i", help=f"Path to official unmodified {feat.OFFICIAL_DAT_FILENAME}.")
    p.add_argument("--check", metavar="DAT", help=f"Verify {feat.OFFICIAL_DAT_FILENAME} size and SHA-256 without building.")
    p.add_argument("--list-features", action="store_true", help="List available profiles and feature groups.")
    p.add_argument(
        "--profile",
        choices=tuple(feat.PROFILES.keys()),
        default="full",
        help="Feature profile to build (default: full).",
    )
    p.add_argument(
        "--features",
        action="append",
        help="Comma-separated feature override (always includes 'core').",
    )
    p.add_argument(
        "--without",
        action="append",
        help="Comma-separated feature groups to leave out of the selection. Their menu rows disappear too.",
    )
    p.add_argument("--output", "-o", default="build/sd_card", help="Output directory for SD card files.")
    p.add_argument("--toolchain-dir", help="Optional directory containing clang / ld.lld / llvm-objcopy / llvm-objdump.")
    p.add_argument("--loader-dir", type=Path, metavar="FOLDER",
                   help="Take the six fujimod loader files from this folder instead of downloading them.")
    p.add_argument("--offline", action="store_true", help="Never use the network.")
    p.add_argument("--payload-dir", help="Optional path to payload/src/ directory.")
    p.add_argument("--read-mode", choices=("fast", "rom"), default="fast", help="ffinit read mode (default: fast).")
    p.add_argument("--quick-boot", action=argparse.BooleanOptionalAction, default=True,
                   help="Share the words both slots have in common and use the faster checksum, copies and clears "
                        "while starting (default: on). Every check stays.")
    p.add_argument("--loader-icache", action=argparse.BooleanOptionalAction, default=True,
                   help="Run our loader steps with the instruction cache on (default: on).")
    p.add_argument("--clarity-probe", action="store_true",
                   help="Test twins only: copy small pieces of the photo, its blur and the result of stock's last Clarity step, once and only when armed over USB.")
    p.add_argument("--start-marks", action="store_true",
                   help="Test twin only: note the time of our loader steps in RAM.")
    p.add_argument("--boot-trace", action="store_true",
                   help="Mark HYB2 boot stages with the rear green LED for video timing.")
    p.add_argument("--debug-gate", action="store_true",
                   help="Developer only. Opens the camera's USB memory read and write commands (0x0129d25c).")
    p.add_argument("--test-twin", action="store_true",
                   help="Developer only. The same build plus the USB memory commands and the AF observer.")
    p.add_argument("--usb-diagnostics", action="store_true",
                   help="Add the read-only USB-C diagnostic menu and device event log (full profile).")
    p.add_argument("--eye-retry", action="store_true",
                   help="Experimental single missing-eye retry (requires af_capture).")
    p.add_argument("--feature-tests", action="store_true",
                   help="Add Playback checks and passive movie RAW, still compression and shutter timing diagnostics to the full profile.")
    p.add_argument("--af-observe", action="store_true",
                   help="Observe AF result, conversion and S1 cue calls in the feature-test profile.")
    p.add_argument("--mem-watch", action="store_true",
                   help="Developer only. Count peaks, waits and refusals of stock movie buffers (needs --debug-gate or --test-twin).")
    p.add_argument("--subject-bench", action="store_true",
                   help="Test twins only: add a timing test of the subject networks to SUBJECT HOLD.")
    p.add_argument("--eye-window", type=int, choices=(36, 40), default=40,
                   help="Frontal primary eye search window (default 40, experimental 36 requires af_capture).")
    cube = p.add_mutually_exclusive_group()
    cube.add_argument("--sd-cube", action="store_true", help="Experimental card-based USER .CUBE loader.")
    cube.add_argument("--cube", type=Path, help="Embed a 3D .cube as USER .CUBE in Film Simulation.")
    p.add_argument("--flog", type=Path, help="Embed a .flog preset in OPEN LOG / HLG.")
    p.add_argument("--keep-build", action="store_true", help="Keep intermediate ELFs/objects under <output>/_build.")
    return p


def _get_loader_files(args: argparse.Namespace) -> int:
    try:
        loader_files.ensure(args.loader_dir, args.offline)
    except (loader_files.LoaderFileError, OSError) as error:
        print(f"Loader files: {error}", file=sys.stderr)
        return 1
    return 0


def main(argv: List[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.list_features:
        print(feat.format_feature_table())
        return 0

    if args.check:
        _inv, info = read_and_verify_dat(Path(args.check).expanduser().resolve())
        print(
            f"OK: {info.filename} verified ({info.size:,} bytes, SHA-256={info.sha256}, "
            f"target={feat.TARGET_ID})"
        )
        return _get_loader_files(args)

    if not args.input:
        parser.error("one of --input, --check, or --list-features is required")

    return _get_loader_files(args) or _build_image(args)


if __name__ == "__main__":
    raise SystemExit(main())
