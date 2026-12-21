#!/usr/bin/env python3
"""Standalone RAM-only Hybrid NOR (HYB2) firmware patcher for GFX100S v2.13.

SPDX-License-Identifier: GPL-3.0-only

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

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
from typing import Dict, List

import features as feat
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
from packer.dat_unpack import load_ram_from_dat, read_and_verify_dat
from packer.hyb2_sd_pack import ModOverlay, OverlayRegion, PatchWord, pack_hybrid_nor_sd_card
from packer.menu_builder import build_menu_arena, verify_imx461_slots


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
) -> List[PatchWord]:
    edits: List[PatchWord] = []
    enabled_set = set(enabled_features)

    hooks = list(feat.HOOK_SPECS)
    if eye_window not in (36, 40):
        raise ValueError("Expected a 36 or 40 pixel eye window")
    if (eye_retry or eye_window != 40) and "af_capture" not in enabled_set:
        raise ValueError("Eye experiments require af_capture (stills or full profile)")
    if eye_retry:
        hooks.append(feat.EYE_RETRY_HOOK)
    if eye_window == 36:
        hooks.append(feat.EYE_WINDOW36_HOOK)
    for spec in hooks:
        if spec.feature not in enabled_set:
            continue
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
            new_w = tramp_va[spec.target]
        elif spec.kind == "branch":
            target = tramp_va[spec.target]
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

    # 22 custom 4-bit AA icon descriptor slots (part of native menus feature group).
    if "menus" in enabled_set:
        for i in range(22):
            slot_va = 0x001E_9440 + (0x0CD9 + i) * 12
            feat.check_addr_safe(slot_va, f"ui_icon_tbl_{i:02d}")
            orig_dim, orig_kind, orig_desc = struct.unpack_from("<III", ram, slot_va)
            if orig_kind != 1 or orig_desc == 0:
                raise ValueError(f"Unexpected stock icon slot {i} @ 0x{slot_va:08x}")
            dim_word = ((42 << 16) | 150) if i >= 17 else ((36 << 16) | 36)
            edits.append(PatchWord(f"ui_icon_tbl_{i:02d}_dim", slot_va + 0, orig_dim, dim_word))
            edits.append(PatchWord(f"ui_icon_tbl_{i:02d}_kind", slot_va + 4, orig_kind, 0))
            edits.append(PatchWord(f"ui_icon_tbl_{i:02d}_desc", slot_va + 8, orig_desc, ICON_DESCS_ADDR + i * 8))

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
    enabled = feat.resolve_features(args.profile, args.features)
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
        print("[3/6] Compiling Dual-Slot A/B payload (ARMv7 Cortex-A7, VFPv4-D16 strict)...")
        payload = build_dual_slot_payload(
            build_dir=build_dir,
            os_sources=feat.OS_SOURCES,
            o3_sources=feat.O3_SOURCES,
            asm_sources=feat.ASM_SOURCES,
            exported_syms=feat.EXPORTED_SYMS,
            shared_state_syms=feat.SHARED_STATE_SYMS,
            immutable_syms=feat.IMMUTABLE_SYMS,
            aapcs_sym_order=feat.AAPCS_SYM_ORDER,
            zclob_sym_order=feat.ZCLOB_SYM_ORDER,
            src_dir=src_dir,
            extra_defines=feat.SOURCE_DEFINES,
            toolchain_dir=toolchain_dir,
        )
        print(
            f"      OK: slot_a={len(payload.slot_a_bytes):,} B ({payload.audited_a} syms), "
            f"slot_b={len(payload.slot_b_bytes):,} B ({payload.audited_b} syms), "
            "0 NEON / 0 D16..D31 / 0 *UND* / 0 div64"
        )

        print("[4/6] Building 51-table native menu arena (pure Python, A/B isolated)...")
        menu = build_menu_arena(
            stock_ram,
            payload.elf_a,
            payload.menu_arena_size,
            payload.shared_state_size,
        )
        print(
            f"      OK: arena={len(menu.menu_arena):,} B, shared={len(menu.shared_state):,} B, "
            f"tables={menu.parent_count}, table_patches={len(menu.table_patches)}, "
            f"str_pool={menu.str_pool_used:,} B"
        )

        print(f"[5/6] Encoding hooks (profile={args.profile}, features={','.join(enabled)})...")
        edits = _encode_hooks(
            stock_ram,
            payload.tramp_va,
            enabled,
            debug_gate=args.debug_gate,
            debug_gate_va=payload.syms_a["gfx_pro_cfg_f7_debug_gate"],
            eye_retry=args.eye_retry,
            eye_window=args.eye_window,
        )
        if "menus" in enabled:
            for tp in menu.table_patches:
                addr = int(tp["address"], 16)
                feat.check_addr_safe(addr, tp["name"])
                edits.append(
                    PatchWord(tp["name"], addr, int(tp["old"], 16), int(tp["new"], 16))
                )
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
        overlay = ModOverlay(regions=regions, edits=edits)

        fast_read = args.read_mode == "fast"
        print(f"[6/6] Packing HYB2 SD card image ({'fast CMD18+SDMA' if fast_read else 'stock ROM read'}) -> {out_dir}")
        pack_summary = pack_hybrid_nor_sd_card(
            inverted_dat,
            stock_ram,
            overlay,
            out_dir,
            fast_read=fast_read,
        )

        manifest = {
            "version": feat.VERSION,
            "target": feat.TARGET_ID,
            "arch": "arm32",
            "abi": "aapcs32-le",
            "firmware_sha256": dat_info.sha256,
            "profile": args.profile,
            "features": enabled,
            "debug_gate": bool(args.debug_gate),
            "eye_retry": args.eye_retry,
            "eye_window": args.eye_window,
            "read_mode": pack_summary["read_mode"],
            "flash_writes": 0,
            "bkup_writes": 0,
            "identity_checks_preserved": True,
            "fsim_lut_addr": hex(FSIM_LUT_ADDR),
            "fsim_lut_size": payload.fsim_lut_size,
            "aapcs_trampolines": len(feat.AAPCS_SYM_ORDER),
            "zclob_trampolines": len(feat.ZCLOB_SYM_ORDER),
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
        description=f"GFX100S v{feat.TARGET_FW_VERSION} standalone RAM-only HYB2 firmware patcher (v{feat.VERSION})."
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
    p.add_argument("--output", "-o", default="build/sd_card", help="Output directory for SD card files.")
    p.add_argument("--toolchain-dir", help="Optional directory containing clang / ld.lld / llvm-objcopy / llvm-objdump.")
    p.add_argument("--payload-dir", help="Optional path to payload/src/ directory.")
    p.add_argument("--read-mode", choices=("fast", "rom"), default="fast", help="ffinit read mode (default: fast).")
    p.add_argument("--debug-gate", action="store_true", help="Include optional USB debug-gate hook (0x0129d25c).")
    p.add_argument("--eye-retry", action="store_true",
                   help="Experimental single missing-eye retry (requires af_capture).")
    p.add_argument("--eye-window", type=int, choices=(36, 40), default=40,
                   help="Frontal primary eye search window (default 40, experimental 36 requires af_capture).")
    p.add_argument("--keep-build", action="store_true", help="Keep intermediate ELFs/objects under <output>/_build.")
    return p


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
        return 0

    if not args.input:
        parser.error("one of --input, --check, or --list-features is required")

    return _build_image(args)


if __name__ == "__main__":
    raise SystemExit(main())
