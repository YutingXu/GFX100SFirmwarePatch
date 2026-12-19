"""
Pure-Python GFX100S 2.13 IMX461 Slot Verifier & 53-Table Native Menu Arena Builder.

Replaces the two build-time emulator invocations (`gfx_pro_mod_init` and
`gfx_pro_native_menus_install`) with pure Python 3.10+ stdlib operating strictly
on the user's in-memory unpacked firmware image and the linked Slot A ELF.

Zero external dependencies, zero hardcoded user paths, zero bundled ROM structs.

SPDX-License-Identifier: GPL-3.0-only
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import struct
from typing import Dict, List, Tuple

# ============================================================================
# Constants matching src/pro_native_menus.{h,c} & src/imx461_pro_unlock.c
# ============================================================================

IMX461_SLOT_TABLE_ADDR = 0x028DFC4C
IMX461_SLOT_STRIDE = 255 * 8  # 255 x {u32 reg, u32 val}
IMX461_SLOT_EXPECTATIONS: Tuple[Tuple[int, int], ...] = (
    (2, 0x80),
    (3, 0x80),
    (4, 0xA0),
    (8, 0xAA),
    (9, 0xAF),
    (18, 0xB6),
    (21, 0xB8),
)

MENU_ARENA_BASE = 0x00860000
MENU_ARENA_LIMIT = 0x00880000
MENU_ARENA_SIZE = MENU_ARENA_LIMIT - MENU_ARENA_BASE  # 128 KiB
MENU_STR_POOL_CAP = 12288

SHARED_STATE_BASE = 0x0089A000
SHARED_STATE_LIMIT = 0x0089F000
PRO_MENU_STATE_MAGIC = 0x47465839  # "GFX9"

SLOT_A_BASE = 0x00E80000
SLOT_A_PHYS_SIZE = 0x000A0000
SLOT_B_BASE = 0x00F80000
SLOT_B_PHYS_SIZE = 0x00080000

FUJI_MENU_SENTINEL_VAL = 0x7FFFFFFE
FUJI_PROPS_SENTINEL_WORD = 0xFFFFFFFF
FUJI_MSG_HDR_FILM_SIM = 0x000002BE

PRO_DGRP_COUNT = 55
PRO_CHILD_TID_BASE = 1300
PRO_ITEM_VAL_BASE = 0x0300
PRO_PS_VAL_BASE = 5
PRO_PS_VAL_COUNT = 2
PRO_FSIM_VAL_BASE = 0x0020
PRO_FSIM_VAL_COUNT = 4
PRO_SUBJ_VAL_COUNT = 5
PRO_MFA_VAL_BASE = 0x0020
PRO_MFA_VAL_COUNT = 3
PRO_DR_VAL_BASE = 0x0020
PRO_DR_VAL_COUNT = 2
PRO_DRP_VAL_BASE = 0x0020
PRO_DRP_VAL_COUNT = 2
PRO_SKIN_VAL_BASE = 0x0020
PRO_SKIN_VAL_COUNT = 1
PRO_RAW_REC_VAL_BASE = 0x0020
PRO_RAW_REC_VAL_COUNT = 2
PRO_RAW_BIT_VAL_BASE = 0x0020
PRO_RAW_BIT_VAL_COUNT = 3
PRO_TOUCH_SET_VAL = 0x0020
PRO_MOV_PIX_VAL_BASE = 0x0020
PRO_MOV_PIX_VAL_COUNT = 3
PRO_MOV_FPS_VAL_BASE = 0x0020
PRO_MOV_FPS_VAL_COUNT = 2
PRO_MOV_BR_VAL_BASE = 0x0020
PRO_MOV_BR_VAL_COUNT = 5
PRO_MOV_FMT_VAL_BASE = 0x0020
PRO_MOV_FMT_VAL_COUNT = 2

PRO_ICON_ID_BASE = 0xFF000CD9
PRO_ICON_PS4 = PRO_ICON_ID_BASE + 15
PRO_ICON_DR800 = PRO_ICON_ID_BASE + 21

# Parent table indices (matching ProParentIdx enum in pro_native_menus.c)
PARENT_DRIVE = 0
PARENT_PIXEL_SHIFT = 1
PARENT_AFMF = 3
PARENT_CONNECTION = 11
PARENT_POWER_MGMT = 12
PARENT_FS_SETTINGS = 13
PARENT_FS_MYMENU = 14
PARENT_FS_FN_QUICK = 15
PARENT_FS_QMENU = 16
PARENT_FACE_EYE = 17
PARENT_FACE_EYE_MYMENU = 18
PARENT_FACE_EYE_FN = 19
PARENT_DRIVE_ALT = 20
PARENT_PS_ALT = 21
PARENT_DRANGE_SET = 22
PARENT_DRANGE_MYMENU = 23
PARENT_DRANGE_FN = 24
PARENT_DRANGE_Q = 25
PARENT_DRP_SET = 26
PARENT_DRP_MYMENU = 27
PARENT_DRP_FN = 28
PARENT_DRP_Q = 29
PARENT_SKIN_SET = 30
PARENT_SKIN_MYMENU = 31
PARENT_SKIN_FN = 32
PARENT_SKIN_Q = 33
PARENT_RAW_REC = 34
PARENT_RAW_BIT = 35
PARENT_TOUCH_SET = 36
PARENT_MOV_BITRATE = 37
PARENT_MOV_BITRATE_Q = 38
PARENT_MOV_AFMF = 39
PARENT_MOV_FACE_EYE = 40
PARENT_MOV_FACE_EYE_MYMENU = 41
PARENT_MOV_FACE_EYE_FN = 42
PARENT_MF_ASSIST = 43
PARENT_MF_ASSIST_MYMENU = 44
PARENT_MOV_MF_ASSIST = 45
PARENT_MOV_MF_ASSIST_MYMENU = 46
PARENT_MOV_PIXEL = 47
PARENT_MOV_PIXEL_Q = 48
PARENT_MOV_FPS = 49
PARENT_MOV_FPS_Q = 50
PARENT_MOV_FMT = 51
PARENT_MOV_FMT_MYMENU = 52
PARENT_COUNT = 53

PRO_MENU_TOUCH_IN_MENUS = 46

# Explicit 19-item allowlist of standalone live-wired menus visible in parent tabs
# for v0.1.0 (zero placebo rows!). Folded live-wired items (3, 11, 24, 25, 26)
# remain accessible inside their native stock menus; all 31 unhooked/staged items
# remain hidden with ABI-stable enums/getters intact for v0.2+.
VISIBLE_MENU_IDS = frozenset(
    {
        0,   # PRO_MENU_LIVE_ND
        1,   # PRO_MENU_LIVE_GND
        2,   # PRO_MENU_PRO_JPEG_HDR
        8,   # PRO_MENU_ASYNC_CLARITY
        14,  # PRO_MENU_DUAL_GAIN_SW_DGO
        27,  # PRO_MENU_FLOG2_GAMUT
        31,  # PRO_MENU_AUDIO_PRO_DSP
        32,  # PRO_MENU_PB_FOCUS_POINT
        35,  # PRO_MENU_GLASS_EFFECT (SMOKED SLATE THEME)
        36,  # PRO_MENU_STARLIGHT_MODE
        37,  # PRO_MENU_REAR_LCD_REFRESH
        38,  # PRO_MENU_DISPLAY_PROFILE
        39,  # PRO_MENU_TOP_LCD_PRO_HUD
        40,  # PRO_MENU_LEVEL_TELEM_HUD
        41,  # PRO_MENU_SURROUND_VIEW
        46,  # PRO_MENU_TOUCH_IN_MENUS
        47,  # PRO_MENU_PRO_FN_SHORTCUTS
        51,  # PRO_MENU_FAST_WAKE_CACHE
        54,  # PRO_MENU_SOFT_SLEEP
    }
)
STOCK_UNPATCHED_PARENTS = frozenset({PARENT_MOV_FMT, PARENT_MOV_FMT_MYMENU})

SHARED_TWIN_BASE: Dict[int, int] = {
    PARENT_FS_MYMENU: PARENT_FS_SETTINGS,
    PARENT_FACE_EYE_MYMENU: PARENT_FACE_EYE,
    PARENT_MOV_FACE_EYE_MYMENU: PARENT_MOV_FACE_EYE,
    PARENT_MF_ASSIST_MYMENU: PARENT_MF_ASSIST,
    PARENT_MOV_MF_ASSIST_MYMENU: PARENT_MOV_MF_ASSIST,
    PARENT_MOV_FMT_MYMENU: PARENT_MOV_FMT,
    PARENT_DRANGE_MYMENU: PARENT_DRANGE_SET,
    PARENT_DRP_MYMENU: PARENT_DRP_SET,
    PARENT_SKIN_MYMENU: PARENT_SKIN_SET,
    PARENT_PS_ALT: PARENT_PIXEL_SHIFT,
}

# Exact 53-table naming order matching build_unified_mod.py
NATIVE_MENU_TABLE_NAMES: Tuple[str, ...] = (
    "drive", "pixel_shift", "iq", "afmf", "shooting", "flash", "movie", "audio",
    "playback", "screen_setup", "button_dial", "connection", "power_mgmt",
    "fs_settings", "fs_mymenu", "fs_fn_quick", "fs_qmenu",
    "face_eye", "face_eye_mymenu", "face_eye_fn", "drive_alt", "ps_alt",
    "drange", "drange_mymenu", "drange_fn", "drange_qmenu",
    "drp", "drp_mymenu", "drp_fn", "drp_qmenu",
    "skin", "skin_mymenu", "skin_fn", "skin_qmenu",
    "raw_rec", "raw_bit", "touch_set",
    "mov_bitrate", "mov_bitrate_q",
    "mov_afmf", "mov_face_eye", "mov_face_eye_my", "mov_face_eye_fn",
    "mf_assist", "mf_assist_my", "mov_mf_assist", "mov_mf_assist_my",
    "mov_pixel", "mov_pixel_q", "mov_fps", "mov_fps_q", "mov_fmt", "mov_fmt_mymenu",
)

# ============================================================================
# Minimal Pure-Python ELF32 Little-Endian Reader
# ============================================================================


class Elf32Image:
    """Minimal read-only ELF32-LE image supporting VA reads, c-strings, and symtab lookup."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.raw = path.read_bytes()
        ident = self.raw[:16]
        if ident[:4] != b"\x7fELF" or ident[4] != 1 or ident[5] != 1:
            raise ValueError(f"Not a 32-bit little-endian ELF: {path}")
        hdr = struct.unpack_from("<16sHHIIIIIHHHHHH", self.raw, 0)
        shoff, shentsize, shnum = hdr[6], hdr[11], hdr[12]
        self._sections: List[Tuple[int, ...]] = [
            struct.unpack_from("<10I", self.raw, shoff + i * shentsize) for i in range(shnum)
        ]
        # Map virtual address ranges -> file slice (only PROGBITS / allocated with data)
        self._alloc: List[Tuple[int, int, int]] = []
        for sec in self._sections:
            sh_type, sh_flags, sh_addr, sh_off, sh_size = sec[1], sec[2], sec[3], sec[4], sec[5]
            if (sh_flags & 2) and sh_type != 8 and sh_size > 0:  # SHF_ALLOC and not SHT_NOBITS
                self._alloc.append((sh_addr, sh_addr + sh_size, sh_off))

        self.syms: Dict[str, int] = {}
        self.sym_sizes: Dict[str, int] = {}
        for sec in self._sections:
            if sec[1] != 2:  # SHT_SYMTAB
                continue
            str_sec = self._sections[sec[6]]
            names = self.raw[str_sec[4] : str_sec[4] + str_sec[5]]
            for off in range(sec[4], sec[4] + sec[5], sec[9]):
                st_name, st_val, st_size, *_ = struct.unpack_from("<IIIBBH", self.raw, off)
                if st_name == 0:
                    continue
                end = names.index(0, st_name)
                name = names[st_name:end].decode("ascii", "ignore")
                if name:
                    self.syms[name] = st_val
                    self.sym_sizes[name] = st_size

    def read_va(self, va: int, size: int) -> bytes:
        for lo, hi, foff in self._alloc:
            if lo <= va and va + size <= hi:
                start = foff + (va - lo)
                return self.raw[start : start + size]
        raise KeyError(f"VA 0x{va:08x}..0x{va + size:08x} not in allocated file-backed sections")

    def read_cstr(self, va: int) -> str | None:
        if va == 0:
            return None
        for lo, hi, foff in self._alloc:
            if lo <= va < hi:
                start = foff + (va - lo)
                max_end = foff + (hi - lo)
                nul = self.raw.index(0, start, max_end)
                return self.raw[start:nul].decode("ascii")
        raise KeyError(f"C-string VA 0x{va:08x} not mapped in {self.path.name}")

    def read_u32(self, va: int) -> int:
        return struct.unpack("<I", self.read_va(va, 4))[0]


