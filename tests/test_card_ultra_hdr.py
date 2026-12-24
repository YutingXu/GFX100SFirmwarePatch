"""Offline card intake tests. No USB transport is created, including for saved captures."""
# SPDX-License-Identifier: GPL-2.0-only
from contextlib import ExitStack, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path, PureWindowsPath
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools import card_ultra_hdr as card


RAF = r"B:\DCIM\103_FUJI\DSCF1234.RAF"
JPG = RAF[:-3]+"JPG"


class Reader:
    def __init__(self, error=None):
        self.files = {RAF: b"original-raf", JPG: b"camera-jpeg"}
        self.calls = []
        self.error = error

    def handle_tool(self, name, args):
        self.calls.append((name, args))
        if self.error == "failed":
            return dict(content=[dict(type="text", text="busy")], isError=True)
        if self.error == "malformed":
            return dict(content=[], isError=False)
        path = args["path"]
        if name == "hw_card_list":
            entries = [dict(name=PureWindowsPath(key).name, bytes=len(data), directory=False)
                       for key, data in self.files.items()]
            if self.error == "changed" and len(self.calls) > 1:
                entries[0]["bytes"] += 1
            if self.error == "duplicate":
                entries += entries
            r = dict(status="card_list_ok", slot=2, path=path, entries=entries)
        elif name == "hw_card_read":
            off = args["offset"]
            chunk = self.files[path][off:off+args["length"]]
            part = Path(args["output"])
            part.write_bytes(chunk[:-1] if self.error == "short" else chunk)
            r = dict(status="card_read_ok", slot=2, path=path, offset=off, bytes_read=len(chunk),
                     out_file=str(part), sha256=hashlib.sha256(chunk).hexdigest())
            if off and isinstance(self.error, dict):
                r.update(self.error)
        else:
            raise AssertionError(name)
        return dict(content=[dict(type="text", text=json.dumps(r))], isError=False)


