"""Compare a five-strip UHD view of each compressed GFX100S RAF with its full decode.

Requires numpy and rawpy. Pass one or more RAFs and optionally one --watch
file per RAF, in the same order. Only an optional JSON report is written.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
from hashlib import sha256
import io
import json
import mmap
from pathlib import Path
import struct
import sys

import numpy as np
import rawpy


STRIP = 768
COUNT = 5
WIDTH = STRIP * COUNT
HEIGHT = 2160
HEADER = struct.Struct(">2sBBBHHHHBH")


def check(condition, explanation):
    if not condition:
        raise ValueError(explanation)


def align16(n):
    return (n+15) & ~15


def dimensions(data, start, size):
    """Locate big-endian dimension entries, bounded by the RAF metadata area."""
    end = start+size
    check(size >= 4, "Missing RAF metadata")
    count, = struct.unpack_from(">I", data, start)
    check(0 < count <= (size-4)//4, "Invalid metadata count")
    pos = start+4
    found = {}
    for _ in range(count):
        check(pos+4 <= end, "Truncated RAF metadata entry")
        tag, length = struct.unpack_from(">HH", data, pos)
        pos += 4
        check(pos+length <= end, "Metadata extends beyond its RAF section")
        if tag in (0x100, 0x110, 0x111, 0x112, 0x113):
            check(length == 4 and tag not in found, f"Invalid RAF dimension tag {tag:#x}")
            found[tag] = pos
        pos += length
    check(len(found) == 5, "Missing RAF dimension tags")
    return found


def directory(data, cfa, end, rel):
    """Read the Fuji little-endian TIFF directory and scalar field positions."""
    pos = cfa+rel
    check(rel >= 8 and pos+2 <= end, "Invalid CFA directory offset")
    count, = struct.unpack_from("<H", data, pos)
    pos += 2
    check(0 < count <= 128 and pos+12*count+4 <= end, "Truncated CFA directory")
    tags = {}
    for i in range(count):
        entry = pos+12*i
        tag, kind, length, value = struct.unpack_from("<HHII", data, entry)
        if tag in (0xf000, 0xf001, 0xf002, 0xf003, 0xf007, 0xf008):
            check(length == 1 and (kind == 4 or (tag == 0xf000 and kind == 13))
                  and tag not in tags, f"Invalid CFA tag {tag:#x}")
            tags[tag] = (value, entry+8)
    return tags, pos+12*count+4


def inspect(data):
    """Check the RAF, Fuji IFD and LSRAW extents before attempting a decode."""
    check(len(data) >= 108 and data[:16] == b"FUJIFILMCCD-RAW ", "Invalid RAF signature")
    preview, n_preview, meta, n_meta, cfa, n_cfa = struct.unpack_from(">6I", data, 84)
    end = cfa+n_cfa
    check(108 <= preview <= preview+n_preview <= meta < meta+n_meta <= cfa < end <= len(data),
          "Invalid or overlapping RAF sections")
    locations = dimensions(data, meta, n_meta)
    check(n_cfa >= 8 and data[cfa:cfa+4] == b"II*\0", "Expected a Fuji CFA TIFF")
    root, = struct.unpack_from("<I", data, cfa+4)
    parent, parent_end = directory(data, cfa, end, root)
    child = parent[0xf000][0]
    check(cfa+child >= parent_end, "Overlapping CFA directories")
    tags, ifd_end = directory(data, cfa, end, child)
    offset = cfa + tags[0xf007][0]
    size = tags[0xf008][0]
    check(ifd_end <= offset and size >= HEADER.size and offset+size <= end,
          "Invalid compressed strip location or length")
    magic, lossless, sensor, bits, h, coded, w, step, cols, groups = HEADER.unpack_from(data, offset)
    check(magic == b"IS" and lossless in (0, 1) and sensor == 0 and bits in (12, 14, 16),
          "Expected a compressed Bayer RAF")
    check((w, h, bits) == tuple(tags[k][0] for k in (0xf001, 0xf002, 0xf003))
          and (h, w) == struct.unpack_from(">HH", data, locations[0x100]),
          "LSRAW and RAF dimensions or bit depths disagree")
    check(step == STRIP and coded == cols*step and coded-step < w <= coded
          and w >= WIDTH and h >= HEIGHT and h == groups*6,
          "Invalid coded width, strip grid or six-row group count")
    header = HEADER.size + align16(4*cols)
    qstride = 0 if lossless else align16(groups)
    payload = offset+header+cols*qstride
    check(payload < offset+size, "Truncated LSRAW length or quantizer table")
    sizes = struct.unpack_from(f">{cols}I", data, offset+HEADER.size)
    check(all(sizes) and payload+sum(sizes) == offset+size, "Invalid LSRAW strip sizes")
    return dict(width=w, height=h, coded_width=coded, bit_depth=bits, mode=(bits-12)//2,
                lossless=bool(lossless), strip_offset=offset, strip_bytes=size,
                header_bytes=header, quantizer_bytes=cols*qstride, block_bytes=sum(sizes),
                block_sizes=list(sizes)), (locations, tags, cfa, payload, qstride)


def uhd_view(data, info, layout, first, keep_percent=100):
    """Use whole streams or a leading fraction of each, rounded up to 16 bytes."""
    locations, tags, cfa, payload, qstride = layout
    stop = first+COUNT
    check(1 <= keep_percent <= 100, "Invalid block retention percentage")
    check(first >= 0 and stop*STRIP <= info["width"], "Five complete strip columns required")
    off = info["strip_offset"]
    view = bytearray(data[:off+HEADER.size])
    struct.pack_into(">HHHHBH", view, off+5, HEIGHT, WIDTH, WIDTH, STRIP, COUNT, HEIGHT//6)
    original = info["block_sizes"][first:stop]
    lengths = [min(n, align16((n*keep_percent+99)//100)) for n in original]
    view.extend(struct.pack(f">{COUNT}I", *lengths))
    view.extend(bytes(align16(4*COUNT)-4*COUNT))
    if qstride:
        for i in range(first, stop):
            begin = off+info["header_bytes"]+qstride*i
            view.extend(data[begin:begin+HEIGHT//6])
            view.extend(bytes(align16(HEIGHT//6)-HEIGHT//6))
    begin = payload + sum(info["block_sizes"][:first])
    for n, kept in zip(original, lengths):
        view.extend(data[begin:begin+kept])
        begin += n
    struct.pack_into(">I", view, 0x68, len(view)-cfa)
    dims = {0x100: (HEIGHT, WIDTH), 0x110: (0, 0), 0x111: (HEIGHT, WIDTH),
            0x112: (WIDTH, HEIGHT), 0x113: (HEIGHT, WIDTH)}
    for tag, pos in locations.items():
        struct.pack_into(">HH", view, pos, *dims[tag])
    for tag, value in ((0xf001, WIDTH), (0xf002, HEIGHT), (0xf008, len(view)-off)):
        struct.pack_into("<I", view, tags[tag][1], value)
    rebuilt, _ = inspect(view)
    check(rebuilt["block_sizes"] == lengths and rebuilt["strip_offset"] == off,
          "Unexpected strip layout after rebuilding the in-memory view")
    return view


def compare_watch(path, info):
    """Compare saved telemetry fields without asserting capture identity."""
    obs = json.loads(path.read_text(encoding="utf-8"))
    # Some saved status replies wrap the decoded status as a text block.
    if isinstance(obs, dict) and isinstance(obs.get("response"), dict):
        reply = obs["response"]
        items = reply.get("content", [])
        check(not reply.get("isError") and len(items) == 1 and items[0].get("type") == "text",
              f"{path.name} does not contain one successful status reply")
        obs = json.loads(items[0]["text"])
    for key in ("result", "telemetry", "formats", "raw", "lsraw_watch"):
        if isinstance(obs, dict) and isinstance(obs.get(key), dict):
            obs = obs[key]
    check(isinstance(obs, dict) and obs.get("status") == "observed" and obs.get("last_success")
          and obs.get("version") == 1 and obs["sequence"] > 0 and obs["sequence"] % 2 == 0,
          f"{path.name} does not contain a stable successful LSRAW observation")
    check(0 < obs["last_bytes"] <= obs["capacity"], "Invalid observed LSRAW byte count")
    keys = ("sequence", "calls", "width", "height", "coded_width", "pitch_lanes", "mode",
            "lossless", "budget_even", "budget_odd", "last_bytes", "capacity",
            "last_us", "clock_valid", "timing_caveat")
    report = {key: obs[key] for key in keys if key in obs}
    fields = ("width", "height", "coded_width", "mode", "lossless")
    report["field_matches"] = {key: obs[key] == info[key] for key in fields}
    report["file"] = path.name
    report["watch_minus_strip_bytes"] = obs["last_bytes"]-info["strip_bytes"]
    report["watch_minus_block_bytes"] = obs["last_bytes"]-info["block_bytes"]
    report["matches_file_fields"] = (all(report["field_matches"].values())
                                     and report["watch_minus_strip_bytes"] == 0)
    return report


def replay(path, first=None, watch=None, keep_percent=100):
    with path.open("rb") as fp, mmap.mmap(fp.fileno(), 0, access=mmap.ACCESS_READ) as data:
        info, layout = inspect(data)
        if first is None:
            first = (info["width"]//STRIP-COUNT)//2
        view = uhd_view(data, info, layout, first, keep_percent)
        info.update(file=path.name, sha256=sha256(data).hexdigest(), file_bytes=len(data))
    x = first*STRIP
    with rawpy.imread(str(path)) as full:
        check(full.raw_image.shape == (info["height"], info["width"])
              and full.raw_image.dtype == np.uint16, "Unexpected LibRaw source mosaic")
        roi = full.raw_image[:HEIGHT, x:x+WIDTH].copy()
    with rawpy.imread(io.BytesIO(view)) as crop:
        image = crop.raw_image
        check(image.shape == roi.shape == (HEIGHT, WIDTH) and image.dtype == np.uint16,
              "Unexpected LibRaw crop mosaic")
        mismatch = int(np.count_nonzero(roi != image))
        check(mismatch == 0, f"{path.name} has {mismatch} mismatched Bayer samples")
        view_bytes = len(view) - info["strip_offset"]
        info.update(strip_start=first, strips=COUNT, shape=list(image.shape), samples=image.size,
                    keep_percent=keep_percent, verified_view_bytes=view_bytes,
                    view_payload_sha256=sha256(memoryview(view)[info["strip_offset"]:]).hexdigest(),
                    repeated_view_2997_MBps=view_bytes*(30000/1001)/1e6,
                    mismatches=mismatch, source_roi_hash=sha256(roi.tobytes()).hexdigest(),
                    test_view_hash=sha256(image.tobytes()).hexdigest())
    per_sample = info["strip_bytes"]/(info["width"]*info["height"])
    info["bits_per_sample"] = 8*per_sample
    info["estimated_uhd_frame_bytes"] = round(WIDTH*HEIGHT*per_sample)
    info["estimated_uhd2997_MBps"] = WIDTH*HEIGHT*per_sample*(30000/1001)/1e6
    if watch:
        info["watch"] = compare_watch(watch, info)
    return info


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("raf", nargs="+", type=Path)
    parser.add_argument("--strip-start", type=int, help="Zero-based first strip, default centered complete strips")
    parser.add_argument("--keep-percent", type=int, default=100, metavar="PCT",
                        help="Keep this percent of each compressed stream and check all UHD samples (1-100)")
    parser.add_argument("--watch", action="append", default=[], type=Path,
                        help="Saved hw_status or LSRAW watch JSON, repeat once per RAF in input order")
    parser.add_argument("--json", type=Path, help="Optional JSON report path")
    args = parser.parse_args()
    if not 1 <= args.keep_percent <= 100:
        parser.error("--keep-percent must be in 1..100")
    if args.watch and len(args.watch) != len(args.raf):
        parser.error("Supply exactly one --watch for each RAF or omit all watches")
    if args.json and (args.json.suffix.lower() == ".raf" or
                      (args.json.exists() and any(args.json.samefile(p) for p in args.raf+args.watch))):
        parser.error("Choose a report path distinct from every input")
    results = []
    for i, path in enumerate(args.raf):
        try:
            row = replay(path, args.strip_start, args.watch[i] if args.watch else None, args.keep_percent)
        except (OSError, ValueError, TypeError, KeyError, struct.error, rawpy.LibRawError) as exc:
            sys.exit(f"{path.name} failed LSRAW replay ({exc})")
        results.append(row)
        policy = "lossless" if row["lossless"] else "lossy"
        print(f"{path.name} {row['width']}x{row['height']} {policy} {row['bit_depth']}-bit, "
              f"{row['strip_bytes']} LSRAW bytes, {row['samples']} UHD samples, "
              f"{row['mismatches']} mismatches")
        print(f"  verified UHD view {row['verified_view_bytes']} bytes at {args.keep_percent}% retention")
        if args.watch:
            obs = row["watch"]
            print(f"  watch seq {obs['sequence']}, watch minus strip {obs['watch_minus_strip_bytes']:+d}, "
                  f"same fields and size {obs['matches_file_fields']}")
    if args.json:
        report = {
            "scope": ("First 2160 rows of five consecutive 768-column streams from the raw mosaic. "
                      "The in-memory view uses original compressed prefixes without re-encoding. "
                      "verified_view_bytes includes LSRAW tables and possible unused tails, excluding RAF metadata. "
                      "For lossy stills the reference is the original lossy decode."),
            "estimates": ("estimated_uhd fields scale the original LSRAW strip by sample count. "
                          "repeated_view_2997_MBps repeats the verified payload at 30000/1001 fps. "
                          "They exclude file overhead and are not encoder or media measurements."),
            "telemetry": ("Mode is inferred as 0/1/2 from 12/14/16-bit file depth. Watch matching "
                          "compares the supplied observation and cannot prove the same exposure."),
            "libraw": rawpy.libraw_version, "rawpy": rawpy.__version__,
            "samples": sum(r["samples"] for r in results),
            "mismatches": sum(r["mismatches"] for r in results),
            "results": results,
        }
        args.json.write_text(json.dumps(report, indent=2)+"\n", encoding="utf-8")


if __name__ == "__main__":
    main()
