#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Draw the bitmaps that the payload embeds.

Every shape and letter below is defined here by coordinates: rectangles, rounded
rectangles and polygons. Nothing is read except the C file that holds the tables,
so no font, screen capture, firmware image or other product's artwork is involved.

    python3 tools/gen_artwork.py            compare the C tables with the drawings
    python3 tools/gen_artwork.py --write    write the drawings into the C tables
    python3 tools/gen_artwork.py --sheet artwork.pgm    save a preview

Values are 4-bit coverage from an 8 x 8 grid of samples per pixel. The left pixel
of each pair is in the high nibble.
"""

import argparse
import functools
import math
import re
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1] / "payload/src"
SUB = 8


# Shapes are tests of a point, in pixels.
def rect(x0, y0, x1, y1):
    return lambda x, y: x0 <= x < x1 and y0 <= y < y1


def rounded(x0, y0, x1, y1, tl, tr=None, br=None, bl=None):
    tr, br, bl = (tl if r is None else r for r in (tr, br, bl))
    corners = ((tl, x0 + tl, y0 + tl, -1, -1), (tr, x1 - tr, y0 + tr, 1, -1),
               (br, x1 - br, y1 - br, 1, 1), (bl, x0 + bl, y1 - bl, -1, 1))

    def inside(x, y):
        if not (x0 <= x < x1 and y0 <= y < y1):
            return False
        for r, cx, cy, sx, sy in corners:
            dx, dy = (x - cx) * sx, (y - cy) * sy
            if dx > 0 and dy > 0 and dx * dx + dy * dy > r * r:
                return False
        return True
    return inside


def ellipse(cx, cy, rx, ry):
    return lambda x, y: ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1


def polygon(*points):
    edges = list(zip(points, points[1:] + points[:1]))

    def inside(x, y):
        odd = False
        for (ax, ay), (bx, by) in edges:
            if (ay > y) != (by > y) and x < ax + (y - ay) * (bx - ax) / (by - ay):
                odd = not odd
        return odd
    return inside


def union(*shapes):
    return lambda x, y: any(s(x, y) for s in shapes)


def cut(shape, *holes):
    return lambda x, y: shape(x, y) and not any(h(x, y) for h in holes)


def move(shape, dx, dy):
    return lambda x, y: shape(x - dx, y - dy)


def ring(x0, y0, x1, y1, s, tl, tr=None, br=None, bl=None):
    """Outline of width s inside a rounded rectangle."""
    tr, br, bl = (tl if r is None else r for r in (tr, br, bl))
    return cut(rounded(x0, y0, x1, y1, tl, tr, br, bl),
               rounded(x0 + s, y0 + s, x1 - s, y1 - s, *(max(r - s, 0) for r in (tl, tr, br, bl))))


def lines(data, indent):
    return "".join(indent + " ".join(f"0x{b:02X}," for b in data[i:i + 16]) + "\n" for i in range(0, len(data), 16))


def pixels(images):
    """C text for a table of images, two pixels to a byte."""
    packed = [[r[i] << 4 | r[i + 1] for r in image for i in range(0, len(r), 2)] for image in images]
    if len(packed) == 1:
        return "{\n" + lines(packed[0], "    ") + "}"
    return "{\n" + "".join("    {\n" + lines(i, "        ") + "    },\n" for i in packed) + "}"


def draw(shape, width, height):
    """Coverage of each pixel from 0 to 15."""
    grid = [(i + 0.5) / SUB for i in range(SUB)]
    full = SUB * SUB
    return [[(sum(shape(x + i, y + j) for j in grid for i in grid) * 15 + full // 2) // full
             for x in range(width)] for y in range(height)]


# One condensed letter style with flat ends, used at every size. w and h are the
# size of the letter, s is the stroke.
def letter(c, w, h, s):
    r = w * 0.45                    # Outer corner of a bowl
    top = (h - s) / 2               # Middle bar
    low = top + s
    lip = max(h * 0.30, s + 1)      # Where an open bowl ends
    stem = rect(0, 0, s, h)
    bowl_top = ring(0, 0, w, low, s, r)
    bowl_low = ring(0, top, w, h, s, r)
    if c in "0O":
        return ring(0, 0, w, h, s, r)
    if c == "1":
        x = (w + s) / 2
        return union(rect(x - s, 0, x, h), polygon((x - s, 0), (x - s, s * 1.4), (0, h * 0.30), (0, h * 0.30 - s * 1.2)))
    if c == "2":
        knee = h * 0.42
        return union(cut(ring(0, 0, w, h, s, r), rect(0, lip, w - s, h), rect(0, knee, w, h)),
                     polygon((w - s, knee), (w, knee), (s * 1.25, h - s), (0, h - s)), rect(0, h - s, w, h))
    if c == "3":
        return cut(union(bowl_top, bowl_low), rect(0, lip, w / 2, top), rect(0, low, w / 2, h - lip),
                   rect(0, top - s, w * 0.3, low + s))
    if c == "4":
        x, bar = w * 0.90 - s, h * 0.64
        return union(rect(x, h * 0.36, x + s, h), rect(0, bar, w, bar + s),
                     polygon((w * 0.42, 0), (w * 0.42 + s * 1.05, 0), (s * 1.05, bar), (0, bar)))
    if c == "5":
        return union(rect(0, 0, w * 0.94, s), rect(0, 0, s, h * 0.5),
                     cut(ring(0, h * 0.36, w, h, s, 0, r, r, r), rect(-1, h * 0.36 + s, w / 2, h - lip)))
    if c in "69":
        six = union(cut(ring(0, 0, w, h, s, r), rect(w / 2, lip, w + 1, h - r)), ring(0, h * 0.38, w, h, s, r))
        return six if c == "6" else lambda x, y: six(w - x, h - y)
    if c == "7":
        return union(rect(0, 0, w, s), polygon((w - s * 1.1, s), (w, s), (w * 0.28 + s * 1.1, h), (w * 0.28, h)))
    if c == "8":
        return union(bowl_top, bowl_low)
    if c == "A":
        a = (w - s * 1.15) / 2
        legs = cut(polygon((a, 0), (w - a, 0), (w, h), (0, h)),
                   polygon((w / 2, s * 1.3), (w - s * 1.08, h + 0.01), (s * 1.08, h + 0.01)))
        return union(legs, cut(rect(0, h * 0.62, w, h * 0.62 + s), lambda x, y: not
                               polygon((a, 0), (w - a, 0), (w, h), (0, h))(x, y)))
    if c == "C":
        return cut(ring(0, 0, w, h, s, r), rect(w / 2, lip, w + 1, h - lip))
    if c == "D":
        return ring(0, 0, w, h, s, 0, r, r, 0)
    if c == "E":
        return union(stem, rect(0, 0, w * 0.92, s), rect(0, top, w * 0.82, low), rect(0, h - s, w * 0.92, h))
    if c == "F":
        return union(stem, rect(0, 0, w * 0.94, s), rect(0, h * 0.43, w * 0.82, h * 0.43 + s))
    if c == "G":
        return union(cut(ring(0, 0, w, h, s, r), rect(w / 2, lip, w + 1, h * 0.5)), rect(w * 0.55, h * 0.5, w, h * 0.5 + s))
    if c == "H":
        return union(stem, rect(w - s, 0, w, h), rect(0, top, w, low))
    if c == "K":
        t = s * 1.2
        return union(stem, polygon((w - t, 0), (w, 0), (s + t * 0.45, h * 0.62), (s * 0.9, h * 0.62), (s * 0.9, h * 0.50)),
                     polygon((w * 0.40, h * 0.42), (w * 0.40 + t, h * 0.36), (w, h), (w - t, h)))
    if c == "N":
        return union(stem, rect(w - s, 0, w, h), polygon((0, 0), (s * 1.05, 0), (w, h), (w - s * 1.05, h)))
    if c == "P":
        return union(stem, ring(0, 0, w, h * 0.56 + s / 2, s, 0, r, r, 0))
    if c == "R":
        bar = h * 0.50
        return union(stem, ring(0, 0, w, bar + s / 2, s, 0, r, r, 0),
                     polygon((w * 0.42, bar), (w * 0.42 + s * 1.1, bar), (w, h), (w - s * 1.12, h)))
    if c == "S":
        return union(cut(bowl_top, rect(w / 2, lip, w + 1, low)), cut(bowl_low, rect(-1, top, w / 2, h - lip)))
    if c == "W":
        t, a, b = s * 0.98, w * 0.24, w * 0.5
        return union(polygon((0, 0), (t, 0), (a + t / 2, h), (a - t / 2, h)),
                     polygon((b - t / 2, 0), (b + t / 2, 0), (a + t / 2, h), (a - t / 2, h)),
                     polygon((b - t / 2, 0), (b + t / 2, 0), (w - a + t / 2, h), (w - a - t / 2, h)),
                     polygon((w - t, 0), (w, 0), (w - a + t / 2, h), (w - a - t / 2, h)))
    if c == "+":
        m = h * 0.54
        return union(rect(0, m - s / 2, w, m + s / 2), rect((w - s) / 2, m - w / 2, (w + s) / 2, m + w / 2))
    if c == ".":
        return rect(0, h - s, s, h)
    if c == ":":
        return union(rect(0, h * 0.24, s, h * 0.24 + s), rect(0, h - h * 0.24 - s, s, h - h * 0.24))
    raise ValueError(f"No drawing for {c!r}")


def advance(c, w, s):
    return {"W": w * 1.4, "+": w * 0.75, "1": w * 0.7, ".": s, ":": s, " ": w * 0.4}.get(c, w)


def text(value, x, y, w, h, s, gap):
    """Letters from x. Returns the shape and the right edge."""
    parts = []
    for c in value:
        size = advance(c, w, s)
        if c != " ":
            parts.append(move(letter(c, size, h, s), x, y))
        x += size + gap
    return union(*parts), x - gap


def centred(value, cx, y, w, h, s, gap):
    width = text(value, 0, y, w, h, s, gap)[1]
    # Start on a whole pixel, so that vertical strokes stay sharp.
    return text(value, int(cx - width / 2 + 0.5), y, w, h, s, gap)[0]


# Film simulations, in menu order: REALA ACE, FORTE CHROME, WARM NEG+, USER .CUBE,
# NATURAL and NATURAL REPRO.
FILMS = ("RA", "FC", "W+", "3D", "NA", "NR")


def film_roll(x, y, w, h):
    """A roll of film as a plain rounded label. One spool end sits in the middle
    of the top, and a short leader with three square holes sticks out on the right."""
    leader = w - 7
    mid = y + 3 + (h - 3) / 2
    holes = [rect(x + leader + 2.5, mid + d - 2, x + leader + 5, mid + d + 2) for d in (-8, 0, 8)]
    return union(rounded(x, y + 3, x + leader - 1, y + h, 5),
                 rounded(x + leader / 2 - 8.5, y, x + leader / 2 + 7.5, y + 4, 1.5, 1.5, 0, 0),
                 cut(rounded(x + leader, mid - 13, x + w, mid + 13, 0, 1.5, 1.5, 0), *holes))


def film_shell():
    return [draw(film_roll(0, 0, 52, 46), 52, 46)]


def film_rec_letters():
    return [draw(centred(t, 17, 2, 15, 24, 4, 3), 36, 28) for t in FILMS]


def film_info_letters():
    return [draw(centred(t, 27, 2, 19, 30, 5, 4), 54, 34) for t in FILMS]


def film_menu_labels():
    """The same roll and letters in the size of the menu tile."""
    return [draw(cut(film_roll(0, 0, 58, 50), centred(t, 25, 14, 17, 26, 5, 4)), 58, 50) for t in FILMS]


# Subject detection: four corner marks around a picture.
def subject_icons():
    marks = cut(ring(0, 0, 42, 28, 3, 4), rect(9, -1, 33, 29), rect(-1, 8, 43, 20))
    person = union(ellipse(21, 8.5, 4.8, 5), rounded(11.5, 15.5, 30.5, 25, 8, 8, 0, 0))
    cat = cut(union(ellipse(21, 15.5, 9, 8), polygon((12, 15), (12.5, 3.5), (20, 9)), polygon((30, 15), (29.5, 3.5), (22, 9))),
              ellipse(17.3, 14.5, 1.4, 1.9), ellipse(24.7, 14.5, 1.4, 1.9), polygon((19.3, 18), (22.7, 18), (21, 20)))
    # Perched, facing right: head, beak, body, long tail and two legs on a branch.
    bird = cut(union(ellipse(25, 8.5, 4.2, 4.2), polygon((28, 6.4), (33.5, 9), (28, 10.8)), ellipse(21.5, 14, 6.8, 5.6),
                     polygon((22, 6), (29, 9), (27, 17), (17, 12)), polygon((15.5, 11.5), (21, 19), (10.5, 22.5), (8, 20.5)),
                     rect(20, 18, 21.5, 23), rect(23.5, 18, 25, 23), rect(17, 22.5, 28, 24.5)),
               ellipse(26.2, 7.8, 1, 1), polygon((14.5, 16.2), (22.5, 15.4), (24.5, 11.5), (23.3, 11), (21.3, 14), (15.5, 14.9)))
    wheels = [(15, 19.5), (27.5, 19.5)]
    car = union(cut(union(rounded(8, 12, 34, 20, 3, 5, 1.5, 1.5), polygon((11.5, 12.5), (15, 5.5), (25, 5.5), (30, 12.5))),
                    polygon((14.3, 11.5), (16.4, 7.5), (19.3, 7.5), (19.3, 11.5)),
                    polygon((21.3, 11.5), (21.3, 7.5), (24, 7.5), (26.9, 11.5)), *(ellipse(x, y, 4.2, 4.2) for x, y in wheels)),
                *(ellipse(x, y, 3, 3) for x, y in wheels))
    star = [(28.5, 4.5), (29.8, 8.7), (34, 10), (29.8, 11.3), (28.5, 15.5), (27.2, 11.3), (23, 10), (27.2, 8.7)]
    auto = union(move(letter("A", 13, 18, 3.5), 10, 5), polygon(*star))
    return [draw(union(marks, i), 42, 28) for i in (person, cat, bird, car, auto)]


# Movie sizes: a film frame with the format cut out, then the shape of the picture.
def movie_sizes():
    holes = [rect(x, y, x + 3, y + 4) for x in (6, 54) for y in (4, 12, 20, 28, 36)]

    def icon(size, shape):
        inside = centred(size, 31.5, 8, 17, 28, 5, 4) if len(size) == 2 else centred(size, 31.5, 8, 10, 28, 3.5, 2)
        after = centred(shape, 97, 7, 18, 30, 5, 5) if len(shape) == 3 else centred(shape, 97, 7, 13, 30, 4, 3)
        return draw(union(cut(rounded(3, 0, 60, 44, 4), inside, *holes), after), 130, 44)
    return [icon("4K", "4:3"), icon("2.9K", "4:3"), icon("4K", "CROP")]


# Drive menu: neutral density (ND), graduated ND (GND) and dual gain (DGO), all in
# the same rounded frame. A full tone is solid. A soft edge is a set of thinning
# bars, so every icon stays pure black and white.
def drive_icons():
    frame = ring(2, 2, 34, 34, 2, 5)
    plate = rounded(2, 2, 34, 34, 5)
    soft = union(*(rect(6, y, 30, y + t) for y, t in ((5, 4), (11, 2), (15, 1))))
    hard = rect(6, 5, 30, 14)

    def value(t):
        return centred(t, 18, 16, 9, 14, 3, 2)

    def head(t):
        return centred(t, 18, 5, 8, 7, 2, 2) if len(t) == 2 else centred(t, 18, 4.5, 7, 7, 2, 1)

    def nd(t):
        return union(cut(plate, rect(4, 13, 32, 32), head("ND")), cut(frame, rect(0, 0, 36, 13)), value(t))

    def arc(cx, cy, r, s, start, end):
        """Part of a ring, degrees clockwise from the right."""
        def inside(x, y):
            return (r - s) ** 2 <= (x - cx) ** 2 + (y - cy) ** 2 <= r * r and \
                start <= math.degrees(math.atan2(y - cy, x - cx)) % 360 <= end
        return inside

    def star(x, y, r):
        return polygon(*((x + math.sin(math.radians(36 * i)) * (r if i % 2 == 0 else r * 0.45),
                          y - math.cos(math.radians(36 * i)) * (r if i % 2 == 0 else r * 0.45)) for i in range(10)))

    trails = union(star(18, 19, 5), arc(18, 19, 11, 2, 200, 300), arc(18, 19, 11, 2, 20, 120),
                   arc(18, 19, 16, 2, 215, 330), arc(18, 19, 16, 2, 35, 150))
    # two exposures laid over each other
    hdr = union(cut(ring(7, 2, 34, 22, 2, 3), rect(0, 7, 29, 40)), ring(2, 7, 29, 34, 2, 3),
                centred("HDR", 15.5, 15, 6, 11, 2, 1))

    def few(t):
        return union(arc(18, 18, 16, 2, 200, 340), arc(18, 18, 11, 2, 205, 335), value(t))

    def gnd(t, edge):
        return union(frame, soft if edge == "S" else hard, move(letter(t, 9, 13, 3), 8, 17),
                     move(letter(edge, 7, 9, 2), 20, 21))

    dgo = centred("DGO", 17.5, 6, 7, 11, 2, 2)
    return [draw(i, 36, 36) for i in (
        cut(plate, centred("ND", 17.5, 11, 11, 14, 3, 3)),
        union(frame, soft, centred("GND", 17.5, 18, 7, 12, 2, 2)),
        trails, *(nd(t) for t in ("2", "4", "8", "16", "32", "64")),
        hdr, *(gnd(t, e) for t, e in ("2S", "4S", "8S", "4H", "8H")),
        union(frame, dgo, rect(7, 21, 29, 23), rect(7, 26, 18, 28)),
        union(frame, dgo, cut(rounded(2, 19, 34, 34, 0, 0, 5, 5), centred("ES", 18, 21, 7, 10, 2, 2))),
        *(few(t) for t in ("2", "4", "8", "16")))]


def encode(data, width=36):
    """Run-length code for decode_rle_stream_1296: runs of black, of white and of
    the row above, then single values and pairs."""
    out, loose, i = b"", [], 0

    def flush():
        nonlocal out, loose
        while loose:
            pairs = min(len(loose) // 2, 48)
            if pairs < 2:
                out += bytes(0xC0 + v for v in loose[:2])
                loose = loose[2:]
            else:
                out += bytes([0xCF + pairs] + [loose[k] << 4 | loose[k + 1] for k in range(0, 2 * pairs, 2)])
                loose = loose[2 * pairs:]

    while i < len(data):
        runs = []
        for first, least, most, same in ((0x00, 1, 64, lambda k: data[k] == 0),
                                         (0x40, 1, 64, lambda k: data[k] == 15),
                                         (0x80, 2, 65, lambda k: data[k] == (data[k - width] if k >= width else 0))):
            k = i
            while k < len(data) and k - i < most and same(k):
                k += 1
            runs.append((k - i, first - least))
        n, first = max(runs)
        # A short run inside loose values costs more than it saves.
        if n >= (4 if loose else 2):
            flush()
            out += bytes([first + n])
            i += n
        else:
            loose.append(data[i])
            i += 1
    flush()
    return out


@functools.cache
def drive_streams():
    """Pick the icons stored whole. The others store their difference from one of those."""
    flat = [[v for row in i for v in row] for i in drive_icons()]
    every = range(len(flat))
    whole = [encode(i) for i in flat]
    delta = [[encode([a ^ b for a, b in zip(flat[i], flat[j])]) for j in every] for i in every]

    def plan(roots):
        return [(255, whole[i]) if i in roots else min(((j, delta[i][j]) for j in roots), key=lambda x: (len(x[1]), x[0]))
                for i in every]

    def size(roots):
        return sum(len(data) for _, data in plan(roots))
    roots = min(({i} for i in every), key=size)
    while True:
        more = min((roots | {i} for i in every), key=size)
        if size(more) >= size(roots):
            return plan(roots)
        roots = more


def drive_table():
    offset, rows = 0, ""
    for parent, data in drive_streams():
        rows += f"    {{ {offset:4d}u, {len(data):3d}u, 0x{parent:02X}u }},\n"
        offset += len(data)
    return "{\n" + rows + "}"


def drive_blob():
    return "{\n" + lines(b"".join(data for _, data in drive_streams()), "    ") + "}"
# Small pixel letters, drawn by hand on a grid: 5 x 7 for text and 3 x 5 for digits.
# Every letter is five wide with cut corners. Zero has a dot, so it differs from O.
SMALL = """
     ..#.. .#.#. .#.#. ..#.. ##..# .#... ..#.. ...#. .#... ..... ..... ..... ..... ..... ....#
     ..#.. .#.#. ##### .#### ##..# #.#.. ..#.. ..#.. ..#.. .#.#. ..#.. ..... ..... ..... ....#
     ..#.. ..... .#.#. #.#.. ...#. #.#.. ..... ..#.. ..#.. ..#.. ..#.. ..... ..... ..... ...#.
     ..#.. ..... .#.#. .###. ..#.. .#... ..... ..#.. ..#.. ##### ##### ..... ##### ..... ..#..
     ..#.. ..... .#.#. ..#.# .#... #.#.# ..... ..#.. ..#.. ..#.. ..#.. ..##. ..... ..... .#...
     ..... ..... ##### ####. #..## #..#. ..... ..#.. ..#.. .#.#. ..#.. ..#.. ..... .##.. #....
     ..#.. ..... .#.#. ..#.. #..## .##.# ..... ...#. .#... ..... ..... .#... ..... .##.. #....

