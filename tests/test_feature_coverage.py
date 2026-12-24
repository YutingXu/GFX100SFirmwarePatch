# SPDX-License-Identifier: GPL-2.0-only
"""Check the public inventory without a card, stock image or local ledger."""
from pathlib import Path
import re
import unittest

import features
from packer import menu_builder as menus
from patch import build_parser


ROOT = Path(__file__).resolve().parents[1]
QUEUE = (
    "Menu and display",
    "Face tracking",
    "Capture and playback",
    "XP4 film simulations",
    "USER .CUBE routing",
    "SD LUT loading",
    "Stock typography",
    "Surround View",
    "RAW recording",
    "JPEG quality",
    "Manual conversion gain",
    "Live GND",
    "Pixel Shift settle",
    "Clarity resize",
    "Open Log and HLG video",
    "Open Gate",
    "Movie bitrate",
    "High frame rates",
    "USB burst",
    "Timecode",
    "XP4 stage routing",
    "Live ND",
    "SW DGO",
    "Ultra HDR source",
    "Ultra HDR JPEG",
    "HLG still",
    "PQ still",
    "Separate SDR and card mirroring",
    "Asynchronous Clarity",
    "Accelerated MTP",
    "Fast Wake Cache",
    "DR800",
    "Local dynamic range",
    "Skin smoothing",
)
PARENTS = {
    "DRIVE": "Drive", "AFMF": "AF/MF", "IQ": "Image Quality", "SHOOTING": "Shooting", "MOVIE": "Movie",
    "AUDIO": "Audio", "PLAYBACK": "Playback", "SCREEN_SETUP": "Screen",
    "AFMF": "AF/MF", "BUTTON_DIAL": "Button/Dial", "CONNECTION": "Connection", "POWER_MGMT": "Power",
    "TIME_CODE": "Time Code", "USER_SETUP": "User Setting",
}

IN_LISTS = {9: "BKT", 20: "MULTI EXPOSURE", 23: "SHUTTER TYPE", 24: "FILE FORMAT"}  # pro_menu_fold.h


