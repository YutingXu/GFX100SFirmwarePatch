"""
Pure-Python GFX100S 2.13 IMX461 Slot Verifier & Native Menu Arena Builder.

Replaces the two build-time emulator invocations (`gfx_pro_mod_init` and
`gfx_pro_native_menus_install`) with pure Python 3.10+ stdlib operating strictly
on the user's in-memory unpacked firmware image and the linked Slot A ELF.

Zero external dependencies, zero hardcoded user paths, zero bundled ROM structs.

SPDX-License-Identifier: GPL-2.0-only
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import struct
from typing import Dict, Iterable, List, Tuple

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

PRO_SUBJ_ICON_DGRP_BASE = 0x0828
PRO_SUBJ_ICON_TID_BASE = 0x0280
FUJI_TBL_FACE_EYE_ADDR = 0x01533060
PRO_DGRP_COUNT = 56
PRO_VALUE_COUNT = 55  # COLOUR PIPELINE has no byte of its own
PRO_MENU_COLOUR_PIPELINE, FUJI_ITEM_FILM_SIM, FUJI_ITEM_SUBJECT = 55, 0x24, 0x1C
PRO_CHILD_TID_BASE = 1300
PRO_ITEM_VAL_BASE = 0x0300
PRO_PS_VAL_BASE = 5
PRO_PS_VAL_COUNT = 2
PRO_DRV_VAL_BASE = 0x0020
PRO_FSIM_VAL_BASE = 0x0020
PRO_FSIM_VAL_COUNT = 6
PRO_SUBJ_VAL_COUNT = 4  # rows shown, PRO_SUBJ_ROWS in pro_native_menus.h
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
PARENT_PLAYBACK = 8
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
PARENT_MOV_FS_SETTINGS = 53
PARENT_MOV_FS_MYMENU = 54
PARENT_MOV_FS_FN_QUICK = 55
PARENT_MOV_FS_OPTIMIZED = 56
PARENT_MOV_FS_QMENU = 57
PARENT_CONV_FILM = 58
PARENT_TIME_CODE = 59
PARENT_USER_SETUP = 60
PARENT_COUNT = 61

PRO_JOINED = 0x10   # choice v of the setting that is folded into this row
PRO_BLOCKED = 0x40  # names the setting that greys this row, never listed
PRO_REFUSED = 0x80  # LOADING, or why a file was refused, never listed
JOINED_ROWS = {16: 15, 35: 36}  # row: folded setting, as joined_menu() in pro_native_menus.c

PRO_MENU_TOUCH_IN_MENUS = 46

# Rows that are Drive modes (pro_menu_drive.inc), and pro_menu_places.h.
DRIVE_ROWS = frozenset({0})
PLACE_TOP, PLACE_END = 0xFFFE, 0xFFFF
# The stock lists that take choices of ours (pro_menu_fold.h), by group: table, root, kind. The twins of one list
# (its button, the menu, My Menu, Fn, Q) all get them.
FOLD_TABLES = {
    0x609: ((0x01500BE8, 3, 13), (0x014FAF88, 3, 13)),                                  # BKT
    0x5E0: ((0x01501138, 3, 13), (0x014FB4D8, 3, 13)),                                  # MULTI EXPOSURE
    0x5E1: ((0x01554840, 137, 11), (0x01554860, 137, 11), (0x01511EE0, 36, 3), (0x015285F8, 4, 2)),     # SHUTTER TYPE
    0x40D: ((0x0154EFF8, 152, 11), (0x0154F018, 152, 11)),                              # FILE FORMAT
}
PRO_FOLD_VAL = 0x60

# The stock row above each autofocus option, by its name. Without a line here: SUBJECT DETECTION SETTING.
AF_OPTION_PLACES = {"AF-S SWEEP": 0x45, "AF-C PREDICT": 0x47}       # AF MODE, AF-C CUSTOM SETTINGS
AF_OPTION_ORDER = ("AF-S SWEEP", "AF-C PREDICT", "PEOPLE FINDER", "EYE CHOICE", "EYE RETRY", "SUBJECT HOLD")

# Playback test groups have dedicated action IDs. Keep them independent
# from normal, persistent camera settings and the five subject icons.
TRIAL_FIRST = 0x811
TRIAL_PARENT = PRO_ITEM_VAL_BASE + PRO_DGRP_COUNT
TRIAL_TABLE_BYTES = 768
# Autofocus options in AF/MF SETTING. Matches pro_af_options.h.
AF_OPTION_FIRST, AF_OPTION_PARENT, AF_OPTION_TABLE_BYTES = 0x820, 0x350, 320
AF_OPTIONS = (
    ("AF-S SWEEP", (("STOCK", "STOCK SWEEP"), ("FAST", "FAST SWEEP (4)"), ("MAX", "FASTEST SWEEP (3)"))),
    ("EYE RETRY", (("OFF", "OFF"), ("ON", "SEARCH TWICE"))),
    ("EYE CHOICE", (("STOCK", "STOCK CHOICE"), ("NEAR", "NEAR EYE"), ("FAR", "FAR EYE"))),
    ("SUBJECT HOLD", (("OFF", "OFF"), ("ON", "KEEP SAME SUBJECT"))),
    ("AF-C PREDICT", (("STOCK", "STOCK PREDICTION"), ("SHORT", "SHORT PREDICTION"))),
)
PEOPLE_OPTION = ("PEOPLE FINDER", (("OFF", "OFF"), ("ON", "ON EXPERIMENTAL")))      # only with "people"
LOOK_OPTION = ("SECOND LOOK", (("OFF", "OFF"), ("ON", "ON EXPERIMENTAL")))         # the last one, only with "second_look"
TRIAL_GROUPS = (
    ("MOVIE TEST", (
        ("4K 4:3", "3840 X 2880 OPEN GATE"),
        ("2.9K", "2880 X 2160 OPEN GATE"),
        ("4K 1:1", "3840 X 2160 CENTER CROP"),
        ("75P", "1920 X 1080 AT 75P"),
        ("120P", "1280 X 720 AT 120P"),
        ("SYNC", "SYNCHRO SCAN"),
        ("SQUEEZE", "ANAMORPHIC DESQUEEZE"),
        ("BREATH", "BREATHING AND T STOP"),
    )),
    ("RAW TEST", (
        *((f"ND{n}", f"LIVE ND {n} FRAMES") for n in (2,4,8,16,32,64)),
        ("DGO", "DUAL GAIN FUSION"),
        ("GND", "ALL FIVE GRADIENTS"),
    )),
    ("IMAGE TEST", (
        ("HDR", "ULTRA HDR JPEG"),
        ("HEIF", "HLG AND PQ HEIF"),
        ("I.Q.", "EXTENDED IQ AND CLARITY"),
        ("RECIPE", "CUSTOM FILM RECIPE"),
        ("LENS", "ADAPTED LENS PROFILE"),
        ("MIRROR", "HDR AND SDR MIRROR"),
    )),
    ("ASSIST TEST", (
        ("SHIFT", "PIXEL SHIFT WAIT"),
        ("FRAME", "SURROUND VIEW"),
        ("LEVEL", "LEVEL AND TELEMETRY"),
        ("LTC", "TIMECODE AND LTC"),
        ("ANGLE", "SHUTTER ANGLE"),
        ("EYE", "EYE AF PAIRS"),
        ("LEVEL+", "KEYSTONE AND SHAKE METER"),
        ("BLINK", "EYE SHARPNESS AND BLINK"),
    )),
    ("MEDIA TEST", (
        ("DNG", "12 BIT PACKING"),
        ("RAW", "RAW 10 BIT HEADER"),
        ("MJPEG", "MJPEG BUFFER SIZE"),
        ("LOG", "LOG COLOR TAGS"),
        ("AUDIO", "AUDIO MONITOR"),
        ("SCOPES", "SCOPES AND EXPOSURE"),
        ("PIP", "DIRECTOR PICTURE IN PICTURE"),
        ("PRE", "PRE SHOT RING"),
    )),
    ("SYSTEM TEST", (
        ("WAKE", "LENS WAKE CACHE"),
        ("USB", "USB VIEW AND BURST"),
        ("MTP", "MTP PACKET SIZES"),
        ("SLOTS", "CARD CACHE SIZES"),
        ("FOCUS", "PLAYBACK FOCUS CROP"),
    )),
    ("STACK TEST", (
        ("SHIFT4", "FOUR SHOT PIXEL SHIFT"),
        ("DRIZZLE", "EIGHT FRAME DRIZZLE"),
        ("BRACKET", "FOCUS AND AE BRACKETS"),
        ("FOCUS", "FOCUS STACK"),
        ("TRAILS", "STAR TRAILS"),
        ("NR", "HANDHELD NOISE REDUCTION"),
        ("HDR+", "EIGHT FRAME RAW MERGE"),
        ("ASTRO", "SKY AND GROUND STACK"),
    )),
    ("CONTROL TEST", (
        ("TRAP", "CAMERA TRAP TRIGGER"),
        ("RACK", "FOCUS RACK AND LIMITS"),
        ("BULB", "BULB TIMER"),
        ("RECALL", "HOLD FN TO RECALL"),
        ("DUAL", "EXPOSURE AND SHADOW DIALS"),
        ("STAR", "STAR FOCUS SWEEP"),
        ("SNAP", "HYPERFOCAL SNAP FOCUS"),
        ("FLASH", "FLASH SYNC WINDOW"),
    )),
    ("BURST TEST", (
        ("C30", "PRECAPTURE 30 FPS S08"),
        ("S03", "S03 PRECAPTURE"),
        ("S02", "S02 PRECAPTURE"),
        ("EARLY", "EARLY SHUTTER PRESS"),
        ("CANCEL", "CANCEL AND REARM"),
        ("DROP", "STALE AND MISSING FRAMES"),
        ("BUSY", "OUTPUT BUSY"),
        ("C30 DNG", "PRETRIGGER DNG"),
    )),
    ("ROUTE TEST", (
        ("RAW12", "12 BIT FRAME INPUT"),
        ("SD", "SD WRITE SIMULATION"),
        ("USB", "USB HOST RECEIVER MODEL"),
        ("SSD", "USB SSD WRITE SIMULATION"),
        ("INVALID", "REJECT INVALID FRAMES"),
        ("FULL", "WRITER BACKPRESSURE"),
        ("ABORT", "INTERRUPTED TRANSFER"),
        ("RATE", "UHD RAW PAYLOAD RATES"),
    )),
    ("CODEC TEST", (
        ("FR10", "LOSSLESS RAW10 ENCODE"),
        ("UNPACK", "LOSSLESS RAW10 DECODE"),
        ("CDNG", "PACKED AND LOSSLESS DNG"),
        ("SEQ", "DNG FRAME SEQUENCE"),
        ("HD60", "1080P60 RAW10 ROW"),
        ("UHD24", "UHD 24P RAW10 ROW"),
        ("SHORT", "TRUNCATED INPUT"),
        ("LOSS", "LIMITS AND SAMPLE LOSS"),
    )),
    ("EXTRA TEST", (
        ("SHUTTER", "EXTENDED SHUTTER LIMITS"),
        ("MF", "MANUAL FOCUS GUIDE"),
        ("PREVIEW", "RAW PREVIEW CACHE"),
        ("POWER", "POWER OFF INTERLOCKS"),
        ("CLEAN", "CLEANING CYCLE POLICY"),
        ("GAIN", "DUAL GAIN MODES"),
        ("ES", "FAST ES READOUT"),
        ("IBIS", "IBIS AUTO LEVEL"),
    )),
    ("LSRAW TEST", (
        ("SOURCE", "RAW INPUT WIDTH CHECK"),
        ("4K LOSS", "UHD LOSSLESS SETUP"),
        ("4K RATE", "UHD LOSSY SETUP"),
        ("DEPTH", "COMPRESSOR DEPTH CODES"),
        ("PITCH", "ROW PADDING LIMIT"),
        ("OFFSET", "CROP ALIGNMENT LIMITS"),
        ("1080P", "FHD WINDOW SETUP"),
        ("CADENCE", "FRAME DEADLINE MODEL"),
    )),
    ("ALL TESTS", ()),
)

# Standalone entries need their processing hooks. Touch is folded into the
# stock Touch Screen Setting.
MENU_REQUIREMENTS = {
    0: {"held_frames"}, 1: {"multiframe"}, 9: {"held_frames"}, 19: {"held_frames"}, 20: {"held_frames"}, 2: {"stills"}, 4: {"hwlut"}, 5: {"picture"}, 22: {"picture", "card_files"}, 51: {"picture"}, 8: {"clarity_ahead"}, 23: {"es_short"}, 14: {"stills"}, 18: {"stills"},
    24: ({"mjpeg"}, {"movie_raw"}), 27: {"cinema", "hwlut"}, 28: {"cinema"}, 29: {"cinema"}, 31: {"audio_tc"}, 32: {"touch_exif"}, 33: {"audio_tc"}, 34: {"hdr_heif"},
    35: set(), 36: set(), 37: {"lcd_refresh"}, 38: set(), 39: {"turbo"}, 40: set(),
    41: set(), 47: set(), 13: {"shooting"}, 15: {"shooting"}, 16: {"shooting"},
    17: {"shooting"}, 21: {"shooting"}, 49: {"comms_diag"},
    55: {"hwlut"}, 12: {"af_capture"}, 30: set(), 42: set(), 43: set(), 44: set(), 45: set(), 52: set(),
}
VISIBLE_MENU_IDS = frozenset(MENU_REQUIREMENTS)
# With these groups the rows merge saved photos in RAW CONVERSION. They need nothing while shooting.
SERIES_ROWS = {0: "series_nd", 20: "series_trails", 9: "series_hdr", 19: "series_focus"}
SERIES_HOOKS = ("series_step",)
# Single options that need more than their row does, as (row, value).
OPTION_REQUIREMENTS = {(2, 3): {"uhdr"}, (5, 3): {"card_files"},
                       (24, 7): {"mjpeg"}, (24, 8): {"movie_raw"}, (24, 9): {"movie_raw"}, (24, 10): {"movie_raw"}, (49, 2): {"usb_ssd"}, (49, 3): {"usb_ssd"}}

# The calls that make each row work. A shown row must have an entry here and
# every one of its hooks installed, or the build stops.
_ASSIST = ("assist_osd_clear", "assist_osd_wait", "assist_frame_lock")
_OSD, _UI = ("lcdc1_live_osd_abgr",), ("soft_sleep_ui_event",)
_MULTI = ("multiframe", "soft_sleep_ui_event", "recbf_compress_raw")
_HELD = (*_MULTI, "multiframe_still", "multiframe_movie")
_TOPLCD = tuple(f"toplcd_flush_case{i}" for i in (6, 7, 8, 9))
_CARD = ("card_loader",)
_MIC = ("audio_int_drc2", "audio_int_drc3", "audio_int_drc5", "audio_int_drc1", "audio_int_drc4",
        "audio_int_step_drc3", "audio_int_step_drc4", "audio_ext_drc2", "audio_ext_drc3", "audio_ext_drc5",
        "audio_ext_drc1", "audio_ext_drc4", "audio_ext_gain_l", "audio_ext_gain_r")
MENU_HOOKS = {
    0: _HELD, 1: _MULTI, 9: _HELD, 19: _HELD, 20: _HELD, 2: ("jpeg_rc_param_get", "jpeg_hard_cap"),
    4: ("hwlut_get_count", "hwlut_get_ptr", "hwlut_enable"),
    12: _ASSIST, 30: ("assist_video_geometry",), 42: _ASSIST, 43: _ASSIST,
    44: (*_ASSIST, "assist_video_geometry"), 45: _ASSIST, 8: ("clarity_memory", "clarity_next_shot", "clarity_play_ready", "clarity_leave_shooting",
                   "clarity_mix_photo", "clarity_mix_live", "clarity_mix_live_end", "clarity_photo_joins"),
    13: _UI, 14: ("imx461_should_hcg",), 15: _UI, 16: _UI, 17: ("shoot_preshoot", "shoot_request"),
    18: ("psms_settle_eep", "psms_settled_a", "psms_settled_b", "psms_begin_a", "psms_begin_b"), 21: _UI,
    23: ("es_short_first", "es_short_read", "es_short_begin", "es_short_16_0", "es_short_16_1", "es_short_14_0", "es_short_14_1"),
    24: ("movie_mjpeg_copy", "movie_mjpeg_header"), 28: ("movie_shutter",), 29: ("movie_shutter",),
    27: ("hwlut_get_ptr", "hwlut_enable", "mov_mode_post_cfg", "natcolor_ccm", "natcolor_tone"), 31: (*_MIC, "wave_first", "audio_block"),
    32: ("pb_exif_tiff_parse", *_OSD), 33: ("wave_first", "audio_block"),
    5: ("natcolor_ccm", "natcolor_tone"), 22: ("lens_frame", "lens_radial", *_CARD), 51: ("raw_preview", "raw_save"),
    34: ("hdr_still_convert", "hdr_still_mark", "hdr_still_rgb", "hdr_still_save"),
    35: ("ui_theme_palette", "ui_theme_menu_allow"), 36: ("ui_theme_palette", *_OSD), 37: ("lcd_refresh_pick", "lcd_refresh_class", "lcd_refresh_line"), 38: _OSD,
    39: _TOPLCD, 40: _OSD, 41: _OSD, 47: ("fn_dispatch",), 48: ("usb_device_event",),
    49: ("mtp_read_done", "mtp_pick_first", "mtp_pick_next", "mtp_read_next"),
    55: ("natcolor_ccm", "natcolor_tone", "natcolor_chroma", "natcolor_film", "natcolor_photo", "bank_film"),
    52: ("clean_first", "clean_done"),
}
_SSD = ("ssd_capacity", "ssd_read", "ssd_write", "ssd_port_menu", "ssd_port_auto", "ssd_usb_run", "ssd_usb_stop")
OPTION_HOOKS = {(42, 6): ("assist_video_geometry",), (42, 7): ("assist_video_geometry",),
                (24, 7): ("movie_mjpeg_submit",), **{(24, v): ("movie_raw_release", "movie_raw_ring") for v in (8, 9, 10)},
                (2, 3): ("uhdr_raw_release", "uhdr_save"), (5, 3): ("natcolor_ccm", "natcolor_tone", *_CARD),
                (49, 2): _SSD, (49, 3): _SSD}
_TABLE = ("gate_watch_enter", "gate_watch_restore", "gate_pools_closed", "gate_params", "gate_rule", "gate_rec_now",
          "gate_rec_after_af", "gate_rec_service", "gate_rec_state")
# Choices added to stock lists, by the group that adds them.
FOLDED_HOOKS = {
    "hwlut": ("hwlut_film_sim_route", "natcolor_ccm", "natcolor_tone", "natcolor_chroma"),
    "picture": ("dr_offset", "dr_tag", "isp_params"),
    "dr800": ("meter_gain", "meter_step"),
    "stills": ("lsraw_cfg",), "touch_exif": ("touch_ui_recv", "tp_menu_gate"),
    # The bitrate rows. movie_mjpeg_copy is the end check of the one-second buffer and must come with them.
    "cinema": ("vid_bitrate_bps", "vid_rc_cap_4k", "mov_row_lookup", "movie_mjpeg_copy", "movie_slow_card"),
    "open_gate": _TABLE, "open_gate_full": (*_TABLE, "movie_encoder_map"), "fhd75": _TABLE,
    "af_capture": ("chase_feat_pool", "chase_kcf_train_q10", "eye_pair_choice", "eye_near_far", "subject_raw_faces",
                   "afs_sweep_samples", "afc_horizon"),
    "people": ("subject_raw_faces",),
    "second_look": ("subject_raw_faces",),
}


def check_menu_wiring(enabled_features: Iterable[str], hooks: set[str], *, usb_diagnostics: bool = False) -> int:
    """Stop the build when a shown row or choice has no working code behind it. Returns the row count."""
    groups = set(enabled_features)
    if "menus" not in groups:
        return 0
    visible, _ = menu_policy(groups)
    if usb_diagnostics and 49 in visible:
        visible.add(48)
    needed = {f"menu row {i}": SERIES_HOOKS if SERIES_ROWS.get(i) in groups
              else MENU_HOOKS.get(i, ("(no entry in MENU_HOOKS)",)) for i in visible}
    needed.update({f"menu row {i}, option {v}": OPTION_HOOKS.get((i, v), ("(no entry in OPTION_HOOKS)",))
                   for (i, v), need in OPTION_REQUIREMENTS.items() if i in visible and need <= groups})
    needed.update({f"added choices of '{g}'": names for g, names in FOLDED_HOOKS.items() if g in groups})
    missing = [f"{what} needs {', '.join(m)}" for what, names in needed.items()
               if (m := [n for n in names if n not in hooks])]
    if missing:
        raise ValueError("Menu shows features this build does not contain: " + "; ".join(sorted(missing)))
    return len(visible)
STOCK_UNPATCHED_PARENTS = frozenset({
    PARENT_RAW_BIT, PARENT_PIXEL_SHIFT, PARENT_PS_ALT,
    PARENT_MOV_FMT, PARENT_MOV_FMT_MYMENU, PARENT_DRIVE, PARENT_DRIVE_ALT,
})
FOLDED_PARENTS = {
    "hwlut": {PARENT_FS_SETTINGS, PARENT_FS_MYMENU, PARENT_FS_FN_QUICK, PARENT_FS_QMENU,
              PARENT_MOV_FS_SETTINGS, PARENT_MOV_FS_MYMENU, PARENT_MOV_FS_FN_QUICK,
              PARENT_MOV_FS_OPTIMIZED, PARENT_MOV_FS_QMENU, PARENT_CONV_FILM},
    "picture": set(range(PARENT_DRANGE_SET, PARENT_SKIN_Q + 1)),
    "stills": {PARENT_RAW_REC},
    "touch_exif": {PARENT_TOUCH_SET},
    "cinema": {PARENT_MOV_BITRATE, PARENT_MOV_BITRATE_Q, PARENT_MOV_PIXEL,
               PARENT_MOV_PIXEL_Q, PARENT_MOV_FPS, PARENT_MOV_FPS_Q},
    "af_capture": {PARENT_AFMF, PARENT_MOV_AFMF, PARENT_FACE_EYE, PARENT_FACE_EYE_FN,
                   PARENT_FACE_EYE_MYMENU, PARENT_MOV_FACE_EYE, PARENT_MOV_FACE_EYE_FN,
                   PARENT_MOV_FACE_EYE_MYMENU},
}


def menu_policy(enabled_features: Iterable[str] | None) -> tuple[set[int], set[int]]:
    """Return standalone menu IDs and tables to keep entirely stock."""
    if enabled_features is None:
        return set(VISIBLE_MENU_IDS), set(STOCK_UNPATCHED_PARENTS) - {PARENT_DRIVE, PARENT_DRIVE_ALT}
    groups = set(enabled_features)
    if "menus" not in groups:
        return set(), set(range(PARENT_COUNT))
    visible = {key for key, required in MENU_REQUIREMENTS.items() if any(r <= groups for r in (required if isinstance(required, tuple) else (required,)))}
    visible.update(i for i, g in SERIES_ROWS.items() if g in groups)
    stock = set(STOCK_UNPATCHED_PARENTS)
    for name, parents in FOLDED_PARENTS.items():
        if name not in groups:
            stock.update(parents)
    if visible & DRIVE_ROWS:
        stock -= {PARENT_DRIVE, PARENT_DRIVE_ALT}
    return visible, stock


SHARED_TWIN_BASE: Dict[int, int] = {
    PARENT_FS_MYMENU: PARENT_FS_SETTINGS,
    PARENT_MOV_FS_MYMENU: PARENT_MOV_FS_SETTINGS,
    PARENT_MOV_FS_OPTIMIZED: PARENT_MOV_FS_FN_QUICK,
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

# Exact descriptor order matching k_parent_specs in pro_native_menus.c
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
    "mov_fs_settings", "mov_fs_mymenu", "mov_fs_fn_quick", "mov_fs_optimized", "mov_fs_qmenu",
    "conv_film", "time_code", "user_setup",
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
# Native Menu Arena Builder (pure-Python port of pro_native_menus.c)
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


def _read_choices(elf: Elf32Image):
    """Decode ProChoice. Each pair is either text or native message IDs."""
    name = "k_pro_opts"
    data = elf.read_va(elf.syms[name], elf.sym_sizes[name])
    choices = []
    for short, long, compact, popup in struct.iter_unpack("<IIHH", data):
        if short and long and not (compact or popup):
            choices.append((elf.read_cstr(short), elf.read_cstr(long)))
        elif compact and popup and not (short or long):
            choices.append((compact, popup))
        else:
            raise ValueError(f"Invalid ProChoice at index {len(choices)}")
    return choices


def _read_order(elf: Elf32Image) -> bytes:
    """Rows in the order the camera lists them. The number is the saved setting, not a position."""
    order = elf.read_va(elf.syms["k_pro_order"], elf.sym_sizes["k_pro_order"])
    if len(set(order)) != len(order) or max(order) >= PRO_DGRP_COUNT:
        raise ValueError("Bad menu row order")
    return order


def _read_places(elf: Elf32Image) -> Dict[int, int]:
    """Row: item value of the stock row above it, or PLACE_TOP. See pro_menu_places.h."""
    places = dict(struct.iter_unpack("<HH", elf.read_va(elf.syms["k_pro_place"], elf.sym_sizes["k_pro_place"])))
    if len(places) * 4 != elf.sym_sizes["k_pro_place"] or max(places) >= PRO_DGRP_COUNT:
        raise ValueError("Bad menu row places")
    return places


def _read_folds(elf: Elf32Image) -> Dict[int, Tuple[int, ...]]:
    """Setting: stock group, stock choice above ours, stock choice whose symbol it borrows, first choice, own symbol. See pro_menu_fold.h."""
    raw = elf.read_va(elf.syms["k_pro_fold"], elf.sym_sizes["k_pro_fold"])
    folds = {menu: (group, after, like, first, icon)
             for group, menu, _base, after, like, _drive, first, icon in struct.iter_unpack("<HBBBBBBI", raw)}
    if len(folds) * 12 != len(raw) or {f[0] for f in folds.values()} - set(FOLD_TABLES):
        raise ValueError("Bad table of folded settings")
    return folds


def place_row(listed: List[int], stock: Iterable[int], after: int) -> int:
    """Row number for a new row, as place_row() in pro_menu_places.h."""
    if after == PLACE_END:
        return len(listed)
    if after != PLACE_TOP and after not in listed:
        raise ValueError(f"Stock menu row 0x{after:x} not found")
    at, stock = 0 if after == PLACE_TOP else listed.index(after) + 1, set(stock)
    while at < len(listed) and listed[at] not in stock:
        at += 1
    return at


def _read_extra(elf: Elf32Image) -> Dict[int, List[Tuple[int, int, str, str]]]:
    """Row: (value, listed before this value, value text, popup text)."""
    raw = elf.read_va(elf.syms["k_pro_extra"], elf.sym_sizes["k_pro_extra"])
    found: Dict[int, List[Tuple[int, int, str, str]]] = {}
    for menu, value, before, _, short, long in struct.iter_unpack("<4BII", raw):
        found.setdefault(menu, []).append((value, before, elf.read_cstr(short), elf.read_cstr(long)))
    return found


def _read_fsim_opts(elf: Elf32Image):
    data = elf.read_va(elf.syms["k_pro_fsim_opts"], PRO_FSIM_VAL_COUNT * 20)
    return [(elf.read_cstr(row), elf.read_cstr(caption), rail, small, tile)
            for row, caption, rail, small, tile in struct.iter_unpack("<5I", data)]


def _read_movie_opts(elf: Elf32Image, name: str):
    data = elf.read_va(elf.syms[name], elf.sym_sizes[name])
    return [(elf.read_cstr(detail), rail, badge, tile)
            for detail, rail, badge, tile in struct.iter_unpack("<4I", data)]


def _read_subj_opts(elf: Elf32Image) -> List[Tuple[int, int, str, str]]:
    base = elf.syms["k_pro_subj_opts"]
    out = []
    for i in range(PRO_SUBJ_VAL_COUNT):
        item_val, icon_id, s_ptr, r_ptr = struct.unpack("<IIII", elf.read_va(base + i * 16, 16))
        out.append((item_val, icon_id, elf.read_cstr(s_ptr) or "", elf.read_cstr(r_ptr) or ""))
    return out


def _arena_cube(elf: Elf32Image, arena_size: int) -> tuple[int, bytes] | None:
    """Read the optional shared RGB0 table from a Playback test build."""
    present = elf.read_u32(elf.syms["g_pro_user_cube_present"])
    if not present:  # USER .CUBE from the card has no embedded nodes.
        return None
    name = "g_pro_user_cube"
    va = elf.syms[name]
    size = 4096 * 8
    if (present != 1 or elf.sym_sizes[name] != size or va % 64 or
            va < MENU_ARENA_BASE or va + size > MENU_ARENA_BASE + arena_size):
        raise ValueError("Invalid embedded USER .CUBE placement in menu arena")
    for other, address in elf.syms.items():
        length = elf.sym_sizes[other]
        if other != name and length and address < va + size and address + length > va:
            raise ValueError(f"Embedded USER .CUBE overlaps {other}")
    data = elf.read_va(va, size)
    if len(data) != size or any(pad or (r | g | b) > 4095
                                for r, g, b, pad in struct.iter_unpack("<4H", data)):
        raise ValueError("Invalid embedded USER .CUBE RGB0 data")
    return va, data


def build_menu_arena(
    ram: bytes,
    elf_path: Path,
    arena_size: int,
    shared_size: int,
    *,
    enabled_features: Iterable[str] | None = None,
    has_cube: bool = False,
    has_flog: bool = False,
    feature_tests: bool = False,
) -> MenuBuildResult:
    """
    Build menu_arena.bin, shared_state.bin, and the MenuTable header patch words
    purely in Python from the user's in-memory unpacked firmware RAM + Slot A ELF.
    """
    visible, stock_parents = menu_policy(enabled_features)
    elf = Elf32Image(elf_path)
    syms = elf.syms

    # The diagnostic build reuses the dormant Connection row, keeping all
    # existing menu state offsets and the USB Burst setting intact.
    if "gfx_pro_tramp_usb_event" in syms and 49 in visible:
        if elf.sym_sizes.get("g_pro_usb_trace") != 256:
            raise ValueError("Unexpected USB trace size")
        visible.add(48)

    if feature_tests:
        if PARENT_PLAYBACK in stock_parents:
            raise ValueError("Self-tests require Playback menus")
        if elf.sym_sizes.get("g_pro_raw_watch_v3") != 268:
            raise ValueError("Unexpected movie source monitor size")
        if elf.sym_sizes.get("g_pro_lsraw_watch") != 96:
            raise ValueError("Unexpected LSRAW monitor size")
        expected = bytes(len(options) for _, options in TRIAL_GROUPS)
        if (elf.sym_sizes.get("g_pro_trial_counts_v4") != len(expected)
                or elf.read_va(syms["g_pro_trial_counts_v4"], len(expected)) != expected
                or elf.sym_sizes.get("g_pro_trial_tables") != TRIAL_TABLE_BYTES * len(expected)):
            raise ValueError("Playback test groups differ from the linked firmware")

    if arena_size > MENU_ARENA_SIZE:
        raise ValueError(f".pro_menu_tables too big: {arena_size} > {MENU_ARENA_SIZE}")

    # Locate exact .pro_menu_tables symbol VAs inside the ELF
    va_parent_backups = syms["g_parent_backups"]
    va_str_used = syms["g_menu_str_used"]
    va_child_tables = syms["g_child_tables"]
    va_drive_menu_tables = syms["g_drive_menu_tables"]
    va_child_entries = syms["g_child_entries"]
    va_child_props = syms["g_child_props"]
    va_str_pool = syms["g_menu_str_pool"]
    va_parent_entries = syms["g_parent_entries"]
    va_parent_props = syms["g_parent_props"]
    va_subj_icon_tables = syms["g_subj_icon_tables"]
    va_subj_icon_entries = syms["g_subj_icon_entries"]
    va_subj_icon_props = syms["g_subj_icon_props"]

    # Read descriptor tables directly from ELF .rodata (always stays in sync with C!)
    k_menus_va = syms["k_pro_menus"]
    k_menus: List[Tuple[int, ...]] = []
    for m in range(PRO_DGRP_COUNT):
        row = struct.unpack("<BBBBHHIIII", elf.read_va(k_menus_va + m * 24, 24))
        k_menus.append(row)

    k_parents_va = syms["k_parent_specs"]
    if elf.sym_sizes["k_parent_specs"] != PARENT_COUNT * 16 or len(NATIVE_MENU_TABLE_NAMES) != PARENT_COUNT:
        raise ValueError("Parent table count differs between payload and menu builder")
    k_parents: List[Tuple[int, ...]] = []
    for p in range(PARENT_COUNT):
        row = struct.unpack("<IHHIBBH", elf.read_va(k_parents_va + p * 16, 16))
        k_parents.append(row)

    k_opts = _read_choices(elf)
    titles = elf.syms["k_pro_subject_titles"]
    still_title, movie_title = (elf.read_cstr(elf.read_u32(titles + i)) for i in (0, 4))
    order, extra, places = _read_order(elf), _read_extra(elf), _read_places(elf)
    folds = _read_folds(elf)
    folded = {other for row, other in JOINED_ROWS.items() if row in visible} | {PRO_MENU_TOUCH_IN_MENUS} | set(folds)
    if lost := visible - set(order) - folded:
        raise ValueError(f"Menu rows without a place on screen: {sorted(lost)}")
    k_fsim_opts = _read_fsim_opts(elf)
    k_subj_opts = _read_subj_opts(elf)
    k_mfa_opts = _read_opt_list(elf, "k_pro_mfa_opts", PRO_MFA_VAL_COUNT)
    k_raw_rec_opts = _read_opt_list(elf, "k_pro_raw_rec_opts", PRO_RAW_REC_VAL_COUNT)
    # Pro levels in three stock lists: labels, and the stock row whose icon each one borrows.
    k_iq_opts = {
        PARENT_DRANGE_SET: (_read_opt_list(elf, "k_pro_dr_opts", PRO_DR_VAL_COUNT)[:1], (3,)),
        PARENT_DRP_SET: (_read_opt_list(elf, "k_pro_drp_opts", PRO_DRP_VAL_COUNT), (3, 2)),
        PARENT_SKIN_SET: (_read_opt_list(elf, "k_pro_skin_opts", PRO_SKIN_VAL_COUNT), (2,)),
    }

    k_mov_pix_opts = _read_movie_opts(elf, "k_pro_mov_pix_opts")
    k_mov_fps_opts = _read_movie_opts(elf, "k_pro_mov_fps_opts")
    k_mov_br_opts = _read_movie_opts(elf, "k_pro_mov_br_opts")

    # Mutable arena image mirroring .pro_menu_tables (0x00860000 .. +arena_size)
    arena = bytearray(arena_size)
    cube = _arena_cube(elf, arena_size) if feature_tests and has_cube else None
    str_pool = bytearray(MENU_STR_POOL_CAP)
    str_used_ref = [0]

    def intern(text: str | None) -> int:
        return _intern_str_pool(str_pool, str_used_ref, va_str_pool, text)

    def write_arena(va: int, data: bytes) -> None:
        off = va - MENU_ARENA_BASE
        if off < 0 or off + len(data) > arena_size:
            raise ValueError(f"Menu write outside arena at 0x{va:08x}")
        if cube and va < cube[0] + len(cube[1]) and va + len(data) > cube[0]:
            raise ValueError(f"Menu write overlaps USER .CUBE at 0x{va:08x}")
        arena[off : off + len(data)] = data

    def write_entry(va: int, item_val: int, sub_tbl: int) -> None:
        write_arena(va, struct.pack("<II", item_val, sub_tbl))

    def write_props(va: int, words: List[int] | Tuple[int, ...]) -> None:
        write_arena(va, struct.pack("<12I", *words))

    sentinel_props = (FUJI_PROPS_SENTINEL_WORD,) * 12
    zero_props = (0,) * 12

    listed_choices: Dict[int, List[Tuple[int, object, object]]] = {}

    # 1. Build child tables (exact order matching build_child_tables() in pro_native_menus.c)
    cursor = 0
    for m in range(PRO_DGRP_COUNT):
        (
            parent_idx, opt_count, _default_val, _parent_val,
            opt_offset, disp_grp, _icon_id, child_icon_base,
            _row_ptr, title_ptr,
        ) = k_menus[m]
        drive_value = _parent_val
        if m == 27 and not has_flog and "card_files" not in (enabled_features or ()):
            opt_count -= 1  # USER .FLOG is last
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
        if m in DRIVE_ROWS:     # the same bar under the Drive list of the menu
            write_arena(va_drive_menu_tables + (drive_value - PRO_DRV_VAL_BASE) * 32,
                        tbl_bytes[:16] + struct.pack("<I", k_parents[PARENT_DRIVE_ALT][0]) + tbl_bytes[20:])

        title_str = elf.read_cstr(title_ptr)
        options = list(range(opt_count))
        if m == 4 and not has_cube:
            options = [v for v in (0, 3) if v < opt_count]  # Keep NATURAL COLOR at its stable value.
        if m == 24:
            options = [0, 7, 8, 10, 9]  # MJPEG, RAW 4K, 3K, 2.3K. The other modes became movie sizes, rates and bit rates.
        if enabled_features is not None:
            options = [v for v in options if OPTION_REQUIREMENTS.get((m, v), set()) <= set(enabled_features)]
        listed: List[Tuple[int, object, object]] = []
        extras = [x for x in extra.get(m, ())
                  if x[0] >= PRO_REFUSED or x[0] - PRO_BLOCKED >= PRO_DGRP_COUNT or  # a stock setting, always there
                  (x[0] - PRO_BLOCKED if x[0] >= PRO_BLOCKED else JOINED_ROWS[m]) in visible]
        for value in options:
            listed += [(v, s, l) for v, before, s, l in extras if before == value]
            if value or m not in DRIVE_ROWS:            # a Drive mode has no OFF
                listed.append((value, *k_opts[opt_offset + value]))
        listed += [(v, s, l) for v, before, s, l in extras if before == 0xFF]
        opt_count = len(listed)
        listed_choices[m] = listed
        for k, (value, s_lbl, l_lbl) in enumerate(listed):
            write_entry(ent_va + k * 8, value, 0)
            w = [0] * 12
            if exp_kind == 13:
                w[1] = child_icon_base + value if child_icon_base and value < PRO_BLOCKED else 0
                w[3] = intern(title_str)
                w[4] = intern(l_lbl)
            elif isinstance(s_lbl, int):
                w[1], w[2] = s_lbl, l_lbl
            else:
                w[1] = intern(s_lbl)
                w[2] = intern(l_lbl)
            write_props(prp_va + k * 48, w)

        write_entry(ent_va + opt_count * 8, FUJI_MENU_SENTINEL_VAL, 0)
        write_props(prp_va + opt_count * 48, sentinel_props)
        cursor += opt_count + 1

    # 1b. 1-entry child tables matching stock 0x015335C8 layout so kind=8 Subject Detection
    # rows (0x01533060 / 0x01533020) render 150x42 monochrome icons from sub_tbl->props48[0].w[1].
    for k in range(PRO_SUBJ_VAL_COUNT):
        _iv, icon_id, _s_lbl, r_lbl = k_subj_opts[k]
        se_va = va_subj_icon_entries + (k * 2) * 8
        sp_va = va_subj_icon_props + (k * 2) * 48
        st_bytes = struct.pack(
            "<HHHHIIIIII",
            130, 8, PRO_SUBJ_ICON_DGRP_BASE + k, 0,
            8, 0, FUJI_TBL_FACE_EYE_ADDR, se_va, sp_va, PRO_SUBJ_ICON_TID_BASE + k,
        )
        write_arena(va_subj_icon_tables + k * 32, st_bytes)
        write_entry(se_va, 0, 0)
        sw = [0] * 12
        sw[1] = icon_id
        sw[2] = intern(r_lbl)
        write_props(sp_va, sw)
        write_entry(se_va + 8, FUJI_MENU_SENTINEL_VAL, 0)
        write_props(sp_va + 48, sentinel_props)

    # 2. Extend parent tables (exact order matching extend_single_parent())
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

        if p_idx in stock_parents:
            count = 0
            while count < pool_cap and struct.unpack_from("<I", ram, r_ent + count * 8)[0] != FUJI_MENU_SENTINEL_VAL:
                count += 1
            if count == pool_cap:
                raise ValueError(f"Parent table {p_idx} missing stock sentinel")
            backups.append((tbl_addr, r_ent, r_prp, count, count, r_ipp & 0xFF, 0))
            continue

        if p_idx in SHARED_TWIN_BASE:
            base_idx = SHARED_TWIN_BASE[p_idx]
            b_tbl_addr, b_orig_ent, b_orig_prp, b_orig_n, b_new_n, _, _ = backups[base_idx]
            if r_ent != b_orig_ent or r_prp != b_orig_prp:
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
                    pw[1] = intern(still_title)
                    write_props(dst_prp_va + 8 * 48, pw)
            elif p_idx == PARENT_MOV_AFMF and stock_n > 4:
                if struct.unpack_from("<I", ram, r_ent + 4 * 8)[0] == 0x001D:
                    pw = list(struct.unpack_from("<12I", ram, r_prp + 4 * 48))
                    pw[1] = intern(movie_title)
                    write_props(dst_prp_va + 4 * 48, pw)

            n = stock_n

            def make_room(after: int) -> int:
                """Place for a row under this stock row. The rows below move down."""
                ent, prp = dst_ent_va - MENU_ARENA_BASE, dst_prp_va - MENU_ARENA_BASE
                listed = [struct.unpack_from("<I", arena, ent + i * 8)[0] for i in range(n)]
                at = place_row(listed, (struct.unpack_from("<I", ram, r_ent + i * 8)[0] for i in range(stock_n)), after)
                write_arena(dst_ent_va + (at + 1) * 8, bytes(arena[ent + at * 8:ent + n * 8]))
                write_arena(dst_prp_va + (at + 1) * 48, bytes(arena[prp + at * 48:prp + n * 48]))
                return at

            if p_idx == PARENT_CONV_FILM:
                for k in (4, 5):  # NATURAL, NATURAL REPRO: symbol and name
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_CONV_FILM overflow")
                    row_lbl, _long, _rail, s36_ic, _tile = k_fsim_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_FSIM_VAL_BASE + k, 0)
                    write_props(dst_prp_va + n * 48, [0, s36_ic, 0, intern(row_lbl)] + [0] * 8)
                    n += 1
            elif exp_dgrp in (0x451, 0x454):
                # 0x23 needs a .CUBE source. 0x24 and 0x25 are for stills only.
                films = [k for k in range(PRO_FSIM_VAL_COUNT)
                         if (k != 3 or has_cube) and (k < 4 or exp_dgrp == 0x451)]
                if not stock_n or n + PRO_FSIM_VAL_COUNT >= pool_cap:
                    raise ValueError(f"Film Simulation parent {p_idx} has invalid stock count {stock_n}")
                for k in films:
                    row_lbl, long_lbl, rail_ic, s36_ic, tile = k_fsim_opts[k]
                    write_entry(dst_ent_va + n * 8, PRO_FSIM_VAL_BASE + k, 0)
                    w = [0] * 12
                    if exp_kind == 2:
                        w[0] = struct.unpack_from("<I", ram, r_prp)[0]
                        w[4] = tile
                    else:
                        w[0] = header_msg_id
                        if p_idx in (PARENT_FS_SETTINGS, PARENT_MOV_FS_SETTINGS):
                            w[1] = rail_ic
                        w[2], w[3] = intern(row_lbl), intern(long_lbl)
                        w[4] = w[6] = s36_ic
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            elif p_idx in (PARENT_FACE_EYE, PARENT_FACE_EYE_FN, PARENT_MOV_FACE_EYE, PARENT_MOV_FACE_EYE_FN):
                subj_hdr = intern(movie_title if p_idx in (PARENT_MOV_FACE_EYE, PARENT_MOV_FACE_EYE_FN) else still_title)
                is_settings = p_idx in (PARENT_FACE_EYE, PARENT_MOV_FACE_EYE)
                if is_settings:
                    for i in range(stock_n):
                        pw = list(struct.unpack_from("<12I", ram, r_prp + i * 48))
                        pw[0] = subj_hdr
                        write_props(dst_prp_va + i * 48, pw)
                # OFF goes last: the list stores every row it passes, and the subjects need face detection.
                off_last = stock_n == 2 and struct.unpack_from("<I", ram, r_ent + 8)[0] == 1
                n -= off_last
                for k in range(PRO_SUBJ_VAL_COUNT):
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_FACE_EYE overflow")
                    item_val, _icon_id, s_lbl, r_lbl = k_subj_opts[k]
                    sub_va = (va_subj_icon_tables + k * 32) if is_settings else 0
                    write_entry(dst_ent_va + n * 8, item_val, sub_va)
                    w = [0] * 12
                    w[0] = subj_hdr
                    w[1] = 0 if is_settings else intern(s_lbl)
                    w[2] = intern(r_lbl)
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
                if off_last:
                    if n + 1 >= pool_cap:
                        raise ValueError("PARENT_FACE_EYE overflow")
                    write_entry(dst_ent_va + n * 8, *struct.unpack_from("<2I", ram, r_ent + 8))
                    w = list(struct.unpack_from("<12I", ram, r_prp + 48))
                    if is_settings:
                        w[0] = subj_hdr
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
            elif PARENT_DRANGE_SET <= p_idx <= PARENT_SKIN_Q:
                opts, like = k_iq_opts[p_idx - (p_idx - PARENT_DRANGE_SET) % 4]
                stock_vals = [struct.unpack_from("<I", ram, r_ent + i * 8)[0] for i in range(stock_n)]
                for k, (s_lbl, l_lbl) in enumerate(opts):
                    if n + 1 >= pool_cap:
                        raise ValueError(f"Picture parent {p_idx} overflow")
                    write_entry(dst_ent_va + n * 8, PRO_DR_VAL_BASE + k, 0)
                    w = list(struct.unpack_from("<12I", ram, r_prp + stock_vals.index(like[k]) * 48))
                    if exp_kind == 2:      # Q menu: stock tile, own title
                        w[0] = intern(l_lbl)
                    else:
                        if exp_kind == 0:
                            w[1] = PRO_ICON_DR800 if p_idx == PARENT_DRANGE_SET else intern(s_lbl)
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
            elif p_idx == PARENT_TOUCH_SET:
                if n + 1 >= pool_cap:
                    raise ValueError("PARENT_TOUCH_SET overflow")
                write_entry(dst_ent_va + n * 8, PRO_TOUCH_SET_VAL, va_child_tables + PRO_MENU_TOUCH_IN_MENUS * 32)
                w = [0] * 12
                w[0] = 0x933
                w[2] = intern(elf.read_cstr(k_menus[PRO_MENU_TOUCH_IN_MENUS][8]))
                write_props(dst_prp_va + n * 48, w)
                n += 1
            elif p_idx in (PARENT_MOV_PIXEL, PARENT_MOV_PIXEL_Q, PARENT_MOV_FPS,
                           PARENT_MOV_FPS_Q, PARENT_MOV_BITRATE, PARENT_MOV_BITRATE_Q):
                if p_idx in (PARENT_MOV_PIXEL, PARENT_MOV_PIXEL_Q):
                    # The third (1:1 crop) mode needs a verified S4 path.
                    choices, first = k_mov_pix_opts[:2], PRO_MOV_PIX_VAL_BASE
                elif p_idx in (PARENT_MOV_FPS, PARENT_MOV_FPS_Q):
                    choices, first = k_mov_fps_opts, PRO_MOV_FPS_VAL_BASE
                else:
                    choices, first = k_mov_br_opts, PRO_MOV_BR_VAL_BASE
                needs = (("open_gate_full", "open_gate") if p_idx in (PARENT_MOV_PIXEL, PARENT_MOV_PIXEL_Q)
                         else ("fhd75", None) if p_idx in (PARENT_MOV_FPS, PARENT_MOV_FPS_Q) else ("cinema",) * 9)
                for k, (detail, rail, badge, tile) in enumerate(choices):
                    if needs[k] is None or enabled_features is not None and needs[k] not in enabled_features:
                        continue
                    if n + 1 >= pool_cap:
                        raise ValueError(f"Movie parent {p_idx} overflow")
                    write_entry(dst_ent_va + n * 8, first + k, 0)
                    w = [0] * 12
                    if p_idx in (PARENT_MOV_PIXEL_Q, PARENT_MOV_FPS_Q, PARENT_MOV_BITRATE_Q):
                        w[0] = struct.unpack_from("<I", ram, r_prp)[0]
                        w[4] = tile
                    else:
                        w[0] = 0x981
                        w[1] = rail
                        w[3] = intern(detail)
                        w[2] = badge or w[3]
                    write_props(dst_prp_va + n * 48, w)
                    n += 1
            else:
                for m in order:
                    (
                        m_parent, _oc, _dv, m_pval, _oo, _dg, m_icon, _cib, m_row_ptr, _tp
                    ) = k_menus[m]
                    if m_parent != (PARENT_DRIVE if p_idx == PARENT_DRIVE_ALT else p_idx):
                        continue
                    if m not in visible or m in folds:
                        continue
                    if n + 1 >= pool_cap:
                        raise ValueError(f"Parent table {p_idx} overflow")
                    child_va = va_child_tables + m * 32
                    at = make_room(places.get(m, PLACE_END))
                    w = [0] * 12
                    iv = m_pval if p_idx in (PARENT_POWER_MGMT, PARENT_CONNECTION) or exp_kind == 13 else PRO_ITEM_VAL_BASE + m
                    if exp_kind == 13:
                        w[1] = m_icon
                        if p_idx == PARENT_DRIVE_ALT:
                            w[2] = m_icon
                            child_va = va_drive_menu_tables + (m_pval - PRO_DRV_VAL_BASE) * 32
                    else:
                        w[0] = header_msg_id
                        w[2 if exp_kind == 8 else 1] = intern(elf.read_cstr(m_row_ptr))
                    write_entry(dst_ent_va + at * 8, iv, child_va)
                    write_props(dst_prp_va + at * 48, w)
                    n += 1

            if p_idx == PARENT_AFMF and p_idx not in stock_parents and "g_pro_af_tables" in syms:
                af_options = (AF_OPTIONS + ((PEOPLE_OPTION,) if "people" in (enabled_features or ()) else ())
                              + ((LOOK_OPTION,) if "second_look" in (enabled_features or ()) else ()))
                if elf.sym_sizes.get("g_pro_af_tables") != len(af_options)*AF_OPTION_TABLE_BYTES:
                    raise ValueError("Autofocus options do not match pro_af_options.h")
                if n+len(af_options) >= pool_cap:
                    raise ValueError("Insufficient space for autofocus options")
                for option, (label, choices) in enumerate(af_options):
                    if label == "SUBJECT HOLD" and "g_pro_subject_bench" in syms:
                        choices += (("TIME", "TIMING TEST"),)
                    child = syms["g_pro_af_tables"] + option*AF_OPTION_TABLE_BYTES
                    end = len(choices)
                    entries, props = child+32, child+32+(end+1)*8
                    if (props+(end+1)*48 > child+AF_OPTION_TABLE_BYTES
                            or child < MENU_ARENA_BASE or child+AF_OPTION_TABLE_BYTES > MENU_ARENA_BASE+len(arena)):
                        raise ValueError("Autofocus option table outside menu arena")
                    write_arena(child, struct.pack(
                        "<HHHHIIIIII", exp_root, exp_kind, AF_OPTION_FIRST+option, 0, 8, 0, tbl_addr, entries, props,
                        PRO_CHILD_TID_BASE+PRO_DGRP_COUNT+len(TRIAL_GROUPS)+option))
                    for value, (short, long) in enumerate(choices):
                        write_entry(entries+8*value, value, 0)
                        write_props(props+48*value, [0, intern(short), intern(long)]+[0]*9)
                    write_entry(entries+8*end, FUJI_MENU_SENTINEL_VAL, 0)
                    write_props(props+48*end, sentinel_props)
                for option in sorted(range(len(af_options)), key=lambda i: AF_OPTION_ORDER.index(af_options[i][0])
                                     if af_options[i][0] in AF_OPTION_ORDER else len(AF_OPTION_ORDER) + i):
                    label = af_options[option][0]
                    at = make_room(AF_OPTION_PLACES.get(label, FUJI_ITEM_SUBJECT))
                    write_entry(dst_ent_va+at*8, AF_OPTION_PARENT+option, syms["g_pro_af_tables"] + option*AF_OPTION_TABLE_BYTES)
                    write_props(dst_prp_va+at*48, [header_msg_id, intern(label)]+[0]*10)
                    n += 1

            if p_idx == PARENT_PLAYBACK and feature_tests:
                if n+len(TRIAL_GROUPS) >= pool_cap:
                    raise ValueError("Insufficient space for Playback tests")
                for group, (label, actions) in enumerate(TRIAL_GROUPS):
                    child = syms["g_pro_trial_tables"] + group*TRIAL_TABLE_BYTES
                    options = (("READY", "CLEAR RESULT"), *actions,
                               ("RUN", "RUN GROUP" if actions else "RUN ALL SELF TESTS"),
                               ("PASS", "LAST TEST PASSED"), ("FAIL", "LAST TEST FAILED"))
                    end = len(options)
                    entries = child+32
                    props = entries+(end+1)*8
                    if (props+(end+1)*48 > child+TRIAL_TABLE_BYTES
                            or child < MENU_ARENA_BASE or child+TRIAL_TABLE_BYTES > MENU_ARENA_BASE+len(arena)):
                        raise ValueError("Playback test table outside menu arena")
                    write_arena(child, struct.pack(
                        "<HHHHIIIIII", exp_root, exp_kind, TRIAL_FIRST+group, 0, 8, 0,
                        tbl_addr, entries, props, PRO_CHILD_TID_BASE+PRO_DGRP_COUNT+group))
                    for value,(short,long) in enumerate(options):
                        write_entry(entries+8*value, value, 0)
                        write_props(props+48*value, [0,intern(short),intern(long)]+[0]*9)
                    write_entry(entries+8*end, FUJI_MENU_SENTINEL_VAL, 0)
                    write_props(props+48*end, sentinel_props)
                    write_entry(dst_ent_va+n*8, TRIAL_PARENT+group, child)
                    write_props(dst_prp_va+n*48, [header_msg_id,intern(label)]+[0]*10)
                    n += 1
            # The first row of a page gives the page its title. Stock's MOUNT ADAPTOR SETTING has the title of
            # another tab. That never shows in stock, where it is not the first row of a page.
            if exp_kind in (0, 8) and n > stock_n > 0 and n > new_ipp:
                titles = [struct.unpack_from("<I", ram, r_prp + i * 48)[0] for i in range(stock_n)]
                title = max(titles, key=titles.count)
                for i in range(n):
                    at = dst_prp_va - MENU_ARENA_BASE + i * 48
                    if struct.unpack_from("<I", arena, at)[0] in set(titles) - {title}:
                        write_arena(dst_prp_va + i * 48, struct.pack("<I", title))
            write_entry(dst_ent_va + n * 8, FUJI_MENU_SENTINEL_VAL, 0)
            write_props(dst_prp_va + n * 48, sentinel_props)
            if exp_kind == 13:
                new_ipp = n         # DRIVE: all on one page

            backups.append((tbl_addr, r_ent, r_prp, stock_n, n, r_ipp & 0xFF, 0))
            new_hdr = struct.pack(
                "<HHHHIIIIII",
                r_root, r_kind, r_dgrp, _r_pad, new_ipp, r_flags, r_parent, dst_ent_va, dst_prp_va, r_tid,
            )
            table_headers[NATIVE_MENU_TABLE_NAMES[p_idx]] = new_hdr

        # Emit patch words matching build_unified_mod.py verbatim
        name = NATIVE_MENU_TABLE_NAMES[p_idx]
        for field_name, field_off in (("items_per_page", 0x08),)[:new_ipp != r_ipp] + (("entries", 0x14), ("props48", 0x18)):
            w_addr = tbl_addr + field_off
            orig = struct.unpack_from("<I", ram, w_addr)[0]
            new_w = struct.unpack_from("<I", new_hdr, field_off)[0]
            if field_off != 0x08 and not (MENU_ARENA_BASE <= new_w < MENU_ARENA_LIMIT):
                raise ValueError(f"MenuTable {name}.{field_name} ptr 0x{new_w:08x} outside menu arena")
            table_patches.append({
                "name": f"menu_tbl_{name}_{field_name}",
                "address": hex(w_addr),
                "old": hex(orig),
                "new": hex(new_w),
            })

    # 3. Stock lists with choices of ours. Lists that share their rows in stock share the longer ones too.
    fold_used, fold_done = 0, {}
    for m, (group, after, like, first, icon) in folds.items():
        if m not in visible:
            continue
        title = intern(elf.read_cstr(k_menus[m][9]))
        choices = [c for c in listed_choices[m] if first <= c[0] < PRO_JOINED]
        for t, (addr, root, kind) in enumerate(FOLD_TABLES[group]):
            r_root, r_kind, r_dgrp, _pad, r_ipp, _flags, _parent, r_ent, r_prp, _tid = struct.unpack_from("<HHHHIIIIII", ram, addr)
            if (r_root, r_kind, r_dgrp) != (root, kind, group):
                raise ValueError(f"Stock list 0x{addr:08x} is not the expected one")
            if (r_ent, r_prp) not in fold_done:
                rows, i = [], 0
                while (row := struct.unpack_from("<2I", ram, r_ent + i * 8)) != (FUJI_MENU_SENTINEL_VAL, 0):
                    rows.append((*row, struct.unpack_from("<12I", ram, r_prp + i * 48)))
                    i += 1
                    if i > 16:
                        raise ValueError(f"Stock list 0x{addr:08x} has no end")
                values = [row[0] for row in rows]
                borrowed, new = rows[values.index(like)][2], []
                for value, short, long in choices:
                    w = list(borrowed)
                    short_id, long_id = (x if isinstance(x, int) else intern(x) for x in (short, long))
                    if kind == 13:                      # bar beside the Drive list: symbol, name, more
                        w = [0, icon + value, 0, title, long_id] + [0] * 7
                    elif kind == 2:                     # Q menu: tile and name
                        w[0] = short_id
                    elif kind == 3 or w[1] >> 24 == 0xFF:       # symbol, name, help
                        w[2], w[3] = long_id, title
                    else:
                        w[1], w[2], w[3] = short_id, long_id, 0
                    new.append((PRO_FOLD_VAL + value, 0, w))
                at = values.index(after) + 1
                rows[at:at] = new
                ent_va = syms["g_fold_space"] + fold_used
                prp_va = ent_va + (len(rows) + 1) * 8
                fold_used += (len(rows) + 1) * 56
                if fold_used > elf.sym_sizes["g_fold_space"]:
                    raise ValueError("Too many choices in stock lists")
                for k, (value, sub, w) in enumerate(rows):
                    write_entry(ent_va + k * 8, value, sub)
                    write_props(prp_va + k * 48, w)
                write_entry(ent_va + len(rows) * 8, FUJI_MENU_SENTINEL_VAL, 0)
                write_props(prp_va + len(rows) * 48, sentinel_props)
                fold_done[r_ent, r_prp] = ent_va, prp_va, len(rows)
            ent_va, prp_va, n = fold_done[r_ent, r_prp]
            words = [("entries", 0x14, r_ent, ent_va), ("props48", 0x18, r_prp, prp_va)]
            if kind == 13 and n > r_ipp:
                raise ValueError(f"Stock draws no bar of {n} symbols")
            if kind == 11 and n > 5 and r_ipp > 5:      # this screen draws 5 rows. FILE FORMAT says 8, stock never has more than 3 there
                words.insert(0, ("items_per_page", 0x08, r_ipp, 5))
            table_patches += [{"name": f"menu_fold_{group:x}_{t}_{field}", "address": hex(addr + off), "old": hex(old), "new": hex(new_w)}
                              for field, off, old, new_w in words]

    # Write string pool, used count, and backup table
    write_arena(va_str_pool, bytes(str_pool))
    write_arena(va_str_used, struct.pack("<I", str_used_ref[0]))
    for idx, bk in enumerate(backups):
        write_arena(va_parent_backups + idx * 16, struct.pack("<IIIBBBB", *bk))

    # Scan all menu structures before inserting the validated RGB0 samples.
    # Two consecutive 12-bit channels can numerically resemble a slot pointer.
    for off in range(0, len(arena) - 3, 4):
        w = struct.unpack_from("<I", arena, off)[0]
        if (SLOT_A_BASE <= w < SLOT_A_BASE + SLOT_A_PHYS_SIZE) or (
            SLOT_B_BASE <= w < SLOT_B_BASE + SLOT_B_PHYS_SIZE
        ):
            raise ValueError(f"menu_arena contains forbidden Slot A/B ptr 0x{w:08x} @ 0x{MENU_ARENA_BASE + off:08x}")

    if cube:
        va, nodes = cube
        start = va - MENU_ARENA_BASE
        arena[start:start + len(nodes)] = nodes

    # Build initial persistent shared_state.bin (matches gfx_pro_native_menus_install + gfx_pro_ui_theme_init)
    shared = bytearray(max(shared_size, 64))
    ms_off = syms["g_pro_menu_state"] - SHARED_STATE_BASE
    struct.pack_into("<IIIII", shared, ms_off, PRO_MENU_STATE_MAGIC, 1, 0, 0, 0)
    for m in range(PRO_VALUE_COUNT):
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