class Intake(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.out = Path(stack.enter_context(tempfile.TemporaryDirectory()))/"new.jpg"
        stack.enter_context(patch.object(card, "CHUNK", 5))
        stack.enter_context(redirect_stdout(io.StringIO()))

    def test_explicit_names_and_exact_ranges(self):
        reader = Reader()

        def check(raf, jpeg, output, white):
            self.assertEqual((raf.read_bytes(), jpeg.read_bytes()), tuple(reader.files.values()))
            self.assertEqual((output, white), (self.out, 6144))

        with patch.object(card.hdr, "export", side_effect=check):
            results = card.main(["--slot", "2", "DCIM/103_FUJI/DSCF1234.RAF", JPG,
                                 str(self.out), "--white", "6144", "--cap", "card.json"], server=reader)
        self.assertEqual([name for name, _ in reader.calls],
                         ["hw_card_list"] + ["hw_card_read"]*6 + ["hw_card_list"])
        self.assertTrue(all(a["cap"] == "card.json" and a["slot"] == 2 for _, a in reader.calls))
        for path, result in zip((RAF, JPG), results):
            data = reader.files[path]
            self.assertEqual(result["sha256"], hashlib.sha256(data).hexdigest())
            calls = [a for _, a in reader.calls if a["path"] == path]
            self.assertEqual([(a["offset"], a["length"]) for a in calls],
                             [(0, 5), (5, 5), (10, len(data)-10)])
            self.assertTrue(all(a["inspect"] is False and not Path(a["output"]).parent.exists()
                                for a in calls))

    def test_arm_replay_accepts_only_a_complete_verified_pair(self):
        from hdr_card_pair import stage_inputs

        camera = Reader()
        with patch.object(card.hdr, "export"):
            records = card.export(camera, 2, RAF, JPG, self.out)
        folder = self.out.parent
        raf, jpeg = folder/"local.raf", folder/"original.jpg"
        raf.write_bytes(camera.files[RAF])
        jpeg.write_bytes(camera.files[JPG])
        receipts = folder/"receipts.json"
        receipts.write_text(json.dumps(records))
        with tempfile.TemporaryDirectory(dir=folder) as tmp:
            a, b = stage_inputs(Path(tmp), raf, jpeg, receipts)
            self.assertEqual((a.read_bytes(), b.read_bytes()), (raf.read_bytes(), jpeg.read_bytes()))
            for path in (a, b):
                stamped = json.loads(path.with_suffix(path.suffix+".transfer.json").read_bytes())
                self.assertEqual(stamped["sha256"], hashlib.sha256(path.read_bytes()).hexdigest())
        changes = [
            lambda r: r.pop(),
            lambda r: r[0].update(slot=True),
            lambda r: r[1].update(slot=1),
            lambda r: r[0].update(path=RAF.replace("1234", "9999")),
            lambda r: r[0].update(bytes=1),
            lambda r: r[0].update(sha256="0"*64),
            lambda r: r[1]["chunks"].pop(),
            lambda r: r[1]["chunks"][0].update(offset=1),
            lambda r: r[1]["chunks"][1].update(bytes=-1),
            lambda r: r[1]["chunks"][-1].update(sha256="0"*64),
        ]
        for i, change in enumerate(changes):
            broken = json.loads(json.dumps(records))
            change(broken)
            receipts.write_text(json.dumps(broken))
            with self.subTest(i=i), tempfile.TemporaryDirectory(dir=folder) as tmp:
                with self.assertRaises(ValueError):
                    stage_inputs(Path(tmp), raf, jpeg, receipts)
        self.assertEqual((raf.read_bytes(), jpeg.read_bytes()), tuple(camera.files.values()))

    def test_bad_inputs_never_read_card(self):
        reader = Reader()
        for path in ("", "DSCF1234.RAF", "DCIM/../file.RAF", RAF.replace("B:", "A:"),
                     JPG, RAF+"*", "DCIM/103_FUJI/*.RAF"):
            with self.assertRaises(ValueError):
                card.export(reader, 2, path, None, self.out)
        self.out.write_bytes(b"old")
        with self.assertRaisesRegex(ValueError, "already exists"):
            card.export(reader, 2, RAF, JPG, self.out)
        self.assertEqual(self.out.read_bytes(), b"old")
        self.assertFalse(reader.calls)

    def test_stem_ignores_higher_numbers_and_refuses_aliases(self):
        camera = Reader()
        camera.files.update({key.replace("1234", "9876"): b"other" for key in (RAF, JPG)})
        args = ["--slot", "2", "--stem", "DCIM/103_FUJI/DSCF1234", str(self.out)]
        with patch.object(card.hdr, "export"):
            receipts = card.main(args, server=camera)
        self.assertEqual([r["path"] for r in receipts], [RAF, JPG])
        camera.calls.clear()
        camera.files[JPG.lower()] = b"alias"
        with self.assertRaisesRegex(ValueError, "Ambiguous"):
            card.export(camera, 2, RAF, JPG, self.out)
        self.assertEqual([k for k, _ in camera.calls], ["hw_card_list"])
        self.out.write_bytes(b"mine")
        for choice in (["--stem", "DCIM/103_FUJI/DSCF1234"], ["--stem", "DCIM/103_FUJI/*"]):
            with self.assertRaises(SystemExit), patch("sys.stderr", io.StringIO()):
                card.main(["--slot", "2", *choice, str(self.out)], server=camera)
        self.assertEqual(self.out.read_bytes(), b"mine")
        self.assertEqual(len(camera.calls), 1)

    def test_snapshot_and_exact_new_pair(self):
        camera = Reader()
        previous = {key.replace("1234", "9988"): b"prior" for key in (RAF, JPG)}
        camera.files = previous.copy()
        before = self.out.with_suffix(".json")
        args = ["--slot", "2", "--snapshot", "DCIM/103_FUJI", str(before)]
        first = card.main(args, server=camera)
        self.assertEqual(json.loads(before.read_text()), first)
        self.assertEqual([k for k, _ in camera.calls], ["hw_card_list"])
        camera.files.update(Reader().files)
        with patch.object(card.hdr, "export"):
            records = card.main(["--slot", "2", "--since", str(before), str(self.out)], server=camera)
        self.assertEqual([r["path"] for r in records], [RAF, JPG])
        self.assertEqual([k for k, _ in camera.calls].count("hw_card_list"), 3)
        camera.calls.clear()
        with self.assertRaises(ValueError):
            card.snapshot(camera, 2, "DCIM/103_FUJI", before)
        with self.assertRaises(ValueError):
            card.export(camera, 1, None, None, self.out, since=before)
        self.assertEqual(json.loads(before.read_text()), first)
        self.assertFalse(camera.calls)

    def test_no_read_on_ambiguous_added_or_replaced_files(self):
        old = RAF.replace("1234", "1099")
        before = self.out.with_suffix(".json")
        camera = Reader()
        camera.files = {old: b"prior"}
        card.snapshot(camera, 2, "DCIM/103_FUJI", before)
        for changes in ({}, {RAF: b"only"}, {RAF: b"a", JPG.replace("1234", "4321"): b"b"},
                        {RAF: b"a", JPG: b"b", old: b"changed"},
                        {RAF: b"a", JPG: b"b", RAF[:-3]+"MOV": b"extra"},
                        {RAF: b"a", JPG: b"b", RAF.replace("1234", "1111"): b"c",
                         JPG.replace("1234", "1111"): b"d"}):
            camera.files = {old: b"prior", **changes}
            camera.calls.clear()
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                card.export(camera, 2, None, None, self.out, since=before)
            self.assertEqual([k for k, _ in camera.calls], ["hw_card_list"])
        self.assertFalse(self.out.exists())

    def test_late_arrival_invalidates_pair_after_transfer(self):
        camera = Reader()
        camera.files = {}
        before = self.out.with_suffix(".json")
        card.snapshot(camera, 2, "DCIM/103_FUJI", before)
        camera.files = Reader().files
        handle = camera.handle_tool

        def add_during_read(name, args):
            if name == "hw_card_read":
                camera.files[JPG.replace("1234", "1235")] = b"arrived"
            return handle(name, args)

        camera.handle_tool = add_during_read
        with patch.object(card.hdr, "export") as export, self.assertRaisesRegex(ValueError, "exactly one"):
            card.export(camera, 2, None, None, self.out, since=before)
        export.assert_not_called()
        self.assertFalse(self.out.exists())

    def test_wrong_baseline_or_existing_output_never_reads(self):
        before = self.out.with_suffix(".json")
        camera = Reader()
        listing = card.snapshot(camera, 2, "DCIM/103_FUJI", before)
        camera.calls.clear()
        for bad in (dict(listing, status="failed"), dict(listing, slot=1),
                    dict(listing, path="A:/DCIM/103_FUJI"), dict(listing, entries=[{}]),
                    dict(name="hw_card_read", args={}, response={})):
            before.write_text(json.dumps(bad))
            with self.assertRaises(ValueError):
                card.export(camera, 2, None, None, self.out, since=before)
        before.write_text(json.dumps(listing))
        self.out.write_bytes(b"original")
        with self.assertRaisesRegex(ValueError, "already exists"):
            card.export(camera, 2, None, None, self.out, since=before)
        self.assertEqual(self.out.read_bytes(), b"original")
        self.assertFalse(camera.calls)

    def test_no_export_after_transfer_errors(self):
        for error in ("failed", "malformed", "changed", "duplicate", "short", {"offset": 0},
                      {"offset": 6}, {"bytes_read": 4}, {"slot": 1}, {"path": JPG},
                      {"status": "failed"}, {"out_file": "elsewhere"}, {"sha256": "0"*64}):
            reader = Reader(error)
            with self.subTest(error=error), patch.object(card.hdr, "export") as export:
                with self.assertRaises((ValueError, RuntimeError)):
                    card.export(reader, 2, RAF, None, self.out)
                export.assert_not_called()
                self.assertFalse(self.out.exists())
                for name, args in reader.calls:
                    if name == "hw_card_read":
                        self.assertFalse(Path(args["output"]).parent.exists())


@unittest.skipUnless(os.getenv("HDR_CARD_REPLAY"), "Optional saved hw_mcp transfers")
class SavedTransfers(unittest.TestCase):
    def test_replay_both_variants(self):
        """Fixture contains one listing, matching read receipts/parts, originals and two exports."""
        from hw_mcp.server import HilMcpServer

        folder = Path(os.environ["HDR_CARD_REPLAY"])
        listings, reads = [], {}
        for file in folder.glob("*-reply.json"):
            record = json.loads(file.read_text())
            args = record["args"]
            self.assertIs(record["response"]["isError"], False)
            data = json.loads(record["response"]["content"][0]["text"])
            if record["name"] == "hw_card_list":
                listings.append(data)
            else:
                self.assertEqual(record["name"], "hw_card_read")
                key = (args["slot"], args["path"], args["offset"], args["length"])
                self.assertNotIn(key, reads)
                self.assertEqual(data["out_file"], args["output"])
                reads[key] = data
        listing, = listings
        raf, = folder.glob("*.RAF")
        jpeg, = folder.glob("*.JPG")
        originals = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in (raf, jpeg)}

        class Replay:
            closed = False

            def close(self):
                self.closed = True

            def card_list(self, slot, path, cap):
                return listing

            def card_read(self, slot, path, offset, length, output, cap):
                r = reads[slot, path, offset, length]
                shutil.copyfile(folder / Path(r["out_file"]).name, output)
                return dict(r, out_file=str(output))

        before = folder/"before.json"
        modes = ["stem", "embedded"]
        if before.exists():
            modes.append("since")
        with tempfile.TemporaryDirectory() as tmp:
            for mode in modes:
                embedded = mode == "embedded"
                transport = Replay()
                base = PureWindowsPath(listing["path"])
                ref = folder/("expected-embedded.jpg" if embedded else "expected.jpg")
                output = Path(tmp)/(mode+".jpg")
                args = ["--slot", str(listing["slot"])]
                if not before.exists():
                    args += ["--white", "6144"]
                if embedded:
                    with patch("hw_mcp.transport.FujimodUsbTransport", return_value=transport):
                        receipts = card.main([*args, "--embedded", str(base/raf.name), str(output),
                                              "--live-loop-bin", __file__])
                    self.assertTrue(transport.closed)
                else:
                    selection = ["--since", str(before)] if mode == "since" else ["--stem", str(base/raf.stem)]
                    receipts = card.main([*args, *selection, str(output)], server=HilMcpServer(transport))
                    self.assertFalse(transport.closed)
                self.assertEqual([r["sha256"] for r in receipts],
                                 [originals[p] for p in ([raf] if embedded else [raf, jpeg])])
                self.assertTrue(output.read_bytes() == ref.read_bytes())
        for path, digest in originals.items():
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), digest)


if __name__ == "__main__":
    unittest.main()
