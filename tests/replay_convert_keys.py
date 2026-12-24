"""What stock 2.13 does with keys while Playback converts a RAW, the only time HDR HEIF holds the video unit.

  python3 tests/replay_convert_keys.py CARD_DIR --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock's own handler 0x0432649C and its table run for real, on both packaged slots. Every event and key code is sent in
the two states that wait for the converter: 9 develops, 16 saves. Nothing may start, stop or leave before 0x12D0, "done".
SPDX-License-Identifier: GPL-2.0-only
"""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import CPSR, LR, PC, SP, STACK, STOP, TASK, Guest, library  # noqa: E402

HANDLER, EVENT, STATE, WISH = 0x0432649C, 0x03B7B244, 0x03B7C608, 0x03B9C258 + 0x7D9
JOB, SETTINGS, PLAYBACK, HDR_HEIF = 0x0A000000, 0x0A010000, 0x0432947C, 34
IGNORED, LEAVES, KEY, DONE = 0x0432DAE8, 0x04361D6C, 0x116, 0x12D0
STARTS = {0x044E5568: "develop", 0x044E4FD8: "save or close", LEAVES: "leave", 0x044E5440: "video clock", 0x044E4A18: "video open"}


class Converter(Guest):
    def convert(self, frame):
        """From the call 0x02304BE0 to the instruction after our hook."""
        self.reg(CPSR, TASK); self.reg(SP, frame - 0x60); self.reg(LR, STOP)
        self.reg(66, JOB); self.reg(67, SETTINGS); self.reg(68, SETTINGS + 0x100); self.reg(77, frame)
        self.ok(self.lib.uc_emu_start(self.uc, 0x02304BE0, 0x0232417C, 0, 1_000_000))
        assert self.reg(PC) == 0x0232417C, hex(self.reg(PC))


def main():
    a = argparse.ArgumentParser()
    a.add_argument("card", type=Path)
    for name in ("--stock-ram", "--cfgdata", "--lib"): a.add_argument(name, type=Path, required=True)
    args = a.parse_args()
    with tempfile.TemporaryDirectory() as work:
        lib = library(args.lib, work)
        for slot in "ab":
            g = Converter(lib, args.stock_ram.read_bytes(), args.cfgdata.read_bytes(), args.card, slot)
            did = []
            for at, what in STARTS.items(): g.on(at, lambda *_, what=what: did.append(what))
            g.on(IGNORED, lambda *_: did.append("ignored"))

            def send(state, event, key=0):
                did.clear()
                g.put(STATE, state.to_bytes(2, "little")); g.put(EVENT, event.to_bytes(2, "little"))
                g.put(EVENT + 0x24, key.to_bytes(2, "little")); g.u8(WISH, 0)
                r = g.call(HANDLER)
                return r & 255, int.from_bytes(g.get(STATE, 2), "little"), g.r8(WISH), list(did)

            for state in (9, 16):
                assert send(state, 0x101) == (0, state, 2, []), "leave is not only noted"
                assert send(state, 0x102) == (0, state, 1, []), "stop is not only noted"
                heard = 0
                for key in range(0x400):
                    r, now, wish, seen = send(state, KEY, key)
                    assert (r, now, wish) == (0, state, 0) and seen in ([], ["ignored"]), (hex(key), r, now, wish, seen)
                    heard += bool(seen)
                assert heard == 7, heard
            # With the wish noted, "done" is what lets it leave.
            g.put(STATE, (16).to_bytes(2, "little")); did.clear()
            g.put(EVENT, DONE.to_bytes(2, "little")); g.u8(WISH, 2); g.u32(0x03B7B244 + 0x20C, 0)
            leaves = g.call(HANDLER)
            # Who starts a conversion: stock's own call and frames, up to our hook. Only Playback's gets CLARITY 0.
            g.on(g.sym["gfx_pro_native_menus_get_val"], lambda m, *_: int(m == HDR_HEIF))
            for done, mode, want in ((PLAYBACK, 6, 0), (0x0432E000, 6, 5), (PLAYBACK, 7, 5)):
                frame, before = STACK - 0x1000, g.w32(g.sym["g_pro_hdr_still"] + 76)
                g.put(JOB, bytes(0x6000)); g.put(SETTINGS, bytes([6] + [0] * 13 + [5] + [0] * 21)); g.u8(0x02D83A78, mode)
                g.u32(frame - 0x40, SETTINGS + 0x100); g.u32(frame - 0x44, done); g.u32(frame - 0x48, SETTINGS)
                g.convert(frame)
                assert (g.r8(JOB + 0xCF5), g.r8(JOB + 0x5E6A)) == (6, want), (hex(done), mode, g.r8(JOB + 0xCF5), g.r8(JOB + 0x5E6A))
                assert g.w32(g.sym["g_pro_hdr_still"] + 76) - before == (want != 0)
            print(f"slot {slot}: ok, 2 states, 1,024 key codes each. Done after a noted leave: {hex(leaves)}, {did}")


if __name__ == "__main__":
    main()