# ============================================================================
# IMX461 Slot Verification (pure-Python port of gfx_pro_verify_imx461_slot)
# ============================================================================


def verify_imx461_slots(
    ram: bytes,
    table_addr: int = IMX461_SLOT_TABLE_ADDR,
    expectations: Tuple[Tuple[int, int], ...] = IMX461_SLOT_EXPECTATIONS,
) -> bool:
    """Verify all expected IMX461 mode-table slot reg01 bytes in unpacked firmware RAM."""
    if table_addr == 0 or (table_addr & 3) != 0:
        return False
    for slot, expected_reg01 in expectations:
        if slot >= 25:
            return False
        base = table_addr + slot * IMX461_SLOT_STRIDE
        if base + IMX461_SLOT_STRIDE > len(ram):
            return False
        matched = False
        for i in range(255):
            reg, val = struct.unpack_from("<II", ram, base + i * 8)
            if reg == 0x00001:
                matched = val == expected_reg01
                break
        if not matched:
            return False
    return True


# ============================================================================
# Native 53-Table Menu Arena Builder (pure-Python port of pro_native_menus.c)
# ============================================================================


@dataclass
class MenuBuildResult:
    menu_arena: bytes
    shared_state: bytes
    table_patches: List[Dict[str, str]]
    table_headers: Dict[str, bytes]
    str_pool_used: int
    parent_count: int


