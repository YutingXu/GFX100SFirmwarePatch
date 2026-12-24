"""Our code opens no file while stock takes or saves a photo, on both packaged slots, in a stock task.
SPDX-License-Identifier: GPL-2.0-only

Stock can hold two files open per card (0x00E31AC0). A photo whose open finds no place is lost. The mock card has those
two places and refuses as stock does: a handle first, then an error as the answer. A call that is never answered is not
carried out, so its file keeps its place, as on the camera until the card is mounted again.
Of our own files only one is open at a time: the mark for it is checked at every card call.
CARD_DIR is a patch.py output made with --keep-build. The other arguments are as for replay_picture.py.
"""
import argparse
import json
from pathlib import Path
import struct
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.isp_guest import Guest, library  # noqa: E402

LAMP, FLAGS, BUSY_BITS = 0x0290CF58, 0x01CBF4D8, (3, 4, 13, 29)      # what 0x0210098C asks for
GREEN, OTHER = (0, 4, 5, 8), (1, 2, 3, 6, 7, 9, 255)
BIRD, AUTO, WIDTH, HEIGHT, LCDC1 = 3, 1, 64, 32, 0xFFFA9000
DRIVER = 0x00E20400                              # stock's table of card driver calls, open at +0x64


class Card:
    """Files, two places per card, and answers that come with the next sleep or face pass."""

    def __init__(self, g, files):
        self.g, self.files, self.open, self.log, self.dead, self.gone, self.wait, self.fh = g, files, {}, [], None, False, None, 100
        self.cards, self.zero, self.fail = "AB", None, False
        g.on(0x012B2664, lambda drive, *_: 4 if chr(drive & 255) in self.cards else 0)
        g.on(0x012B30B4, self.wrapper)
        g.on(0x00E2F71C, self.f_open)                   # the card driver's own open, which the screenshot calls
        g.on(0x012B3190, self.f_read)
        g.on(0x012B3258, self.f_write)
        g.on(0x012B3320, self.f_close)
        g.on(0x012B60A4, lambda *_: self.answer())
        g.u32(0x019D6F9C, 0); g.u32(0x019D6FA0, 1); g.u32(0x019D7270, DRIVER); g.u32(0x019D7274, DRIVER)

    def places(self, drive):
        return sum(p[0][0] == drive for p in self.open.values())

    def taken(self):
        return self.g.w32(self.g.sym["g_pro_card_taken"])

    def later(self, kind, cb, status, aux=0):
        """False: never answered. `gone`: from the first such call on, nothing is answered any more."""
        assert self.taken() == 1, f"{kind} without the mark for our one open file"
        self.log.append(kind)
        if self.dead == kind or (self.gone and self.dead is True):
            self.dead = True if self.gone else kind
            return False
        self.wait = cb, status, aux
        return True

    def answer(self):
        """Calls back our code. Without a context switch it is enough to run it on the side, so keep the registers."""
        if self.wait:
            (cb, status, aux), self.wait = self.wait, None
            self.g.done(cb, status, aux)
        return 0

    def wrapper(self, cb, path, mode, _):
        """Stock's wrapper takes every file opened for writing for a photo and resets the last file number (0x012A52DC)."""
        assert not mode, "a file of ours opened for writing through stock's photo wrapper"
        return self.f_open(cb, path, mode, 0)

    def f_open(self, cb, path, mode, _):
        name = self.g.get(path, 64).split(b"\0")[0].decode()
        assert not self.open and not self.wait, f"{name} opened while another file of ours is open: {self.open}"
        if self.zero:                                   # no handle: the error comes at once, or later as for other calls
            if self.zero == "opened":                   # no handle left, but a place: stock opens the file and answers 0
                self.open[0] = [name, b""]
                self.later("open", cb, 0)
                return 0
            self.later("refused", cb, 4)
            if self.zero == "at once":
                self.answer()
            return 0
        self.fh += 1
        if (not mode and name not in self.files) or self.places(name[0]) >= 2:
            self.later("refused", cb, 4)
            return self.fh
        self.open[self.fh] = [name, b""]
        self.later("open", cb, 0)
        return self.fh

    def f_read(self, cb, fh, n, buf):
        data = self.files[self.open[fh][0]][:n]
        if self.later("read", cb, 0, len(data)):
            self.g.put(buf, data)
        return 0

    def f_write(self, cb, fh, n, buf):
        if self.later("write", cb, 0):
            self.open[fh][1] += self.g.get(buf, n)
        return 0

    def f_close(self, cb, fh, *_):
        assert fh, "stock hangs on a close without a handle (0x012B3370)"
        if self.fail:                                   # error state: answered at once, nothing is closed (0x00E2FC40)
            self.later("close", cb, 7)
            self.answer()
            return 0
        if self.later("close", cb, 0):
            name, data = self.open.pop(fh)
            if data:
                self.files[name] = data
        return 0

    def photo(self, drive="A"):
        """Stock's own save finds a place."""
        return self.places(drive) < 2