class FeatureCoverage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.doc = (ROOT / "docs/FEATURE_COVERAGE.md").read_text(encoding="utf-8")
        entries = [[field.strip() for field in line.split("|")[1:-1]]
                   for line in cls.doc.splitlines() if re.match(r"^\| Q?\d+ ", line)]
        cls.settings = [row for row in entries if not row[0].startswith("Q")]
        cls.queue = [row for row in entries if row[0].startswith("Q")]
        cls.full = features.resolve_features("full")

    def test_settings_and_parents(self):
        src = (ROOT / "payload/src/pro_native_menus.c").read_text(encoding="utf-8")
        table = src.split("static const ProMenuDesc k_pro_menus[PRO_DGRP_COUNT] = {", 1)[1].split("};", 1)[0]
        pattern = r'\{\s*PARENT_(\w+),[^{}"]*?\b(0x[0-9A-Fa-f]+),\s*[^,]+,\s*[^,]+,\s*"([^"]+)"'
        rows = re.findall(pattern, table)
        # The diagnostics build substitutes a label at the same display group.
        special = [row for row in rows if int(row[1], 16) == 0x805]
        self.assertEqual([r[2] for r in special], ["USB-C DIAGNOSTICS", "WIFI 3X TURBO"])
        self.assertIn(special[0][2], self.settings[48][4])
        rows.remove(special[0])
        self.assertEqual(len(rows), menus.PRO_DGRP_COUNT)
        if "es_short" in self.full:                  # ES_SHORT_ROW stands in for the row of FLASH / ES
            rows[23] = re.search(r"#define ES_SHORT_ROW "+pattern, src).groups()
        visible, stock = menus.menu_policy(self.full)
        self.assertEqual(len(visible), 43)
        for i, ((parent, group, label), row) in enumerate(zip(rows, self.settings, strict=True)):
            self.assertEqual(int(group, 16), 0x7d5+i)
            self.assertEqual(row[:2], [f"{i:02d}", label])
            if i in visible and i in menus.JOINED_ROWS.values():
                self.assertEqual(row[2], "Folded · "+rows[{v: k for k, v in menus.JOINED_ROWS.items()}[i]][2])
            elif i in visible and i in IN_LISTS:
                self.assertEqual(row[2], "Folded · "+IN_LISTS[i])
            elif i in visible:
                self.assertEqual(row[2], "Menu · "+PARENTS[parent])
            else:
                route = "Hidden"
                if i in (3, 6, 7, 10, 11, 25, 26, 46):
                    route = "Folded"
                elif i in (48, 50, 53):
                    route = "Automatic"
                self.assertEqual(row[2].split(" · ")[0], route, label)
        for parent in (menus.PARENT_RAW_REC, menus.PARENT_MF_ASSIST, menus.PARENT_MOV_MF_ASSIST,
                       menus.PARENT_MOV_BITRATE, menus.PARENT_MOV_PIXEL, menus.PARENT_MOV_FPS,
                       menus.PARENT_TOUCH_SET):
            self.assertNotIn(parent, stock)

    def test_usb_diagnostics_variant(self):
        parser = build_parser()
        self.assertFalse(parser.parse_args([]).usb_diagnostics)
        self.assertTrue(parser.parse_args(["--profile", "full", "--usb-diagnostics"]).usb_diagnostics)
        self.assertNotIn(features.USB_EVENT_HOOK, features.HOOK_SPECS)
        self.assertTrue(features.hook_allowed_for_features(features.USB_EVENT_HOOK, self.full))
        for token in ("--usb-diagnostics", "USB-C DIAGNOSTICS", "ARM TEST", "HOLD LOG"):
            self.assertIn(token, self.doc)

    def test_queue_and_references(self):
        self.assertEqual([row[:2] for row in self.queue],
                         [[f"Q{i:02d}", label] for i, label in enumerate(QUEUE, 1)])
        ids = {row[0] for row in self.settings}
        for _, label, refs, _, _ in self.queue:
            if refs != "—":
                self.assertFalse(set(refs.split(", ")) - ids, label)

    def test_evidence_paths(self):
        actions = {f"{group} / {name}" for group, choices in menus.TRIAL_GROUPS for name, _ in choices}
        for key, _, _, tests, scope in self.settings+self.queue:
            self.assertTrue(scope, key)
            for item in tests.split(", "):
                self.assertRegex(item, r"^`[^`]+`$")
                route = item[1:-1]
                if route not in actions:
                    self.assertRegex(route, r"^(tests/[a-z0-9_]+\.(py|c|h)|verify\.py)$", key)
                    self.assertTrue((ROOT / route).is_file(), route)

    def test_related_hooks(self):
        enabled = {h.name for h in features.HOOK_SPECS if features.hook_allowed_for_features(h, self.full)}
        expected = {"wifi_kasago_tx_retry", "wifi_osl_delay_trim", "wifi_sdioh_req_buf", "wifi_dhd_f2_blk512",
                    "soft_sleep_ui_event", "toplcd_poweroff", "lcdc1_live_osd_abgr", "imx461_should_hcg",
                    "shoot_preshoot", "shoot_request", "psms_settle_eep", "psms_settled_a", "psms_settled_b", "psms_begin_a", "psms_begin_b",
                    "lsraw_cfg", "play_preview_keep", "play_decoder_close", "play_decoder_wait", "play_clip_codec", "play_clip_read", "turbo_memcpy", "mtp_dcfg_init",
                    *(f"toplcd_flush_case{i}" for i in range(6, 10))}
        self.assertFalse(expected - enabled, expected - enabled)
        # SOFT SLEEP has a group of its own. Without it only these four calls are gone, and stock's own words stand there.
        calls = {f"soft_sleep_apo_{mode}" for mode in ("rec", "play", "srec", "splay")}
        on, off = ({h.name for h in features.HOOK_SPECS if features.hook_allowed_for_features(h, kit)}
                   for kit in ({*self.full, "soft_sleep"}, set(self.full) - {"soft_sleep"}))
        self.assertEqual(on - off, calls)
        self.assertEqual(calls & enabled, calls if "soft_sleep" in self.full else set())
        # CLARITY SPEED: its hooks exist and come and go with the group.
        clarity = {"clarity_memory", "clarity_next_shot", "clarity_play_ready", "clarity_leave_shooting",
                   "clarity_mix_photo", "clarity_mix_live", "clarity_mix_live_end", "clarity_photo_joins"}
        self.assertEqual(clarity & enabled, clarity if "clarity_ahead" in self.full else set())
        ahead = (*self.full, "clarity_ahead")
        self.assertFalse(clarity - {h.name for h in features.HOOK_SPECS if features.hook_allowed_for_features(h, ahead)})


if __name__ == "__main__":
    unittest.main()
