"""Feature catalog, v0.1.0 Dual-Slot A/B memory map, and hook specs for GFX100S 2.13.

SPDX-License-Identifier: GPL-2.0-only

Pure Python 3.10+ standard library. Contains ZERO proprietary firmware bytes,
ZERO hardcoded user paths, and ZERO third-party trademarks.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, Iterable, List, Tuple

VERSION = "0.2"
TARGET_MODEL = "gfx100s"
TARGET_FW_VERSION = "2.13"
TARGET_ID = "gfx100s-213"

# Required user-supplied official update container (never bundled in this repo).
OFFICIAL_DAT_FILENAME = "FWUP0026.DAT"
OFFICIAL_DAT_BYTES = 50_197_040
OFFICIAL_DAT_SHA256 = "ea997915ac5accc79699392b47909bb29506f66ec8d571e5804dd1fb0408fd12"

# Verified stock firmware identity blocks (RAM VA, size, SHA-256).
IDENTITY_CHECKS: Tuple[Tuple[str, int, int, str], ...] = (
    (
        "cfg_read_byte",
        0x0129_D2D8,
        36,
        "fd4cb46daf766b1ad67d16bc74fae342c928c0fd6a5acec5bae9118f6f037ed1",
    ),
    (
        "firmware_id_block",
        0x0235_7010,
        180,
        "31c1701425c61d6fdd01165ca253f19a63f4791e079c3291d7240c09fb1e14fd",
    ),
)

# Locked Dual-Slot A/B RAM memory map (matches packer/build_payload.py & payload/src/pro_ab_slots.h).
MENU_ARENA_ADDR = 0x0086_0000
MENU_ARENA_LIMIT = 0x0088_0000
FSIM_LUT_ADDR = 0x0088_0000
FSIM_LUT_LIMIT = 0x0089_0000
STAGING_BASE_ADDR = 0x0089_0000
STAGING_LIMIT_ADDR = 0x0089_8000
TRAMP_ADDR = 0x0089_8000
TRAMP_SIZE = 0x1000
ZCLOB_AB_TRAMP_VA = 0x0089_8920
ACTIVE_TBL_PTR_VA = 0x0089_8FF8
DISPATCH_AB_ADDR = 0x0089_9000
DISPATCH_AB_SIZE = 0x0C00
DISPATCH_A_ADDR = 0x0089_9000
DISPATCH_B_ADDR = 0x0089_9400
AB_HEADER_ADDR = 0x0089_9900
ICON_DESCS_ADDR = 0x0089_9C00
ICON_DESCS_SIZE = 0x0200
SHARED_STATE_ADDR = 0x0089_A000
SHARED_STATE_LIMIT = 0x0089_F000
IMMUTABLE_ADDR = 0x0089_F000
IMMUTABLE_LIMIT = 0x0089_F700
SLOT_A_BASE = 0x00E8_0000
SLOT_A_PHYS_SIZE = 0x000A_0000
SLOT_B_BASE = 0x00F8_0000
SLOT_B_PHYS_SIZE = 0x0008_0000
SLOT_CAP_BYTES = 0x0008_0000
# Extra room, linked per slot, plus one work area shared by both slots (payload/src/pro_room.h).
ROOM_A_BASE = 0x00DA_0000
ROOM_B_BASE = 0x00DE_0000
ROOM_CAP_BYTES = 0x0004_0000
ROOM_SHARED_BASE = 0x00F0_0000
ROOM_SHARED_BYTES = 0x0002_0000

# Forbidden patch-target ranges (stock BKUP NVRAM, staging, MMIO, internal NOR aperture).
FORBIDDEN_RANGES: Tuple[Tuple[str, int, int], ...] = (
    ("bkup_nvram_shadow", 0x01C7_339C, 0x01C7_BFEC),
    ("bkup_undo_buffer", 0x0186_A0A0, 0x0186_E6C8),
    ("ab_staging_window", 0x0089_0000, 0x0089_8000),
    ("nor_flash_aperture", 0xF000_0000, 0xF800_0000),
    ("soc_mmio_space", 0xFF00_0000, 0xFFFF_FFFF),
)

# Optional SD card folder conventions (generic, user-supplied assets only).
SD_USER_FOLDERS: Dict[str, str] = {
    "luts": "/LUTS/",
    "luts_alt": "/GFXPRO/LUTS/",
    "log_profiles": "/LOG/",
    "recipes": "/RECIPES/",
    "lenses": "/LENSES/",
}

# Build-time C/ASM sources under payload/src/ (compiled strictly VFPv4-D16, 0 NEON, 0 D16..D31).
OS_SOURCES: Tuple[str, ...] = (
    "pro_unified_entry.c",
    "imx461_pro_unlock.c",
    "pro_osd_abgr_hook.c",
    "pro_native_menus.c",
    "pro_mem_guard.c",
    "pro_ui_font_icons.c",
    "pro_stock_boot_math_turbo.c",
    "pro_fn_bulb_snap.c",
    "pro_display_touch_60hz.c",
    "pro_playback_fs_accel.c",
    "pro_shutter_release.c",
    "pro_hw_lut_rawconv.c",
    "pro_card_load.c",
    "pro_natural_color_isp.c",
    "pro_natcolor_convert.c",
    "pro_bank_look.c",
    "pro_natcolor_convert_std.c",
    "pro_natcolor_convert_repro.c",
    "pro_picture.c",
    "pro_lens.c",
    "pro_clarity_async.c",
    "pro_raw_preview.c",
    "pro_wifi_bcm43438_accel.c",
    "pro_usbc_dwc3_uvc.c",
    "pro_audio_wm8962_dsp.c",
    "pro_telemetry_level_hud.c",
    "pro_toplcd_hud.c",
    "pro_hw_diag_log.c",
    "pro_soft_sleep.c",
    "pro_shoot_gate.c",
    "pro_hil_bridge.c",
    "pro_live_nd_dgo_hook.c",
    "pro_multiframe.c",
    "pro_mf_fast.c",
    "pro_stack_series.c", "pro_stack_merge.c", "pro_stk_pair.c", "pro_stk_focus.c", "pro_capture.c",
    "pro_message.c",
    "pro_format_hooks.c",
    "pro_psms_settle.c",
    "pro_hdr_heif_neon.c",
    "pro_memory.c",
    "pro_play_preview.c",
    "pro_play_decoder.c",
    "pro_play_clip.c",
    "pro_still_export.c",
    "pro_hdr_still.c",
    "pro_stock_3a_pdaf_neon.c",
    "pro_stock_capture_p2_neon.c",
    "pro_stock_cdaf_eye5_neon.c",
    "pro_eye_retry.c",
    "pro_cinema_log_luts.c",
    "pro_real_log.c",
    "pro_user_cube.c",
    "pro_raw_mjpeg_rec.c",
    "pro_timecode_sync.c",
    "pro_pdaf_safety.c",
    "pro_surround_crop.c",
    "pro_live_assist.c",
    "pro_live_zones.c",
    "pro_subject.c", "pro_af_target.c",
    "pro_af_options.c",
    "pro_usb_mtp_fast.c",
    "pro_gate_watch.c",
    "pro_gate_table.c",
    "pro_movie_shutter.c",
    "pro_movie_card.c",
    "pro_movie_encoder.c",
    "pro_movie_mjpeg.c",
    "pro_movie_limit.c",
    "pro_movie_raw.c",
    "pro_es_short.c",
    "pro_usb_readahead.c",
    "pro_usb_ssd.c",
    "pro_sensor_clean.c",
)

# Built only for the explicit Playback self-test option. No extra camera
# entry points or layout changes are needed in the ordinary profiles.
TRIAL_SOURCES: Tuple[str, ...] = (
    "pro_extended_iq.c", "pro_trial.c", "pro_trial_cinema.c", "pro_trial_nd.c",
    "pro_trial_stills.c", "pro_trial_assist.c", "pro_trial_media.c", "pro_trial_system.c",
    "pro_trial_stack.c", "pro_trial_monitor.c", "pro_trial_control.c", "pro_control_ops.c",
    "pro_trial_burst.c", "pro_trial_route.c", "pro_trial_codec.c", "pro_trial_extra.c",
    "pro_raw_observe.c", "pro_ljpeg12.c", "pro_trial_lsraw.c", "pro_lsraw_watch.c",
)

# Sources linked into the extra room instead of the slot, when they are part of
# the build. One name per line. Nothing else is needed: calls and data work both
# ways between slot and room. Assembly sources stay in the slot.
# The slots have far more space left than the room, so new files belong in the slot.
# A live slot reload replaces only the slot, one more reason to keep code there.
ROOM_SOURCES: Tuple[str, ...] = (
    "pro_subject.c", "pro_subject_nn.c",
    "pro_hdr_heif_neon.c",
    "pro_shoot_gate.c",
    "pro_multiframe.c",
    "pro_picture.c",
    "pro_lens.c",
    "pro_raw_preview.c",
    "pro_live_assist.c",
    "pro_usb_ssd.c",
    "pro_hdr_still.c",
)

O3_SOURCES: Tuple[str, ...] = (
    "pro_stock_ui_turbo.c",
    "pro_stock_capture_turbo.c",
    "eye_fast_neon.c",
    "pro_stock_af_chase_neon.c",
    "pro_subject_nn.c",
)

ASM_SOURCES: Tuple[str, ...] = ("pro_rtos_trampolines.S",)

SOURCE_DEFINES: Dict[str, Tuple[str, ...]] = {
    "pro_usb_readahead.c": ("-mno-unaligned-access", "-Oz"),
    "pro_message.c": ("-mno-unaligned-access", "-Oz"),
    "pro_card_load.c": ("-mno-unaligned-access", "-Oz", "-DPRO_HWLUT_ENABLE_LIVE_HOOKS=1"),
    "pro_usb_ssd.c": ("-mno-unaligned-access", "-Oz"),
    "pro_stack_series.c": ("-mno-unaligned-access", "-Oz"),
    "pro_capture.c": ("-mno-unaligned-access", "-Oz"),
    **{n: ("-mno-unaligned-access", "-O2") for n in ("pro_stack_merge.c", "pro_stk_focus.c")},
    "pro_stk_pair.c": ("-mno-unaligned-access", "-Os"),     # 3 KB less than -O2
    "pro_memory.c": ("-mno-unaligned-access", "-Oz"),
    "pro_play_preview.c": ("-mno-unaligned-access",),
    "pro_play_clip.c": ("-mno-unaligned-access",),       # the reader hands over a name at any address
    "pro_hdr_still.c": ("-mno-unaligned-access", "-O2"),  # alignment checks are on
    "pro_format_hooks.c": ("-mno-unaligned-access",),
    "pro_audio_wm8962_dsp.c": ("-mno-unaligned-access",),
    "pro_timecode_sync.c": ("-mno-unaligned-access",),
    # JPEG segment lengths can begin on odd addresses. An optimized
    # halfword read at such an offset faults under strict ARM alignment.
    "pro_hdr_heif_neon.c": ("-mno-unaligned-access",),
    "pro_shoot_gate.c": ("-mno-unaligned-access",),
    "pro_mf_fast.c": ("-mno-unaligned-access", "-O2"),
    "pro_hw_lut_rawconv.c": ("-DPRO_HWLUT_ENABLE_LIVE_HOOKS",),
    "pro_live_nd_dgo_hook.c": ("-DPRO_FEATURE_TESTS=1",),
}
# Code that belongs to a group and is compiled only with it.
GROUP_DEFINES: Dict[str, Dict[str, str]] = {
    "movie_table": {"pro_native_menus.c": "-DPRO_MOVIE_TABLE=1"},
    "open_gate": {"pro_native_menus.c": "-DPRO_OPEN_GATE=1", "pro_gate_table.c": "-DPRO_OPEN_GATE=1"},
    "open_gate_full": {"pro_native_menus.c": "-DPRO_OPEN_GATE_FULL=1", "pro_gate_table.c": "-DPRO_OPEN_GATE_FULL=1"},
    "fhd75": {"pro_native_menus.c": "-DPRO_FHD75=1", "pro_gate_table.c": "-DPRO_FHD75=1", "pro_format_hooks.c": "-DPRO_FHD75=1"},
    "gate_rows": {n: "-DPRO_GATE_ROWS=1" for n in ("pro_native_menus.c", "pro_gate_table.c", "pro_format_hooks.c",
                                                "pro_ui_font_icons.c")},
    "rate_75p": {n: "-DPRO_RATE_75P=1" for n in ("pro_native_menus.c", "pro_gate_table.c", "pro_format_hooks.c",
                                              "pro_ui_font_icons.c")},
    "mjpeg": {"pro_native_menus.c": "-DPRO_MJPEG=1", "pro_movie_mjpeg.c": "-DPRO_MJPEG=1", "pro_message.c": "-DPRO_MJPEG=1"},
    "movie_raw": {"pro_native_menus.c": "-DPRO_MOVIE_RAW=1", "pro_movie_mjpeg.c": "-DPRO_MOVIE_RAW=1", "pro_movie_raw.c": "-DPRO_MOVIE_RAW=1",
                  "pro_message.c": "-DPRO_MOVIE_RAW=1", "pro_movie_card.c": "-DPRO_MOVIE_RAW=1",
                  "pro_live_assist.c": "-DPRO_MOVIE_RAW=1", "pro_shoot_gate.c": "-DPRO_MOVIE_RAW=1"},
    "shooting": {"pro_shoot_gate.c": "-DPRO_SHOOTING=1"},
    "multiframe": {"pro_shoot_gate.c": "-DPRO_MULTIFRAME=1", "pro_osd_abgr_hook.c": "-DPRO_LIVE_GND=1",
                   "pro_multiframe.c": "-DPRO_LIVE_GND=1", "pro_native_menus.c": "-DPRO_LIVE_GND=1"},
    "messages": {n: "-DPRO_MESSAGES=1" for n in ("pro_message.c", "pro_fn_bulb_snap.c")},
    "uhdr": {n: "-DPRO_HDR_JPEG=1" for n in ("pro_native_menus.c", "pro_message.c")},
    "hdr_heif": {"pro_message.c": "-DPRO_HDR_HEIF=1"},
    "clarity_ahead": {n: "-DPRO_CLARITY_AHEAD=1" for n in ("pro_native_menus.c", "pro_message.c")},
    "dr800": {n: "-DPRO_DR800=1" for n in ("pro_native_menus.c", "pro_picture.c")},
    "es_short": {"pro_native_menus.c": "-DPRO_ES_SHORT=1"},
    "lcd_refresh": {"pro_native_menus.c": "-DPRO_LCD_REFRESH=1"},
    "held_frames": {"pro_multiframe.c": "-DPRO_HELD_FRAMES=1", "pro_native_menus.c": "-DPRO_HELD_FRAMES=1"},
    "series": {"pro_native_menus.c": "-DPRO_SAVED_SERIES=1", "pro_osd_abgr_hook.c": "-DPRO_SAVED_SERIES=1"},
    "series_nd": {n: "-DPRO_SERIES_ND=1" for n in ("pro_stack_series.c", "pro_native_menus.c")},
    "series_trails": {n: "-DPRO_SERIES_TRAILS=1" for n in ("pro_stack_series.c", "pro_native_menus.c")},
    "series_hdr": {"pro_stack_series.c": "-DPRO_SERIES_HDR=1", "pro_native_menus.c": "-DPRO_SERIES_HDR=1", "pro_osd_abgr_hook.c": "-DPRO_SERIES_HDR=1"},
    "series_focus": {"pro_stack_series.c": "-DPRO_SERIES_FOCUS=1", "pro_native_menus.c": "-DPRO_SERIES_FOCUS=1"},
    "capture_merge": {n: "-DPRO_CAPTURE_MERGE=1" for n in ("pro_capture.c", "pro_stack_series.c", "pro_multiframe.c", "pro_shoot_gate.c",
                                                           "pro_hdr_heif_neon.c", "pro_message.c", "pro_native_menus.c")},
    "people": {n: "-DPRO_PEOPLE=1" for n in ("pro_subject.c", "pro_osd_abgr_hook.c", "pro_native_menus.c", "pro_af_options.c", "pro_subject_bench.c")},
    "second_look": {n: "-DPRO_SECOND_LOOK=1" for n in ("pro_subject.c", "pro_subject_nn.c", "pro_osd_abgr_hook.c", "pro_native_menus.c", "pro_af_options.c", "pro_subject_bench.c")},
}
# Size first, and no unaligned access: the camera runs with alignment checks on.
SIZE_FIRST_SOURCES: Tuple[str, ...] = (
    "pro_osd_abgr_hook.c", "pro_native_menus.c", "pro_display_touch_60hz.c",
    "pro_hdr_heif_neon.c", "pro_hw_lut_rawconv.c", "pro_playback_fs_accel.c",
    "pro_fn_bulb_snap.c", "pro_hil_bridge.c", "pro_format_hooks.c",
    "pro_wifi_bcm43438_accel.c", "pro_ui_font_icons.c", "pro_gate_watch.c", "pro_gate_table.c",
    "pro_movie_shutter.c", "pro_movie_card.c", "pro_movie_encoder.c", "pro_movie_mjpeg.c", "pro_movie_limit.c",
    "pro_movie_raw.c",
)
for _name in SIZE_FIRST_SOURCES:
    SOURCE_DEFINES[_name] = (*SOURCE_DEFINES.get(_name, ()), "-Oz", "-mno-unaligned-access")

# Symbols pinned via -u when linking both A and B slots.
EXPORTED_SYMS: Tuple[str, ...] = (
    # Core boot / RTOS / A/B Immutable / OSD / Guard / Diag
    "gfx_pro_mod_init",
    "gfx_pro_osd_hook_from_lcdc1",
    "gfx_pro_osd_draw_live_abgr",
    "tx_pre_save_d32",
    "tx_pre_rest_d32",
    "tx_irq_save_d32",
    "tx_irq_rest_d32",
    "gfx_pro_lcdc1_commit_trampoline",
    "gfx_pro_cfg_f7_debug_gate",
    "gfx_pro_sync_icache_cb",
    "gfx_pro_ab_commit_cb",
    "gfx_pro_imm_patch_ro_word_cb",
    "gfx_pro_tramp_aapcs_table",
    "gfx_pro_tramp_hil_exec",
    "gfx_pro_tramp_zclob_table",
    "gfx_pro_ab_fallback_ret0",
    "g_pro_ab_active_tbl_ptr",
    "g_pro_ab_dispatch_a",
    "g_pro_ab_dispatch_b",
    "g_pro_ab_dispatch_zclob",
    "g_pro_ab_header",
    "g_pro_icon_descs",
    "gfx_pro_guard_init",
    "gfx_pro_guard_hook_enter",
    "gfx_pro_guard_hook_exit",
    "gfx_pro_guard_record_fault",
    "gfx_pro_valid_osd_fb_span",
    "gfx_pro_diag_init",
    "gfx_pro_diag_mark",
    "gfx_pro_diag_set_led",
    "gfx_pro_diag_draw_shutdown_strip",
    "gfx_pro_hw_exception_handler",
    # 51-table native menu engine
    "gfx_pro_native_menus_get_touch_menu",
    "gfx_pro_native_menus_get_pb_focus_point",
    "gfx_pro_native_menus_get_ai_subject_af",
    "gfx_pro_native_menus_get_display_profile",
    "gfx_pro_native_menus_get_lcd_refresh",
    "gfx_pro_native_menus_get_film_sim_pro",
    "gfx_pro_native_menus_get_dual_gain",
    "gfx_pro_native_menus_get_sw_dgo",
    "gfx_pro_native_menus_get_val",
    "gfx_pro_wrap_pwr_conn_rt1",
    "gfx_pro_wrap_pwr_ok_alt",
    "gfx_pro_wrap_pwr_conn_okrt2",
    "gfx_pro_wrap_pwr_ok",
    "gfx_pro_hook_menu_pred",
    "gfx_pro_hook_menu_get",
    "gfx_pro_hook_menu_gate",
    "gfx_pro_hook_menu_commit",
    "gfx_pro_tramp_menu_pred",
    "gfx_pro_tramp_menu_get",
    "gfx_pro_tramp_menu_gate",
    "gfx_pro_tramp_menu_commit",
    "gfx_pro_menu_closing",
    "gfx_pro_menu_q_back",
    "gfx_pro_tramp_movie_size",
    "g_pro_menu_state",
    # Font, 22 custom 4-bit AA icons, measure text & themes
    "gfx_pro_hook_ascii_to_u16",
    "gfx_pro_hook_u16_copy",
    "gfx_pro_hook_measure_text",
    "gfx_pro_tramp_measure_text",
    "gfx_pro_tramp_text_scale",
    "gfx_pro_hook_icon_width",
    "gfx_pro_hook_icon_height",
    "gfx_pro_hook_icon_kind",
    "gfx_pro_hook_icon_desc",
    "gfx_pro_custom_icon_raster",
    "gfx_pro_tramp_icon_03fd0924",
    "gfx_pro_hook_theme_palette",
    "gfx_pro_hook_theme_menu_allow",
    "gfx_pro_tramp_theme_palette",
    "gfx_pro_tramp_theme_menu_allow",
    # System / UI / Math / Capture / Eye-AF accelerators
    "gfx_single_eye_search_fast",
    "gfx_eye_pair_retry",
    "gfx_pro_psms_settle_eep_hook",
    "gfx_pro_psms_settled_hook",
    "gfx_pro_psms_begin_hook",
    "gfx_pro_eye_af_get_telemetry",
    "gfx_turbo_memset",
    "gfx_turbo_memset32",
    "gfx_turbo_memcpy",
    "gfx_turbo_yycbcr422_to_abgr8888",
    "gfx_turbo_fdl_gray16_to_abgr",
    "gfx_pro_ev_log2_pow2_div",
    "gfx_pro_ev_log2_u32_0238fac4",
    "gfx_pro_aeabi_uldivmod_turbo",
    "gfx_pro_dcache_clean_mva_stock_hook",
    "gfx_pro_cpukiz_stock_hook",
    "gfx_fast_param_get_u8",
    "gfx_fast_param_get_u16",
    "gfx_fast_param_get_u32",
    # Phase-2 AF / 3A / Pre-defect hooks
    "gfx_chase_crop_yuv2rgb_neon",
    "gfx_chase_feat_pool_32x32_neon",
    "gfx_chase_fft1d_32_neon",
    "gfx_chase_fft2d_32_fwd_neon",
    "gfx_chase_ifft2d_32_neon",
    "gfx_chase_kcf_train_q10_neon",
    "gfx_3a_gain_scale_02402cf0_neon",
    "gfx_eye5_classify_pair_q16",
    "gfx_eye5_refine_validate_neon",
    "gfx_tsk_face_smooth_project_neon",
    "gfx_cdaf_5pt_peak_fit_fast",
    "gfx_cdaf_117zone_slope_peak_neon",
    "gfx_cdaf_117zone_init_bufs_neon",
    "gfx_pro_predefect_12bit_stock_hook",
    "gfx_pro_predefect_10bit_stock_hook",
    # Touch-in-menus, display color profiles, HW 3D LUT & playback EXIF
    "pro_color_init",
    "pro_color_adopt_foreign",
    "pro_color_apply_profile",
    "gfx_pro_tramp_touch_ui_recv",
    "gfx_pro_hook_touch_ui_recv",
    "gfx_pro_touch_ui_next",
    "gfx_pro_tramp_tp_gate",
    "gfx_pro_tramp_lcd_pick",
    "gfx_pro_hook_lcd_class",
    "gfx_pro_hook_lcd_line",
    "gfx_pro_hook_tp_gate",
    "gfx_pro_hwlut_live_get_count",
    "gfx_pro_hwlut_live_get_ptr",
    "gfx_pro_hwlut_live_film_sim_to_lut",
    "gfx_pro_hwlut_live_enabled",
    "gfx_pro_tramp_natcolor_ccm",
    "gfx_pro_tramp_natcolor_tone",
    "gfx_pro_tramp_natcolor_chroma",
    "gfx_pro_tramp_natcolor_film",
    "gfx_pro_tramp_natcolor_mono",
    "gfx_pro_tramp_natcolor_filter",
    "gfx_pro_tramp_natcolor_photo",
    "gfx_pro_tramp_natcolor_bracket",
    "gfx_pro_tramp_natcolor_convert",
    "gfx_pro_tramp_natcolor_choose",
    "gfx_pro_bank_film",
    "gfx_pro_bank_keep",
    "gfx_pro_tramp_bank_copy",
    "gfx_pro_natcolor_photo_cfg",
    "gfx_pro_natcolor_stage_ccm",
    "gfx_pro_natcolor_stage_tone",
    "gfx_pro_natcolor_stage_chroma",
    "gfx_pro_tramp_hdr_still_convert",
    "gfx_pro_tramp_hdr_still_mark",
    "gfx_pro_hdr_still_rgb",
    "gfx_pro_tramp_hdr_still_save",
    "g_pro_hdr_still",
    "gfx_pro_tramp_dr_offset",
    "gfx_pro_tramp_dr_tag",
    "gfx_pro_tramp_meter_gain",
    "gfx_pro_tramp_meter_step",
    "gfx_pro_tramp_isp_params",
    "gfx_pro_tramp_lens_frame",
    "gfx_pro_card_receive",
    "gfx_pro_tramp_lens_radial",
    "g_pro_hwlut_stats",
    "gfx_pro_tramp_exif_tiff_parse",
    "gfx_pro_pb_hook_exif_tiff",
    "gfx_pro_pb_get_live_meta",
    "gfx_pro_pb_is_single_photo_unzoomed",
    # Top sub-LCD HUD
    "gfx_pro_toplcd_flush_hook",
    "gfx_pro_toplcd_poweroff_hook",
    # Soft-sleep
    "gfx_pro_soft_sleep_wrap_apo_rec",
    "gfx_pro_soft_sleep_wrap_apo_play",
    "gfx_pro_soft_sleep_wrap_apo_setup_rec",
    "gfx_pro_soft_sleep_wrap_apo_setup_play",
    "gfx_pro_soft_sleep_ui_event_hook",
    "gfx_pro_soft_sleep_set_enabled",
    # HIL bridge v2
    "gfx_pro_hil_init_mailbox",
    "gfx_pro_hil_poll_or_exec",
    "gfx_pro_hil_obs_tick",
    # Live ND & software DGO
    "gfx_pro_tramp_msg_draw",
    "gfx_pro_tramp_msg_draw_view",
    "gfx_pro_tramp_bulb_clock",
    "pro_mf_tramp_owned", "pro_mf_pool_mode", "g_pro_mf_trace",
    "pro_ser_step", "pro_ser_notice", "g_pro_ser_trace", "g_pro_cap",
    "gfx_pro_tramp_recbf_compress_raw",
    "gfx_pro_tramp_imx461_should_use_hcg",
    "g_pro_lnd_dgo_state",
    "gfx_pro_lnd_dgo_init",
    "gfx_pro_lnd_dgo_set_ops",
    "gfx_pro_lnd_dgo_arm_live_nd",
    "gfx_pro_lnd_dgo_arm_sw_dgo",
    "gfx_pro_lnd_dgo_disarm",
    # Wi-Fi & USB-C diagnostics
    "gfx_pro_wifi_hook_kasago_tx",
    "gfx_pro_wifi_hook_osl_delay",
    "gfx_pro_wifi_hook_sdioh_req_buf",
    "gfx_pro_wifi_set_bench_mode",
    "g_pro_wifi_stats",
    "g_pro_wifi_cfg",
    "gfx_pro_dwc3_apply_live_bench",
    "gfx_pro_dwc3_set_bench_mode",
    "g_pro_usb_bench_cfg",
    "g_pro_usb_bench_stats",
    # Retired rail dispatch slots, followed by the recording planner.
    "gfx_pro_shutter_rail_wait_5ms_hook",
    "gfx_pro_shutter_rail_gpio_off_hook",
    "g_pro_shutter_trace",
    "gfx_pro_shutter_flags_equal",
    "gfx_pro_shutter_check_primary",
    "gfx_pro_shutter_merge_optional",
    "gfx_pro_shutter_merge_primary",
    "gfx_pro_assist_clear",
    "gfx_pro_assist_video",
    "gfx_pro_assist_wait",
    "gfx_pro_assist_lock",
    "g_pro_assist",
    "g_pro_zones",
    # Format hooks (LSRAW, high-bitrate, Open Gate 4:3, HFR, Pro JPEG)
    "gfx_pro_tramp_lsraw_cfg",
    "gfx_pro_tramp_vid_rc_cap_4k",
    "gfx_pro_tramp_clip_tags_encoder",
    "gfx_pro_tramp_clip_tags_header",
    "gfx_pro_tramp_vid_bitrate_bps",
    "gfx_pro_tramp_vid_rc_cap_fhd",
    "gfx_pro_tramp_mov_mode_post_cfg",
    "gfx_pro_tramp_mov_row_lookup",
    "gfx_pro_tramp_mov_mve_fps",
    "gfx_pro_tramp_mov_wh_width",
    "gfx_pro_tramp_mov_wh_height",
    "gfx_pro_tramp_imx461_mode_set",
    "gfx_pro_tramp_jpeg_rc_param_get",
    "gfx_pro_tramp_jpeg_hard_cap",
    "pro_format_hooks_telemetry",
    "g_fmt_telem",
    # Open-standard cinema log LUTs & raw/MJPEG video telemetry
    "pro_log_build_hw_3dlut_12b",
    "g_pro_rec_raw_mjpeg_telem",
    # Audio DSP hooks & telemetry
    "gfx_pro_audio_write_int",
    "gfx_pro_audio_write_int_last",
    "gfx_pro_audio_write_ext",
    "gfx_pro_tramp_wave_first",
    "gfx_pro_audio_recorder_receive",
    "g_pro_audio_live_telem",
    # Fail-open timecode sync (default OFF)
    "gfx_pro_tc_live_tick",
    "gfx_pro_tc_wave_ltc_apply",
    "g_pro_tc_live_ctrl",
    "g_pro_tc_telem",
    # Core 3 PDAF defensive curve guard (0x0254650C)
    "gfx_pro_tramp_pdaf_curve_guard",
    "gfx_pro_tramp_pdaf_row_guard",
    "g_pro_pdaf_guard_rejects",
    # v12.0 Live GND, Async Clarity, Subject CNN, USB3 MTP Fast, Ultra HDR, Pro Fn & Fast Wake
    "gfx_pro_lnd_dgo_arm_live_gnd",
    "gfx_pro_tramp_clarity_mem_judge",
    "gfx_pro_tramp_clarity_next_shot",
    "gfx_pro_tramp_clarity_play_ready",
    "gfx_pro_clarity_leave_shooting",
    "gfx_pro_play_preview_keep", "g_pro_play_preview",
    "gfx_pro_play_decoder_close", "gfx_pro_play_decoder_wait", "g_pro_play_decoder",
    "pro_play_clip_codec", "pro_play_clip_read",
    "gfx_pro_tramp_raw_preview_start",
    "gfx_pro_tramp_raw_preview_finish",
    "gfx_pro_tramp_clarity_early_unlock",
    "gfx_pro_tramp_clarity_capture_mode",
    "gfx_subj_raw_to_list",
    "g_pro_subj_report",
    "gfx_af_sweep_samples",
    "gfx_af_eye_pair",
    "gfx_af_eye_pick",
    "gfx_pro_tramp_af_horizon",
    "g_pro_af_horizon",
    "g_pro_af_uses",
    "g_pro_af_option",
    "g_pro_af_tables",
    "gfx_pro_tramp_mtp_dcfg_init",
    "gfx_pro_tramp_mtp_stream_start",
    "gfx_pro_tramp_mtp_tx_done",
    "gfx_pro_tramp_uhdr_save",
    "gfx_pro_tramp_fn_dispatch",
    "gfx_pro_shoot_preshoot_set",
    "gfx_pro_tramp_shoot_request",
    "gfx_pro_shoot_ui_event",
    "gfx_pro_tramp_lens_wake_catalog",
    "gfx_pro_ra_done",
    "gfx_pro_ra_pick",
    "gfx_pro_ra_read",
    "gfx_pro_ssd_capacity",
    "gfx_pro_ssd_port",
    "gfx_pro_tramp_ssd_read",
    "gfx_pro_tramp_ssd_write",
    "gfx_pro_tramp_ssd_usb_run",
    "gfx_pro_tramp_ssd_usb_stop",
    "gfx_pro_clean_first",
    "gfx_pro_tramp_clean_done",
    "g_pro_readahead",
    "g_pro_ssd",
    # v12.6 Screenshot to SD + v12.7 Film-Box card header/height hooks
    "gfx_pro_screenshot_to_sd",
    "gfx_pro_fsim_hdr_widget",
    "gfx_pro_fsim_hdr_widget_at",
    "gfx_pro_tramp_fsim_card_hdr",
    "gfx_pro_tramp_fsim_desc_h",
    "gfx_pro_uhdr_save_job",
    "gfx_pro_tramp_uhdr_raw_release",
    # 2880 x 2160 movie and Live GND
    "pro_gate_watch_enter",
    "pro_gate_watch_restore",
    "pro_gate_pools_closed",
    "pro_gate_params",
    "pro_gate_rule",
    "pro_gate_rec_start",
    "pro_gate_rec_send",
    "g_pro_gate_watch",
    "g_pro_gate_table",
    "g_pro_movie_mjpeg",
    "g_pro_movie_raw",
    "g_pro_movie_limits",
    "pro_movie_rate_fits",
    "pro_movie_size_fits",
    "pro_movie_chunk_bound",
    "pro_movie_shutter",
    "pro_movie_encoder_map",
    "pro_movie_slow_card",
    "pro_movie_seconds_get",
    "pro_movie_seconds_draw",
    "pro_movie_mjpeg_submit",
    "pro_movie_scaler_run",
    "pro_movie_thumb_scale",
    "pro_movie_mjpeg_copy",
    "pro_movie_mjpeg_header",
    "pro_movie_raw_release",
    "pro_movie_raw_ring",
    "pro_movie_raw_pack",
    "pro_movie_raw_unpack",
    "pro_movie_raw_space",
    "g_pro_es_short",
    "pro_es_short_first",
    "pro_es_short_read",
    "pro_es_short_begin",
    "pro_es_short_16",
    "pro_es_short_14",
    "gfx_pro_tramp_clarity_mix_photo",
    "gfx_pro_tramp_clarity_mix_live",
    "gfx_pro_tramp_clarity_mix_live_end",
    "gfx_pro_tramp_clarity_photo_joins",
    "g_pro_clarity_mix",
)

# Read by packer/menu_builder.py on the host. The camera runs the finished
# arena, so these roots and the option text they keep stay out of both slots.
MENU_SOURCE_SYMS: Tuple[str, ...] = ("gfx_pro_native_menus_install", "k_pro_skin_opts")

SHARED_STATE_SYMS: Tuple[str, ...] = (
    "g_pro_menu_state",
    "g_pro_hwlut_stats",
    "g_pro_wifi_stats",
    "g_pro_lnd_dgo_state",
    "g_pro_shutter_trace",
    "g_pro_hdr_still",
    "g_fmt_telem",
    "g_pro_ui_theme",
    "g_pro_touch_ui_live",
    "g_gfx_pro_eye_af_telem",
    "g_pro_usb_bench_cfg",
    "g_pro_usb_bench_stats",
    "g_pro_rec_raw_mjpeg_telem",
    "g_pro_audio_live_telem",
    "g_pro_readahead",
    "g_pro_ssd",
)

IMMUTABLE_SYMS: Tuple[str, ...] = (
    "gfx_pro_cfg_f7_debug_gate",
    "gfx_pro_sync_icache_cb",
    "gfx_pro_ab_commit_cb",
    "gfx_pro_imm_patch_ro_word_cb",
    "gfx_pro_tramp_hil_exec",
    "g_pro_ab_active_tbl_ptr",
    "g_pro_ab_header",
    "g_pro_icon_descs",
)

# Permanent AAPCS indirect trampoline order (index 0 MUST remain gfx_pro_hil_poll_or_exec).
AAPCS_SYM_ORDER: Tuple[str, ...] = (
    "gfx_pro_hil_poll_or_exec",
    "gfx_pro_hw_exception_handler",
    "gfx_pro_lcdc1_commit_trampoline",
    "gfx_pro_tramp_menu_pred",
    "gfx_pro_tramp_menu_get",
    "gfx_pro_tramp_menu_gate",
    "gfx_pro_tramp_menu_commit",
    "gfx_pro_tramp_movie_size",
    "gfx_pro_wrap_pwr_conn_rt1",
    "gfx_pro_wrap_pwr_ok_alt",
    "gfx_pro_wrap_pwr_conn_okrt2",
    "gfx_pro_wrap_pwr_ok",
    "gfx_pro_hook_ascii_to_u16",
    "gfx_pro_hook_u16_copy",
    "gfx_pro_tramp_measure_text",
    "gfx_pro_hook_icon_width",
    "gfx_pro_hook_icon_height",
    "gfx_pro_hook_icon_kind",
    "gfx_pro_hook_icon_desc",
    "gfx_pro_tramp_theme_palette",
    "gfx_pro_tramp_theme_menu_allow",
    "gfx_turbo_memset32",
    "gfx_turbo_memset",
    "gfx_turbo_memcpy",
    "gfx_turbo_yycbcr422_to_abgr8888",
    "gfx_turbo_fdl_gray16_to_abgr",
    "gfx_pro_ev_log2_pow2_div",
    "gfx_pro_ev_log2_u32_0238fac4",
    "gfx_pro_aeabi_uldivmod_turbo",
    "gfx_pro_dcache_clean_mva_stock_hook",
    "gfx_pro_cpukiz_stock_hook",
    "gfx_fast_param_get_u8",
    "gfx_fast_param_get_u16",
    "gfx_fast_param_get_u32",
    "gfx_pro_toplcd_flush_hook",
    "gfx_pro_toplcd_poweroff_hook",
    "gfx_pro_tramp_touch_ui_recv",
    "gfx_pro_tramp_tp_gate",
    "gfx_pro_hwlut_live_get_count",
    "gfx_pro_hwlut_live_get_ptr",
    "gfx_pro_hwlut_live_film_sim_to_lut",
    "gfx_pro_tramp_exif_tiff_parse",
    "gfx_single_eye_search_fast",
    "gfx_pro_predefect_12bit_stock_hook",
    "gfx_pro_predefect_10bit_stock_hook",
    "gfx_chase_crop_yuv2rgb_neon",
    "gfx_chase_feat_pool_32x32_neon",
    "gfx_chase_fft1d_32_neon",
    "gfx_chase_fft2d_32_fwd_neon",
    "gfx_chase_ifft2d_32_neon",
    "gfx_chase_kcf_train_q10_neon",
    "gfx_3a_gain_scale_02402cf0_neon",
    "gfx_eye5_classify_pair_q16",
    "gfx_eye5_refine_validate_neon",
    "gfx_tsk_face_smooth_project_neon",
    "gfx_cdaf_5pt_peak_fit_fast",
    "gfx_cdaf_117zone_slope_peak_neon",
    "gfx_cdaf_117zone_init_bufs_neon",
    "gfx_pro_soft_sleep_wrap_apo_rec",
    "gfx_pro_soft_sleep_wrap_apo_play",
    "gfx_pro_soft_sleep_wrap_apo_setup_rec",
    "gfx_pro_soft_sleep_wrap_apo_setup_play",
    "gfx_pro_soft_sleep_ui_event_hook",
    "pro_mf_tramp_owned",
    "gfx_pro_tramp_recbf_compress_raw",
    "gfx_pro_tramp_imx461_should_use_hcg",
    "gfx_pro_wifi_hook_kasago_tx",
    "gfx_pro_wifi_hook_osl_delay",
    "gfx_pro_shutter_rail_wait_5ms_hook",
    "gfx_pro_shutter_rail_gpio_off_hook",
    "gfx_pro_tramp_lsraw_cfg",
    "gfx_pro_tramp_jpeg_rc_param_get",
    "gfx_pro_wifi_hook_sdioh_req_buf",
    "gfx_pro_wifi_set_bench_mode",
    "gfx_pro_dwc3_apply_live_bench",
    "gfx_pro_dwc3_set_bench_mode",
    "gfx_pro_tramp_vid_bitrate_bps",
    "gfx_pro_tramp_vid_rc_cap_fhd",
    "gfx_pro_tramp_mov_mode_post_cfg",
    "gfx_pro_tramp_mov_row_lookup",
    "gfx_pro_tramp_mov_mve_fps",
    "gfx_pro_tramp_mov_wh_width",
    "gfx_pro_tramp_mov_wh_height",
    "gfx_pro_tramp_imx461_mode_set",
    "gfx_pro_audio_write_int",
    "gfx_pro_audio_write_int_last",
    "gfx_pro_audio_write_ext",
    "gfx_pro_tc_live_tick",
    "gfx_pro_tc_wave_ltc_apply",
    "gfx_pro_tramp_pdaf_curve_guard",
    "",  # was the resize check. The place stays, so later entries keep theirs
    "gfx_pro_tramp_clarity_mem_judge",
    "gfx_pro_tramp_clarity_next_shot",
    "gfx_pro_tramp_clarity_play_ready",
    "gfx_pro_clarity_leave_shooting",
    "gfx_pro_play_preview_keep",
    "gfx_pro_tramp_raw_preview_start",
    "gfx_pro_tramp_raw_preview_finish",
    "gfx_pro_tramp_mtp_stream_start",
    "gfx_pro_tramp_mtp_tx_done",
    "gfx_pro_tramp_uhdr_save",
    "gfx_pro_tramp_fn_dispatch",
    "gfx_pro_tramp_lens_wake_catalog",
    "gfx_eye_pair_retry",
    "gfx_pro_psms_settle_eep_hook",
    "gfx_pro_hwlut_live_enabled",
    "gfx_pro_uhdr_save_job",
    "gfx_pro_tramp_uhdr_raw_release",
    "gfx_pro_shutter_flags_equal",
    "gfx_pro_shutter_check_primary",
    "gfx_pro_shutter_merge_optional",
    "gfx_pro_shutter_merge_primary",
    "gfx_pro_tramp_natcolor_ccm",
    "gfx_pro_tramp_natcolor_tone",
    "gfx_pro_tramp_natcolor_chroma",
    "gfx_pro_tramp_natcolor_film",
    "gfx_pro_tramp_natcolor_mono",
    "gfx_pro_tramp_natcolor_filter",
    "gfx_pro_tramp_natcolor_photo",
    "gfx_pro_tramp_natcolor_bracket",
    "gfx_pro_tramp_natcolor_convert",
    "gfx_pro_tramp_natcolor_choose",
    "gfx_pro_bank_film",
    "gfx_pro_bank_keep",
    "gfx_pro_tramp_bank_copy",
    "gfx_pro_natcolor_photo_cfg",
    "gfx_pro_natcolor_stage_ccm",
    "gfx_pro_natcolor_stage_tone",
    "gfx_pro_natcolor_stage_chroma",
    "gfx_pro_shoot_preshoot_set",
    "gfx_pro_tramp_shoot_request",
    "gfx_pro_shoot_ui_event",
    "pro_gate_watch_enter",
    "pro_gate_watch_restore",
    "pro_gate_pools_closed",
    "pro_gate_params",
    "pro_gate_rule",
    "pro_gate_rec_start",
    "pro_gate_rec_send",
    "pro_movie_shutter",
    "pro_movie_encoder_map",
    "pro_movie_slow_card",
    "pro_movie_seconds_get",
    "pro_movie_seconds_draw",
    "pro_movie_mjpeg_submit",
    "pro_movie_scaler_run",
    "pro_movie_thumb_scale",
    "pro_movie_mjpeg_copy",
    "pro_movie_mjpeg_header",
    "gfx_pro_assist_clear",
    "gfx_pro_assist_video",
    "gfx_pro_tramp_lcd_pick",
    "gfx_pro_hook_lcd_class",
    "gfx_pro_hook_lcd_line",
    "gfx_pro_assist_wait",
    "gfx_subj_raw_to_list",
    "gfx_af_eye_pair",
    "gfx_af_eye_pick",
    "gfx_af_sweep_samples",
    "gfx_pro_tramp_af_horizon",  # 0x0255C010: r12 is free there, changes only r8
    "gfx_pro_ra_done",
    "gfx_pro_ra_pick",
    "gfx_pro_ra_read",
    "gfx_pro_ssd_capacity",
    "gfx_pro_ssd_port",
    "gfx_pro_tramp_ssd_read",
    "gfx_pro_tramp_ssd_write",
    "gfx_pro_tramp_ssd_usb_run",
    "gfx_pro_tramp_ssd_usb_stop",
    "gfx_pro_clean_first",
    "gfx_pro_tramp_clean_done",
    "gfx_pro_audio_recorder_receive",
    "gfx_pro_tramp_hdr_still_mark",
    "gfx_pro_hdr_still_rgb",
    "gfx_pro_tramp_hdr_still_save",
    "gfx_pro_tramp_dr_offset",
    "gfx_pro_tramp_dr_tag",
    "gfx_pro_tramp_meter_gain",
    "gfx_pro_tramp_meter_step",
    "gfx_pro_tramp_isp_params",
    "gfx_pro_tramp_lens_frame",
    "gfx_pro_tramp_lens_radial",
    "gfx_pro_tramp_text_scale",
    "pro_mf_pool_mode",
    "gfx_pro_assist_lock",
    "gfx_pro_tramp_clip_tags_encoder",
    "gfx_pro_tramp_clip_tags_header",
    "gfx_pro_tramp_msg_draw",
    "gfx_pro_tramp_msg_draw_view",
    "gfx_pro_tramp_bulb_clock",
    "gfx_pro_psms_settled_hook",
    "gfx_pro_psms_begin_hook",
    "gfx_pro_tramp_hdr_still_convert",
    "pro_movie_raw_release",
    "pro_movie_raw_ring",
    "pro_movie_raw_pack",
    "pro_movie_raw_unpack",
    "pro_movie_raw_space",
    "pro_ser_step",
    "gfx_pro_card_receive",
    "gfx_pro_menu_closing",
    "gfx_pro_menu_q_back",
    "pro_es_short_first",
    "pro_es_short_read",
    "pro_es_short_begin",
    "pro_es_short_16",
    "pro_es_short_14",
    "gfx_pro_play_decoder_close",
    "gfx_pro_play_decoder_wait",
    "pro_play_clip_codec",
    "pro_play_clip_read",
    "gfx_pro_tramp_clarity_mix_photo",
    "gfx_pro_tramp_clarity_mix_live",
    "gfx_pro_tramp_clarity_mix_live_end",
    "gfx_pro_tramp_clarity_photo_joins",
)

# Zero-clobber atomic A/B trampolines (preserve caller r0-r12 / NZCV).
ZCLOB_SYM_ORDER: Tuple[str, ...] = (
    "gfx_pro_tramp_icon_03fd0924",
    "gfx_pro_tramp_vid_rc_cap_4k",
    "gfx_pro_tramp_jpeg_hard_cap",
    "gfx_pro_tramp_wave_first",            # Preserves live r12 PCM pointer @ 0x0129b7d0
    "gfx_pro_tramp_clarity_early_unlock",  # Mid-fn @ 0x022C3A40: preserves all regs except r3
    "gfx_pro_tramp_clarity_capture_mode",  # Mid-fn @ 0x022DC6A4: preserves all regs except r3
    "gfx_pro_tramp_mtp_dcfg_init",       # Mid-fn @ 0x021A9E10: changes only r2
    "gfx_pro_tramp_fsim_card_hdr",         # Mid-fn @ 0x03DA01C4: replays ldr r3,[r11,#-0xfc]; cmp r3,#0
    "gfx_pro_tramp_fsim_desc_h",           # Mid-fn @ 0x03DA1B30: preserves mid-fn r6
    "gfx_pro_tramp_pdaf_row_guard",        # 0x0254A8B4: r12 holds the first sample
)

# Optional USB debug-gate hook (enabled only with --debug-gate).
DEBUG_GATE_ADDR = 0x0129_D25C
DEBUG_GATE_EXP_ORIG = 0xE92D_4830


@dataclass(frozen=True)
class FeatureGroup:
    key: str
    title: str
    status: str  # "verified_live" | "verified_emu" | "experimental"
    required: bool
    summary: str


FEATURES: Dict[str, FeatureGroup] = {
    "core": FeatureGroup(
        key="core",
        title="Core Safety, OSD & A/B Engine",
        status="verified_live",
        required=True,
        summary="Fatal exception catcher, LCDC1 OSD/observer, Core 3 PDAF curve bounds guard.",
    ),
    "menus": FeatureGroup(
        key="menus",
        title="Native Menus, Icons & Themes",
        status="verified_emu",
        required=False,
        summary="Profile-specific native menus, icons and themes.",
    ),
    "turbo": FeatureGroup(
        key="turbo",
        title="System, Math, UI & SPI4 Turbo",
        status="verified_live",
        required=False,
        summary="Fast memcpy/memset, YUV->ABGR, CLZ log2/uldivmod, inline SPI4 poll, top sub-LCD HUD.",
    ),
    "touch_exif": FeatureGroup(
        key="touch_exif",
        title="Touch-in-Settings, 60 Hz LCD & EXIF",
        status="verified_emu",
        required=False,
        summary="Left-rail Settings touch fix (is_child >= 2u), Rear LCD 60 Hz (PAL bypass), playback EXIF hook.",
    ),
    "af_capture": FeatureGroup(
        key="af_capture",
        title="AF / Eye-AF / 3A / Pre-Defect Turbo",
        status="verified_emu",
        required=False,
        summary="TSK_CHASE KCF/FFT + Subject AF ridge/Vehicle pupil suppress, Eye5, CDAF, pre-defect hooks.",
    ),
    "hwlut": FeatureGroup(
        key="hwlut",
        title="Hardware 3D LUT & Open Log Engine",
        status="verified_emu",
        required=False,
        summary="XP4 film looks, optional USER .CUBE and cinema log curves with optional embedded .flog.",
    ),
    "stills": FeatureGroup(
        key="stills",
        title="Stills Formats, GND & Dual Gain",
        status="experimental",
        required=False,
        summary="LSRAW budgets, Q98/Q99, GND, gain and Pixel Shift wait. ND/DGO require a sequence provider.",
    ),
    "cinema": FeatureGroup(
        key="cinema",
        title="Video Formats & Cinema Modes",
        status="experimental",
        required=False,
        summary="Movie bitrate, S08 preflight and recorder integration. Open Gate requires a verified producer. HFR disabled.",
    ),
    "movie_table": FeatureGroup(
        key="movie_table",
        title="Movie Size Tables",
        status="experimental",
        required=False,
        summary="Loads and unloads the stock table changes that 2880 x 2160, 3840 x 2880 and 75p need.",
    ),
    "open_gate": FeatureGroup(
        key="open_gate",
        title="2880 x 2160 Movie",
        status="experimental",
        required=False,
        summary="Playback of 2880 x 2160 clips. With gate_rows also recording at 23.98, 24, 25 and 29.97p.",
    ),
    "open_gate_full": FeatureGroup(
        key="open_gate_full",
        title="3840 x 2880 Movie",
        status="experimental",
        required=False,
        summary="3840 x 2880 recording at 23.98 and 24p, with gate_rows only. Never recorded on a camera. Playback shows the small picture and refuses PLAY.",
    ),
    "fhd75": FeatureGroup(
        key="fhd75",
        title="Full HD 75p",
        status="experimental",
        required=False,
        summary="1920 x 1080 at 75p, with rate_75p only. In no ready-made set. On a camera the 75p mode stopped Live View from restarting, and the menu no longer reacted.",
    ),
    "gate_rows": FeatureGroup(
        key="gate_rows",
        title="4:3 in the Movie Menu",
        status="experimental",
        required=False,
        summary="Opens the rows of open_gate and open_gate_full. Without it they are hidden. 2880 x 2160 was chosen and recorded on a camera at 23.98 and 29.97p.",
    ),
    "rate_75p": FeatureGroup(
        key="rate_75p",
        title="75p in the Movie Menu",
        status="experimental",
        required=False,
        summary="Opens the row of fhd75. In no ready-made set. On a camera the 75p mode stopped Live View from restarting, and the menu no longer reacted.",
    ),
    "movie_buffers": FeatureGroup(
        key="movie_buffers",
        title="Larger Full HD Buffers",
        status="experimental",
        required=False,
        summary="600 and 720 Mb/s in Full HD, experimental. Uses 4K buffer memory. Short clips recorded on a camera, the full rates are not proven.",
    ),
    "mjpeg": FeatureGroup(
        key="mjpeg",
        title="MJPEG Movie",
        status="experimental",
        required=False,
        summary="RECORD MODE > MJPEG 422 for Full HD up to 29.97p. On a camera an earlier version never ended the recording. The fix is only replayed.",
    ),
    "uhdr": FeatureGroup(
        key="uhdr",
        title="Ultra HDR JPEG",
        status="experimental",
        required=False,
        summary="JPEG QUALITY > ULTRA HDR adds a highlight gain map to the saved JPEG.",
    ),
    "multiframe": FeatureGroup(
        key="multiframe",
        title="Live GND",
        status="experimental",
        required=False,
        summary="LIVE GND edits the RAW before it is saved. Also the base of held_frames.",
    ),
    "held_frames": FeatureGroup(
        key="held_frames",
        title="Live ND and Stacking",
        status="experimental",
        required=False,
        summary="LIVE ND, STAR TRAILS, FOCUS STACK and two-frame SW DGO keep frames in RAW buffers borrowed from the camera.",
    ),
    "series": FeatureGroup(
        key="series",
        title="Merge Saved Series",
        status="experimental",
        required=False,
        summary="What LIVE ND, STAR TRAILS, MERGE and FOCUS STACK share: they merge saved photos in Playback's RAW CONVERSION. Uncompressed RAW only. Shows no row by itself.",
    ),
    "series_nd": FeatureGroup(
        key="series_nd",
        title="Live ND From Saved Photos",
        status="experimental",
        required=False,
        summary="LIVE ND: the mean of 2, 4, 8 or 16 saved photos. Never run on a camera.",
    ),
    "series_trails": FeatureGroup(
        key="series_trails",
        title="Star Trails From Saved Photos",
        status="experimental",
        required=False,
        summary="STAR TRAILS: the brightest value of 2, 4, 8 or 16 saved photos. Never run on a camera.",
    ),
    "series_hdr": FeatureGroup(
        key="series_hdr",
        title="Merge Two Exposures",
        status="experimental",
        required=False,
        summary="DUAL GAIN > MERGE from two saved photos, the darker one first. 10 of 10 real pairs from five brackets at ISO 8000 merged in tests on a computer. Never run on a camera.",
    ),
    "series_focus": FeatureGroup(
        key="series_focus",
        title="Focus Stack From Saved Photos",
        status="experimental",
        required=False,
        summary="FOCUS STACK from saved photos. Not ready: it refused a real focus bracket at ISO 8000.",
    ),
    "capture_merge": FeatureGroup(
        key="capture_merge",
        title="Live ND, Star Trails and HDR at Capture",
        status="experimental",
        required=False,
        summary="One press takes the series and one more photo, and that one gets the merged picture. Needs uncompressed RAW and, except HDR, the electronic shutter. Never run on a camera.",
    ),
    "shooting": FeatureGroup(
        key="shooting",
        title="Shutter Button Features",
        status="experimental",
        required=False,
        summary="Snap focus, bulb timer, long bulb, 12-bit ES burst, pre-shot and auto-level release.",
    ),
    "hdr_heif": FeatureGroup(
        key="hdr_heif",
        title="HDR HEIF From RAW",
        status="experimental",
        required=False,
        summary="PLAY BACK MENU > HDR HEIF saves a 10-bit HLG or PQ .HIF from a TIFF 16-bit RAW conversion.",
    ),
    "picture": FeatureGroup(
        key="picture",
        title="Picture Options",
        status="experimental",
        required=False,
        summary="Area D-Range, stronger skin smoothing, recipes, adapted lenses and FAST RAW PREVIEW. Photos only.",
    ),
    "dr800": FeatureGroup(
        key="dr800",
        title="DR800",
        status="experimental",
        required=False,
        summary="DYNAMIC RANGE > DR800: photos only, fixed ISO 800 or higher, else DR400. On the camera as bright as DR100, the RAW 0.96 stops below DR400.",
    ),
    "clarity_ahead": FeatureGroup(
        key="clarity_ahead",
        title="Clarity Speed",
        status="experimental",
        required=False,
        summary="AHEAD allows the next photo while one Clarity job runs. Playback still waits for it.",
    ),
    "card_files": FeatureGroup(
        key="card_files",
        title="Files From The Card",
        status="experimental",
        required=False,
        summary="Reads RECIPES/RECIPE.TXT, LENSES/LENS1..3.TXT, LUTS/USER.CUBE and one LOG/*.FLOG in another task when you select them. Read only.",
    ),
    "usb_ssd": FeatureGroup(
        key="usb_ssd",
        title="USB-C SSD As Slot 2",
        status="experimental",
        required=False,
        summary="A powered USB-C drive in place of card slot 2. Never run on a camera. In no profile.",
    ),
    "movie_raw": FeatureGroup(
        key="movie_raw",
        title="Compressed RAW Movie",
        status="experimental",
        required=False,
        summary="MJPEG / RAW MOVIE > RAW 4K (to 25p), RAW 3K and RAW 2.3K (to 29.97p) with a 4K 16:9 setting. One clip of RAW 2.3K, 5 s, recorded on a camera. The camera cannot play them.",
    ),
    "es_short": FeatureGroup(
        key="es_short",
        title="Shorter ES Lag",
        status="experimental",
        required=False,
        summary="A single photo with the electronic shutter from 1/60 to 1/3200 s starts after a 25 ms frame, not a full one. On a camera 45 ms instead of 385 ms in 16-bit. The check of the pictures is still open.",
    ),
    "audio_tc": FeatureGroup(
        key="audio_tc",
        title="Audio DSP & Timecode Engine",
        status="experimental",
        required=False,
        summary="TSK_AUDIO/TSK_WAVE (zclob r12-safe) DSP + streaming 720-frame SMPTE 12M LTC & Top-LCD TC.",
    ),
    "sleep_rail": FeatureGroup(
        key="sleep_rail",
        title="UI Events",
        status="experimental",
        required=False,
        summary="The call where shooting features and Soft Sleep see keys and power events. Stock controls shutter power.",
    ),
    "soft_sleep": FeatureGroup(
        key="soft_sleep",
        title="Soft Sleep",
        status="experimental",
        required=False,
        summary="Left out: the camera switches off as stock does. The group never switches only the screens off, and with the switch on MOVIE or with USB it keeps the camera on for good.",
    ),
    "shutter_lag": FeatureGroup(
        key="shutter_lag",
        title="Still shutter release",
        status="experimental",
        required=False,
        summary="Speed up recording flag comparisons and dependency scans. Camera timing pending.",
    ),
    "lcd_refresh": FeatureGroup(
        key="lcd_refresh",
        title="LCD REFRESH",
        status="experimental",
        required=False,
        summary="SCREEN SETUP > LCD REFRESH, 60 Hz for the rear screen. Off by default. Without the group the row and its three hooks are gone.",
    ),
    "people": FeatureGroup(
        key="people",
        title="People Finder",
        status="experimental",
        required=False,
        summary="PEOPLE FINDER in the AF menu, off by default: our own models look for faces and eyes in HUMAN while stock finds no face. Needs PEOPLE.GSC and EYE.GSC on a card.",
    ),
    "second_look": FeatureGroup(
        key="second_look",
        title="Second Look",
        status="experimental",
        required=False,
        summary="SECOND LOOK in the AF menu, off by default: ANIMAL and VEHICLE look again, closer, at the AF box or at their own best guess where the first look is not enough. Needs model files with the extra cutoffs. Never run on a camera.",
    ),
    "messages": FeatureGroup(
        key="messages",
        title="Messages",
        status="experimental",
        required=False,
        summary="Short messages in the shooting view: Fn1 changes, screenshots, and LIVE GND photos without a gradient.",
    ),
    "comms_diag": FeatureGroup(
        key="comms_diag",
        title="Wi-Fi, USB-C & Flash Diagnostics",
        status="verified_emu",
        required=False,
        summary="BCM43438 SDIO 512 B + TX retry/delay hooks, optional USB burst tuning, flash timer NOP.",
    ),
}

# Groups that no ready-made profile contains.
LEFT_OUT: Tuple[str, ...] = ("usb_ssd", "held_frames", "series_focus", "soft_sleep", "fhd75", "rate_75p")
# Two ways to do the same: one owner of the four menu rows.
EXCLUDES: Tuple[Tuple[str, str], ...] = (("held_frames", "series"),)
PROFILES: Dict[str, Tuple[str, ...]] = {
    "minimal": ("core",),
    "stills": ("core", "menus", "turbo", "touch_exif", "af_capture", "hwlut", "stills",
               "uhdr", "multiframe", "held_frames", "series", "series_nd", "series_trails", "series_hdr", "capture_merge", "shooting", "hdr_heif", "picture", "card_files", "sleep_rail", "soft_sleep", "messages", "shutter_lag", "lcd_refresh"),
    "cinema": ("core", "menus", "turbo", "touch_exif", "hwlut", "cinema", "movie_table", "open_gate", "open_gate_full",
               "fhd75", "movie_buffers", "mjpeg", "card_files", "audio_tc", "sleep_rail", "soft_sleep", "messages", "shutter_lag", "lcd_refresh"),
    # The drive code writes to a disk and has never run on a camera, so it must be asked for by name.
    "full": tuple(FEATURES),
}
PROFILES = {name: tuple(k for k in keys if k not in LEFT_OUT) for name, keys in PROFILES.items()}


# A group that sits on another one is left out when that one is.
FEATURE_NEEDS: Dict[str, Tuple[str, ...]] = {
    "movie_table": ("menus", "cinema"),
    "open_gate": ("menus", "cinema", "movie_table"),
    "open_gate_full": ("menus", "cinema", "movie_table"),
    "fhd75": ("menus", "cinema", "movie_table"),
    "gate_rows": ("menus", "cinema", "movie_table", "open_gate"),
    "rate_75p": ("menus", "cinema", "movie_table", "fhd75"),
    "movie_buffers": ("cinema",),
    "mjpeg": ("menus", "cinema"),
    "movie_raw": ("menus", "cinema"),
    "uhdr": ("menus", "stills"),
    "multiframe": ("menus", "stills", "sleep_rail"),
    "held_frames": ("menus", "stills", "sleep_rail", "multiframe"),
    "series": ("menus", "stills"),
    "series_nd": ("menus", "stills", "series"),
    "series_trails": ("menus", "stills", "series"),
    "series_hdr": ("menus", "stills", "series"),
    "series_focus": ("menus", "stills", "series"),
    "capture_merge": ("menus", "stills", "sleep_rail", "multiframe", "shooting", "series", "uhdr", "messages"),
    "es_short": ("menus", "stills"),
    "hdr_heif": ("menus", "hwlut", "stills"),
    "picture": ("menus", "hwlut", "stills"),
    "clarity_ahead": ("menus", "hwlut", "stills", "picture", "messages"),
    "dr800": ("menus", "hwlut", "stills", "picture"),
    "card_files": ("menus", "hwlut"),
    "usb_ssd": ("menus", "comms_diag"),
    "shooting": ("menus", "sleep_rail"),
    "soft_sleep": ("sleep_rail",),
    "messages": ("menus",),
    "people": ("menus", "af_capture"),
    "second_look": ("menus", "af_capture"),
    "lcd_refresh": ("menus",),
}

# Several features share this call. Without any of the named groups it goes
# straight to the second target.
SHARED_HOOKS: Dict[str, Tuple[Tuple[str, ...], str]] = {
    "soft_sleep_ui_event": (("shooting", "multiframe"), "gfx_pro_soft_sleep_ui_event_hook"),
}

@dataclass(frozen=True)
class HookSpec:
    name: str
    feature: str
    kind: str  # "branch" | "word"
    addr: int
    exp_orig: int
    target: str = ""  # symbol name in tramp_va for kind=="branch"
    is_bl: bool = False
    word_val: int = 0  # literal u32 for kind=="word"


# Explicit AF experiments. Keep the stock pair routine callable at 0x025A7A4C.
EYE_RETRY_HOOK = HookSpec("eye_pair_retry", "af_capture", "branch", 0x025A8E38,
                          0xEBFFFB03, "gfx_eye_pair_retry", True)
EYE_WINDOW36_HOOK = HookSpec("eye_window36", "af_capture", "word", 0x025A7A90,
                             0xE3A03028, word_val=0xE3A03024)
USB_EVENT_HOOK = HookSpec("usb_device_event", "comms_diag", "branch", 0x021ABC24,
                          0xE2143C0F, "gfx_pro_tramp_usb_event")

# Only in --feature-tests builds. Observe an existing still job once per stock call.
LSRAW_TIMING_HOOK = HookSpec("lsraw_observe_submit", "stills", "branch", 0x02298560,
                             0xEB0083B9, "gfx_pro_lsraw_observe_submit", True)
# Attach measurements to the UI observer so a control build can omit shutter_lag.
SHUTTER_TIMING_HOOKS = (
    HookSpec("shutter_trace_request", "sleep_rail", "branch", 0x022BAB60, 0xEB006ACF, "gfx_pro_shutter_request", True),
    HookSpec("shutter_trace_dispatch", "sleep_rail", "branch", 0x022C0784, 0xEB005302, "gfx_pro_shutter_dispatch", True),
)

# Separate opt-in on 2.13. Raw result, conditional conversion and S1 cue request.
AF_OBSERVE_HOOKS = (
    HookSpec("af_observe_result", "af_capture", "branch", 0x02266BE8, 0xEBFFFFC2, "pro_af_result", True),
    HookSpec("af_observe_convert", "af_capture", "branch", 0x02266B24, 0xEBFFCC5C, "pro_af_convert", True),
    HookSpec("af_observe_cue", "af_capture", "branch", 0x0223B110, 0xEB008C01, "pro_af_cue", True),
)

# Separate opt-in on 2.13. Peaks and refusals of stock frame memory, at calls made under semaphore 0x79.
MEM_WATCH_HOOKS = (
    HookSpec("mem_watch_movie_wait", "stills", "branch", 0x02294E1C, 0xEBC0849C, "pro_mem_tap_wait", True),
    HookSpec("mem_watch_movie_done", "stills", "branch", 0x02294EC0, 0xEBC0866F, "pro_mem_tap_done", True),
)

# Test twins only (--clarity-probe). Reads what goes into stock's last Clarity step and what comes out.
CLARITY_PROBE_HOOK = HookSpec("clarity_probe", "stills", "branch", 0x022A1700, 0xEB00635D, "gfx_pro_clarity_probe", True)

# Standard hook table (matches verified GFX100S 2.13 RAM opcodes verbatim).
# 2.13 UI classification sites preceding the hooked icon accessors. The actual
# stock table still stops at F83 with the special F84 entry stored separately.
UI_ICON_LAST = 0xFA5
_UI_ICON_R3 = (0x03BF3200, 0x03BF504C, 0x03BF538C, 0x03BF55F4, 0x03BF5D54,
               0x03FCCBDC, 0x03FCCC64, 0x03FD1C04, 0x03FD1CF4)

HOOK_SPECS: Tuple[HookSpec, ...] = (
    # Core safety & OSD
    HookSpec("hw_exc_fatal_panic", "core", "branch", 0x00057BE8, 0xEBFFFFC3, "gfx_pro_hw_exception_handler", True),
    HookSpec("lcdc1_live_osd_abgr", "core", "branch", 0x0126946C, 0xEBB7C6C7, "gfx_pro_lcdc1_commit_trampoline", True),
    HookSpec("assist_osd_clear", "core", "branch", 0x01281408, 0xEB03A989, "gfx_pro_assist_clear", True),
    HookSpec("assist_video_geometry", "core", "branch", 0x0126961C, 0xEBB7C65B, "gfx_pro_assist_video", True),
    HookSpec("play_preview_keep", "core", "branch", 0x02305A54, 0xEBFE8161, "gfx_pro_play_preview_keep", True),
    HookSpec("play_decoder_close", "core", "branch", 0x0120409C, 0xEB000D67, "gfx_pro_play_decoder_close", True),
    HookSpec("play_decoder_wait", "core", "branch", 0x012043E8, 0xEB001429, "gfx_pro_play_decoder_wait", True),
    HookSpec("play_clip_codec", "core", "branch", 0x011AD18C, 0xEBFEB4EB, "pro_play_clip_codec", True),
    HookSpec("play_clip_read", "core", "ptr", 0x044E4B8C, 0x011ADD58, "pro_play_clip_read"),
    HookSpec("assist_osd_wait", "core", "branch", 0x01281780, 0xEB00D5D8, "gfx_pro_assist_wait", True),
    HookSpec("assist_frame_lock", "core", "branch", 0x01281D8C, 0xEB000672, "gfx_pro_assist_lock", True),
    HookSpec("lcd_refresh_pick", "lcd_refresh", "branch", 0x0228F8DC, 0xE92D4830, "gfx_pro_tramp_lcd_pick", False),
    HookSpec("lcd_refresh_class", "lcd_refresh", "branch", 0x02389BE0, 0xEBBB1DE2, "gfx_pro_hook_lcd_class", True),
    HookSpec("lcd_refresh_line", "lcd_refresh", "branch", 0x0235CAC8, 0xE14B51B8, "gfx_pro_hook_lcd_line", True),
    HookSpec("pdaf_curve_guard", "core", "branch", 0x0254650C, 0xE92D4FF0, "gfx_pro_tramp_pdaf_curve_guard", False),
    HookSpec("pdaf_row_guard", "core", "branch", 0x0254A8B4, 0xE3550001, "gfx_pro_tramp_pdaf_row_guard", False),
    # Native menu engine + RAM state-machine wrappers
    HookSpec("native_menu_pred", "menus", "branch", 0x02170F44, 0xE92D4FF0, "gfx_pro_tramp_menu_pred"),
    HookSpec("native_menu_get", "menus", "branch", 0x021697E4, 0xE92D4FF0, "gfx_pro_tramp_menu_get"),
    HookSpec("native_menu_gate", "menus", "branch", 0x0215B650, 0xE92D4830, "gfx_pro_tramp_menu_gate"),
    HookSpec("native_menu_commit", "menus", "branch", 0x0215DEBC, 0xE92D4FF0, "gfx_pro_tramp_menu_commit"),
    HookSpec("native_menu_opening", "menus", "branch", 0x0215BCEC, 0xEBC05F06, "gfx_pro_menu_closing", True),
    HookSpec("native_menu_closing", "menus", "branch", 0x0215BD04, 0xEBC05F00, "gfx_pro_menu_closing", True),
    HookSpec("native_menu_q_back", "menus", "branch", 0x0215BD44, 0xEBFFE061, "gfx_pro_menu_q_back", True),
    # OK in the MF ASSIST lists (groups 0x55A, 0x55B). Only the values 0 to 3 are known there and only 4 and up get past this
    # branch: stock then waits for a deeper list for ever, and RIGHT stays dead. Without it our rows end the step as STANDARD does.
    HookSpec("mf_assist_ok", "menus", "word", 0x02029ABC, 0x1AFFFFCB, word_val=0xE320F000),
    HookSpec("sm_pwr_conn_rt1", "menus", "ptr", 0x026F08A0, 0x02038EF0, "gfx_pro_wrap_pwr_conn_rt1"),
    HookSpec("sm_pwr_ok_alt", "menus", "ptr", 0x026F08E4, 0x0203CC18, "gfx_pro_wrap_pwr_ok_alt"),
    HookSpec("sm_pwr_conn_okrt2", "menus", "ptr", 0x026F096C, 0x0203E898, "gfx_pro_wrap_pwr_conn_okrt2"),
    HookSpec("sm_pwr_ok", "menus", "ptr", 0x026F09F8, 0x020433BC, "gfx_pro_wrap_pwr_ok"),
    # MOVW r3 (r2 at 03FD1720). Only the 12-bit immediate changes.
    *(HookSpec(f"ui_icon_limit_{addr:x}", "menus", "word", addr, 0xE3003F84,
               word_val=0xE3003000 | UI_ICON_LAST) for addr in _UI_ICON_R3),
    HookSpec("ui_icon_limit_3fd1720", "menus", "word", 0x03FD1720, 0xE3002F84,
             word_val=0xE3002000 | UI_ICON_LAST),
    # Text measurement, custom 4-bit AA icons and themes
    HookSpec("ui_ascii_glyphs", "menus", "branch", 0x03FCBD94, 0xE52DB004, "gfx_pro_hook_ascii_to_u16"),
    HookSpec("ui_text_scale", "menus", "branch", 0x03FD1978, 0xE35004FE, "gfx_pro_tramp_text_scale"),
    HookSpec("ui_measure_text", "menus", "branch", 0x03FD1B00, 0xE92D4FF0, "gfx_pro_tramp_measure_text"),
    HookSpec("ui_icon_width", "menus", "branch", 0x03FD1990, 0xE52DB004, "gfx_pro_hook_icon_width"),
    HookSpec("ui_icon_height", "menus", "branch", 0x03FD19EC, 0xE52DB004, "gfx_pro_hook_icon_height"),
    HookSpec("ui_icon_kind", "menus", "branch", 0x03FD1A48, 0xE52DB004, "gfx_pro_hook_icon_kind"),
    HookSpec("ui_icon_desc", "menus", "branch", 0x03FD1AA4, 0xE52DB004, "gfx_pro_hook_icon_desc"),
    HookSpec("ui_icon_raster", "menus", "branch", 0x03FD0924, 0xE594500C, "gfx_pro_tramp_icon_03fd0924"),
    HookSpec("ui_theme_palette", "menus", "branch", 0x03C3199C, 0xE92D48F0, "gfx_pro_tramp_theme_palette"),
    HookSpec("ui_theme_menu_allow", "menus", "branch", 0x03C318C4, 0xE52DB004, "gfx_pro_tramp_theme_menu_allow"),
    # System / UI / Math / SPI4 / Top sub-LCD turbo
    HookSpec("turbo_memset32", "turbo", "branch", 0x012BA18C, 0xE52DB004, "gfx_turbo_memset32"),
    HookSpec("turbo_memset", "turbo", "branch", 0x012BA1B4, 0xE1803002, "gfx_turbo_memset"),
    HookSpec("turbo_memcpy", "turbo", "branch", 0x012B9FBC, 0xE92D4870, "gfx_turbo_memcpy"),
    HookSpec("turbo_dt_memset", "turbo", "branch", 0x03FD2C60, 0xE6EF1071, "gfx_turbo_memset"),
    HookSpec("turbo_dt_memcpy", "turbo", "branch", 0x03FD2D1C, 0xE16F3F12, "gfx_turbo_memcpy"),
    HookSpec("turbo_yuv2abgr", "turbo", "branch", 0x01289EB4, 0xE92D4FF0, "gfx_turbo_yycbcr422_to_abgr8888"),
    HookSpec("turbo_fdl_blit", "turbo", "branch", 0x03FD30A8, 0xE92D4FF0, "gfx_turbo_fdl_gray16_to_abgr"),
    HookSpec("turbo_ev_log2", "turbo", "branch", 0x0238F9E8, 0xE1903001, "gfx_pro_ev_log2_pow2_div"),
    HookSpec("ev_log2_u32_0238fac4", "turbo", "branch", 0x0238FAC4, 0xE52DB004, "gfx_pro_ev_log2_u32_0238fac4"),
    HookSpec("turbo_uldivmod", "turbo", "branch", 0x0005B2A0, 0xE3530000, "gfx_pro_aeabi_uldivmod_turbo"),
    HookSpec("turbo_mva_clean", "turbo", "branch", 0x00059224, 0xE3A02002, "gfx_pro_dcache_clean_mva_stock_hook"),
    HookSpec("turbo_cpukiz_neon", "turbo", "branch", 0x022AA5A4, 0xE92D4FF0, "gfx_pro_cpukiz_stock_hook"),
    HookSpec("turbo_param_u8", "turbo", "branch", 0x0129D568, 0xE92D4800, "gfx_fast_param_get_u8"),
    HookSpec("turbo_param_u16", "turbo", "branch", 0x0129D578, 0xE92D4830, "gfx_fast_param_get_u16"),
    HookSpec("turbo_param_u32", "turbo", "branch", 0x0129D5C4, 0xE92D4830, "gfx_fast_param_get_u32"),
    HookSpec("toplcd_flush_case6", "turbo", "branch", 0x0124CD7C, 0xEBFFFF1C, "gfx_pro_toplcd_flush_hook", True),
    HookSpec("toplcd_flush_case7", "turbo", "branch", 0x0124D2F0, 0xEBFFFDBF, "gfx_pro_toplcd_flush_hook", True),
    HookSpec("toplcd_flush_case8", "turbo", "branch", 0x0124D33C, 0xEBFFFDAC, "gfx_pro_toplcd_flush_hook", True),
    HookSpec("toplcd_flush_case9", "turbo", "branch", 0x0124D390, 0xEBFFFD97, "gfx_pro_toplcd_flush_hook", True),
    HookSpec("toplcd_poweroff", "turbo", "branch", 0x012EEDF0, 0xEBFD7457, "gfx_pro_toplcd_poweroff_hook", True),
    HookSpec("spi4_poll_loop1_0", "turbo", "word", 0x02393774, 0xE24B0018, word_val=0xE30C0204),
    HookSpec("spi4_poll_loop1_1", "turbo", "word", 0x02393778, 0xEBB88B3D, word_val=0xE34F0FF6),
    HookSpec("spi4_poll_loop1_2", "turbo", "word", 0x0239377C, 0xE55B3018, word_val=0xE5903000),
    HookSpec("spi4_poll_loop1_3", "turbo", "word", 0x02393780, 0xE3530000, word_val=0xE3130001),
    HookSpec("spi4_poll_loop1_4", "turbo", "word", 0x02393784, 0x1AFFFFFA, word_val=0x1AFFFFFC),
    HookSpec("spi4_poll_loop2_0", "turbo", "word", 0x023938A8, 0xE24B0020, word_val=0xE30C0204),
    HookSpec("spi4_poll_loop2_1", "turbo", "word", 0x023938AC, 0xEBB88AF0, word_val=0xE34F0FF6),
    HookSpec("spi4_poll_loop2_2", "turbo", "word", 0x023938B0, 0xE55B3020, word_val=0xE5903000),
    HookSpec("spi4_poll_loop2_3", "turbo", "word", 0x023938B4, 0xE3530000, word_val=0xE3130001),
    # Touch-in-Settings & Playback EXIF
    HookSpec("touch_ui_recv", "touch_exif", "branch", 0x020ACA9C, 0xEB052EB2, "gfx_pro_tramp_touch_ui_recv", True),
    HookSpec("tp_menu_gate", "touch_exif", "branch", 0x0124DFD8, 0xE5D43003, "gfx_pro_tramp_tp_gate", True),
    HookSpec("pb_exif_tiff_parse", "touch_exif", "branch", 0x011A8C74, 0xE92D4FF0, "gfx_pro_tramp_exif_tiff_parse"),
    # Hardware 3D LUT routing
    HookSpec("hwlut_get_count", "hwlut", "branch", 0x011D5E14, 0xE52DB004, "gfx_pro_hwlut_live_get_count"),
    HookSpec("hwlut_get_ptr", "hwlut", "branch", 0x011D5DD0, 0xE52DB004, "gfx_pro_hwlut_live_get_ptr"),
    HookSpec("hwlut_film_sim_route", "hwlut", "branch", 0x0219907C, 0xE92D4BF0, "gfx_pro_hwlut_live_film_sim_to_lut"),
    HookSpec("hwlut_enable", "hwlut", "branch", 0x02199994, 0xE92D4830, "gfx_pro_hwlut_live_enabled"),
    # NATURAL films. Shared by Live View and still processing.
    HookSpec("natcolor_ccm", "hwlut", "branch", 0x0219A7C4, 0xE92D49F0, "gfx_pro_natcolor_stage_ccm"),
    HookSpec("natcolor_tone", "hwlut", "branch", 0x0219B05C, 0xE92D49F0, "gfx_pro_natcolor_stage_tone"),
    HookSpec("natcolor_chroma", "hwlut", "branch", 0x02194D58, 0xE92D4870, "gfx_pro_natcolor_stage_chroma"),
    HookSpec("natcolor_film", "hwlut", "branch", 0x021A5630, 0xE52DB004, "gfx_pro_tramp_natcolor_film"),
    HookSpec("natcolor_mono", "hwlut", "branch", 0x021A614C, 0xE52DB004, "gfx_pro_tramp_natcolor_mono"),
    HookSpec("natcolor_filter", "hwlut", "branch", 0x021A5788, 0xE52DB004, "gfx_pro_tramp_natcolor_filter"),
    HookSpec("natcolor_photo", "hwlut", "branch", 0x02313E90, 0xE59B0008, "gfx_pro_tramp_natcolor_photo"),
    HookSpec("natcolor_bracket", "hwlut", "branch", 0x022DA39C, 0xE5C538E0, "gfx_pro_tramp_natcolor_bracket"),
    HookSpec("natcolor_convert", "hwlut", "branch", 0x02324064, 0xE5C438E0, "gfx_pro_tramp_natcolor_convert"),
    HookSpec("natcolor_photo_cfg", "hwlut", "branch", 0x022B1868, 0xE92D4FF0, "gfx_pro_natcolor_photo_cfg"),
    HookSpec("natcolor_choose", "hwlut", "branch", 0x0213F150, 0xE5C32009, "gfx_pro_tramp_natcolor_choose"),
    HookSpec("bank_film", "hwlut", "branch", 0x0118B454, 0xEBFF525A, "gfx_pro_bank_film", True),
    HookSpec("bank_keep", "hwlut", "branch", 0x021694BC, 0xEBBADFE3, "gfx_pro_bank_keep", True),
    HookSpec("bank_copy", "hwlut", "branch", 0x011535DC, 0xEBFD85FB, "gfx_pro_tramp_bank_copy", True),
    # HLG / PQ .HIF from a 16-bit TIFF RAW conversion
    HookSpec("hdr_still_convert", "hdr_heif", "branch", 0x02324178, 0xE5C43CF5, "gfx_pro_tramp_hdr_still_convert"),
    HookSpec("hdr_still_mark", "hdr_heif", "branch", 0x022B1FA0, 0xEBFBD209, "gfx_pro_tramp_hdr_still_mark", True),
    HookSpec("hdr_still_rgb", "hdr_heif", "branch", 0x022F59AC, 0xEBFE9459, "gfx_pro_hdr_still_rgb", True),
    HookSpec("hdr_still_save", "hdr_heif", "branch", 0x02299838, 0xEBC081DF, "gfx_pro_tramp_hdr_still_save", True),
    HookSpec("dr_offset", "picture", "branch", 0x0239BE34, 0xE92D4800, "gfx_pro_tramp_dr_offset"),
    HookSpec("dr_tag", "picture", "branch", 0x02314EEC, 0xE5C40EE4, "gfx_pro_tramp_dr_tag"),
    HookSpec("meter_gain", "dr800", "branch", 0x024992D4, 0xEBB810A7, "gfx_pro_tramp_meter_gain", True),
    HookSpec("meter_step", "dr800", "branch", 0x024DD938, 0xEBFAF909, "gfx_pro_tramp_meter_step", True),
    HookSpec("isp_params", "picture", "branch", 0x0218D9A8, 0xE92D4BF0, "gfx_pro_tramp_isp_params"),
    HookSpec("card_loader", "card_files", "branch", 0x012E4330, 0xEBFF4AEC, "gfx_pro_card_receive", True),
    HookSpec("lens_frame", "picture", "branch", 0x022D81CC, 0xE51B302C, "gfx_pro_tramp_lens_frame"),
    HookSpec("lens_radial", "picture", "branch", 0x021D05E4, 0xE92D4FF0, "gfx_pro_tramp_lens_radial"),
    # AF / Eye-AF / 3A / Pre-defect turbo
    HookSpec("eye_af_single_search", "af_capture", "branch", 0x025A7840, 0xE92D4FF0, "gfx_single_eye_search_fast"),
    HookSpec("predefect_12b", "af_capture", "branch", 0x022A2E44, 0xE92D4FF0, "gfx_pro_predefect_12bit_stock_hook"),
    HookSpec("predefect_10b", "af_capture", "branch", 0x022A4AC8, 0xE92D4FF0, "gfx_pro_predefect_10bit_stock_hook"),
    HookSpec("chase_crop_yuv2rgb", "af_capture", "branch", 0x0253CB10, 0xE24DD008, "gfx_chase_crop_yuv2rgb_neon"),
    HookSpec("chase_feat_pool", "af_capture", "branch", 0x0253CFD0, 0xE92D4FF0, "gfx_chase_feat_pool_32x32_neon"),
    HookSpec("chase_fft1d_32", "af_capture", "branch", 0x0253D304, 0xE92D4FF0, "gfx_chase_fft1d_32_neon"),
    HookSpec("chase_fft2d_32_fwd", "af_capture", "branch", 0x0253D5A0, 0xE92D4FF0, "gfx_chase_fft2d_32_fwd_neon"),
    HookSpec("chase_ifft2d_32", "af_capture", "branch", 0x0253DA40, 0xE92D4FF0, "gfx_chase_ifft2d_32_neon"),
    HookSpec("chase_kcf_train_q10", "af_capture", "branch", 0x0253DD0C, 0xE92D4FF0, "gfx_chase_kcf_train_q10_neon"),
    HookSpec("3a_gain_scale", "af_capture", "branch", 0x02402CF0, 0xE92D4800, "gfx_3a_gain_scale_02402cf0_neon"),
    HookSpec("eye5_classify_pair", "af_capture", "branch", 0x025A53CC, 0xE92D4FF0, "gfx_eye5_classify_pair_q16"),
    HookSpec("eye5_refine_val", "af_capture", "branch", 0x025A72E4, 0xE92D4FF0, "gfx_eye5_refine_validate_neon"),
    HookSpec("tsk_face_smooth", "af_capture", "branch", 0x025B2858, 0xE92D4FF0, "gfx_tsk_face_smooth_project_neon"),
    HookSpec("cdaf_5pt_peak", "af_capture", "branch", 0x024740C4, 0xE92D4BF0, "gfx_cdaf_5pt_peak_fit_fast"),
    HookSpec("cdaf_slope_peak", "af_capture", "branch", 0x02476398, 0xE92D4FF0, "gfx_cdaf_117zone_slope_peak_neon"),
    HookSpec("cdaf_init_bufs", "af_capture", "branch", 0x02477194, 0xE92D4BF0, "gfx_cdaf_117zone_init_bufs_neon"),
    # Autofocus choices and subject detection. All pass through to stock while their option is 0.
    HookSpec("eye_pair_choice", "af_capture", "branch", 0x025A8E38, 0xEBFFFB03, "gfx_af_eye_pair", True),
    HookSpec("eye_near_far", "af_capture", "branch", 0x025A8A78, 0xEBFFEADE, "gfx_af_eye_pick", True),
    HookSpec("subject_raw_faces", "af_capture", "branch", 0x025B4C20, 0xEBFFD697, "gfx_subj_raw_to_list", True),
    HookSpec("afs_sweep_samples", "af_capture", "branch", 0x0242A1FC, 0xEBB9CCD9, "gfx_af_sweep_samples", True),
    HookSpec("afc_horizon", "af_capture", "branch", 0x0255C010, 0xE1520003, "gfx_pro_tramp_af_horizon"),
    # Soft sleep and UI wake
    HookSpec("soft_sleep_apo_rec", "soft_sleep", "ptr", 0x026F36C0, 0x01F77260, "gfx_pro_soft_sleep_wrap_apo_rec"),
    HookSpec("soft_sleep_apo_play", "soft_sleep", "ptr", 0x026F36C4, 0x01F772EC, "gfx_pro_soft_sleep_wrap_apo_play"),
    HookSpec("soft_sleep_apo_srec", "soft_sleep", "ptr", 0x026F36C8, 0x01F77330, "gfx_pro_soft_sleep_wrap_apo_setup_rec"),
    HookSpec("soft_sleep_apo_splay", "soft_sleep", "ptr", 0x026F36CC, 0x01F77374, "gfx_pro_soft_sleep_wrap_apo_setup_play"),
    HookSpec("soft_sleep_ui_event", "sleep_rail", "branch", 0x020ACB0C, 0xEBFFFEB9, "gfx_pro_shoot_ui_event", True),
    # Stock's bulb clock (text 39) shows the time left on our timer.
    HookSpec("bulb_clock", "shooting", "branch", 0x03C42A88, 0xE3073C2C, "gfx_pro_tramp_bulb_clock"),
    # Recording planner, including ordinary 0x1158 single shots
    HookSpec("shutter_lag_flags", "shutter_lag", "branch", 0x022D4EA4, 0xEB00F5CF, "gfx_pro_shutter_flags_equal", True),
    HookSpec("shutter_lag_owner", "shutter_lag", "branch", 0x022D417C, 0xE30C3330, "gfx_pro_shutter_check_primary"),
    HookSpec("shutter_lag_optional", "shutter_lag", "branch", 0x022D4214, 0xE30E3010, "gfx_pro_shutter_merge_optional"),
    HookSpec("shutter_lag_primary", "shutter_lag", "branch", 0x022D46B8, 0xE30E3010, "gfx_pro_shutter_merge_primary"),
    # Stills formats, Live ND & SW DGO
    # ConvertToYC, inside stock owner 12's mapping of the captured RAW.
    HookSpec("multiframe", "multiframe", "branch", 0x02304658, 0xEBFE5F71, "pro_mf_tramp_owned", True),
    # Both calls that change the still pool layout. Stock keeps its row table there, so our planes must go first.
    HookSpec("multiframe_still", "held_frames", "branch", 0x022DE088, 0xEBFECC85, "pro_mf_pool_mode", True),
    HookSpec("multiframe_movie", "held_frames", "branch", 0x022DE154, 0xEBFECC52, "pro_mf_pool_mode", True),
    # First step of a RAW conversion in Playback, before stock looks at the RAW it has loaded.
    HookSpec("series_step", "series", "branch", 0x02306E44, 0xEBFFBCFD, "pro_ser_step", True),
    # Our messages, where stock has no warning of its own to draw.
    HookSpec("message_draw", "messages", "branch", 0x03BFEEDC, 0xE3073C2C, "gfx_pro_tramp_msg_draw"),
    HookSpec("message_draw_view", "messages", "branch", 0x03BFF3D0, 0xE3073C2C, "gfx_pro_tramp_msg_draw_view"),
    HookSpec("recbf_compress_raw", "stills", "branch", 0x022F7B08, 0xEBFE8273, "gfx_pro_tramp_recbf_compress_raw", True),
    HookSpec("imx461_should_hcg", "stills", "branch", 0x024F6964, 0xE92D4830, "gfx_pro_tramp_imx461_should_use_hcg"),
    # LIVE GND at ConvertToYC, inside stock owner 12's successful mapping interval.
    # Ultra HDR JPEG: RAW release after the render, then the only JPEG writer call.
    HookSpec("uhdr_raw_release", "uhdr", "branch", 0x0230471C, 0xEB003B7F, "gfx_pro_tramp_uhdr_raw_release", True),
    HookSpec("uhdr_save", "uhdr", "branch", 0x022FA6F4, 0xEBFE7B88, "gfx_pro_tramp_uhdr_save", True),
    HookSpec("lsraw_cfg", "stills", "branch", 0x02297B64, 0xE92D4BF0, "gfx_pro_tramp_lsraw_cfg"),
    HookSpec("jpeg_rc_param_get", "stills", "branch", 0x0229CF8C, 0xEB02146D, "gfx_pro_tramp_jpeg_rc_param_get", True),
    HookSpec("jpeg_hard_cap", "stills", "branch", 0x0233C7DC, 0xE1A03083, "gfx_pro_tramp_jpeg_hard_cap"),
    HookSpec("shoot_preshoot", "shooting", "branch", 0x0117FC60, 0xEBFFC71A, "gfx_pro_shoot_preshoot_set", True),
    HookSpec("shoot_request", "shooting", "branch", 0x0239BB00, 0xE92D48F0, "gfx_pro_tramp_shoot_request"),
    HookSpec("psms_settle_eep", "stills", "branch", 0x024F466C, 0xEBB6A3BD, "gfx_pro_psms_settle_eep_hook", True),
    # The two timer callbacks of that wait. GYRO may leave the timer running a little longer.
    HookSpec("psms_settled_a", "stills", "branch", 0x024E6C00, 0xEB0036A6, "gfx_pro_psms_settled_hook", True),
    HookSpec("psms_settled_b", "stills", "branch", 0x024F084C, 0xEB000F93, "gfx_pro_psms_settled_hook", True),
    HookSpec("psms_begin_a", "stills", "branch", 0x024E6A18, 0xEB003A83, "gfx_pro_psms_begin_hook", True),
    HookSpec("psms_begin_b", "stills", "branch", 0x024F06F4, 0xEB00134C, "gfx_pro_psms_begin_hook", True),
    # Single photos with ES: the shortest first frame. uxth r0, r0 in 0x0250D630, twice at 16 bit and twice at 14 bit
    HookSpec("es_short_first", "es_short", "branch", 0x024E3EF0, 0xEBFFFC59, "pro_es_short_first", True),
    HookSpec("es_short_read", "es_short", "branch", 0x024EDB20, 0xEBFFE853, "pro_es_short_read", True),
    HookSpec("es_short_begin", "es_short", "branch", 0x024F5540, 0xEBB8EF69, "pro_es_short_begin", True),
    HookSpec("es_short_16_0", "es_short", "branch", 0x0250D70C, 0xE6FF0070, "pro_es_short_16", True),
    HookSpec("es_short_16_1", "es_short", "branch", 0x0250D72C, 0xE6FF0070, "pro_es_short_16", True),
    HookSpec("es_short_14_0", "es_short", "branch", 0x0250D754, 0xE6FF0070, "pro_es_short_14", True),
    HookSpec("es_short_14_1", "es_short", "branch", 0x0250D774, 0xE6FF0070, "pro_es_short_14", True),
    # Video formats & cinema modes
    HookSpec("vid_rc_cap_4k", "cinema", "branch", 0x0233B60C, 0xE3A02D76, "gfx_pro_tramp_vid_rc_cap_4k"),
    HookSpec("vid_bitrate_bps", "cinema", "branch", 0x0233D678, 0xE1A03503, "gfx_pro_tramp_vid_bitrate_bps"),
    HookSpec("vid_rc_cap_fhd", "cinema", "branch", 0x0233B63C, 0xE3072355, "gfx_pro_tramp_vid_rc_cap_fhd"),
    HookSpec("clip_tags_encoder", "cinema", "branch", 0x0233B64C, 0xE2844903, "gfx_pro_tramp_clip_tags_encoder"),
    HookSpec("clip_tags_header", "cinema", "branch", 0x0233E408, 0xE2453005, "gfx_pro_tramp_clip_tags_header"),
    HookSpec("mov_mode_post_cfg", "cinema", "branch", 0x0233D6E8, 0xE5C32AA4, "gfx_pro_tramp_mov_mode_post_cfg"),
    HookSpec("mov_row_lookup", "cinema", "branch", 0x0233D78C, 0xE8BD8830, "gfx_pro_tramp_mov_row_lookup"),
    HookSpec("mov_mve_fps", "cinema", "branch", 0x0233B438, 0xE2843903, "gfx_pro_tramp_mov_mve_fps"),
    HookSpec("mov_wh_width", "cinema", "branch", 0x012DAED4, 0xE52DB004, "gfx_pro_tramp_mov_wh_width"),
    HookSpec("mov_wh_height", "cinema", "branch", 0x012DB044, 0xE52DB004, "gfx_pro_tramp_mov_wh_height"),
    # 2880 x 2160 at 29.97p, pro_gate_table.c. The table loads at gate_watch_restore, inside task 32's
    # own transition lock while no pool is open. gate_watch_enter pairs with it.
    HookSpec("gate_watch_enter", "movie_table", "branch", 0x0232CE38, 0xEBFAF1A8, "pro_gate_watch_enter", True),
    HookSpec("gate_watch_restore", "movie_table", "branch", 0x0232CD94, 0xEBFD9F77, "pro_gate_watch_restore", True),
    HookSpec("gate_pools_closed", "movie_table", "branch", 0x0232CC9C, 0xEBFD9FB5, "pro_gate_pools_closed", True),
    HookSpec("gate_params", "movie_table", "branch", 0x02281A1C, 0xEBFF6E2F, "pro_gate_params", True),
    HookSpec("gate_rule", "movie_table", "branch", 0x02280E28, 0xEB00ECEF, "pro_gate_rule", True),
    HookSpec("gate_rec_now", "movie_table", "branch", 0x01F83014, 0xEB04E14A, "pro_gate_rec_start", True),
    HookSpec("gate_rec_after_af", "movie_table", "branch", 0x01F830E8, 0xEB04E115, "pro_gate_rec_start", True),
    HookSpec("gate_rec_service", "movie_table", "branch", 0x0220A4FC, 0xEBFFB142, "pro_gate_rec_send", True),
    # Let the record step after an AF stop choose its own next state, as the direct step does
    HookSpec("gate_rec_state", "movie_table", "word", 0x026A0228, 0xFFFE0008, word_val=0x00010008),
    # SHUTTER ANGLE and SYNCHRO SCAN: the movie call that turns a shutter value into sensor lines
    HookSpec("movie_shutter", "cinema", "branch", 0x02502694, 0xEB0025DC, "pro_movie_shutter", True),
    # The encoder's page table, built once per start. Adds reference memory for 3840 x 2880 only
    HookSpec("movie_encoder_map", "open_gate_full", "branch", 0x012035AC, 0xEB000C1C, "pro_movie_encoder_map", True),
    # The only stock step that reports a movie stopped by a slow card
    HookSpec("movie_slow_card", "cinema", "branch", 0x01F8320C, 0xEB068E67, "pro_movie_slow_card", True),
    # Remaining recording time with an added bitrate: the table read, and the one drawing step that reads it directly
    HookSpec("movie_seconds_get", "cinema", "branch", 0x01157C28, 0xE52DB004, "pro_movie_seconds_get"),
    HookSpec("movie_seconds_draw", "cinema", "branch", 0x03C4E18C, 0xE59374D8, "pro_movie_seconds_draw"),
    # movie_mjpeg_copy also holds the end check of the one-second buffer, so it comes with the bitrate rows.
    # MJPEG: before the encoder gets a picture, before its coded frame is copied, and the MOV header
    HookSpec("movie_mjpeg_submit", "mjpeg", "branch", 0x02339D60, 0xEB000E8A, "pro_movie_mjpeg_submit", True),
    # The thumbnail task and MJPEG take turns at the scaler: stock's two calls of it, and the thumbnail's own
    HookSpec("movie_scaler_run_0", "mjpeg", "branch", 0x022A12CC, 0xEB005C85, "pro_movie_scaler_run", True),
    HookSpec("movie_scaler_run_1", "mjpeg", "branch", 0x022A1348, 0xEB005C66, "pro_movie_scaler_run", True),
    HookSpec("movie_thumb_scale", "mjpeg", "branch", 0x0233C37C, 0xEBFD9386, "pro_movie_thumb_scale", True),
    HookSpec("movie_mjpeg_copy", "cinema", "branch", 0x0233DFF4, 0xEB09DCAF, "pro_movie_mjpeg_copy", True),
    HookSpec("movie_mjpeg_header", "cinema", "branch", 0x0233BC48, 0xEBB9C7AE, "pro_movie_mjpeg_header", True),
    # RAW: the recorder gives a sensor buffer back
    HookSpec("movie_raw_release", "movie_raw", "branch", 0x023392B4, 0xEB0193CC, "pro_movie_raw_release", True),
    HookSpec("movie_raw_ring", "movie_raw", "branch", 0x024D4C74, 0xEBFFFA43, "pro_movie_raw_ring", True),
    # RAW: no photo step waits for a unit that hangs
    HookSpec("movie_raw_pack", "movie_raw", "branch", 0x02298560, 0xEB0083B9, "pro_movie_raw_pack", True),
    HookSpec("movie_raw_unpack", "movie_raw", "branch", 0x02298650, 0xEB008404, "pro_movie_raw_unpack", True),
    # RAW: stock asks twice before each picture whether it still fits on the card
    HookSpec("movie_raw_space_0", "movie_raw", "branch", 0x0234409C, 0xEBFFBBEE, "pro_movie_raw_space", True),
    HookSpec("movie_raw_space_1", "movie_raw", "branch", 0x02344178, 0xEBFFBBB7, "pro_movie_raw_space", True),
    # Play 2880x2160. Size table with one more row in unused padding, its four address loads, UHD decoder clock
    HookSpec("play_43_size_0", "open_gate", "word", 0x044E5F00, 0x00000000, word_val=0x01E00280),
    HookSpec("play_43_size_1", "open_gate", "word", 0x044E5F04, 0x00000000, word_val=0x01400000),
    HookSpec("play_43_size_2", "open_gate", "word", 0x044E5F08, 0x00000000, word_val=0x000100F0),
    HookSpec("play_43_size_3", "open_gate", "word", 0x044E5F0C, 0x00000000, word_val=0x02D00500),
    HookSpec("play_43_size_4", "open_gate", "word", 0x044E5F10, 0x00000000, word_val=0x07800006),
    HookSpec("play_43_size_5", "open_gate", "word", 0x044E5F14, 0x00000000, word_val=0x00070438),
    HookSpec("play_43_size_6", "open_gate", "word", 0x044E5F18, 0x00000000, word_val=0x04380800),
    HookSpec("play_43_size_7", "open_gate", "word", 0x044E5F1C, 0x00000000, word_val=0x0F000008),
    HookSpec("play_43_size_8", "open_gate", "word", 0x044E5F20, 0x00000000, word_val=0x00090870),
    HookSpec("play_43_size_9", "open_gate", "word", 0x044E5F24, 0x00000000, word_val=0x08701000),
    HookSpec("play_43_size_10", "open_gate", "word", 0x044E5F28, 0x00000000, word_val=0x0B40000A),
    HookSpec("play_43_size_11", "open_gate", "word", 0x044E5F2C, 0x00000000, word_val=0x000B0870),
    HookSpec("play_43_size_12", "open_gate", "word", 0x044E5F30, 0x00000000, word_val=0xFFFFFFFF),
    HookSpec("play_43_size_13", "open_gate", "word", 0x044E5F34, 0x00000000, word_val=0x000000FF),
    HookSpec("play_43_load_0", "open_gate", "word", 0x04348184, 0xE30C2BD0, word_val=0xE3052F00),
    HookSpec("play_43_load_1", "open_gate", "word", 0x043481C4, 0xE30C3BD0, word_val=0xE3053F00),
    HookSpec("play_43_load_2", "open_gate", "word", 0x04348C8C, 0x130C3BD0, word_val=0x13053F00),
    HookSpec("play_43_load_3", "open_gate", "word", 0x04348CBC, 0xE30C3BD0, word_val=0xE3053F00),
    HookSpec("play_43_clock", "open_gate", "word", 0x04376D50, 0xE3530C0F, word_val=0xE3530EB4),
    HookSpec("play_43_pitch", "open_gate", "word", 0x01201E78, 0xE313007F, word_val=0xE313003F),
    HookSpec("imx461_mode_set", "cinema", "branch", 0x02509964, 0xE92D4870, "gfx_pro_tramp_imx461_mode_set"),
    # Audio DSP (wave_* routed via zclob stubs to preserve live r12)
    # AUDIO FILTER: every write of a microphone register that LIMIT or VOICE changes, in stock's audio task
    HookSpec("audio_int_drc2", "audio_tc", "branch", 0x01292B58, 0xEBFFFCE6, "gfx_pro_audio_write_int", True),
    HookSpec("audio_int_drc3", "audio_tc", "branch", 0x01292BB8, 0xEBFFFCCE, "gfx_pro_audio_write_int", True),
    HookSpec("audio_int_drc5", "audio_tc", "branch", 0x01292BF0, 0xEBFFFCC0, "gfx_pro_audio_write_int", True),
    HookSpec("audio_int_drc1", "audio_tc", "branch", 0x01292C28, 0xEBFFFCB2, "gfx_pro_audio_write_int", True),
    HookSpec("audio_int_drc4", "audio_tc", "branch", 0x01292C7C, 0xEBFFFC9D, "gfx_pro_audio_write_int", True),
    HookSpec("audio_int_step_drc3", "audio_tc", "branch", 0x012949BC, 0xEBFFF54D, "gfx_pro_audio_write_int", True),
    HookSpec("audio_int_step_drc4", "audio_tc", "branch", 0x01294A10, 0xEBFFF538, "gfx_pro_audio_write_int_last", True),
    HookSpec("audio_ext_drc2", "audio_tc", "branch", 0x012930BC, 0xEBFFFB8D, "gfx_pro_audio_write_ext", True),
    HookSpec("audio_ext_drc3", "audio_tc", "branch", 0x01293130, 0xEBFFFB70, "gfx_pro_audio_write_ext", True),
    HookSpec("audio_ext_drc5", "audio_tc", "branch", 0x0129317C, 0xEBFFFB5D, "gfx_pro_audio_write_ext", True),
    HookSpec("audio_ext_drc1", "audio_tc", "branch", 0x012931C8, 0xEBFFFB4A, "gfx_pro_audio_write_ext", True),
    HookSpec("audio_ext_drc4", "audio_tc", "branch", 0x0129323C, 0xEBFFFB2D, "gfx_pro_audio_write_ext", True),
    HookSpec("audio_ext_gain_l", "audio_tc", "branch", 0x01293BC0, 0xEBFFF8CC, "gfx_pro_audio_write_ext", True),
    HookSpec("audio_ext_gain_r", "audio_tc", "branch", 0x01293BD8, 0xEBFFF8C6, "gfx_pro_audio_write_ext", True),
    HookSpec("wave_first", "audio_tc", "branch", 0x0129B7D0, 0xE3A0E000, "gfx_pro_tramp_wave_first"),
    HookSpec("audio_block", "audio_tc", "branch", 0x0232C824, 0xEBBE29AF, "gfx_pro_audio_recorder_receive", True),
    # Wi-Fi, USB-C & flash diagnostics
    HookSpec("flash_zombie_timer_nop", "comms_diag", "word", 0x01246D64, 0xEB013FA6, word_val=0xE320F000),
    HookSpec("mtp_dcfg_init", "comms_diag", "branch", 0x021A9E10, 0xE3402042, "gfx_pro_tramp_mtp_dcfg_init"),
    HookSpec("wifi_kasago_tx_retry", "comms_diag", "branch", 0x044A7638, 0xE92D4800, "gfx_pro_wifi_hook_kasago_tx"),
    HookSpec("wifi_osl_delay_trim", "comms_diag", "branch", 0x043C33E8, 0xE92D4800, "gfx_pro_wifi_hook_osl_delay"),
    HookSpec("wifi_sdioh_req_buf", "comms_diag", "branch", 0x043C2680, 0xE92D4FF0, "gfx_pro_wifi_hook_sdioh_req_buf"),
    HookSpec("wifi_dhd_f2_blk512", "comms_diag", "word", 0x046679D4, 0x00000040, word_val=0x00000200),
    HookSpec("wifi_sdio_mva_sync", "comms_diag", "word", 0x011F5164, 0x9A00000E, word_val=0xEA00000E),
    HookSpec("wifi_img_rto_min_200", "comms_diag", "word", 0x043A1024, 0xE3A02E19, word_val=0xE3A020C8),
    HookSpec("wifi_img_sndbuf_256k", "comms_diag", "word", 0x043A10B4, 0xE3A02802, word_val=0xE3A02701),
    HookSpec("wifi_img_rcvbuf_32k", "comms_diag", "word", 0x043A10E4, 0xE3A02B02, word_val=0xE3A02902),
    # Retain stock cache maintenance, memory allocation and completion order.
    HookSpec("clarity_memory", "clarity_ahead", "branch", 0x022DD164, 0xE92D4830, "gfx_pro_tramp_clarity_mem_judge"),
    HookSpec("clarity_next_shot", "clarity_ahead", "branch", 0x022EBC30, 0xEB0099BE, "gfx_pro_tramp_clarity_next_shot", is_bl=True),
    # AHEAD only: no playback while a Clarity job runs.
    HookSpec("clarity_play_ready", "clarity_ahead", "branch", 0x022ECF94, 0xE92D4830, "gfx_pro_tramp_clarity_play_ready"),
    HookSpec("clarity_leave_shooting", "clarity_ahead", "branch", 0x02227360, 0xEB019225, "gfx_pro_clarity_leave_shooting", is_bl=True),
    # Stock has no lock on the mixer, which photos and Live View share.
    HookSpec("clarity_mix_photo", "clarity_ahead", "branch", 0x022B9034, 0xE92D49F0, "gfx_pro_tramp_clarity_mix_photo"),
    HookSpec("clarity_mix_live", "clarity_ahead", "branch", 0x0238CD98, 0xE92D48F0, "gfx_pro_tramp_clarity_mix_live"),
    HookSpec("clarity_mix_live_end", "clarity_ahead", "branch", 0x0238D154, 0xE92D4800, "gfx_pro_tramp_clarity_mix_live_end"),
    HookSpec("clarity_photo_joins", "clarity_ahead", "branch", 0x022E0034, 0xE92D4800, "gfx_pro_tramp_clarity_photo_joins"),
    HookSpec("raw_preview", "picture", "branch", 0x02304968, 0xE92D4FF0, "gfx_pro_tramp_raw_preview_start"),
    HookSpec("raw_save", "picture", "branch", 0x02304D5C, 0xE92D4810, "gfx_pro_tramp_raw_preview_finish"),
    # MTP telemetry with stock chunks and ZLP handling.
    HookSpec("mtp_stream_start", "comms_diag", "branch", 0x021C35DC, 0xE92D4FF0, "gfx_pro_tramp_mtp_stream_start"),
    # Read the next half of the stock 4 MiB buffer while USB sends the other.
    HookSpec("mtp_read_done", "comms_diag", "branch", 0x021C2ECC, 0xE92D4800, "gfx_pro_ra_done"),
    HookSpec("mtp_pick_first", "comms_diag", "branch", 0x021C3704, 0xEBFFF1BD, "gfx_pro_ra_pick", True),
    HookSpec("mtp_pick_next", "comms_diag", "branch", 0x021C371C, 0xEBFFF1B7, "gfx_pro_ra_pick", True),
    HookSpec("mtp_read_next", "comms_diag", "branch", 0x021C3818, 0xEBFFFDB5, "gfx_pro_ra_read", True),
    # USB-C drive behind slot 2 sector IO. The host role starts and ends inside stock USB start and stop.
    HookSpec("ssd_capacity", "usb_ssd", "branch", 0x011EB380, 0xE92D48F0, "gfx_pro_ssd_capacity"),
    HookSpec("ssd_read", "usb_ssd", "branch", 0x011EBFBC, 0xE92D4FF0, "gfx_pro_tramp_ssd_read"),
    HookSpec("ssd_write", "usb_ssd", "branch", 0x011EC234, 0xE92D4BF0, "gfx_pro_tramp_ssd_write"),
    HookSpec("ssd_port_menu", "usb_ssd", "branch", 0x023553BC, 0xEBFFFF9E, "gfx_pro_ssd_port", True),
    HookSpec("ssd_port_auto", "usb_ssd", "branch", 0x0235543C, 0xEBFFFF7E, "gfx_pro_ssd_port", True),
    HookSpec("ssd_usb_run", "usb_ssd", "branch", 0x021AA17C, 0xEB05DFF5, "gfx_pro_tramp_ssd_usb_run", True),
    HookSpec("ssd_usb_stop", "usb_ssd", "branch", 0x021AA3A8, 0xE92D4830, "gfx_pro_tramp_ssd_usb_stop"),
    HookSpec("clean_first", "menus", "branch", 0x0209C180, 0xEB0571D6, "gfx_pro_clean_first", True),
    HookSpec("clean_done", "menus", "branch", 0x0209C288, 0xE92D4800, "gfx_pro_tramp_clean_done"),
    # Keep Ultra HDR and lens cache at stock entry points until inputs are bound.
    HookSpec("fn_dispatch", "menus", "branch", 0x020DEBC8, 0xE92D4830, "gfx_pro_tramp_fn_dispatch"),
    # MOVIE MODE: size line under the lists for the added 4:3 sizes
    HookSpec("movie_size_line", "menus", "branch", 0x03DD3818, 0xEBFA047E, "gfx_pro_tramp_movie_size"),
    # v12.8 Film-Box card header (0x03DA01C4 common tail) & description height (0x03DA1B30) hooks
    HookSpec("fsim_card_hdr", "menus", "branch", 0x03DA01C4, 0xE51B30FC, "gfx_pro_tramp_fsim_card_hdr"),
    HookSpec("fsim_desc_h", "menus", "branch", 0x03DA1B30, 0xE2800014, "gfx_pro_tramp_fsim_desc_h"),
)


def without_left_out(enabled, os_sources, exports, shared, immutable, aapcs, zclob):
    """Take the code and names of the groups that are not enabled out of the build. Call table places stay empty and return 0.
    patch.py and tools/trace_menu_text.py both use it."""
    def drop(names, gone):
        return tuple(n for n in names if not gone(n))

    def blank(names, gone):
        return tuple("" if gone(n) else n for n in names)

    if "messages" not in enabled:
        gone = lambda n: "gfx_pro_tramp_msg_" in n
        exports, aapcs = drop(exports, gone), blank(aapcs, gone)
    if "held_frames" not in enabled:
        gone = lambda n: n == "pro_mf_pool_mode"
        exports, aapcs = drop(exports, gone), blank(aapcs, gone)
    if "movie_raw" not in enabled:
        gone = lambda n: n in ("g_pro_movie_raw", "pro_movie_raw_release", "pro_movie_raw_ring", "pro_movie_raw_pack",
                               "pro_movie_raw_unpack", "pro_movie_raw_space")
        os_sources = drop(os_sources, lambda n: n == "pro_movie_raw.c")
        exports, aapcs = drop(exports, gone), blank(aapcs, gone)
    if "es_short" not in enabled:
        gone = lambda n: "pro_es_short" in n
        os_sources, exports, aapcs = drop(os_sources, lambda n: n == "pro_es_short.c"), drop(exports, gone), blank(aapcs, gone)
    if "series" not in enabled:
        os_sources = drop(os_sources, lambda n: n.startswith(("pro_stack_", "pro_stk_")))
        exports = drop(exports, lambda n: n.startswith(("pro_ser_", "g_pro_ser_")))
        aapcs = blank(aapcs, lambda n: n == "pro_ser_step")
    if "capture_merge" not in enabled:
        os_sources, exports = drop(os_sources, lambda n: n == "pro_capture.c"), drop(exports, lambda n: n == "g_pro_cap")
    for group, source in (("series_hdr", "pro_stk_pair.c"), ("series_focus", "pro_stk_focus.c")):
        if group not in enabled:
            os_sources = drop(os_sources, lambda n: n == source)
    if "clarity_ahead" not in enabled:
        gone = lambda n: "clarity" in n
        exports, shared, aapcs, zclob = drop(exports, gone), drop(shared, gone), blank(aapcs, gone), blank(zclob, gone)
    if "usb_ssd" not in enabled:
        gone = lambda n: "_ssd" in n
        os_sources = drop(os_sources, lambda n: n == "pro_usb_ssd.c")
        exports, shared, immutable, aapcs = drop(exports, gone), drop(shared, gone), drop(immutable, gone), blank(aapcs, gone)
    return os_sources, exports, shared, immutable, aapcs, zclob


def resolve_features(profile: str = "full", raw_features: Iterable[str] | None = None,
                     without: Iterable[str] | None = None) -> List[str]:
    """Resolve a profile or comma-separated feature list into ordered unique keys."""
    if profile not in PROFILES:
        raise ValueError(f"Unknown profile '{profile}'. Expected one of: {', '.join(PROFILES)}")
    if raw_features is None:
        selected = set(PROFILES[profile])
    else:
        selected = {"core"}
        for item in raw_features:
            for token in item.split(","):
                name = token.strip().lower()
                if not name:
                    continue
                if name == "all":
                    selected.update(FEATURES.keys())
                elif name in FEATURES:
                    selected.add(name)
                else:
                    raise ValueError(
                        f"Unknown feature '{name}'. Expected one of: {', '.join(FEATURES)}, all"
                    )
    for item in without or ():
        for name in filter(None, (t.strip().lower() for t in item.split(","))):
            if name not in FEATURES or FEATURES[name].required:
                raise ValueError(f"Cannot leave out '{name}'")
            selected.discard(name)
    if "clarity_ahead" in selected and "messages" not in selected:
        raise ValueError("'clarity_ahead' needs 'messages': it must be able to say that a photo is unfinished")
    selected -= {k for k, needs in FEATURE_NEEDS.items() if not selected.issuperset(needs)}
    if "series" in selected and not selected & {"series_nd", "series_trails", "series_hdr", "series_focus"}:
        if raw_features is None:
            selected.discard("series")   # --without took the last mode out of a profile, so its core goes too
        else:
            raise ValueError("'series' alone offers nothing: add series_nd, series_trails, series_hdr or series_focus")
    for one, other in EXCLUDES:
        if one in selected and other in selected:
            raise ValueError(f"'{one}' and '{other}' cannot be in one build")
    return [k for k in FEATURES if k in selected]


def hook_allowed_for_features(hook: HookSpec, enabled: Iterable[str]) -> bool:
    return hook.feature in enabled


def check_addr_safe(addr: int, name: str) -> None:
    """Reject any patch address overlapping identity blocks, BKUP NVRAM, staging, NOR, or MMIO."""
    for label, start, size, _sha in IDENTITY_CHECKS:
        if start <= addr < start + size:
            raise ValueError(f"Hook '{name}' @ 0x{addr:08x} overlaps identity check '{label}'")
    for label, start, end in FORBIDDEN_RANGES:
        if start <= addr < end:
            raise ValueError(f"Hook '{name}' @ 0x{addr:08x} overlaps forbidden region '{label}'")


def format_feature_table() -> str:
    """Render a concise human-readable feature & profile summary."""
    lines = [
        f"GFX100SFirmwarePatch v{VERSION} — GFX100S v{TARGET_FW_VERSION} ({OFFICIAL_DAT_FILENAME}, RAM-only HYB2)",
        "",
        "Profiles:",
    ]
    for pname, members in PROFILES.items():
        lines.append(f"  {pname:<8} -> {', '.join(members)}")
    lines.extend(["", "Feature Groups:"])
    status_label = {
        "verified_live": "Verified Live",
        "verified_emu": "Emulator Verified",
        "experimental": "Experimental",
    }
    for key, fg in FEATURES.items():
        req = " [required]" if fg.required else ""
        cnt = sum(1 for h in HOOK_SPECS if h.feature == key)
        if key == "menus":
            cnt_note = f"{cnt} hooks + 51 native tables + 22 icons"
        else:
            cnt_note = f"{cnt} hooks"
        lines.append(f"  {key:<11} [{status_label[fg.status]:<17}] {fg.title}{req} ({cnt_note})")
        lines.append(f"              {fg.summary}")
    lines.extend(["", "Optional SD Card Folders:"])
    for role, path in SD_USER_FOLDERS.items():
        lines.append(f"  {role:<13} {path}")
    return "\n".join(lines)
