#!/usr/bin/env python3
"""Write the movie table words from a 2.13 RAM image. make_movie_words.py RAM OUT_DIR

rates: 4:3 at 23.98, 24 and 25p. Requests 94, 93 and 92 get what request 91 got live.
hfr75: 1920 x 1080 at 75p. Request 111 reads the fast 3 x 6 sensor mode (slot 15) through the window
       stock FHD uses, 3882 x 1092 from line 1181. Same picture size, so nothing after the sensor changes.
size:  the one 4:3 word that 2880 x 2160 needs and 3840 x 2880 does not: the encoder width, 3840 to 2880.
full:  3840 x 2880, on top of the shared 4:3 words. The output pool of mode 6 keeps its memory and holds
       16 pictures of 2880 rows instead of 22 of 2160. pro_movie_encoder.c lends what is left to the encoder.
"""
import hashlib
from pathlib import Path
import struct
import sys

RAM_SHA = "b685e74c7771103ca8365206935a4975b501ef1a506de01e575ecdcc82872d48"
INDEX, TIMING, SLOTS, ISP, GEOM = 0x0283ee98, 0x0283d778, 0x028dfc4c, 0x0274bbb4, 0x0275b60c
OUT_DIR, OUT_LIST, OUT_BASE, WIDTH = 0x027354b0, 0x02726160, 0x2e6c5000, 0x0175a638
FREE_ROW, S15 = 0x33, 15                 # No request uses timing row 0x33. It already names slot 15


def movi(r, v):
    assert v < 256
    return 0xe3a00000 | r << 12 | v


class Words:
    def __init__(self, ram):
        self.ram, self.image, self.note = ram, {}, {}

    def put(self, a, data, note):
        for i, x in enumerate(data):
            self.image[a+i] = x
            self.note[(a+i) & ~3] = note

    def u32(self, a, note, *v):
        self.put(a, struct.pack("<%dI" % len(v), *v), note)

    def code(self, a, old, new, note):
        assert struct.unpack_from("<I", self.ram, a)[0] == old, hex(a)
        self.u32(a, note, new)

    def out(self, last=()):
        rows = []
        for a in sorted({k & ~3 for k in self.image}):
            old = self.ram[a:a+4]
            new = bytes(self.image.get(a+i, old[i]) for i in range(4))
            if old != new:
                rows.append((a, *struct.unpack("<2I", old+new), self.note[a]))
        return sorted(rows, key=lambda w: (w[0] in last, w[0]))


def rates(ram):
    w = Words(ram)
    for r in (92, 93, 94):
        assert ram[ISP+12*r:][:12] == ram[ISP+12*91:][:12] and ram[INDEX+4*r:][:4] == ram[INDEX+4*91:][:4]
        w.put(ISP+12*r, bytes((0x14, 0x0f)), "ISP record %d" % r)
        w.u32(INDEX+4*r, "sensor mode, request %d" % r, 0x84020028)
    return w.out([INDEX+4*r for r in (92, 93, 94)])


def hfr75(ram):
    w = Words(ram)
    rows, stock = 1092, struct.unpack_from("<29H", ram, GEOM+58*7)
    g = list(struct.unpack_from("<29H", ram, GEOM+58*10))
    cut = g[17]-rows
    for i in (1, 5, 9, 13, 17):
        g[i] -= cut
    assert g[14] == stock[14] and g[16:18] == list(stock[16:18])        # Same picture
    assert g[15]-g[3] == stock[15]-stock[3] and g[5] == stock[5]        # Same place in the frame
    w.put(GEOM+58*7, struct.pack("<29H", *g), "sensor geometry 7")
    assert ram[ISP+12*111:][:2] == bytes((7, 0x12)) and ram[ISP+12*208] == 10
    w.put(ISP+12*111, bytes((10,)), "ISP record 111")
    # 72 MHz / 798 clocks / 1202 lines = 75.06, 0.08% fast. Stock rounds down to even lines the same way, and its
    # 59.94 is 0.07% fast. Slot 15 full field needs 46 lines more than it reads, this has 110.
    w.u32(TIMING+28*FREE_ROW, "timing row 0x33", 1202, 1202, 798, 800, 1202, 75062, 76)
    s12, s15 = ([struct.unpack_from("<2I", ram, SLOTS+2040*s+8*i) for i in range(4, 9)] for s in (12, S15))
    assert [x[0] for x in s12] == [x[0] for x in s15] == [5, 6, 7, 8, 9]
    assert s12[1][1] | s12[2][1] << 8 == 1181 and s12[3][1] | s12[4][1] << 8 == rows
    for i, (_, v) in zip(range(4, 9), s12):
        w.u32(SLOTS+2040*S15+8*i+4, "slot 15 window <- slot 12", v)
    # Rate 59.94 answers 75/1 to the sensor, exposure and AF. The recorder counts 75 frames a second.
    w.code(0x02505ba4, 0xe51b301c, movi(3, 1), "rate denominator (code)")
    w.code(0x02505bac, 0xe51b3018, movi(3, 75), "rate numerator (code)")
    w.code(0x0233cf44, 0xe3a0003c, movi(0, 75), "recorder frames per second (code)")
    w.u32(INDEX+4*111, "sensor mode, request 111", 0x84020000 | FREE_ROW)
    return w.out([INDEX+4*111])


def size(ram):
    w = Words(ram)
    w.u32(WIDTH, "UHD width", 2880)
    return w.out()


def full(ram):
    w = Words(ram)
    assert struct.unpack_from("<2I", ram, OUT_DIR) == (22, OUT_LIST)
    slot, new = 0x16ad000, 0x16ad000*2880//2160
    assert new*16+0xf1e000 == slot*22 and not new & 4095
    w.u32(OUT_DIR, "output pool, pictures", 16)
    for i in range(22):
        lo = OUT_BASE+slot*i
        assert struct.unpack_from("<12I", ram, OUT_LIST+48*i) == (0, lo, lo, 0, lo, 0, slot, 11008, 8192, 2160, 0, 0), i
    for i in range(16):
        lo = OUT_BASE+new*i
        w.u32(OUT_LIST+48*i, "output pool, picture %d" % i, 0, lo, lo, 0, lo, 0, new, 11008, 8192, 2880)
    w.u32(WIDTH+0x300, "UHD height", 2880)
    return w.out()


SETS = {"size": size, "full": full, "rates": rates, "hfr75": hfr75}


def main():
    ram = Path(sys.argv[1]).read_bytes()
    assert hashlib.sha256(ram).hexdigest() == RAM_SHA, "Not the 2.13 image"
    for name, make in SETS.items():
        rows = make(ram)
        text = "/* SPDX-License-Identifier: GPL-2.0-only\n * Generated by tools/make_movie_words.py. Address, 2.13 value, new value. */\n"
        text += "".join("    {0x%08xu, 0x%08xu, 0x%08xu}, /* %s */\n" % x for x in rows)
        (Path(sys.argv[2])/("pro_movie_words_%s.inc" % name)).write_text(text)
        print(name, len(rows))


if __name__ == "__main__":
    main()
