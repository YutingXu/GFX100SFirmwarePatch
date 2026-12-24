"""Check saved GFX100S 2.13 29.97p All-Intra MOV controls without camera access.

Run with a directory containing the capture manifests and card-read replies.
This checks a specific MOV layout against the extracted sample tables and
decodes only the frames actually retrieved. Requires ffmpeg, ffprobe and numpy.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess

import numpy as np


def check(condition, message):
    if not condition:
        raise ValueError(message)


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def config(record):
    """Convert the HEVC parameter arrays from hvcC to Annex B."""
    check(record[0] == 1 and record[21] & 3 == 3, "invalid hvcC")
    pos = 23
    result = bytearray()
    for _ in range(record[22]):
        count = struct.unpack_from(">H", record, pos + 1)[0]
        pos += 3
        for _ in range(count):
            size = struct.unpack_from(">H", record, pos)[0]
            pos += 2
            check(size >= 2 and pos + size <= len(record), "truncated parameter set")
            result += b"\0\0\0\1" + record[pos:pos + size]
            pos += size
    check(pos == len(record), "trailing hvcC data")
    return result


def longest_run(mask):
    boundaries = np.flatnonzero(np.diff(np.r_[0, mask, 0]))
    return int((boundaries[1::2] - boundaries[::2]).max(initial=0))


def row_check(y):
    flat = longest_run(y.std(axis=1) < 3)
    repeated = longest_run(np.diff(y.astype(np.int16), axis=0).std(axis=1) < 1)
    check(max(flat, repeated) < 16, "suspect flat or repeated rows, inspect the scene")
    return flat, repeated


def decode(parameters, packet, width, height):
    stream = bytearray(parameters)
    cursor = 0
    while cursor < len(packet):
        size = u32(packet, cursor)
        cursor += 4
        check(2 <= size <= len(packet) - cursor, "invalid HEVC packet")
        stream += b"\0\0\0\1" + packet[cursor:cursor + size]
        cursor += size

    def run(*cmd):
        return subprocess.run(cmd, input=stream, stdout=subprocess.PIPE, check=True).stdout

    info = json.loads(run("ffprobe", "-v", "error", "-f", "hevc", "-show_streams",
                          "-of", "json", "pipe:0"))["streams"][0]
    check((info["width"], info["height"], info["pix_fmt"]) == (width, height, "yuv420p10le"),
          "coded image differs from hvc1")
    check((info["color_primaries"], info["color_transfer"], info["color_space"]) ==
          ("bt709", "smpte170m", "smpte170m"), "unexpected HEVC color metadata")
    frame = run("ffmpeg", "-v", "error", "-xerror", "-f", "hevc", "-i", "pipe:0",
                "-frames:v", "1", "-pix_fmt", "yuv420p10le", "-f", "rawvideo", "-")
    check(len(frame) == width * height * 3, "truncated frame")
    y = np.frombuffer(frame, "<u2", width * height).reshape(height, width)
    flat, repeated = row_check(y)
    return dict(sha256=hashlib.sha256(frame).hexdigest(), max_flat=flat, max_repeated=repeated)


def inspect(clip, parts):
    """Check track fields and index continuity in the camera's reserved moov."""
    start, header = parts["header"]
    check(start == 0 and len(header) == 16384, "unexpected header span")
    check(header[4:8] == b"ftyp" and header[u32(header, 0) + 4:][:4] == b"moov",
          "unexpected QuickTime layout")
    width, height = struct.unpack_from(">HH", header, header.index(b"hvc1") + 28)
    check((width, height) in ((3840, 2160), (4096, 2160)), "unexpected stock dimensions")
    tk = header.index(b"tkhd")
    check(struct.unpack_from(">II", header, tk + 80) == (width << 16, height << 16),
          "track dimensions differ from hvc1")
    check(struct.unpack_from(">3H", header, header.index(b"colrnclc") + 8) == (1, 6, 6),
          "unexpected SDR color tags")
    hc = header.index(b"hvcC")
    parameters = config(header[hc + 4:hc - 4 + u32(header, hc - 4)])
    sz = header.index(b"stsz")
    count = u32(header, sz + 12)
    check(0 < count <= 300 and not u32(header, sz + 8) and
          u32(header, sz - 4) == 20 + 4 * count, "invalid video size table")
    sizes = struct.unpack_from(f">{count}I", header, sz + 16)
    check(min(sizes) > 0, "zero-length video sample")
    for tag in (b"mvhd", b"mdhd"):
        check(struct.unpack_from(">II", header, header.index(tag) + 16) == (30000, count * 1001),
              "inconsistent movie and video clocks")
    check(struct.unpack_from(">3I", header, header.index(b"stts") + 8) == (1, count, 1001),
          "unexpected video time-to-sample table")
    check(struct.unpack_from(">4I", header, header.index(b"stsc") + 8) == (1, 1, 30, 1),
          "unexpected video sample-to-chunk table")
    free = sz - 4 + u32(header, sz - 4)
    offset, block = parts.get("co64", parts["chunk"])
    moov_end = u32(header, 0) + u32(header, u32(header, 0))
    check(header[free + 4:free + 8] == b"free" and free + u32(header, free) == offset and
          offset + u32(block, 0) <= moov_end and
          block[4:8] == b"co64" and parts["chunk"] == (offset, block[:32]),
          "wrong chunk table")
    chunks = u32(block, 12)
    check(count == chunks * 30 and u32(block, 0) == 16 + 8 * chunks <= len(block),
          "sample count disagrees with chunk index")
    starts = struct.unpack_from(f">{chunks}Q", block, 16)
    end = moov_end
    offsets = []
    for i, start in enumerate(starts):
        check(end <= start, "overlapping chunks")
        end = start
        for size in sizes[i * 30:(i + 1) * 30]:
            offsets.append(end)
            end += size
    check(end <= clip["bytes"], "video exceeds file length")
    frames = {}
    for suffix, (off, packet) in parts.items():
        if suffix == "first":
            index = 0
        elif re.fullmatch(r"f\d+", suffix):
            index = int(suffix[1:])
        else:
            continue
        check(0 <= index < count and (off, len(packet)) == (offsets[index], sizes[index]),
              "wrong sample offset or size")
        frames[index] = decode(parameters, packet, width, height)
    check(0 in frames, "no sample at the start of the clip")
    return dict(file=clip["name"], bytes=clip["bytes"], width=width, height=height,
                fps="30000/1001", chunks=chunks, indexed=count,
                payload_mbps=round(sum(sizes) * 8 * 30000 / (count * 1001 * 1e6), 3),
                decoded=frames)


