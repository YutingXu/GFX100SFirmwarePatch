"""Offline feature and payload regressions. SPDX-License-Identifier: GPL-2.0-only"""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import features
from packer import menu_builder as menus
from patch import _enc_arm_branch, _encode_hooks, build_parser

ROOT = Path(__file__).resolve().parents[1]


class Wiring(unittest.TestCase):
    def test_shutter_wiring(self):
        self.assertNotIn("pro_shutter_lag_accel.c", (*features.OS_SOURCES, *features.O3_SOURCES))
        self.assertFalse({h.addr for h in features.HOOK_SPECS} &
                         {0x024DBE34, 0x024DC720, 0x022087DC, 0x02208A44})
        planner = tuple(h for h in features.HOOK_SPECS if h.feature == "shutter_lag")
        self.assertEqual({h.addr for h in planner}, {0x22D417C, 0x22D4214, 0x22D46B8, 0x22D4EA4})
        probes = features.SHUTTER_TIMING_HOOKS
        order = features.AAPCS_SYM_ORDER + tuple(h.target for h in probes)
        targets = {name: features.TRAMP_ADDR + i*8 for i, name in enumerate(order)}
        ram = bytearray(0x22D4EA8)
        for hook in planner + probes:
            struct.pack_into("<I", ram, hook.addr, hook.exp_orig)
        with patch.object(features, "HOOK_SPECS", planner):
            def encode(groups, trace):
                return _encode_hooks(ram, targets, groups, debug_gate=False,
                                     debug_gate_va=0, feature_tests=trace)
            self.assertEqual(encode(["sleep_rail"], False), [])
            self.assertEqual(len(encode(["sleep_rail"], True)), 2)
            self.assertEqual(len(encode(["shutter_lag"], False)), 4)
            groups = ["shutter_lag", "sleep_rail"]
            for edit, site in zip(encode(groups, True), planner + probes, strict=True):
                self.assertEqual(edit.new, _enc_arm_branch(site.addr, targets[site.target],
                                                          link=site.addr in (0x22D4EA4, 0x22BAB60, 0x22C0784)))
                ram[site.addr] ^= 1
                with self.assertRaisesRegex(ValueError, "Stock opcode mismatch"):
                    encode(groups, True)
                ram[site.addr] ^= 1

    def test_shipped_features_need_no_test_flag(self):
        """Nothing a user can choose may depend on a developer option, and no build may show a dead row."""
        args = build_parser().parse_args([])
        for flag in ("feature_tests", "debug_gate", "af_observe", "usb_diagnostics", "test_twin", "eye_retry"):
            self.assertFalse(getattr(args, flag), flag)
        hooks = {h.name: h for h in features.HOOK_SPECS}
        self.assertNotIn(features.DEBUG_GATE_ADDR, {h.addr for h in hooks.values()})
        self.assertEqual(len(hooks), len(features.HOOK_SPECS))
        self.assertEqual(len({h.addr for h in hooks.values()}), len(features.HOOK_SPECS), "two hooks on one address")
        for drop in (None, *features.FEATURES):
            if drop and features.FEATURES[drop].required:
                continue
            for profile, groups in features.PROFILES.items():
                if drop == "messages" and "clarity_ahead" in groups:   # refused: a photo could stay unfinished in silence
                    with self.assertRaisesRegex(ValueError, "'clarity_ahead' needs 'messages'"):
                        features.resolve_features(profile, without=[drop])
                    continue
                enabled = features.resolve_features(profile, without=[drop] if drop else None)
                installed = {n for n, h in hooks.items() if h.feature in enabled}
                try:
                    menus.check_menu_wiring(enabled, installed)
                except ValueError as why:
                    self.fail(f"{profile} without {drop}: {why}")
                for hook, (groups, _) in features.SHARED_HOOKS.items():
                    self.assertIn(hook, hooks)
                    self.assertLessEqual(set(groups), set(features.FEATURES))
        full = features.resolve_features("full")
        for name in ("gate_params", "uhdr_save", "multiframe", "movie_mjpeg_copy", "soft_sleep_ui_event", "vid_bitrate_bps"):
            hook, = [h for h in features.HOOK_SPECS if h.name == name]
            if not features.hook_allowed_for_features(hook, full):
                continue
            with self.assertRaisesRegex(ValueError, "does not contain"):
                menus.check_menu_wiring(full, set(hooks) - {name})

    def test_still_test_hooks_are_optional(self):
        multiframe, = [h for h in features.HOOK_SPECS if h.name == "multiframe"]
        self.assertEqual(multiframe.addr, 0x02304658)
        self.assertEqual(multiframe.exp_orig, _enc_arm_branch(0x02304658, 0x0229C424, link=True))
        sites = (features.LSRAW_TIMING_HOOK,)
        for hook in sites:
            self.assertNotIn(hook, features.HOOK_SPECS)
        self.assertFalse(build_parser().parse_args([]).feature_tests)
        ram = bytearray(max(hook.addr for hook in sites) + 4)
        targets = {hook.target: 0x00898aa0 + 8*i for i, hook in enumerate(sites)}
        for hook, addr, stock in zip(sites, (0x02298560,), (0x022b944c,), strict=True):
            self.assertEqual(hook.addr, addr)
            struct.pack_into("<I", ram, addr, _enc_arm_branch(addr, stock, link=True))
        with patch.object(features, "HOOK_SPECS", ()):
            def encode(active):
                return _encode_hooks(ram, targets, ["stills"],
                                     debug_gate=False, debug_gate_va=0,
                                     feature_tests=active)
            self.assertEqual(encode(False), [])
            for edit, hook in zip(encode(True), sites, strict=True):
                self.assertEqual(edit.new, _enc_arm_branch(hook.addr, targets[hook.target], link=True))
                ram[hook.addr] ^= 1
                with self.assertRaisesRegex(ValueError, "Stock opcode mismatch"):
                    encode(True)
                ram[hook.addr] ^= 1

    def test_profiles(self):
        for profile in features.PROFILES:
            with self.subTest(profile=profile):
                groups = features.resolve_features(profile)
                visible, stock = menus.menu_policy(groups)
                hooks = {h.name for h in features.HOOK_SPECS
                         if features.hook_allowed_for_features(h, groups)}
                self.assertEqual("shutter_lag_flags" in hooks, profile != "minimal")
                self.assertIn(menus.PARENT_RAW_BIT, stock)
                self.assertEqual(menus.PARENT_RAW_REC not in stock, "stills" in groups)
                self.assertEqual(menus.PARENT_MOV_PIXEL not in stock, "cinema" in groups)
                self.assertEqual(33 in visible, "audio_tc" in groups)
                self.assertEqual(27 in visible, {"cinema", "hwlut"} <= set(groups))
                self.assertEqual("hwlut_enable" in hooks, "hwlut" in groups)
                self.assertEqual({37 in visible, *(f"lcd_refresh_{n}" in hooks for n in ("pick", "class", "line"))}, {"lcd_refresh" in groups})
                self.assertEqual(1 in visible, {"recbf_compress_raw", "multiframe"} <= hooks)
                for row in (5, 51):
                    self.assertEqual(row in visible, "picture" in groups)
                self.assertEqual(22 in visible, {"picture", "card_files"} <= set(groups))
                self.assertEqual(1 in visible, "multiframe" in hooks)
                for row in (0, 9, 19, 20):
                    self.assertEqual(row in visible, "multiframe_still" in hooks or menus.SERIES_ROWS[row] in groups)
                self.assertEqual(18 in visible, "psms_settle_eep" in hooks)
                for row in (13, 15, 16, 17, 21):
                    self.assertEqual(row in visible, {"shoot_request", "shoot_preshoot",
                                                      "soft_sleep_ui_event"} <= hooks)
                self.assertEqual(49 in visible, "mtp_dcfg_init" in hooks)
                self.assertFalse({"es_fps_timer", "still_req_select", "imx461_shadow_patch",
                                  "ui_font_ascii_to_u16", "ui_font_u16_copy", "mtp_chunk_setup",
                                  "lens_wake_catalog"} & hooks)
                self.assertEqual({"uhdr_raw_release", "uhdr_save"} <= hooks, "uhdr" in groups)
                self.assertFalse(any(h.startswith(("dwc3_zlp", "clarity_nuke")) for h in hooks))
                if "stills" in groups:
                    self.assertIn("lsraw_cfg", hooks)
                self.assertEqual("imx461_mode_set" in hooks, "cinema" in groups)
                drive = {menus.PARENT_DRIVE, menus.PARENT_DRIVE_ALT}
                self.assertTrue(menus.STOCK_UNPATCHED_PARENTS - drive <= stock)
                self.assertEqual(drive <= stock, not visible & menus.DRIVE_ROWS)
        visible, stock = menus.menu_policy(["core", "menus", "cinema"])
        self.assertNotIn(27, visible)
        self.assertIn(menus.PARENT_FS_SETTINGS, stock)
        self.assertIn(menus.PARENT_FACE_EYE, stock)
        self.assertIn(menus.PARENT_TOUCH_SET, stock)

    def test_raw_call_preserves_link(self):
        spec = next(h for h in features.HOOK_SPECS if h.name == "recbf_compress_raw")
        self.assertTrue(spec.is_bl)
        self.assertEqual(spec.addr, 0x022F7B08)
        self.assertEqual(spec.exp_orig, _enc_arm_branch(spec.addr, 0x022984DC, link=True))

    @unittest.skipUnless(shutil.which("clang"), "host Clang unavailable")
    def test_payload(self):
        dead_strip = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
        cases = [
            ("live_nd_dgo", "-pthread", "-DLND_THREAD_TEST", "payload/src/pro_live_nd_dgo_hook.c"),
            ("live_nd_producer", "payload/src/pro_live_nd_dgo_hook.c"),
            ("extended_iq", "payload/src/pro_extended_iq.c"),
            ("cinema_formats", "payload/src/pro_format_hooks.c"),
            ("surround_crop", "-ffunction-sections", dead_strip),
            ("live_assist", "-ffunction-sections", dead_strip, "payload/src/pro_surround_crop.c"),
            ("timecode_stream",),
            ("card_load", "-DPRO_HWLUT_HOST_TEST", "-ffunction-sections", dead_strip,
             "payload/src/pro_hw_lut_rawconv.c"),
            ("real_log", "-DPRO_REAL_LOG_SIM", "payload/src/pro_cinema_log_luts.c", "-lm"),
            ("subject_nn", "payload/src/pro_subject_nn.c"),
            ("shutter_model", "payload/src/pro_shutter_lag_accel.c"),
            ("psms_settle", "payload/src/pro_psms_settle.c"),
            ("still_processing", "-pthread", "-DTEST_CLARITY_THREADS",
             "payload/src/pro_clarity_async.c", "payload/src/pro_hdr_heif_neon.c"),
            ("clarity_enqueue", "payload/src/pro_clarity_async.c"),
            ("hdr_transfer", "payload/src/pro_hdr_heif_neon.c", "-lm"),
            ("stock_glyphs", "-DPRO_UI_HOST_TEST", "payload/src/pro_ui_font_icons.c"),
            ("stock_glyphs", "-DPRO_UI_HOST_TEST", "-DPRO_GATE_ROWS", "payload/src/pro_ui_font_icons.c"),
            ("stock_glyphs", "-DPRO_UI_HOST_TEST", "-DPRO_RATE_75P", "payload/src/pro_ui_font_icons.c"),
            ("mtp_wake", "payload/src/pro_stock_boot_math_turbo.c",
             "payload/src/pro_usb_mtp_fast.c", "payload/src/pro_usbc_dwc3_uvc.c"),
            ("fn1_shortcuts",),
            ("trial_router", "-DPRO_FEATURE_TESTS", "payload/src/pro_trial.c"),
            ("trial_stack", "payload/src/pro_trial_stack.c"),
            ("trial_burst", "payload/src/pro_trial_burst.c", "payload/src/pro_trial_stack.c"),
            ("trial_route", "payload/src/pro_trial_route.c"),
            ("trial_lsraw", "payload/src/pro_trial_lsraw.c"),
            ("lsraw_watch", "payload/src/pro_lsraw_watch.c"),
            ("trial_codec", "-DPRO_FEATURE_TESTS", "-ffunction-sections", "-fdata-sections", dead_strip,
             "payload/src/pro_trial_codec.c", "payload/src/pro_ljpeg12.c", "payload/src/pro_trial_media.c", "payload/src/pro_trial_stack.c"),
            ("trial_extra", "-ffunction-sections", "-fdata-sections", dead_strip,
             "payload/src/pro_trial_extra.c", "payload/src/pro_hw_lut_rawconv.c"),
            ("trial_monitor", "payload/src/pro_trial_monitor.c"),
            ("trial_control", "-ffunction-sections", "-fdata-sections", dead_strip,
             "payload/src/pro_trial_control.c", "payload/src/pro_control_ops.c",
             "payload/src/pro_fn_bulb_snap.c"),
            ("trial_cinema", "-DPRO_FEATURE_TESTS", "-ffunction-sections", dead_strip,
             "payload/src/pro_trial_cinema.c", "payload/src/pro_format_hooks.c"),
            ("trial_media", "-DPRO_FEATURE_TESTS", "-ffunction-sections", "-fdata-sections", dead_strip,
             *[f"payload/src/pro_{n}.c" for n in ("trial_media", "raw_mjpeg_rec",
               "cinema_log_luts", "audio_wm8962_dsp")]),
            ("audio_chip", "-ffunction-sections", dead_strip, "payload/src/pro_audio_wm8962_dsp.c"),
            ("trial_nd", "payload/src/pro_trial_nd.c", "payload/src/pro_live_nd_dgo_hook.c"),
            ("trial_stills", "payload/src/pro_trial_stills.c", "payload/src/pro_still_export.c",
             "payload/src/pro_extended_iq.c", "payload/src/pro_hdr_heif_neon.c",
             "payload/src/pro_clarity_async.c", "payload/src/pro_control_ops.c", "-lm"),
            ("trial_assist", "-DGFX_HOST_BUILD", "-ffunction-sections", "-fdata-sections", dead_strip,
             *[f"payload/src/pro_{n}.c" for n in ("trial_assist", "psms_settle", "surround_crop",
               "telemetry_level_hud", "timecode_sync", "toplcd_hud", "stock_cdaf_eye5_neon")]),
            ("trial_system", "-ffunction-sections", "-fdata-sections", dead_strip,
             *[f"payload/src/pro_{n}.c" for n in ("trial_system", "playback_fs_accel",
               "stock_boot_math_turbo", "usb_mtp_fast", "usbc_dwc3_uvc")]),
        ]
        for assets in range(3):
            cases.append(("hwlut_live", "-DPRO_HWLUT_HOST_TEST", f"-DASSETS={assets}",
                          "payload/src/pro_hw_lut_rawconv.c", "payload/src/pro_cinema_log_luts.c",
                          "payload/src/pro_natural_color_isp.c", "payload/src/pro_hdr_still.c"))
        with tempfile.TemporaryDirectory() as tmp:
            for name, *args in cases:
                with self.subTest(case=name, args=args):
                    exe = Path(tmp) / name
                    subprocess.run(["clang", "-std=c11", "-O1", "-Ipayload/src",
                                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                    f"tests/test_{name}.c", *args, "-o", exe], cwd=ROOT, check=True)
                    subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