def _intern_str_pool(
    pool: bytearray,
    used_ref: List[int],
    pool_base_va: int,
    text: str | None,
) -> int:
    if text is None:
        return 0
    raw = text.encode("ascii")
    length = len(raw)
    used = used_ref[0]
    off = 0
    while off < used:
        nul = pool.index(0, off, used)
        clen = nul - off
        if clen == length and pool[off:nul] == raw:
            return pool_base_va + off
        off = nul + 1
    if length + 1 > (MENU_STR_POOL_CAP - used):
        raise ValueError(f"menu string pool overflow ({used} + {length + 1} > {MENU_STR_POOL_CAP})")
    pool[used : used + length] = raw
    pool[used + length] = 0
    used_ref[0] = used + length + 1
    return pool_base_va + used


def _read_opt_list(elf: Elf32Image, sym: str, count: int) -> List[Tuple[str, str]]:
    base = elf.syms[sym]
    out: List[Tuple[str, str]] = []
    for i in range(count):
        s_ptr, l_ptr = struct.unpack("<II", elf.read_va(base + i * 8, 8))
        out.append((elf.read_cstr(s_ptr) or "", elf.read_cstr(l_ptr) or ""))
    return out


def _read_fsim_opts(elf: Elf32Image) -> List[Tuple[str, str, str, str, int, int, int, int, int, int]]:
    base = elf.syms["k_pro_fsim_opts"]
    out = []
    for i in range(PRO_FSIM_VAL_COUNT):
        vals = struct.unpack("<10I", elf.read_va(base + i * 40, 40))
        out.append((
            elf.read_cstr(vals[0]) or "",
            elf.read_cstr(vals[1]) or "",
            elf.read_cstr(vals[2]) or "",
            elf.read_cstr(vals[3]) or "",
            vals[4], vals[5], vals[6], vals[7], vals[8], vals[9],
        ))
    return out