class Camera(Guest):
    def done(self, cb, status, aux):
        """What the callbacks do: status and answer first, then the flag. They are ours, so find their three variables."""
        for names, wide in ((("s_io_status", "s_io_aux", "s_io_done"), 1),
                            (("s_scr_fs_status", None, "s_scr_fs_done"), 0)):
            if cb == self.sym[self.callback[names[0]]]:
                self.u32(self.sym[names[0]], status)
                if names[1]:
                    self.u32(self.sym[names[1]], aux)
                (self.u32 if wide else self.u8)(self.sym[names[2]], 1)
                return
        raise AssertionError(f"unknown callback {cb:#x}")
    callback = {"s_io_status": "io_done", "s_scr_fs_status": "scr_fs_cb"}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("card", type=Path)
    p.add_argument("--stock-ram", type=Path, required=True)
    p.add_argument("--cfgdata", type=Path, required=True)
    p.add_argument("--lib", required=True)
    p.add_argument("--model", type=Path, help="A real BIRD.GSC. Without it a file that is read and then refused")
    p.add_argument("--only", help="one of screenshot, model. With time-outs: the first of each pair")
    p.add_argument("--part", choices=("busy", "wait", "missing", "together", "timeout"), help="one part")
    a = p.parse_args()
    ram, cfg = a.stock_ram.read_bytes(), a.cfgdata.read_bytes()
    groups = json.loads((a.card / "manifest.json").read_text())["features"]
    model = a.model.read_bytes() if a.model else b"no model" * 100
    files = {"A:\\MODELS\\BIRD.GSC": model}
    with tempfile.TemporaryDirectory() as tmp:
        lib = library(a.lib, tmp)
        for slot in "ab":
            def camera():
                g = Camera(lib, ram, cfg, a.card, slot)
                g.call(g.sym["gfx_pro_native_menus_get_val"], 0)
                card = Card(g, dict(files))
                for at, v in ((0x08, 0x1000), (0x44, 0x02000000), (0x50, WIDTH), (0x54, HEIGHT << 16 | WIDTH)):
                    g.u32(LCDC1 + at, v)
                return g, card

            def passes(g, card, n, start=0):
                for i in range(n):
                    card.answer()
                    g.call(g.sym["load_step"], BIRD, start + 10 * i)

            error = lambda g: g.w32(g.sym["g_pro_subj_report"] + 12)
            # LUTs, recipes and lens profiles are read in another task: replay_card_load.py
            ways = {"screenshot": lambda g, c: g.call(g.sym["gfx_pro_screenshot_to_sd"])}
            if "load_step" in camera()[0].sym and "af_capture" in groups:
                ways["model"] = lambda g, c: passes(g, c, 12)

            # Busy: no file is opened. Every bit stock asks for, and every other lamp pattern.
            states = [(0, 1 << b) for b in BUSY_BITS] + [(lamp, 0) for lamp in OTHER] + [(GREEN[-1], 1 << BUSY_BITS[0])]
            for name, use in ways.items() if a.part in (None, "busy") else ():
                if a.only not in (None, name):
                    continue
                for lamp, flags in states:
                    g, card = camera()
                    g.u8(LAMP, lamp); g.u32(FLAGS, flags)
                    use(g, card)
                    assert not card.log, f"{name} used the card while stock was busy (lamp {lamp}, flags {flags:#x}): {card.log}"
                # Free again: the same camera now does it.
                for lamp in GREEN:
                    g.u8(LAMP, lamp); g.u32(FLAGS, 0)
                    card.log = []
                    use(g, card)
                    if name == "model" and lamp != GREEN[0]:
                        break                                                    # loaded once, not again
                    assert card.log[0] == "open" and card.log[-1] == "close" and not card.open, (name, card.log)
                    assert not card.taken(), f"{name} kept the mark after its file was closed"
                if name == "model":
                    want = 0 if a.model else 3
                    assert error(g) == want and g.get(g.sym["s_file"], len(model)) == model, error(g)
                if name == "screenshot":
                    shots = [n for n in card.files if n.endswith(".BMP")]
                    assert len(shots) == len(GREEN) and all(len(card.files[n]) == 54 + (WIDTH * 3 + 3 & ~3) * HEIGHT for n in shots), shots

            # The model loader does not give up while stock is busy, however long that takes.
            if "model" in ways and a.only in (None, "model") and a.part in (None, "wait"):
                g, card = camera()
                g.u32(FLAGS, 1 << BUSY_BITS[0])
                passes(g, card, 500)
                assert not card.log
                g.u32(FLAGS, 0)
                passes(g, card, 12, 5000)
                assert card.log[0] == "open" and card.log[-1] == "close" and error(g) == (0 if a.model else 3), (card.log, error(g))

            # No model file on the cards: the badge says so once every place was asked, and a new choice searches again.
            if "model" in ways and a.only in (None, "model") and a.part in (None, "missing"):
                looking, no_model, vehicle, out = 0, 2, 5, 0x0FE00000
                badge = lambda g: g.call(g.sym["gfx_subj_badge"]) & 255
                find = lambda g, card, mode, n: [(card.answer(), g.call(g.sym["gfx_af_target_find"], mode, 0, out)) for _ in range(n)]
                for cards in ("AB", "A", "B", ""):
                    g, card = camera()
                    card.cards, card.files = cards, {}
                    asked = 2 * len(cards)
                    while len(card.log) < asked:                    # an answer is heard on one pass, the next place is asked on the one after
                        find(g, card, BIRD, 1)
                        assert (error(g), badge(g)) == (0, looking), (cards, card.log, error(g), badge(g))
                    find(g, card, BIRD, 20)
                    assert card.log == ["refused"] * asked and (error(g), badge(g)) == (2, no_model), \
                        f"slot {slot}: card {cards or 'none'} without a model file: error {error(g)}, badge {badge(g)}, asked {len(card.log)}"
                    # The file is there now and another subject is chosen, then BIRD again.
                    for drive in cards[-1:]:
                        card.files = {drive + ":\\MODELS\\BIRD.GSC": model}
                        find(g, card, vehicle, 12)
                        assert (error(g), badge(g)) == (2, no_model)
                        card.log = []
                        find(g, card, BIRD, 12)
                        assert card.log[-3:] == ["open", "read", "close"] and not card.open and error(g) == (0 if a.model else 3), (card.log, error(g))

                # The same for AUTO, and for a subject changed while an open is under way: that answer counts for neither.
                for first, chosen in ((AUTO, AUTO), (BIRD, vehicle), (BIRD, AUTO), (AUTO, BIRD)):
                    g, card = camera()
                    card.files = {}
                    g.call(g.sym["gfx_af_target_find"], first, 0, out)
                    assert card.log == ["refused"] and card.wait, card.log
                    asked = 4 + (first != chosen)
                    find(g, card, chosen, 40)
                    assert card.log == ["refused"] * asked and (error(g), badge(g)) == (no_model, no_model), \
                        f"slot {slot}: subject {first}, then {chosen}, no model file: error {error(g)}, badge {badge(g)}, asked {len(card.log)}"

            # One file of ours at a time.
            for name, use in ways.items() if a.part in (None, "together") else ():
                if a.only not in (None, name):
                    continue
                # Another one is open: no card call, and the mark stays the other's. Closed again: it works.
                g, card = camera()
                g.u32(g.sym["g_pro_card_taken"], 1)
                use(g, card)
                assert not card.log and card.taken() == 1, (name, card.log)
                g.u32(g.sym["g_pro_card_taken"], 0)
                use(g, card)
                assert card.log[0] == "open" and card.log[-1] == "close" and not card.taken(), (name, card.log)
                # Stock gives no handle. The mark goes back with stock's answer, not before, and the next try works.
                for zero in ("at once", "later"):
                    g, card = camera()
                    card.zero = zero
                    card.files["B:\\MODELS\\BIRD.GSC"] = model          # the loader takes a refused open for a place without a file
                    if name == "model":
                        passes(g, card, 1)
                        assert card.log == ["refused"] and card.taken() == 1, (zero, card.log)
                        g.call(g.sym["load_step"], BIRD, 5)
                        assert card.log == ["refused"] and card.taken() == (zero == "later"), (zero, card.log)
                    else:
                        use(g, card)
                        assert card.log and set(card.log) == {"refused"}, (name, zero, card.log)
                        assert not card.taken(), f"slot {slot}: {name}: no handle, answered {zero}, mark kept"
                    card.zero, card.log = None, []
                    use(g, card)
                    assert "open" in card.log and card.log[-1] == "close" and not card.open and not card.taken(), (name, zero, card.log)
            # A close answered with an error, or an open without a handle answered with 0: the file may stay open for good.
            # None of the four opens another one, and a photo finds the other place, also when the card works again.
            for first in ways if a.part in (None, "together") else ():
                for case in ("close", "handle"):
                    for second in ways if a.only in (None, first) else ():
                        g, card = camera()
                        what = f"slot {slot}: {first}, {'close answered with an error' if case == 'close' else 'opened without a handle'}, then {second}"
                        card.fail, card.zero = case == "close", "opened" if case == "handle" else None
                        ways[first](g, card)
                        assert card.log.count("open") == 1 and len(card.open) == 1 and card.taken() == 1, (what, card.log)
                        assert card.log[-1] == ("close" if case == "close" else "open"), (what, card.log)
                        if first == "model" and case == "close":
                            assert error(g) == (0 if a.model else 3), (what, error(g))        # the file was read completely
                        card.fail, card.zero, before = False, None, list(card.log)
                        for i in (1, 2):
                            passes(g, card, 12, 100000 * i) if second == "model" else ways[second](g, card)
                        assert card.log == before and card.taken() == 1 and card.photo(), (what, card.log)
            # The model loader works in small steps, so the others can come in between. They open nothing until it is done.
            if "model" in ways and a.only in (None, "model") and a.part in (None, "together"):
                for name, use in ways.items():
                    for steps in range(1, 4) if name != "model" else ():
                        g, card = camera()
                        passes(g, card, steps)
                        before = list(card.log)
                        # Step 3: the close is sent but not answered yet, so the mark is still held.
                        assert (card.open or card.log[-1] == "close") and card.taken() == 1, (steps, card.log)
                        held, card.wait = card.wait, None
                        use(g, card)
                        assert card.log == before and card.taken() == 1, (name, steps, card.log)
                        card.wait = held
                        passes(g, card, 12, 100)
                        assert card.log[-1] == "close" and not card.open and not card.taken(), (name, steps, card.log)
                        use(g, card)
                        assert card.log.count("open") == 2 and not card.open and not card.taken(), (name, steps, card.log)

            # Time-outs: after the first call without an answer, whichever of them sent it, none of them opens a file
            # until a restart. So at most one place is ever taken, and a photo finds the other.
            if a.part in (None, "timeout"):
                def twice(name, g, card, start):
                    """The loader needs the clock to run on."""
                    ways[name](g, card) if name != "model" else (passes(g, card, 12, start), passes(g, card, 2, start + 50000))

                pairs = 0
                for first in ways:
                    if a.only not in (None, first):
                        continue
                    for kind in ("open", "write" if first == "screenshot" else "read", "close"):
                        for gone in (True, False):
                            for second in ways:
                                g, card = camera()
                                card.dead, card.gone = kind, gone
                                what = f"slot {slot}: {first} without an answer to {kind}{' and all later calls' if gone else ''}, then {second}"
                                twice(first, g, card, 0)
                                assert card.log.count("open") == 1 and card.log.count(kind) == 1, (what, card.log)
                                if kind == "write":
                                    assert card.log[-1] == "close" and len(card.open) == gone, (what, card.log)     # the close is still sent
                                for i in (1, 2):
                                    twice(second, g, card, 100000 * i)
                                assert card.places("A") + card.places("B") <= 1 and card.photo(), (what, card.log)
                                assert card.log.count("open") == 1 and "refused" not in card.log, (what, card.log)
                                assert card.taken() == 1, what + ": mark given back without an answer"
                                pairs += 1
                                if second == "model" and first != "model":
                                    # It says so in the badge and no longer asks stock on each pass.
                                    asked = []
                                    g.on(0x0210098C, lambda *_: asked.append(1) or 1)
                                    passes(g, card, 20, 400000)
                                    assert not asked and error(g) == 1, (what, len(asked), error(g))
                assert pairs == 6 * len(ways) * (1 if a.only else len(ways))

                # A load that is under way when another path gets no answer still ends and closes its file.
                if "model" in ways and a.only in (None, "model"):
                    g, card = camera()
                    passes(g, card, 1)
                    assert card.log == ["open"]
                    g.u32(g.sym["g_pro_card_stuck"], 1)
                    passes(g, card, 12, 100)
                    assert card.log[-1] == "close" and not card.open and error(g) == (0 if a.model else 1), (card.log, error(g))
            if a.part or a.only:
                print(f"slot {slot}: only part {a.part or 'all'} of {a.only or ', '.join(ways)} passed")
                continue
            print(f"slot {slot}: {', '.join(ways)}: no file opened in {len(states)} busy states, all work when stock is free, "
                  "only one file of ours is open at a time, and after a call without an answer none opens another, so a photo finds a place")


if __name__ == "__main__":
    main()
