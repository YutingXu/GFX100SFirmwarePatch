"""Offline DWC3 capability checks. SPDX-License-Identifier: GPL-2.0-only"""

import json
import struct
import unittest

from tools.usb_recording_probe import GCTL, decode_trace, describe, hardware_params, read_register, selected_role


class USBRecordingProbe(unittest.TestCase):
    @staticmethod
    def hil(address, payload):
        size = len(bytes.fromhex(payload))
        reply = {"address": address.lower(), "size": size, "hex": payload}
        return {"name": "hw_read_mem", "args": {"address": address, "size": size},
                "response": {"content": [{"type": "text", "text": json.dumps(reply)}],
                             "isError": False}}

    manifest = {"target": "gfx100s-213", "usb_trace": {"address": "0x89a880", "size": 256}}

    def test_held_log(self):
        words = [4, 2, 1, 90, 12, 3, 1, 0x4020404a]
        words += [82, 3, 0x30d82000, 0, 140, 2, 0x30d82000, 0x2897c]
        words += [100, 0, 0x30d82000, 0] + [107, 1, 0x30d82000, 0] * 11
        reply = self.hil("0x89a880", struct.pack("<64I", *words).hex())
        report = decode_trace(reply, self.manifest)
        self.assertIn("Kept 12, overflow 3, missed 1", report)
        self.assertIn("Event 01  LCD=100  disconnect", report)
        self.assertIn("Latest    LCD=140  connect done", report)
        self.assertIn("DSTS=0x0002897c", report)

    def test_unseen_and_invalid_logs(self):
        words = [4, 2, 1, 0, 0, 0, 0, 0] + [0, 4, 0, 0] * 2 + [0] * 48
        def capture(data):
            return self.hil("0x89a880", struct.pack("<64I", *data).hex())
        self.assertIn("unseen", decode_trace(capture(words), self.manifest))
        for index, value in ((0, 5), (1, 1), (2, 0), (4, 13), (5, 1), (9, 5)):
            bad = words.copy()
            bad[index] = value
            with self.assertRaises(ValueError):
                decode_trace(capture(bad), self.manifest)
        with self.assertRaises(ValueError):
            decode_trace(self.hil("0x89a840", "00"*256), self.manifest)
        with self.assertRaises(ValueError):
            decode_trace(self.hil("0x89a880", "00"*252), self.manifest)

    def test_camera_hil_capture(self):
        params = self.hil("0xFFB0C140", "4a402040")
        control = self.hil("0xFFB0C110", "0020d830")
        self.assertEqual(hardware_params(params), 0x4020404A)
        self.assertIn("Dual-role", describe(hardware_params(params)))
        self.assertEqual(selected_role(read_register(control, GCTL)), "device")
        with self.assertRaises(ValueError):
            hardware_params(control)
        control["args"] = params["args"]
        with self.assertRaises(ValueError):
            hardware_params(control)

    def test_hil_errors_and_ambiguous_reads(self):
        for change in ({"isError": True}, {"content": []}, {"content": [None, None]}):
            reply = self.hil("0xFFB0C140", "4a402040")
            reply["response"].update(change)
            with self.assertRaises(ValueError):
                hardware_params(reply)
        raw = {"address": "0xffb0c140", "size": 4, "hex": "4a402040"}
        self.assertEqual(hardware_params(raw), 0x4020404A)
        for change in ({"length": 4}, {"hex": "4a40"}, {"size": 8}):
            with self.assertRaises(ValueError):
                hardware_params(raw | change)

    def test_port_selection(self):
        self.assertEqual(selected_role(0x30D81000), "host")
        self.assertIn("OTG", selected_role(0x30D83000))
        for value in (0, 0xFFFFFFFF, 0x30D80000):
            with self.assertRaises(ValueError):
                selected_role(value)

    def test_read_mem_little_endian(self):
        reply = {"address": "0xffb0c140", "length": 4, "data_hex": "02402020"}
        self.assertEqual(hardware_params(reply), 0x20204002)
        self.assertIn("Dual-role", describe(hardware_params(reply)))
        self.assertIn("unverified", describe(hardware_params(reply)))
        self.assertIn("Device-only", describe(0x20204000))

    def test_reject_unrelated_and_partial_reads(self):
        reply = {"address": "0xffb0c140", "length": 4, "data_hex": "02402020"}
        for change in ({"address": "0xffb0c110"}, {"length": 8}, {"data_hex": "0240"}):
            with self.assertRaises(ValueError):
                hardware_params(reply | change)

    def test_snapshot_must_include_hardware_mode(self):
        raw = ["0x0"] * 12
        raw[4] = "0x30d82000"  # Device selected, even on a possible dual-role core.
        raw[8] = "0x5533320a"
        capture = {"camera": "Fujifilm GFX100S", "firmware": "2.13",
                   "mmio_snapshots": {"dwc3_global_0xFFB0C100": {"raw": raw}}}
        with self.assertRaisesRegex(ValueError, "does not cover"):
            hardware_params(capture)
        raw.extend(["0x0"] * 4 + ["0x20204002"])
        self.assertEqual(hardware_params(capture), 0x20204002)
        raw[8] = "0x0"
        with self.assertRaisesRegex(ValueError, "core ID"):
            hardware_params(capture)

    def test_inconclusive_modes(self):
        for value in (0, 2, 0xFFFFFFFF, 0x20204001, 0x20204003):
            with self.assertRaises(ValueError):
                describe(value)