def read_parts(root):
    clips, files = {}, {}
    for path in sorted(root.glob("*/manifest.json")):
        data = json.loads(path.read_text())
        if "clip" not in data:
            continue
        check(data["complete"] and data["clip"]["stable"], "incomplete recording")
        clip = data["clip"]
        name = clip["name"]
        check(name not in clips and re.fullmatch(r"DSCF\d{4}\.MOV", name), "duplicate clip")
        clips[name] = clip
        for extra, parts in ((False, clip["parts"]), (True, data.get("additional", []))):
            for p in parts:
                f = p["file"]
                match = re.fullmatch(r"(DSCF\d{4}\.MOV)\.(header|chunk|co64|first|f\d+)", f)
                check(match is not None, "invalid capture filename")
                movie, suffix = match.groups()
                check(extra or movie == name, "unexpected source movie")
                label = "-sample-" + f if extra else "-sample." + suffix
                receipt = root / (path.parent.name + label + "-reply.json")
                record = json.loads(receipt.read_text())
                check(record["name"] == "hw_card_read" and not record["response"]["isError"],
                      "card read failed")
                r = json.loads(record["response"]["content"][0]["text"])
                blob = (path.parent / f).read_bytes()
                check(r["path"] == "A:\\DCIM\\103_FUJI\\" + movie and r["slot"] == 1 and
                      r["status"] == "card_read_ok" and Path(r["out_file"]).name == f and
                      r["offset"] == p["offset"] and len(blob) == r["bytes_read"] == p["length"]
                      and hashlib.sha256(blob).hexdigest() == p["sha256"] == r["sha256"],
                      "card read receipt mismatch")
                dest = files.setdefault(movie, {})
                check(suffix not in dest, "duplicate part")
                dest[suffix] = (p["offset"], blob)
    check(clips and clips.keys() == files.keys(), "missing clips")
    return clips, files


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    clips, files = read_parts(args.folder)
    print(json.dumps([inspect(clips[k], files[k]) for k in sorted(clips)], indent=2))
