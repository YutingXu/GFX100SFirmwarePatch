"""Feature catalog, v0.1.0 Dual-Slot A/B memory map, and hook specs for GFX100S 2.13.

SPDX-License-Identifier: GPL-3.0-only

Pure Python 3.10+ standard library. Contains ZERO proprietary firmware bytes,
ZERO hardcoded user paths, and ZERO third-party trademarks.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, Iterable, List, Tuple

VERSION = "0.1.0"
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
    "pro_shutter_lag_accel.c",
    "pro_hw_lut_rawconv.c",
    "pro_clarity_async.c",
    "pro_wifi_bcm43438_accel.c",
    "pro_usbc_dwc3_uvc.c",
    "pro_audio_wm8962_dsp.c",
    "pro_telemetry_level_hud.c",
    "pro_toplcd_hud.c",
    "pro_hw_diag_log.c",
    "pro_soft_sleep.c",
    "pro_hil_bridge.c",
    "pro_live_nd_dgo_hook.c",
    "pro_format_hooks.c",
    "pro_hdr_heif_neon.c",
    "pro_stock_3a_pdaf_neon.c",
    "pro_stock_capture_p2_neon.c",
    "pro_stock_cdaf_eye5_neon.c",
    "pro_eye_retry.c",
    "pro_cinema_log_luts.c",
    "pro_raw_mjpeg_rec.c",
    "pro_timecode_sync.c",
    "pro_pdaf_safety.c",
    "pro_surround_crop.c",
    "pro_subject_cnn.c",
    "pro_usb_mtp_fast.c",
)

O3_SOURCES: Tuple[str, ...] = (
    "pro_stock_ui_turbo.c",
    "pro_stock_capture_turbo.c",
    "eye_fast_neon.c",
    "pro_stock_af_chase_neon.c",
)

ASM_SOURCES: Tuple[str, ...] = ("pro_rtos_trampolines.S",)

SOURCE_DEFINES: Dict[str, Tuple[str, ...]] = {
    "pro_hw_lut_rawconv.c": ("-DPRO_HWLUT_ENABLE_LIVE_HOOKS",),
}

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
    "gfx_pro_native_menus_install",
    "gfx_pro_native_menus_uninstall",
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
    "g_pro_menu_state",
    # Font, 22 custom 4-bit AA icons, measure text & themes
    "gfx_pro_hook_ascii_to_u16",
    "gfx_pro_hook_u16_copy",
    "gfx_pro_hook_measure_text",
    "gfx_pro_tramp_measure_text",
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
    "pro_color_notify_panel_switch",
    "pro_color_apply_profile",
    "gfx_pro_tramp_touch_ui_recv",
    "gfx_pro_hook_touch_ui_recv",
    "gfx_pro_tramp_tp_gate",
    "gfx_pro_hook_tp_gate",
    "gfx_pro_hwlut_live_get_count",
    "gfx_pro_hwlut_live_get_ptr",
    "gfx_pro_hwlut_live_film_sim_to_lut",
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
    "gfx_pro_tramp_recbf_compress_raw",
    "gfx_pro_tramp_imx461_should_use_hcg",
    "g_pro_lnd_dgo_state",
    "gfx_pro_lnd_dgo_init",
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
    # Shutter rail GPIO 44 hooks
    "gfx_pro_shutter_rail_wait_5ms_hook",
    "gfx_pro_shutter_rail_gpio_off_hook",
    "g_pro_shutter_rail",
    # Format hooks (LSRAW, high-bitrate, Open Gate 4:3, HFR, Pro JPEG)
    "gfx_pro_tramp_lsraw_cfg",
    "gfx_pro_tramp_vid_rc_cap_4k",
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
    "gfx_pro_tramp_audio_int_gain",
    "gfx_pro_tramp_audio_ext_gain",
    "gfx_pro_tramp_wave_first",
    "gfx_pro_tramp_wave_wrap",
    "g_pro_audio_live_telem",
    # Fail-open timecode sync (default OFF)
    "gfx_pro_tc_live_tick",
    "gfx_pro_tc_wave_ltc_apply",
    "g_pro_tc_live_ctrl",
    "g_pro_tc_telem",
    # Core 3 PDAF defensive curve guard (0x0254650C)
    "gfx_pro_tramp_pdaf_curve_guard",
    "g_pro_pdaf_guard_rejects",
    # v12.0 Live GND, Async Clarity, Subject CNN, USB3 MTP Fast, Ultra HDR, Pro Fn & Fast Wake
    "gfx_pro_lnd_dgo_arm_live_gnd",
    "gfx_pro_tramp_clarity_resize_needed",
    "gfx_pro_tramp_clarity_mem_judge",
    "gfx_pro_tramp_clarity_early_unlock",
    "gfx_pro_tramp_clarity_capture_mode",
    "gfx_pro_subject_cnn_init",
    "gfx_pro_subject_cnn_load_model",
    "gfx_pro_subject_cnn_unload_model",
    "gfx_pro_subject_cnn_configure",
    "gfx_pro_subject_cnn_detect",
    "gfx_chase_subject_cnn_load_model",
    "gfx_chase_subject_cnn_unload_model",
    "gfx_chase_subject_cnn_has_model",
    "gfx_chase_subject_cnn_inject_face_list",
    "gfx_pro_tramp_mtp_chunk_setup",
    "gfx_pro_tramp_mtp_stream_start",
    "gfx_pro_tramp_mtp_tx_done",
    "gfx_pro_tramp_uhdr_save",
    "gfx_pro_tramp_fn_dispatch",
    "gfx_pro_tramp_lens_wake_catalog",
)

SHARED_STATE_SYMS: Tuple[str, ...] = (
    "g_pro_menu_state",
    "g_pro_hwlut_stats",
    "g_pro_wifi_stats",
    "g_pro_lnd_dgo_state",
    "g_pro_shutter_rail",
    "g_fmt_telem",
    "g_pro_ui_theme",
    "g_pro_touch_ui_live",
    "g_gfx_pro_eye_af_telem",
    "g_pro_usb_bench_cfg",
    "g_pro_usb_bench_stats",
    "g_pro_rec_raw_mjpeg_telem",
    "g_pro_audio_live_telem",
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
    "gfx_pro_tramp_audio_int_gain",
    "gfx_pro_tramp_audio_ext_gain",
    "gfx_pro_tc_live_tick",
    "gfx_pro_tc_wave_ltc_apply",
    "gfx_pro_tramp_pdaf_curve_guard",
    "gfx_pro_tramp_clarity_resize_needed",
    "gfx_pro_tramp_clarity_mem_judge",
    "gfx_pro_tramp_mtp_stream_start",
    "gfx_pro_tramp_mtp_tx_done",
    "gfx_pro_tramp_uhdr_save",
    "gfx_pro_tramp_fn_dispatch",
    "gfx_pro_tramp_lens_wake_catalog",
    "gfx_eye_pair_retry",
)

# Zero-clobber atomic A/B trampolines (preserve caller r0-r12 / NZCV).
ZCLOB_SYM_ORDER: Tuple[str, ...] = (
    "gfx_pro_tramp_icon_03fd0924",
    "gfx_pro_tramp_vid_rc_cap_4k",
    "gfx_pro_tramp_jpeg_hard_cap",
    "gfx_pro_tramp_wave_first",            # Preserves live r12 PCM pointer @ 0x0129b7d0
    "gfx_pro_tramp_wave_wrap",             # Preserves r0-r12/NZCV @ 0x0129b870
    "gfx_pro_tramp_clarity_early_unlock",  # Mid-fn @ 0x022C3A40: preserves all regs except r3
    "gfx_pro_tramp_clarity_capture_mode",  # Mid-fn @ 0x022DC6A4: preserves all regs except r3
    "gfx_pro_tramp_mtp_chunk_setup",       # Mid-fn @ 0x021C88A0: preserves r0..r2,r4..r12,lr,sp,APSR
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
        status="verified_live",
        required=False,
        summary="51 patched native tables (14 standalone + 5 folded live items, 0 placebo), 22 AA icons, themes.",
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
        status="verified_live",
        required=False,
        summary="64 KiB ping-pong 16^3 12-bit LUT routing + live Open Log curves (ACEScct/OpenLog-14/15/SD .flog).",
    ),
    "stills": FeatureGroup(
        key="stills",
        title="Stills Formats, Live ND & SW DGO",
        status="experimental",
        required=False,
        summary="LSRAW config, Pro JPEG Q98/Q99 CoW cap, Live ND & SW DGO hooks (disarmed at boot).",
    ),
    "cinema": FeatureGroup(
        key="cinema",
        title="Video Formats & Cinema Modes",
        status="experimental",
        required=False,
        summary="500/600/720 Mbps caps, Open Gate 4:3, 75P/120P hooks, IMX461 mode hook.",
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
        title="Soft-Sleep & Shutter Rail",
        status="experimental",
        required=False,
        summary="DRAM-preserving soft-sleep APO wrappers & safe S1 GPIO 44 shutter rail hooks.",
    ),
    "comms_diag": FeatureGroup(
        key="comms_diag",
        title="Wi-Fi, USB-C & Flash Diagnostics",
        status="verified_live",
        required=False,
        summary="BCM43438 SDIO 512 B + TX retry/delay hooks, DWC3 NumP/ZLP trims, flash timer NOP.",
    ),
}

PROFILES: Dict[str, Tuple[str, ...]] = {
    "minimal": ("core",),
    "stills": ("core", "menus", "turbo", "touch_exif", "af_capture", "hwlut", "stills", "sleep_rail"),
    "cinema": ("core", "menus", "turbo", "touch_exif", "hwlut", "cinema", "audio_tc", "sleep_rail"),
    "full": tuple(FEATURES.keys()),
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

# Standard hook table (matches verified GFX100S 2.13 RAM opcodes verbatim).
HOOK_SPECS: Tuple[HookSpec, ...] = (
    # Core safety & OSD
    HookSpec("hw_exc_fatal_panic", "core", "branch", 0x00057BE8, 0xEBFFFFC3, "gfx_pro_hw_exception_handler", True),
    HookSpec("lcdc1_live_osd_abgr", "core", "branch", 0x0126946C, 0xEBB7C6C7, "gfx_pro_lcdc1_commit_trampoline", True),
    HookSpec("pdaf_curve_guard", "core", "branch", 0x0254650C, 0xE92D4FF0, "gfx_pro_tramp_pdaf_curve_guard", False),
    # Native menu engine + RAM state-machine wrappers
    HookSpec("native_menu_pred", "menus", "branch", 0x02170F44, 0xE92D4FF0, "gfx_pro_tramp_menu_pred"),
    HookSpec("native_menu_get", "menus", "branch", 0x021697E4, 0xE92D4FF0, "gfx_pro_tramp_menu_get"),
    HookSpec("native_menu_gate", "menus", "branch", 0x0215B650, 0xE92D4830, "gfx_pro_tramp_menu_gate"),
    HookSpec("native_menu_commit", "menus", "branch", 0x0215DEBC, 0xE92D4FF0, "gfx_pro_tramp_menu_commit"),
    HookSpec("sm_pwr_conn_rt1", "menus", "ptr", 0x026F08A0, 0x02038EF0, "gfx_pro_wrap_pwr_conn_rt1"),
    HookSpec("sm_pwr_ok_alt", "menus", "ptr", 0x026F08E4, 0x0203CC18, "gfx_pro_wrap_pwr_ok_alt"),
    HookSpec("sm_pwr_conn_okrt2", "menus", "ptr", 0x026F096C, 0x0203E898, "gfx_pro_wrap_pwr_conn_okrt2"),
    HookSpec("sm_pwr_ok", "menus", "ptr", 0x026F09F8, 0x020433BC, "gfx_pro_wrap_pwr_ok"),
    # Font, measure text, 22 custom 4-bit AA icons & themes
    HookSpec("ui_font_ascii_to_u16", "menus", "branch", 0x03FCBD94, 0xE52DB004, "gfx_pro_hook_ascii_to_u16"),
    HookSpec("ui_font_u16_copy", "menus", "branch", 0x03FCBDFC, 0xE52DB004, "gfx_pro_hook_u16_copy"),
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
    # Soft-sleep & S1 GPIO 44 shutter rail
    HookSpec("soft_sleep_apo_rec", "sleep_rail", "ptr", 0x026F36C0, 0x01F77260, "gfx_pro_soft_sleep_wrap_apo_rec"),
    HookSpec("soft_sleep_apo_play", "sleep_rail", "ptr", 0x026F36C4, 0x01F772EC, "gfx_pro_soft_sleep_wrap_apo_play"),
    HookSpec("soft_sleep_apo_srec", "sleep_rail", "ptr", 0x026F36C8, 0x01F77330, "gfx_pro_soft_sleep_wrap_apo_setup_rec"),
    HookSpec("soft_sleep_apo_splay", "sleep_rail", "ptr", 0x026F36CC, 0x01F77374, "gfx_pro_soft_sleep_wrap_apo_setup_play"),
    HookSpec("soft_sleep_ui_event", "sleep_rail", "branch", 0x020ACB0C, 0xEBFFFEB9, "gfx_pro_soft_sleep_ui_event_hook", True),
    HookSpec("rail_wait_5ms_1", "sleep_rail", "branch", 0x024DBE34, 0xEBB939A2, "gfx_pro_shutter_rail_wait_5ms_hook", True),
    HookSpec("rail_wait_5ms_2", "sleep_rail", "branch", 0x024DC720, 0xEBB93767, "gfx_pro_shutter_rail_wait_5ms_hook", True),
    HookSpec("rail_wait_5ms_h", "sleep_rail", "branch", 0x022087DC, 0xEBC48738, "gfx_pro_shutter_rail_wait_5ms_hook", True),
    HookSpec("rail_gpio_off_h", "sleep_rail", "branch", 0x02208A44, 0xEBC47D02, "gfx_pro_shutter_rail_gpio_off_hook", True),
    # Stills formats, Live ND & SW DGO
    HookSpec("recbf_compress_raw", "stills", "branch", 0x022F7A10, 0xE92D48F0, "gfx_pro_tramp_recbf_compress_raw"),
    HookSpec("imx461_should_hcg", "stills", "branch", 0x024F6964, 0xE92D4830, "gfx_pro_tramp_imx461_should_use_hcg"),
    HookSpec("lsraw_cfg", "stills", "branch", 0x02297B64, 0xE92D4BF0, "gfx_pro_tramp_lsraw_cfg"),
    HookSpec("jpeg_rc_param_get", "stills", "branch", 0x0233C4E0, 0xEB7EE240, "gfx_pro_tramp_jpeg_rc_param_get", True),
    HookSpec("jpeg_hard_cap", "stills", "branch", 0x0233C7DC, 0xE1A03083, "gfx_pro_tramp_jpeg_hard_cap"),
    # Video formats & cinema modes
    HookSpec("vid_rc_cap_4k", "cinema", "branch", 0x0233B60C, 0xE3A02D76, "gfx_pro_tramp_vid_rc_cap_4k"),
    HookSpec("vid_bitrate_bps", "cinema", "branch", 0x0233D678, 0xE1A03503, "gfx_pro_tramp_vid_bitrate_bps"),
    HookSpec("vid_rc_cap_fhd", "cinema", "branch", 0x0233B63C, 0xE3072355, "gfx_pro_tramp_vid_rc_cap_fhd"),
    HookSpec("mov_mode_post_cfg", "cinema", "branch", 0x0233D6E8, 0xE5C32AA4, "gfx_pro_tramp_mov_mode_post_cfg"),
    HookSpec("mov_row_lookup", "cinema", "branch", 0x0233D78C, 0xE8BD8830, "gfx_pro_tramp_mov_row_lookup"),
    HookSpec("mov_mve_fps", "cinema", "branch", 0x0233B438, 0xE2843903, "gfx_pro_tramp_mov_mve_fps"),
    HookSpec("mov_wh_width", "cinema", "branch", 0x012DAED4, 0xE52DB004, "gfx_pro_tramp_mov_wh_width"),
    HookSpec("mov_wh_height", "cinema", "branch", 0x012DB044, 0xE52DB004, "gfx_pro_tramp_mov_wh_height"),
    HookSpec("imx461_mode_set", "cinema", "branch", 0x02509964, 0xE92D4870, "gfx_pro_tramp_imx461_mode_set"),
    # Audio DSP (wave_* routed via zclob stubs to preserve live r12)
    HookSpec("audio_int_gain", "audio_tc", "branch", 0x01294934, 0xE92D4800, "gfx_pro_tramp_audio_int_gain"),
    HookSpec("audio_ext_gain", "audio_tc", "branch", 0x01294AF4, 0xE240301A, "gfx_pro_tramp_audio_ext_gain"),
    HookSpec("wave_first", "audio_tc", "branch", 0x0129B7D0, 0xE3A0E000, "gfx_pro_tramp_wave_first"),
    HookSpec("wave_wrap", "audio_tc", "branch", 0x0129B870, 0xE1A0C004, "gfx_pro_tramp_wave_wrap"),
    # Wi-Fi, USB-C & flash diagnostics
    HookSpec("flash_zombie_timer_nop", "comms_diag", "word", 0x01246D64, 0xEB013FA6, word_val=0xE320F000),
    HookSpec("dwc3_dcfg_nump15", "comms_diag", "word", 0x021A9E10, 0xE3402042, word_val=0xE340205E),
    HookSpec("dwc3_zlp_nuke_nop_0", "comms_diag", "word", 0x021ACAB0, 0xEBC4325B, word_val=0xE1A00000),
    HookSpec("dwc3_zlp_nuke_nop_1", "comms_diag", "word", 0x021ACB48, 0xEBC43235, word_val=0xE1A00000),
    HookSpec("wifi_kasago_tx_retry", "comms_diag", "branch", 0x044A7638, 0xE92D4800, "gfx_pro_wifi_hook_kasago_tx"),
    HookSpec("wifi_osl_delay_trim", "comms_diag", "branch", 0x043C33E8, 0xE92D4800, "gfx_pro_wifi_hook_osl_delay"),
    HookSpec("wifi_sdioh_req_buf", "comms_diag", "branch", 0x043C2680, 0xE92D4FF0, "gfx_pro_wifi_hook_sdioh_req_buf"),
    HookSpec("wifi_dhd_f2_blk512", "comms_diag", "word", 0x046679D4, 0x00000040, word_val=0x00000200),
    HookSpec("wifi_sdio_mva_sync", "comms_diag", "word", 0x011F5164, 0x9A00000E, word_val=0xEA00000E),
    HookSpec("wifi_img_rto_min_200", "comms_diag", "word", 0x043A1024, 0xE3A02E19, word_val=0xE3A020C8),
    HookSpec("wifi_img_sndbuf_256k", "comms_diag", "word", 0x043A10B4, 0xE3A02802, word_val=0xE3A02701),
    HookSpec("wifi_img_rcvbuf_32k", "comms_diag", "word", 0x043A10E4, 0xE3A02B02, word_val=0xE3A02902),
    # v12.0 Async Clarity Tier-1 (7 cache-nuke eliminations) + Tier-1B/fail-closed Tier-2 hooks
    HookSpec("clarity_nuke_resz", "stills", "word", 0x022A7928, 0xE3A03001, word_val=0xE3A03000),
    HookSpec("clarity_nuke_mix", "stills", "word", 0x022B9270, 0xE3A01001, word_val=0xE3A01000),
    HookSpec("clarity_nuke_zfil", "stills", "word", 0x022B8A2C, 0xE3A01001, word_val=0xE3A01000),
    HookSpec("clarity_nuke_base", "stills", "word", 0x022BA2C4, 0xE3A01001, word_val=0xE3A01000),
    HookSpec("clarity_nuke_luma", "stills", "word", 0x022BA418, 0xE3A01001, word_val=0xE3A01000),
    HookSpec("clarity_nuke_tone", "stills", "word", 0x022BA5B4, 0xE3A01001, word_val=0xE3A01000),
    HookSpec("clarity_nuke_lpae", "stills", "word", 0x02313480, 0xE3A03001, word_val=0xE3A03000),
    HookSpec("clarity_resize_needed", "stills", "branch", 0x022F3DB8, 0xE92D4800, "gfx_pro_tramp_clarity_resize_needed"),
    HookSpec("clarity_mem_judge", "stills", "branch", 0x022DD164, 0xE92D4830, "gfx_pro_tramp_clarity_mem_judge"),
    HookSpec("clarity_early_unlock", "stills", "branch", 0x022C3A40, 0xE1D536DA, "gfx_pro_tramp_clarity_early_unlock"),
    HookSpec("clarity_capture_mode", "stills", "branch", 0x022DC6A4, 0xE1D536DA, "gfx_pro_tramp_clarity_capture_mode"),
    # v12.0 USB3 MTP Fast ping-pong hooks (fail-closed 1 MiB until arena armed)
    HookSpec("mtp_chunk_setup", "comms_diag", "branch", 0x021C88A0, 0xE3A03601, "gfx_pro_tramp_mtp_chunk_setup"),
    HookSpec("mtp_stream_start", "comms_diag", "branch", 0x021C35DC, 0xE92D4FF0, "gfx_pro_tramp_mtp_stream_start"),
    HookSpec("mtp_tx_done", "comms_diag", "branch", 0x021C2ECC, 0xE92D4800, "gfx_pro_tramp_mtp_tx_done"),
    # v12.0 Ultra HDR save-media entry hook (fail-closed passthrough)
    HookSpec("uhdr_save", "stills", "branch", 0x0229951C, 0xE92D4FF0, "gfx_pro_tramp_uhdr_save"),
    # v12.0 Pro Fn Shortcuts & fail-closed Fast Wake Cache hooks
    HookSpec("fn_dispatch", "menus", "branch", 0x020DEBC8, 0xE92D4830, "gfx_pro_tramp_fn_dispatch"),
    HookSpec("lens_wake_catalog", "turbo", "branch", 0x012247B4, 0xE92D4FF0, "gfx_pro_tramp_lens_wake_catalog"),
)


def resolve_features(profile: str = "full", raw_features: Iterable[str] | None = None) -> List[str]:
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
    return [k for k in FEATURES if k in selected]


def hook_allowed_for_features(hook: HookSpec, enabled: Iterable[str]) -> bool:
    return hook.feature in set(enabled)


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
