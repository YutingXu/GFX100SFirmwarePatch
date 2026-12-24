"""Replay FAST RAW PREVIEW on both packaged slots, with the stock 2.13 RAW conversion code.

  python3 tests/replay_raw_preview.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock functions run for: start a preview, import its settings, choose the stage list, report the
end, encode and store, close. Memory pools, the RAW header parser and the stage worker are
modelled: the test records which job each request posts and plays the worker's part.
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import hashlib
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

START, FINISH, ENDED, JOB = 0x02304968, 0x02304D5C, 0x022F3318, 0x02D81278
PLAYBACK, USB = 0x0432947C, 0x0432E000
SETTINGS, SOURCE, RESULT = 0x8000000, 0x8000100, 0x8000200
PLAIN, CLARITY, SAVE_PLAIN, SAVE_CLARITY = 39, 40, 43, 44


class Converter:
    def __init__(self, g):
        self.g, self.log, self.fail = g, [], 0
        g.ok(g.lib.uc_mem_map(g.uc, 0xAB200000, 0x600000, 3))   # stock conversion work memory
        for a in (0x02293CF8, 0x02312128, 0x02315EA8, 0x023113BC, 0x012C85C4, 0x022F3E00, 0x022F4350,
                  0x022939E0, 0x02295E54, 0x022962EC, 0x02324F90, 0x012B6094, 0x0119E224):
            g.on(a, lambda *_: 0)
        g.on(0x022918AC, lambda *_: 1)                      # record found
        g.on(0x011A3A48, lambda *_: 1)                      # EXIF tag lookup: not present
        g.on(0x02323BAC, lambda *_: self.fail)              # RAW header parser
        g.on(0x022912A4, lambda *_: self.note("pools"))
        g.on(0x02291290, lambda *_: self.note("close"))
        g.on(0x012B6C9C, self.post)
        for a, name in ((PLAYBACK, "playback"), (USB, "usb")):
            g.on(a, lambda *_, name=name: self.note((name, g.reg(66))))

    def note(self, x):
        self.log.append(x)
        return 0

    def post(self, *_):
        job = self.g.w32(self.g.reg(67) + 8)
        frame = self.g.w32(self.g.w32(job))
        clarity = self.g.r8(frame + 0x5E6A)
        return self.note((self.g.r8(job + 4), clarity))

    def take(self):
        out, self.log = self.log, []
        return out

    def preview(self, clarity, done=PLAYBACK, end=True, file_type=1):
        g = self.g
        s = bytearray(range(1, 37)); s[0] = file_type; s[14] = clarity & 0xFF; s[0x1B] = 0
        g.put(SETTINGS, s)
        g.put(SOURCE, struct.pack("<11I", *(0xAB400000 + 4096 * i for i in range(11))))
        g.put(RESULT, bytes(40))
        g.call(START, SETTINGS, SOURCE, RESULT, done)
        assert g.get(SETTINGS, 36) == bytes(s), "playback's own settings stay as they were"
        if end:
            self.end()
        return self.take()

    def end(self, error=0): self.g.call(ENDED, JOB, error)

    def save(self, n=1, done=PLAYBACK):
        self.g.call(FINISH, n, done)
        return self.take()


def stock_run(c, clarity):
    out = [c.preview(clarity), c.save()]
    c.end(); out.append(c.take())
    out += [c.preview(clarity), c.save(0)]
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    assert hashlib.sha256(ram).hexdigest() == "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
    ok = ("playback", 0)
    heif = "hdr_heif" in json.loads((a.card / "manifest.json").read_text())["features"]
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        stock = Converter(Guest(lib, ram, cfg))
        want = {v: stock_run(stock, v) for v in (0, 3, -5)}
        print("stock with Clarity +3:", *want[3])
        tiff = {(t, v): (stock.preview(v, file_type=t), stock.save()) for t in (5, 6) for v in (0, 5, -5)}
        print("stock 16-bit TIFF with Clarity 0 and +5:", tiff[6, 0], tiff[6, 5])
        assert tiff[6, 0] != tiff[6, 5]
        for slot in "ab":
            c = Converter(Guest(lib, ram, cfg, a.card, slot))
            val = c.g.sym["gfx_pro_native_menus_get_val"]
            c.g.call(val, 0)
            row = lambda v: c.g.run(0x0215DEBC, 0x7FF00000, (0x808, v))  # noqa: E731
            row(0)
            assert {v: stock_run(c, v) for v in want} == want, "OFF is stock"
            row(1)
            assert c.g.call(val, 51) == 1
            assert stock_run(c, 0) == want[0], "nothing to skip without Clarity"
            for v in (3, -5):
                raw = v & 0xFF
                assert c.preview(v) == ["pools", (PLAIN, 0), ok]
                assert c.save() == ["close", "pools", (CLARITY, raw)], "saving develops with Clarity"
                c.end(); assert c.take() == [(SAVE_CLARITY, raw)], "then encodes"
                c.end(); assert c.take() == ["close", ok], "one answer to playback, after the file"
                # Look again, change nothing, leave without saving.
                assert c.preview(v)[1] == (PLAIN, 0)
                assert c.save(0) == ["close", ok]
                assert c.save(1) == [ok], "nothing open, as in stock"
                # Clarity changed back to 0 before saving.
                c.preview(v); c.preview(0)
                assert c.save() == [(SAVE_PLAIN, 0)]
                c.end(); assert c.take() == ["close", ok]
                # The row is switched off between preview and save: the file still gets Clarity.
                c.preview(v); row(0)
                assert c.save()[-1] == (CLARITY, raw)
                row(1)
                # Cancelled while it develops for the save: no file, one answer, closed.
                assert c.save(0) == []
                c.end(); assert c.take() == ["close", ok]
                # The second development fails: playback hears the error, and stock is closed.
                c.preview(v); c.save()
                c.end(5); assert c.take() == ["close", ("playback", 5)]
                assert c.save(1) == [ok]
                c.preview(v); c.fail = 1
                c.save(); c.fail = 0
                assert c.g.w32(0x02D83CB4) == 0
                assert stock_run(c, 0) == want[0]
                # USB conversion uses the same engine and stays stock.
                assert c.preview(v, USB)[1] == (CLARITY, raw)
                assert c.save(1, USB) == [(SAVE_CLARITY, raw)]
                c.end(); assert c.take() == ["close", ("usb", 0)]
            # An HDR HIF (row 0x7F7, 16-bit TIFF = 6) is made without Clarity: one development, plain save.
            # An 8-bit TIFF (5) and OFF keep it. A build without HDR HIF makes an ordinary TIFF, even with an old value
            # saved in the row: then both developments keep their Clarity.
            hdr = lambda v: c.g.run(0x0215DEBC, 0x7FF00000, (0x7F7, v))  # noqa: E731
            for fast in (0, 1):
                row(fast)
                for v in (5, 0, -5):
                    hdr(1)
                    hif = 0 if heif else v
                    assert c.preview(v, file_type=6) == tiff[6, hif][0], "wrong Clarity with the row on"
                    assert c.save() == tiff[6, hif][1], "a second development"
                    c.end(); assert c.take() == ["close", ok]
                    assert c.preview(v, file_type=6) == tiff[6, hif][0]
                    assert c.save(0) == ["close", ok], "left without saving"
                    c.preview(v, file_type=6); c.save()
                    c.end(2); assert c.take() == ["close", ("playback", 2)], "a refused save"
                    kept = 0 if fast else v         # FAST previews without Clarity, as before
                    assert c.preview(v, file_type=5) == tiff[5, kept][0], "8-bit TIFF"
                    c.save(0)
                    hdr(0)
                    assert c.preview(v, file_type=6) == tiff[6, kept][0], "OFF keeps Clarity"
                    c.save(0)
            print(f"slot {slot}: fast RAW preview passed")


if __name__ == "__main__":
    main()