.###. ..#.. ####. ####. #..#. ##### .###. ##### .###. .###. ..... ..... ...#. ..... .#... .###.
#...# .##.. ....# ....# #..#. #.... #.... ....# #...# #...# .##.. ..##. ..#.. ..... ..#.. #...#
#...# ..#.. ....# ....# #..#. #.... #.... ....# #...# #...# .##.. ..##. .#... ##### ...#. ....#
#.#.# ..#.. .###. ..##. #..#. ####. ####. ...#. .###. .#### ..... ..... #.... ..... ....# ..##.
#...# ..#.. #.... ....# ##### ....# #...# ..#.. #...# ....# .##.. ..##. .#... ##### ...#. ..#..
#...# ..#.. #.... ....# ...#. ....# #...# ..#.. #...# ....# .##.. ..#.. ..#.. ..... ..#.. .....
.###. .###. ##### ####. ...#. ####. .###. ..#.. .###. .###. ..... .#... ...#. ..... .#... ..#..

.###. .###. ####. .#### ####. ##### ##### .#### #...# .###. ..### #...# #.... #...# #...# .###.
#...# #...# #...# #.... #...# #.... #.... #.... #...# ..#.. ....# #..#. #.... ##.## ##..# #...#
#.### #...# #...# #.... #...# #.... #.... #.... #...# ..#.. ....# #.#.. #.... #.#.# #.#.# #...#
#.#.# #...# ####. #.... #...# ####. ####. #..## ##### ..#.. ....# ##... #.... #.#.# #..## #...#
#.### ##### #...# #.... #...# #.... #.... #...# #...# ..#.. ....# #.#.. #.... #...# #...# #...#
#.... #...# #...# #.... #...# #.... #.... #...# #...# ..#.. #...# #..#. #.... #...# #...# #...#
.#### #...# ####. .#### ####. ##### #.... .#### #...# .###. .###. #...# ##### #...# #...# .###.