def _read_subj_opts(elf: Elf32Image) -> List[Tuple[int, str, str]]:
    base = elf.syms["k_pro_subj_opts"]
    out = []
    for i in range(PRO_SUBJ_VAL_COUNT):
        item_val, s_ptr, r_ptr = struct.unpack("<III", elf.read_va(base + i * 12, 12))
        out.append((item_val, elf.read_cstr(s_ptr) or "", elf.read_cstr(r_ptr) or ""))
    return out


def build_menu_arena(
    ram: bytes,
    elf_path: Path,
    arena_size: int,
    shared_size: int,
) -> MenuBuildResult:
    """
    Build menu_arena.bin, shared_state.bin, and all 53 MenuTable header patch words
    purely in Python from the user's in-memory unpacked firmware RAM + Slot A ELF.
    """
    elf = Elf32Image(elf_path)
    syms = elf.syms

    if arena_size > MENU_ARENA_SIZE:
        raise ValueError(f".pro_menu_tables too big: {arena_size} > {MENU_ARENA_SIZE}")

    # Locate exact .pro_menu_tables symbol VAs inside the ELF
    va_parent_backups = syms["g_parent_backups"]
    va_str_used = syms["g_menu_str_used"]
    va_child_tables = syms["g_child_tables"]
    va_child_entries = syms["g_child_entries"]
    va_child_props = syms["g_child_props"]
    va_str_pool = syms["g_menu_str_pool"]
    va_parent_entries = syms["g_parent_entries"]
    va_parent_props = syms["g_parent_props"]

    # Read descriptor tables directly from ELF .rodata (always stays in sync with C!)
    k_menus_va = syms["k_pro_menus"]
    k_menus: List[Tuple[int, ...]] = []
    for m in range(PRO_DGRP_COUNT):
        row = struct.unpack("<BBBBHHIIII", elf.read_va(k_menus_va + m * 24, 24))
        k_menus.append(row)

    k_parents_va = syms["k_parent_specs"]
    k_parents: List[Tuple[int, ...]] = []
    for p in range(PARENT_COUNT):
        row = struct.unpack("<IHHIBBH", elf.read_va(k_parents_va + p * 16, 16))
        k_parents.append(row)

    k_opts_va = syms["k_pro_opts"]
    k_opts_count = elf.sym_sizes["k_pro_opts"] // 8
    k_opts = _read_opt_list(elf, "k_pro_opts", k_opts_count)
    k_ps_opts = _read_opt_list(elf, "k_pro_ps_opts", PRO_PS_VAL_COUNT)
    k_fsim_opts = _read_fsim_opts(elf)
    k_subj_opts = _read_subj_opts(elf)
    k_mfa_opts = _read_opt_list(elf, "k_pro_mfa_opts", PRO_MFA_VAL_COUNT)
    k_dr_opts = _read_opt_list(elf, "k_pro_dr_opts", PRO_DR_VAL_COUNT)
    k_drp_opts = _read_opt_list(elf, "k_pro_drp_opts", PRO_DRP_VAL_COUNT)
    if "k_pro_skin_opts" in syms:
        k_skin_opts = _read_opt_list(elf, "k_pro_skin_opts", PRO_SKIN_VAL_COUNT)
    else:
        k_skin_opts = [("AI", "AI SKIN PRO")]
    k_raw_rec_opts = _read_opt_list(elf, "k_pro_raw_rec_opts", PRO_RAW_REC_VAL_COUNT)
    k_raw_bit_opts = _read_opt_list(elf, "k_pro_raw_bit_opts", PRO_RAW_BIT_VAL_COUNT)
    k_mov_pix_opts = _read_opt_list(elf, "k_pro_mov_pix_opts", PRO_MOV_PIX_VAL_COUNT)
    k_mov_fps_opts = _read_opt_list(elf, "k_pro_mov_fps_opts", PRO_MOV_FPS_VAL_COUNT)
    k_mov_br_opts = _read_opt_list(elf, "k_pro_mov_br_opts", PRO_MOV_BR_VAL_COUNT)

    # Mutable arena image mirroring .pro_menu_tables (0x00860000 .. +arena_size)
    arena = bytearray(arena_size)
    str_pool = bytearray(MENU_STR_POOL_CAP)
    str_used_ref = [0]

    def intern(text: str | None) -> int:
        return _intern_str_pool(str_pool, str_used_ref, va_str_pool, text)

    def write_arena(va: int, data: bytes) -> None:
        off = va - MENU_ARENA_BASE
        arena[off : off + len(data)] = data

    def write_entry(va: int, item_val: int, sub_tbl: int) -> None:
        write_arena(va, struct.pack("<II", item_val, sub_tbl))

    def write_props(va: int, words: List[int] | Tuple[int, ...]) -> None:
        write_arena(va, struct.pack("<12I", *words))

    sentinel_props = (FUJI_PROPS_SENTINEL_WORD,) * 12
    zero_props = (0,) * 12

    # 1. Build child tables (exact order matching build_child_tables() in pro_native_menus.c)
    cursor = 0
    for m in range(PRO_DGRP_COUNT):
        (
            parent_idx, opt_count, _default_val, _parent_val,
            opt_offset, disp_grp, _icon_id, child_icon_base,
            _row_ptr, title_ptr,
        ) = k_menus[m]
        ps = k_parents[parent_idx]
        tbl_addr, _, _, _, exp_root, exp_kind, _ = ps

        ent_va = va_child_entries + cursor * 8
        prp_va = va_child_props + cursor * 48
        ipp = 7 if exp_kind == 13 else 8
        # FujiMenuTable (32 B): u16 root, u16 type, u16 dgrp, u16 pad06, u32 ipp, u32 flags,
        #                       u32 parent, u32 entries, u32 props48, u32 tbl_id
        tbl_bytes = struct.pack(
            "<HHHHIIIIII",
            exp_root, exp_kind, disp_grp, 0,
            ipp, 0, tbl_addr, ent_va, prp_va, PRO_CHILD_TID_BASE + m,
        )
        write_arena(va_child_tables + m * 32, tbl_bytes)

        title_str = elf.read_cstr(title_ptr)
        for k in range(opt_count):
            s_lbl, l_lbl = k_opts[opt_offset + k]
            write_entry(ent_va + k * 8, k, 0)
            w = [0] * 12
            if exp_kind == 13:
                w[1] = child_icon_base + k
                w[3] = intern(title_str)
                w[4] = intern(l_lbl)
            elif exp_kind == 8:
                sl = intern(s_lbl)
                w[1] = sl
                w[2] = sl
            else:
                w[1] = intern(s_lbl)
                w[2] = intern(l_lbl)
            write_props(prp_va + k * 48, w)

        write_entry(ent_va + opt_count * 8, FUJI_MENU_SENTINEL_VAL, 0)
        write_props(prp_va + opt_count * 48, sentinel_props)
        cursor += opt_count + 1

    # 2. Extend all 53 parent tables (exact order matching extend_single_parent())
    backups: List[Tuple[int, int, int, int, int, int, int]] = []
    table_patches: List[Dict[str, str]] = []
    table_headers: Dict[str, bytes] = {}

    for p_idx in range(PARENT_COUNT):
        tbl_addr, pool_offset, pool_cap, header_msg_id, exp_root, exp_kind, exp_dgrp = k_parents[p_idx]
        hdr_raw = ram[tbl_addr : tbl_addr + 32]
        r_root, r_kind, r_dgrp, _r_pad, r_ipp, r_flags, r_parent, r_ent, r_prp, r_tid = struct.unpack(
            "<HHHHIIIIII", hdr_raw
        )
        if r_root != exp_root or r_kind != exp_kind or r_dgrp != exp_dgrp or r_ent == 0 or r_prp == 0:
            raise ValueError(
                f"Parent table {p_idx} ({NATIVE_MENU_TABLE_NAMES[p_idx]}) @ 0x{tbl_addr:08x} "
                f"header mismatch: got ({r_root},{r_kind},0x{r_dgrp:x}), expected ({exp_root},{exp_kind},0x{exp_dgrp:x})"
            )

        dst_ent_va = va_parent_entries + pool_offset * 8
        dst_prp_va = va_parent_props + pool_offset * 48
        new_ipp = r_ipp

        if p_idx in STOCK_UNPATCHED_PARENTS:
            # v0.1.0 zero-placebo: leave MOVIE FILE FORMAT (0x40D) 100% stock (n=3).
            backups.append((tbl_addr, r_ent, r_prp, 3, 3, r_ipp & 0xFF, 0))
            continue

        if p_idx in SHARED_TWIN_BASE:
            base_idx = SHARED_TWIN_BASE[p_idx]
            b_tbl_addr, b_orig_ent, b_orig_prp, b_orig_n, b_new_n, _, _ = backups[base_idx]
            if p_idx == PARENT_PS_ALT:
                if b_orig_n == 0 or b_orig_n + 1 >= pool_cap:
                    raise ValueError("PARENT_PS_ALT pool overflow")
                sent_val = struct.unpack_from("<I", ram, r_ent + b_orig_n * 8)[0]
                if sent_val != FUJI_MENU_SENTINEL_VAL:
                    raise ValueError("PARENT_PS_ALT missing sentinel")
                for i in range(b_orig_n):
                    if ram[r_ent + i * 8 : r_ent + (i + 1) * 8] != ram[b_orig_ent + i * 8 : b_orig_ent + (i + 1) * 8]:
                        raise ValueError("PARENT_PS_ALT entry mismatch vs PARENT_PIXEL_SHIFT")
                    if ram[r_prp + i * 48 : r_prp + (i + 1) * 48] != ram[b_orig_prp + i * 48 : b_orig_prp + (i + 1) * 48]:
                        raise ValueError("PARENT_PS_ALT props48 mismatch vs PARENT_PIXEL_SHIFT")
            elif r_ent != b_orig_ent or r_prp != b_orig_prp:
                raise ValueError(
                    f"Shared twin table {p_idx} ({NATIVE_MENU_TABLE_NAMES[p_idx]}) ptr mismatch vs base {base_idx}"
                )
            backups.append((tbl_addr, r_ent, r_prp, b_orig_n, b_new_n, r_ipp & 0xFF, 0))
            new_hdr = struct.pack(
                "<HHHHIIIIII",
                r_root, r_kind, r_dgrp, _r_pad, new_ipp, r_flags, r_parent, dst_ent_va, dst_prp_va, r_tid,
            )
            table_headers[NATIVE_MENU_TABLE_NAMES[p_idx]] = new_hdr
        else:
            stock_n = 0
            while stock_n + 1 < pool_cap:
                iv = struct.unpack_from("<I", ram, r_ent + stock_n * 8)[0]
                if iv == FUJI_MENU_SENTINEL_VAL:
                    break
                stock_n += 1
            if struct.unpack_from("<I", ram, r_ent + stock_n * 8)[0] != FUJI_MENU_SENTINEL_VAL:
                raise ValueError(f"Parent table {p_idx} missing sentinel within cap {pool_cap}")

            # Copy stock entries & props48 verbatim
            for i in range(stock_n):
                e_bytes = ram[r_ent + i * 8 : r_ent + (i + 1) * 8]
                p_bytes = ram[r_prp + i * 48 : r_prp + (i + 1) * 48]
                write_arena(dst_ent_va + i * 8, e_bytes)
                write_arena(dst_prp_va + i * 48, p_bytes)

            # Relabel AF/MF row 8 (0x1C) and Movie AF/MF row 4 (0x1D)
            if p_idx == PARENT_AFMF and stock_n > 8:
                if struct.unpack_from("<I", ram, r_ent + 8 * 8)[0] == 0x001C:
                    pw = list(struct.unpack_from("<12I", ram, r_prp + 8 * 48))
                    pw[1] = intern("SUBJECT DETECTION SETTING")
                    write_props(dst_prp_va + 8 * 48, pw)
            elif p_idx == PARENT_MOV_AFMF and stock_n > 4:
                if struct.unpack_from("<I", ram, r_ent + 4 * 8)[0] == 0x001D:
                    pw = list(struct.unpack_from("<12I", ram, r_prp + 4 * 48))
                    pw[1] = intern("SUBJECT DETECTION SETTING")
                    write_props(dst_prp_va + 4 * 48, pw)

            n = stock_n
            if p_idx == PARENT_PIXEL_SHIFT:
                for k in range(PRO_PS_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_PIXEL_SHIFT overflow")
                    write_entry(dst_ent_va + n * 8, PRO_PS_VAL_BASE + k, 0)
                    w = [0] * 12
                    w[1] = PRO_ICON_PS4 + k
                    w[3] = intern("PRO PIXEL SHIFT")
                    w[4] = intern(k_ps_opts[k][1])
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_FS_SETTINGS, PARENT_FS_FN_QUICK):
                for k in range(PRO_FSIM_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_FS overflow")
                    _sl, row_lbl, long_lbl, _qt, rail_ic, b36_ic, s36_ic, *_ = k_fsim_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_FSIM_VAL_BASE + k, 0)
                    w = [0] * 12
                    w[0] = FUJI_MSG_HDR_FILM_SIM
                    w[1] = rail_ic if p_idx == PARENT_FS_SETTINGS else 0
                    w[2] = intern(row_lbl)
                    w[3] = intern(long_lbl)
                    w[4] = b36_ic
                    w[6] = s36_ic
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx == PARENT_FS_QMENU:
                for k in range(PRO_FSIM_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_FS_QMENU overflow")
                    qtitle = k_fsim_opts[k][3]
                    q80_ic = k_fsim_opts[k][9]
                    write_entry(dst_ent_va + n * 8, PRO_FSIM_VAL_BASE + k, 0)
                    w = [0] * 12
                    w[0] = intern(qtitle)
                    w[4] = q80_ic
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_FACE_EYE, PARENT_FACE_EYE_FN, PARENT_MOV_FACE_EYE, PARENT_MOV_FACE_EYE_FN):
                subj_hdr = intern("SUBJECT DETECTION SETTING")
                if p_idx in (PARENT_FACE_EYE, PARENT_MOV_FACE_EYE):
                    for i in range(stock_n):
                        pw = list(struct.unpack_from("<12I", ram, r_prp + i * 48))
                        pw[0] = subj_hdr
                        write_props(dst_prp_va + i * 48, pw)
                for k in range(PRO_SUBJ_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_FACE_EYE overflow")
                    item_val, s_lbl, r_lbl = k_subj_opts[k]
                    write_entry(dst_ent_va + n * 8, item_val, 0)
                    w = [0] * 12
                    w[0] = subj_hdr
                    w[1] = intern(s_lbl)
                    w[2] = intern(r_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_MF_ASSIST, PARENT_MOV_MF_ASSIST):
                mfa_hdr = struct.unpack_from("<I", ram, r_prp)[0] if stock_n > 0 else 0x456
                for k in range(PRO_MFA_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_MF_ASSIST overflow")
                    s_lbl, l_lbl = k_mfa_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_MFA_VAL_BASE + k, 0)
                    w = [0] * 12
                    w[0] = mfa_hdr
                    w[1] = intern(s_lbl)
                    w[2] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_DRANGE_SET, PARENT_DRANGE_FN, PARENT_DRANGE_Q):
                for k in range(PRO_DR_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_DRANGE overflow")
                    s_lbl, l_lbl = k_dr_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_DR_VAL_BASE + k, 0)
                    w = [0] * 12
                    if p_idx == PARENT_DRANGE_Q:
                        w[0] = intern(s_lbl)
                    else:
                        w[1] = PRO_ICON_DR800 if p_idx == PARENT_DRANGE_SET else intern(s_lbl)
                        w[2] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_DRP_SET, PARENT_DRP_FN, PARENT_DRP_Q):
                for k in range(PRO_DRP_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_DRP overflow")
                    s_lbl, l_lbl = k_drp_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_DRP_VAL_BASE + k, 0)
                    w = [0] * 12
                    if p_idx == PARENT_DRP_Q:
                        w[0] = intern(s_lbl)
                    else:
                        w[1] = intern(s_lbl)
                        w[2] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_SKIN_SET, PARENT_SKIN_FN, PARENT_SKIN_Q):
                for k in range(PRO_SKIN_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_SKIN overflow")
                    s_lbl, l_lbl = k_skin_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_SKIN_VAL_BASE + k, 0)
                    w = [0] * 12
                    if p_idx == PARENT_SKIN_Q:
                        w[0] = intern(s_lbl)
                    else:
                        w[1] = intern(s_lbl)
                        w[2] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx == PARENT_RAW_REC:
                for k in range(PRO_RAW_REC_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_RAW_REC overflow")
                    s_lbl, l_lbl = k_raw_rec_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_RAW_REC_VAL_BASE + k, 0)
                    w = [0] * 12
                    w[0] = 0xB95
                    w[1] = intern(s_lbl)
                    w[2] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx == PARENT_RAW_BIT:
                for k in range(PRO_RAW_BIT_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_RAW_BIT overflow")
                    s_lbl, l_lbl = k_raw_bit_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_RAW_BIT_VAL_BASE + k, 0)
                    w = [0] * 12
                    w[0] = 0xB95
                    w[1] = intern(s_lbl)
                    w[2] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx == PARENT_TOUCH_SET:
                if n + 1 >= pool_cap:
                    raise ValueError("PARENT_TOUCH_SET overflow")
                write_entry(dst_ent_va + n * 8, PRO_TOUCH_SET_VAL, va_child_tables + PRO_MENU_TOUCH_IN_MENUS * 32)
                w = [0] * 12
                w[0] = 0x933
                w[2] = intern("TOUCH IN MENUS")
                write_props(dst_prp_va + n * 48, w)
                n += 1
            elif p_idx in (PARENT_MOV_PIXEL, PARENT_MOV_PIXEL_Q):
                for k in range(PRO_MOV_PIX_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_MOV_PIXEL overflow")
                    s_lbl, l_lbl = k_mov_pix_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_MOV_PIX_VAL_BASE + k, 0)
                    w = [0] * 12
                    if p_idx == PARENT_MOV_PIXEL_Q:
                        w[0] = intern(s_lbl)
                        w[4] = 0xFF00097E
                    else:
                        w[0] = 0x981
                        w[2] = intern(s_lbl)
                        w[3] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_MOV_FPS, PARENT_MOV_FPS_Q):
                for k in range(PRO_MOV_FPS_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_MOV_FPS overflow")
                    s_lbl, l_lbl = k_mov_fps_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_MOV_FPS_VAL_BASE + k, 0)
                    w = [0] * 12
                    if p_idx == PARENT_MOV_FPS_Q:
                        w[0] = intern(s_lbl)
                        w[4] = 0xFF000981
                    else:
                        w[0] = 0x981
                        w[2] = intern(s_lbl)
                        w[3] = intern(l_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_MOV_BITRATE, PARENT_MOV_BITRATE_Q):
                for k in range(PRO_MOV_BR_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_MOV_BITRATE overflow")
                    s_lbl, l_lbl = k_mov_br_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_MOV_BR_VAL_BASE + k, 0)
                    w = [0] * 12
                    if p_idx == PARENT_MOV_BITRATE_Q:
                        w[0] = intern(s_lbl)
                        w[4] = 0xFF000987
                    else:
                        lbl = intern(l_lbl)
                        w[0] = 0x981
                        w[2] = lbl
                        w[3] = lbl
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            else:
                for m in range(PRO_DGRP_COUNT):
                    (
                        m_parent, _oc, _dv, m_pval, _oo, _dg, m_icon, _cib, m_row_ptr, _tp
                    ) = k_menus[m]
                    if m_parent != p_idx and not (p_idx == PARENT_DRIVE_ALT and m_parent == PARENT_DRIVE):
                        continue
                    if m not in VISIBLE_MENU_IDS:
                        continue
                    if n + 1 >= pool_cap:
                        raise ValueError(f"Parent table {p_idx} overflow")
                    child_va = va_child_tables + m * 32
                    w = [0] * 12
                    if p_idx in (PARENT_DRIVE, PARENT_DRIVE_ALT):
                        write_entry(dst_ent_va + n * 8, m_pval, child_va)
                        w[1] = m_icon
                    elif exp_kind == 8:
                        iv = m_pval if p_idx in (PARENT_POWER_MGMT, PARENT_CONNECTION) else (PRO_ITEM_VAL_BASE + m)
                        write_entry(dst_ent_va + n * 8, iv, child_va)
                        w[0] = header_msg_id
                        w[2] = intern(elf.read_cstr(m_row_ptr))
                    else:
                        write_entry(dst_ent_va + n * 8, PRO_ITEM_VAL_BASE + m, child_va)
                        w[0] = header_msg_id
                        w[1] = intern(elf.read_cstr(m_row_ptr))
                    write_props(dst_prp_va + n * 48, w)
                    n += 1

            write_entry(dst_ent_va + n * 8, FUJI_MENU_SENTINEL_VAL, 0)
            write_props(dst_prp_va + n * 48, sentinel_props)

            if p_idx in (PARENT_DRIVE, PARENT_DRIVE_ALT):
                new_ipp = n if n <= 10 else 10
            backups.append((tbl_addr, r_ent, r_prp, stock_n, n, r_ipp & 0xFF, 0))
            new_hdr = struct.pack(
                "<HHHHIIIIII",
                r_root, r_kind, r_dgrp, _r_pad, new_ipp, r_flags, r_parent, dst_ent_va, dst_prp_va, r_tid,
            )
            table_headers[NATIVE_MENU_TABLE_NAMES[p_idx]] = new_hdr

        # Emit patch words matching build_unified_mod.py verbatim
        name = NATIVE_MENU_TABLE_NAMES[p_idx]
        fields = (
            [("items_per_page", 0x08), ("entries", 0x14), ("props48", 0x18)]
            if name in ("drive", "drive_alt")
            else [("entries", 0x14), ("props48", 0x18)]
        )
        for field_name, field_off in fields:
            w_addr = tbl_addr + field_off
            orig = struct.unpack_from("<I", ram, w_addr)[0]
            new_w = struct.unpack_from("<I", new_hdr, field_off)[0]
            if field_name != "items_per_page" and not (MENU_ARENA_BASE <= new_w < MENU_ARENA_LIMIT):
                raise ValueError(f"MenuTable {name}.{field_name} ptr 0x{new_w:08x} outside menu arena")
            table_patches.append({
                "name": f"menu_tbl_{name}_{field_name}",
                "address": hex(w_addr),
                "old": hex(orig),
                "new": hex(new_w),
            })

    # Write string pool, used count, and backup table
    write_arena(va_str_pool, bytes(str_pool))
    write_arena(va_str_used, struct.pack("<I", str_used_ref[0]))
    for idx, bk in enumerate(backups):
        write_arena(va_parent_backups + idx * 16, struct.pack("<IIIBBBB", *bk))

    # Zero-tolerance A/B isolation gate: ZERO Slot A/B pointers inside menu_arena!
    for off in range(0, len(arena) - 3, 4):
        w = struct.unpack_from("<I", arena, off)[0]
        if (SLOT_A_BASE <= w < SLOT_A_BASE + SLOT_A_PHYS_SIZE) or (
            SLOT_B_BASE <= w < SLOT_B_BASE + SLOT_B_PHYS_SIZE
        ):
            raise ValueError(f"menu_arena contains forbidden Slot A/B ptr 0x{w:08x} @ 0x{MENU_ARENA_BASE + off:08x}")

    # Build initial persistent shared_state.bin (matches gfx_pro_native_menus_install + gfx_pro_ui_theme_init)
    shared = bytearray(max(shared_size, 64))
    ms_off = syms["g_pro_menu_state"] - SHARED_STATE_BASE
    struct.pack_into("<IIIII", shared, ms_off, PRO_MENU_STATE_MAGIC, 1, 0, 0, 0)
    for m in range(PRO_DGRP_COUNT):
        shared[ms_off + 20 + m] = k_menus[m][2]  # default_val
    th_off = syms["g_pro_ui_theme"] - SHARED_STATE_BASE
    shared[th_off : th_off + 4] = bytes((0, 0, 164, 194))

    return MenuBuildResult(
        menu_arena=bytes(arena),
        shared_state=bytes(shared),
        table_patches=table_patches,
        table_headers=table_headers,
        str_pool_used=str_used_ref[0],
        parent_count=len(table_headers),
    )
