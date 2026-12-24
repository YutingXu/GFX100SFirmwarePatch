#!/usr/bin/env python3
"""Turn a GFX100S RAW movie into one DNG file per frame. Runs on a Mac, offline.

  movie_raw.py CLIP.MOV OUTDIR [--raf] [--cfa RGGB] [--black 4080] [--info]

The clip is a normal MOV whose picture track is named gfrw (payload/src/pro_movie_raw.c). Each picture is a 64-byte
record and then the compressed data a still RAF holds. LibRaw, through rawpy, unpacks it. Needs numpy and rawpy.

--raf   also write each frame as a small RAF. LibRaw programs open it. Others are untested.
--cfa   colours of the first two samples of the first two sensor rows. RGGB, measured on the first clip against a RAW photo.
--black, --white   levels for the DNG files. Black was about 4062 or 4080 in dark takes.
--info  only list the frames.

"budgets" in the report is how hard the pictures were compressed: 2304 is 4 bits a sample, 1824 is 3.2, 1152 is 2. Numbers
below the first one mean a noisy scene, or a card that was too slow for a while (RAW 4K and RAW 3K only).

A clip with no index, cut off by a power loss, is searched for frames instead. Sound is written to sound.wav when the
index is there and the sound is plain PCM. Numbers with no picture are listed, never filled in. A program that opens the
files as a sequence can then show two clips.

Each DNG is uncompressed. A minute at 24p needs 24 GB for RAW 4K (3840 x 2166), 15 GB for RAW 3K and 8.6 GB for RAW 2.3K.
Compare that with the free space first.

The report starts with a verdict:
  COMPLETE     the camera closed the file and every frame has its picture
  INCOMPLETE   the camera closed the file, but the listed frames have no picture
  BROKEN       the camera did not close the file. Every whole frame found is saved, the end and the sound are missing
The exit code is 0, 3 and 4. It is 1 if a picture cannot be unpacked or the file holds no RAW frames.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse, io, json, mmap, struct, sys
from pathlib import Path

RECORD = struct.Struct("<I6H3Ii I2H".replace(" ", ""))      # ProRawFrame
KEYS = ("magic version head width height x y bytes frame sensor lead us budget slot").split()
MAGIC = 0x57524647
SENSOR = (3887, 2208)
MODEL = b"GFX100S"


def record(d, at):
    """The frame record at a place in the file, or None."""
    if at+64 > len(d): return None
    r = dict(zip(KEYS, RECORD.unpack_from(d, at)))
    ok = (r["magic"] == MAGIC and r["version"] == 1 and r["head"] == 64 and r["width"] and not r["width"] % 768 and
          r["height"] and not r["height"] % 6 and r["x"]+r["width"] <= SENSOR[0] and r["y"]+r["height"] <= SENSOR[1])
    if ok and r["bytes"]:
        s = d[at+64:at+80]
        ok = (len(s) == 16 and s[:2] == b"IS" and struct.unpack_from(">H", s, 5)[0] == r["height"] and
              struct.unpack_from(">H", s, 9)[0] == r["width"])
    r["at"] = at
    return r if ok else None


# ---- MOV ----
def boxes(d, at, end):
    while at+8 <= end:
        n, kind = struct.unpack_from(">I4s", d, at); head = 8
        if n == 1 and at+16 <= end: n, head = struct.unpack_from(">Q", d, at+8)[0], 16
        elif n == 0: n = end-at
        if n < head or at+n > end: return
        yield kind, at+head, at+n
        at += n


def find(d, at, end, *path):
    for kind, a, b in boxes(d, at, end):
        if kind == path[0]: return (a, b) if len(path) == 1 else find(d, a, b, *path[1:])
    return None


def tracks(d):
    """[(name, [(place, length)], sample description place, time scale, sample duration)]"""
    moov = find(d, 0, len(d), b"moov"); out = []
    for kind, a, b in boxes(d, *moov) if moov else ():
        if kind != b"trak": continue
        t, clock = find(d, a, b, b"mdia", b"minf", b"stbl"), find(d, a, b, b"mdia", b"mdhd")
        if not t or not clock: continue
        box = {k: x for k, x, _ in boxes(d, *t)}
        if not {b"stsd", b"stsz", b"stsc", b"stts"} <= set(box): continue
        size, count = struct.unpack_from(">2I", d, box[b"stsz"]+4)
        sizes = [size]*count if size else struct.unpack_from(">%dI" % count, d, box[b"stsz"]+12)
        wide = b"co64" in box
        if not wide and b"stco" not in box: continue
        p = box[b"co64" if wide else b"stco"]; n, = struct.unpack_from(">I", d, p+4)
        chunks = struct.unpack_from(">%d%s" % (n, "Q" if wide else "I"), d, p+8)
        n, = struct.unpack_from(">I", d, box[b"stsc"]+4)
        runs = [struct.unpack_from(">3I", d, box[b"stsc"]+8+12*i) for i in range(n)]+[(len(chunks)+1, 0, 0)]
        places, i = [], 0
        for (first, per, _), (after, _, _) in zip(runs, runs[1:]):
            for c in range(first-1, after-1):
                q = chunks[c]
                for s in sizes[i:i+per]: places.append((q, s)); q += s
                i += per
        v1 = d[clock[0]] == 1
        out.append((bytes(d[box[b"stsd"]+12:box[b"stsd"]+16]), places, box[b"stsd"]+8,
                    struct.unpack_from(">I", d, clock[0]+(20 if v1 else 12))[0], struct.unpack_from(">I", d, box[b"stts"]+12)[0]))
    return out


def frames(d):
    """(frame records in clip order, rate or None, how they were found)"""
    for name, places, _, scale, step in tracks(d):
        if name == b"gfrw":
            got = [record(d, at) for at, n in places if n >= 64 and at+n <= len(d)]
            if got and all(got): return got, (scale, step), "index"
            break
    got, at = [], d.find(struct.pack("<I", MAGIC))
    while at >= 0:
        r = record(d, at)
        if r and at+64+r["bytes"] <= len(d): got.append(r); at += 64+r["bytes"]
        else: at += 4
        at = d.find(struct.pack("<I", MAGIC), at)
    return got, None, "search"


def listed(d):
    """Frames the index names. More than frames() finds if the file was cut after it was closed."""
    return next((len(places) for name, places, *_ in tracks(d) if name == b"gfrw"), 0)


def sound(d, out):
    """Write PCM sound as a WAV file. Returns a line about it."""
    for name, places, at, scale, _ in tracks(d):
        if name not in (b"sowt", b"twos", b"in24", b"lpcm"): continue
        channels, bits = struct.unpack_from(">2H", d, at+24); big = name in (b"twos", b"in24")
        if name == b"lpcm": channels, _, bits, flags = struct.unpack_from(">4I", d, at+48); big = bool(flags & 2)
        if name == b"in24": bits = 24
        width = bits//8
        if width not in (2, 3) or not channels: return "sound: unknown PCM layout, not written"
        # Fixed-size PCM lists one entry per sample. Join them into runs.
        data, i = bytearray(), 0
        step = channels*width
        while i < len(places):
            a, j = places[i][0], i+1
            unit = step if places[i][1] in (1, step) else places[i][1]
            while j < len(places) and places[j][0] in (places[j-1][0]+places[j-1][1], places[j-1][0]+unit): j += 1
            data += d[a:a+unit*(j-i)]; i = j
        if big:
            b = bytes(data); n = len(b)//width*width
            for k in range(width): data[k:n:width] = b[width-1-k:n:width]
        h = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36+len(data), b"WAVE", b"fmt ", 16, 1, channels, scale, scale*step,
                        step, bits, b"data", len(data))
        (out/"sound.wav").write_bytes(h+data)
        return f"sound: {channels} channels, {bits} bit, {scale} Hz"
    return "sound: none found that is plain PCM"


# ---- pictures ----
def raf(strip, w, h):
    """A minimal RAF around one compressed picture, for LibRaw and for --raf."""
    sizes = {0x100: (h, w), 0x110: (0, 0), 0x111: (h, w), 0x112: (w, h), 0x113: (h, w)}
    meta = struct.pack(">I", len(sizes))+b"".join(struct.pack(">4H", t, 4, *v) for t, v in sizes.items())
    tags = [(0xf001, 4, w), (0xf002, 4, h), (0xf003, 4, strip[4]), (0xf007, 4, 2048), (0xf008, 4, len(strip))]
    tiff = (struct.pack("<2sHIH2HIII", b"II", 42, 8, 1, 0xf000, 13, 1, 26, 0)+struct.pack("<H", len(tags))+
            b"".join(struct.pack("<2H2I", t, k, 1, v) for t, k, v in tags)+bytes(4)).ljust(2048, b"\0")+strip
    head = bytearray(0x800); m, c = 0x400, len(head)
    head[:16], head[16:20], head[20:28], head[28:60] = b"FUJIFILMCCD-RAW ", b"0201", b"FF383501", MODEL.ljust(32, b"\0")
    head[60:64] = b"0100"
    # LibRaw takes the CFA part only with a maker name from the preview's EXIF. This one has no picture.
    exif = (struct.pack("<2sHIH2H2I2H2II", b"II", 42, 8, 2, 271, 2, 9, 38, 272, 2, 8, 47, 0)+b"FUJIFILM\0"+MODEL+b"\0")
    jpeg = b"\xff\xd8\xff\xe1"+struct.pack(">H", len(exif)+8)+b"Exif\0\0"+exif+b"\xff\xd9"
    head[0x94:0x94+len(jpeg)] = jpeg
    struct.pack_into(">6I", head, 0x54, 0x94, len(jpeg), m, len(meta), c, len(tiff)); head[m:m+len(meta)] = meta
    return bytes(head)+tiff


def picture(d, r):
    """(samples, colour matrix, daylight neutral) of one frame record."""
    import numpy as np, rawpy
    with rawpy.imread(io.BytesIO(raf(bytes(d[r["at"]+64:r["at"]+64+r["bytes"]]), r["width"], r["height"]))) as o:
        a = o.raw_image.copy()
        if a.shape != (r["height"], r["width"]): raise ValueError(f"decoder returned {a.shape}")
        return a, np.array(o.rgb_xyz_matrix)[:3], o.daylight_whitebalance[:3]


def timecode(frame, rate):
    """DNG tag 51043: eight bytes as in SMPTE 12M, frames first. Starts at 0, no drop frame."""
    fps = max(1, round(rate[0]/rate[1])); s = frame//fps; bcd = lambda v: v//10 << 4 | v % 10
    return bytes((bcd(frame % fps), bcd(s % 60), bcd(s//60 % 60), bcd(s//3600 % 24), 0, 0, 0, 0))


def dng(a, r, matrix, wb, cfa, black, white, rate, reel=b""):
    """An uncompressed 16-bit DNG 1.4, with frame rate, time code and reel name for an image sequence."""
    h, w = a.shape; sx, sy = r["x"] & 1, r["y"] & 1
    pattern = bytes("RGB".index(cfa[2*((y+sy) & 1)+((x+sx) & 1)]) for y in (0, 1) for x in (0, 1))
    frac = lambda v, k=10000: struct.pack("<2i", round(v*k), k)
    text = lambda b: (2, len(b)+1, b+b"\0")
    short, long = (lambda *v: (3, len(v), struct.pack("<%dH" % len(v), *v))), (lambda *v: (4, len(v), struct.pack("<%dI" % len(v), *v)))
    raw = lambda k, n, b: (k, n, b)
    tags = {254: long(0), 256: long(w), 257: long(h), 258: short(16), 259: short(1), 262: short(32803), 271: text(b"FUJIFILM"),
            272: text(MODEL), 273: long(0), 274: short(1), 277: short(1), 278: long(h), 279: long(2*w*h), 284: short(1),
            305: text(b"movie_raw.py"), 33421: short(2, 2), 33422: raw(1, 4, pattern), 50706: raw(1, 4, b"\1\4\0\0"),
            50707: raw(1, 4, b"\1\1\0\0"), 50708: text(MODEL+b" RAW movie"), 50714: long(black), 50717: long(white),
            50778: short(21)}
    if any(any(x) for x in matrix): tags[50721] = raw(10, 9, b"".join(frac(x) for y in matrix for x in y))
    if all(wb): tags[50728] = raw(5, 3, b"".join(frac(min(wb)/x) for x in wb))
    if rate: tags[51044] = raw(10, 1, struct.pack("<2i", *rate)); tags[51043] = raw(1, 8, timecode(r["frame"], rate))
    if reel: tags[51081] = text(reel)
    at = 8+2+12*len(tags)+4; body, rows = bytearray(), []
    for t, (k, n, b) in sorted(tags.items()):
        if len(b) <= 4: rows.append([t, k, n, b.ljust(4, b"\0")])
        else: rows.append([t, k, n, struct.pack("<I", at+len(body))]); body += b+bytes(-len(b) % 4)
    start = at+len(body)
    for q in rows:
        if q[0] == 273: q[3] = struct.pack("<I", start)
    return (struct.pack("<2sHIH", b"II", 42, 8, len(rows))+b"".join(struct.pack("<2HI4s", *q) for q in rows)+bytes(4)+
            bytes(body)+a.astype("<u2").tobytes())


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("clip", type=Path); p.add_argument("out", type=Path, nargs="?")
    p.add_argument("--raf", action="store_true"); p.add_argument("--info", action="store_true")
    p.add_argument("--cfa", default="RGGB", choices=("RGGB", "GRBG", "BGGR", "GBRG"))
    p.add_argument("--black", type=int, default=4080); p.add_argument("--white", type=int, default=65504)
    a = p.parse_args()
    if not a.info and not a.out: p.error("OUTDIR is needed without --info")
    with a.clip.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        got, rate, how = frames(d)
        if not got: sys.exit("No RAW frames in this file")
        empty = [r["frame"] for r in got if not r["bytes"]]
        shown = [r["sensor"] for r in got if r["bytes"]]
        verdict = "BROKEN" if how == "search" else "INCOMPLETE" if empty or len(got) != listed(d) else "COMPLETE"
        report = {"verdict": verdict, "frames": len(got), "found_by": how, "size": [got[0]["width"], got[0]["height"]],
                  "rate": rate and rate[0]/rate[1], "without_picture": empty,
                  "sensor_frames_not_used": sum(max(0, y-x-1) for x, y in zip(shown, shown[1:])),
                  "sensor_frame_twice": sum(x == y for x, y in zip(shown, shown[1:])), "lead": sorted({r["lead"] for r in got}),
                  "bits_a_sample": round(8*sum(r["bytes"] for r in got)/max(1, sum(r["width"]*r["height"] for r in got if r["bytes"])), 2),
                  "budgets": sorted({r["budget"] for r in got if r["bytes"]}), "largest_bytes": max(r["bytes"] for r in got), "longest_us": max(r["us"] for r in got)}
        if not a.info:
            a.out.mkdir(parents=True, exist_ok=True); bad = []
            for r in got:
                if not r["bytes"]: continue
                name = a.out/f"{a.clip.stem}_{r['frame']:06d}"
                if a.raf:
                    name.with_suffix(".RAF").write_bytes(raf(bytes(d[r["at"]+64:r["at"]+64+r["bytes"]]), r["width"], r["height"]))
                try: s, m, wb = picture(d, r)
                except Exception as e: bad.append([r["frame"], str(e)[:100]]); continue
                name.with_suffix(".DNG").write_bytes(dng(s, r, m, wb, a.cfa, a.black, a.white, rate, a.clip.stem.encode("ascii", "replace")))
            report["not_decoded"] = bad; report["sound"] = sound(d, a.out) if how == "index" else "sound: needs the index"
        print(json.dumps(report, indent=1))
        sys.exit(1 if report.get("not_decoded") else {"COMPLETE": 0, "INCOMPLETE": 3, "BROKEN": 4}[verdict])


if __name__ == "__main__": main()