####. .###. ####. .#### ##### #...# #...# #...# #...# #...# ##### .###. #.... .###. ..#.. .....
#...# #...# #...# #.... ..#.. #...# #...# #...# #...# #...# ....# .#... #.... ...#. .#.#. .....
#...# #...# #...# #.... ..#.. #...# #...# #...# .#.#. .#.#. ...#. .#... .#... ...#. #...# .....
####. #...# ####. .###. ..#.. #...# #...# #.#.# ..#.. ..#.. ..#.. .#... ..#.. ...#. ..... .....
#.... #.#.# #.#.. ....# ..#.. #...# #...# #.#.# .#.#. ..#.. .#... .#... ...#. ...#. ..... .....
#.... #..#. #..#. ....# ..#.. #...# .#.#. ##.## #...# ..#.. #.... .#... ....# ...#. ..... .....
#.... .##.# #...# ####. ..#.. .###. ..#.. #...# #...# ..#.. ##### .###. ....# .###. ..... #####

#.... ..... ..... .##.. ..#.. ...#.
#.... ..... ..... #..#. ..#.. ..#..
#.... ####. .#### #..#. .#.#. .##..
####. #...# #.... .##.. .#.#. #####
#...# ####. .###. ..... #...# ..##.
#...# #.... ....# ..... #...# ..#..
####. #.... ####. ..... ##### .#...
"""

# 0 to 9 and the decimal point.
TINY = """
### .#. ### ### #.# ### #.. ### ### ### ...
#.# ##. ..# ..# #.# #.. #.. ..# #.# #.# ...
#.# .#. ### .## ### ### ### .#. ### ### ...
#.# .#. #.. ..# ..# ..# #.# .#. #.# ..# ...
### ### ### ### ..# ### ### .#. ### ..# .#.
"""


def small_letters():
    """Rows of 5 bits for the characters 32 to 95, then b, p, s, degree, delta and
    lightning. Bit 0 is the left column."""
    letters = [[0] * 7]
    for block in SMALL.strip("\n").split("\n\n"):
        grid = [line.split() for line in block.splitlines()]
        letters += [[sum((c == "#") << i for i, c in enumerate(grid[y][x])) for y in range(7)]
                    for x in range(len(grid[0]))]
    return letters


def tiny_digits():
    """15 bits for each digit, 3 to a row. Bit 0 is the top left."""
    grid = [line.split() for line in TINY.strip().splitlines()]
    return [sum((c == "#") << i for i, c in enumerate("".join(row[x] for row in grid))) for x in range(11)]


def large_digits():
    """Countdown digits 0 to 9 and a colon in the shared letter style, 10 x 16.
    A pixel is on when the drawing covers at least half of it."""
    out = []
    for c in "0123456789:":
        x, w = {"1": (3, 6), ":": (4, 10)}.get(c, (0, 10))
        image = draw(move(letter(c, w, 16, 2), x, 0), 10, 16)
        out.append([sum((v >= 8) << i for i, v in enumerate(row)) for row in image])
    return out


def rows_table(rows, digits, per_line):
    text = ["{" + ", ".join(f"0x{v:0{digits}X}" for v in r) + "}" for r in rows]
    return "{\n" + "".join("    " + ", ".join(text[i:i + per_line]) + ",\n" for i in range(0, len(text), per_line)) + "}"


# Table name, file, drawing.
IMAGES = (
    ("kFsimShell52x46_4b", "pro_osd_abgr_hook.c", film_shell),
    ("kFsimRecMasks_4b", "pro_osd_abgr_hook.c", film_rec_letters),
    ("kFsimInfoMasks_4b", "pro_osd_abgr_hook.c", film_info_letters),
    ("kProFsCanisters58x50", "pro_ui_font_icons.c", film_menu_labels),
    ("kSubjIconsTight", "pro_ui_font_icons.c", subject_icons),
    ("kMovPixIcons130x44", "pro_ui_font_icons.c", movie_sizes),
)


def tables():
    """Name, file and C text of every table."""
    for name, file, drawing in IMAGES:
        yield name, file, pixels(drawing())
    yield "kProIconRleMeta", "pro_ui_font_icons.c", drive_table()
    yield "kProIconRleBlob", "pro_ui_font_icons.c", drive_blob()
    yield "g_pro_font5x7", "pro_font5x7.h", rows_table(small_letters(), 2, 2)
    yield "kFbsDigits", "pro_fn_bulb_snap.c", rows_table(large_digits(), 4, 1)
    yield "k_font", "pro_live_assist.c", "{\n    " + ", ".join(f"0x{v:04X}" for v in tiny_digits()) + ",\n}"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--write", action="store_true", help="Update the C tables")
    parser.add_argument("--sheet", type=Path, help="Save all drawings as one PGM image")
    args = parser.parse_args()
    stale, count = [], 0
    for name, file, new in tables():
        count += 1
        path = SOURCE / file
        source = path.read_text(encoding="utf-8")
        found = re.search(rf"\b{name}(?:\[[^\]]*\])+ = (\{{.*?\n\}});", source, re.S)
        if not found:
            sys.exit(f"{name} is missing from {file}")
        if found[1] != new:
            stale.append(name)
            if args.write:
                path.write_text(source[:found.start(1)] + new + source[found.end(1):], encoding="utf-8")
    if args.sheet:
        sheet = [i for _, _, drawing in IMAGES for i in drawing()] + drive_icons()
        width = max(len(i[0]) for i in sheet)
        rows = [[v * 17 for v in r] + [40] * (width - len(r)) for i in sheet for r in i + [[0] * width] * 2]
        args.sheet.write_bytes(b"P5 %d %d 255\n" % (width, len(rows)) + bytes(v for r in rows for v in r))
    if stale and not args.write:
        sys.exit("These tables differ from their drawings: " + ", ".join(stale))
    print("Updated " + ", ".join(stale) if stale else f"All {count} tables match their drawings")


if __name__ == "__main__":
    main()
