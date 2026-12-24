#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline GFX100S UHD / DCI 29.97p HEVC validator for short custom profile clips.

Supply the complete MOV or its .header file with .chunk, .first and optionally
.co64, .f45, .f89 beside it. --out writes a new report only. Dependencies are
NumPy, FFmpeg with trace_headers, and FFprobe. No device or transport API.
"""
import argparse
from collections import Counter
from fractions import Fraction
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import numpy as np

PROFILE = dict(hlg=(9,18,9), log12=(1,2,1), log14=(9,2,9), log15=(2,2,2),
               aces=(2,2,2), param=(9,2,9),
               film=(1,6,6), stock=(1,6,6), route1=(1,6,6))
TARGET = Fraction(30000, 1001)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def run(cmd, data=None):
    proc = subprocess.run(cmd, input=data, capture_output=True, timeout=180)
    require(proc.returncode == 0, cmd[0] + " failed. " + proc.stderr.decode(errors="replace")[-900:])
    return proc


def sha(data):
    return hashlib.sha256(data).hexdigest()


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def boxes(data, pos, limit):
    """Return payload start and end. A reserved moov can extend beyond sparse bytes."""
    while pos+8 <= min(len(data), limit):
        size, kind = struct.unpack_from(">I4s", data, pos)
        prefix = 8
        if size == 1:
            size, = struct.unpack_from(">Q", data, pos+8)
            prefix = 16
        if size == 0:
            size = limit-pos
        require(prefix <= size <= limit-pos, f"Invalid {kind!r} extent at {pos}")
        yield kind, (pos+prefix, pos+size)
        pos += size


def child(data, parent, kind, skip=0):
    return next((bounds for name, bounds in boxes(data, parent[0]+skip, parent[1]) if name == kind), None)


def need(data, parent, kind, skip=0):
    item = child(data, parent, kind, skip)
    require(item is not None, f"Missing {kind!r}")
    return item


def metadata(data, total, sparse):
    root = (0, total or (1 << 40))
    require(data[4:8] == b"ftyp", "Expected an ISO/QuickTime movie")
    moov = need(data, root, b"moov")
    for entry, track in boxes(data, *moov):
        if entry != b"trak":
            continue
        media = need(data, track, b"mdia")
        hd = need(data, media, b"hdlr")[0]
        if data[hd+8:hd+12] == b"vide":
            break
    else:
        raise ValueError("No video track in supplied movie metadata")
    table = need(data, need(data, media, b"minf"), b"stbl")
    sd = need(data, table, b"stsd")
    require(u32(data, sd[0]+4) == 1, "Expected one video sample description")
    codec, entry = next(boxes(data, sd[0]+8, sd[1]))
    require(codec in (b"hvc1", b"hev1"), "Expected HEVC")
    wh = struct.unpack_from(">2H", data, entry[0]+24)
    tk = need(data, track, b"tkhd")
    require(struct.unpack_from(">2I", data, tk[1]-8) == tuple(x << 16 for x in wh),
            "Track and video entry dimensions differ")
    col = need(data, entry, b"colr", 78)
    subtype, *colors = struct.unpack_from(">4s3H", data, col[0])
    require(subtype in (b"nclc", b"nclx"), "Unexpected color box")
    hc = need(data, entry, b"hvcC", 78)
    hv = data[hc[0]:hc[1]]
    require(len(hv) >= 23 and hv[0] == 1 and hv[21] & 3 == 3, "Invalid HEVC configuration")
    md = need(data, media, b"mdhd")[0]
    if data[md] == 1:
        scale, ticks = struct.unpack_from(">IQ", data, md+20)
    else:
        scale, ticks = struct.unpack_from(">II", data, md+12)
    z, ze = need(data, table, b"stsz")
    fixed, count = struct.unpack_from(">2I", data, z+4)
    require(0 < count <= 3600 and not fixed and ze == z+12+count*4, "Invalid sample size table")
    sizes = struct.unpack_from(f">{count}I", data, z+12)
    require(min(sizes) > 0, "Zero-length video sample")
    ts, te = need(data, table, b"stts")
    require(te == ts+16 and struct.unpack_from(">2I", data, ts+4) == (1, count), "Variable or invalid stts")
    step = u32(data, ts+12)
    require(step and scale and count*step == ticks and Fraction(scale,step) == TARGET,
            "Unexpected media clock or sample duration")
    sc, se = need(data, table, b"stsc")
    nsc = u32(data, sc+4)
    require(0 < nsc <= count and se == sc+8+12*nsc, "Invalid chunk map")
    chunk_map = list(struct.iter_unpack(">3I", data[sc+8:se]))
    require(chunk_map[0][0] == 1 and all(a[0] < b[0] for a,b in zip(chunk_map, chunk_map[1:]))
            and all(size and sid == 1 for _,size,sid in chunk_map), "Invalid sample-to-chunk map")
    if sparse:
        require(data[ze+4:ze+8] == b"free", "Unknown sparse camera layout")
        table_offset = ze + u32(data, ze)
        prefix = sparse["chunk"]
        raw = sparse.get("co64", prefix)
        require(raw.startswith(prefix[:min(len(raw),len(prefix))]) and len(prefix) == 32 and
                raw[4:8] == b"co64" and table_offset+u32(raw,0) <= table[1], "Invalid co64 prefix")
        n_chunks = u32(raw, 12)
        require(u32(raw,0) == 16+8*n_chunks, "Incorrect co64 extent")
        available = min((len(raw)-16)//8,n_chunks)
        require(available == n_chunks or "co64" not in sparse, "Truncated complete co64")
        starts = struct.unpack_from(f">{available}Q", raw, 16)
    else:
        idx = child(data, table, b"co64")
        fmt, width = ("Q",8) if idx else ("I",4)
        start, last = idx or need(data, table, b"stco")
        table_offset = start-8
        n_chunks = u32(data, start+4)
        require(0 < n_chunks <= count and start+8+width*n_chunks == last, "Invalid offsets table")
        starts = struct.unpack_from(f">{n_chunks}{fmt}", data, start+8)
    require(1 <= len(starts) <= n_chunks <= count and chunk_map[-1][0] <= n_chunks,
            "Invalid chunk count")
    chunk_map.append((n_chunks+1,0,0))
    per_chunk = [a[1] for a,b in zip(chunk_map, chunk_map[1:]) for _ in range(b[0]-a[0])]
    require(sum(per_chunk) == count, "Chunk and sample counts differ")
    offsets = []
    end = moov[1] if sparse else 0
    for start, n in zip(starts, per_chunk):
        require(start >= end, "Overlapping video chunks")
        end = start
        for size in sizes[len(offsets):len(offsets)+n]:
            offsets.append(end)
            end += size
    if total:
        require(end <= total, "Video samples exceed file size")
    if not sparse:
        payloads = [span for kind,span in boxes(data,*root) if kind == b"mdat"]
        require(all(any(lo <= off and off+size <= hi for lo,hi in payloads)
                    for off,size in zip(offsets,sizes)), "Video sample outside mdat")
    meta = dict(codec=codec.decode(), width=wh[0], height=wh[1], frames=count, clock=scale,
                delta=step, fps=str(TARGET), seconds=round(ticks/scale,6), video_bytes=sum(sizes),
                video_mbps=round(sum(sizes)*8*scale/ticks/1e6,4), chunks=n_chunks,
                checked_chunks=len(starts), indexed_positions=len(offsets),
                colr_type=subtype.decode(), colr=colors, hvcc_level_idc=hv[12])
    return meta, hv, offsets, sizes, table_offset


def annexb(hv, packet):
    out = bytearray()
    pos = 23
    for _ in range(hv[22]):
        n, = struct.unpack_from(">H", hv, pos+1)
        pos += 3
        for _ in range(n):
            size, = struct.unpack_from(">H", hv, pos)
            pos += 2
            require(2 <= size <= len(hv)-pos, "Short hvcC parameter set")
            out += b"\0\0\0\1" + hv[pos:pos+size]
            pos += size
    require(pos == len(hv), "Unexpected hvcC bytes")
    pos = 0
    while pos < len(packet):
        size = u32(packet, pos)
        pos += 4
        require(2 <= size <= len(packet)-pos, "Short HEVC NAL payload")
        out += b"\0\0\0\1" + packet[pos:pos+size]
        pos += size
    return out


def parse_sps(text):
    def field(name):
        values = set(int(s) for s in re.findall(r"\b"+name+r"\s+[01]+\s+= (\d+)", text))
        require(len(values) == 1, f"Missing or inconsistent HEVC field {name}")
        return values.pop()
    present = field("colour_description_present_flag")
    require(present in (0, 1), "Invalid HEVC colour description flag")
    names = ("colour_primaries","transfer_characteristics","matrix_coefficients")
    tags = [field(k) for k in names] if present else None
    return dict(vui=tags, colour_description_present=bool(present),
                width=field("pic_width_in_luma_samples"), height=field("pic_height_in_luma_samples"),
                luma_depth=8+field("bit_depth_luma_minus8"), chroma_depth=8+field("bit_depth_chroma_minus8"),
                full_range=field("video_full_range_flag"))


def headers(stream):
    trace = run(["ffmpeg","-nostdin","-hide_banner","-loglevel","info","-f","hevc","-i","pipe:0",
                 "-map","0:v:0","-c:v","copy","-bsf:v","trace_headers","-f","null","-"],stream)
    return parse_sps(trace.stderr.decode(errors="replace"))


def color_checks(colr, sps, profile):
    # OpenLog-15 and ACEScct can omit the colour description entirely.
    # Preserve that absence in the evidence, even when the MOV says 2/2/2.
    expected = PROFILE[profile]
    checks = dict(expected_container_tags=tuple(colr) == expected)
    if sps["colour_description_present"]:
        checks["colr_agrees_with_hevc"] = list(colr) == sps["vui"]
        checks["expected_hevc_tags"] = tuple(sps["vui"]) == expected
    else:
        checks["permitted_omission"] = expected == (2, 2, 2)
    return checks


def row_runs(mask):
    breaks = np.flatnonzero(np.diff(np.r_[0,mask,0])).reshape(-1,2)
    return dict(longest=int((breaks[:,1]-breaks[:,0]).max(initial=0)),
                intervals=[list(map(int,(a,b))) for a,b in breaks if b-a>=16])


def frame_stats(b, w, h):
    require(len(b) == w*h*3, "Short decoded 10-bit 4:2:0 frame")
    plane = np.frombuffer(b, "<u2")
    y = plane[:w*h].reshape(h,w)
    cb,cr = plane[w*h:].reshape(2,h//2,w//2)
    flat = row_runs(y.std(axis=1) < 3)
    diff = np.diff(y.astype(np.int16),axis=0)
    changed = np.count_nonzero(diff, axis=1)
    repeated = row_runs(changed == 0)
    similar = row_runs(diff.std(axis=1) < 1)
    similar["changed_pixels_min_max"] = [[int(changed[a:b].min()),int(changed[a:b].max())]
                                         for a,b in similar["intervals"]]
    def edge(top):
        return [round(float((a[:n] if top else a[-n:]).mean()),2)
                for a,n in ((y,64),(cb,32),(cr,32))]
    return dict(yuv_sha256=sha(b), flat_luma=flat, exact_repeated_rows=repeated, low_difference_rows=similar,
                top_64_yuv=edge(True),
                bottom_64_yuv=edge(False), luma_mean=round(float(y.mean()),2),
                luma_sd=round(float(y.std()),2), inspect_bands=max(flat["longest"],repeated["longest"])>=16)


def luma_summary(hist):
    """Summarize decoded 10-bit luma codes without assuming a signal range or a curve."""
    require(hist.shape == (1024,) and np.all(hist >= 0), "Invalid 10-bit luma histogram")
    cumulative = hist.cumsum(dtype=np.int64)
    count = int(cumulative[-1])
    require(count > 0, "Empty luma histogram")
    occupied = np.flatnonzero(hist)
    def percentile(p):
        return int(cumulative.searchsorted((count * p + 99) // 100))
    return dict(samples=count, minimum=int(occupied[0]), maximum=int(occupied[-1]),
                mean=round(float(hist @ np.arange(1024, dtype=np.int64)) / count, 4),
                p50=percentile(50), p95=percentile(95), p99=percentile(99),
                codes_921_to_1023=int(hist[921:].sum()), code_1023=int(hist[-1]))


def scan_rows(path, meta):
    """Read one luma plane at a time, without storing an uncompressed clip."""
    w, h, count = meta["width"], meta["height"], meta["frames"]
    require(0 < count <= 300, "Full row scan supports short test recordings up to 300 frames")
    args = ["ffmpeg", "-v", "error", "-nostdin", "-xerror", "-err_detect", "explode",
            "-threads", "3", "-protocol_whitelist", "file", "-f", "mov", "-i", str(path),
            "-map", "0:v:0", "-vf", "extractplanes=y", "-fps_mode", "passthrough",
            "-pix_fmt", "gray10le", "-f", "rawvideo", "-"]
    longest_flat = longest_repeat = 0
    histogram = np.zeros(1024, dtype=np.int64)
    flagged = []
    with tempfile.TemporaryFile() as log, subprocess.Popen(args, stdout=subprocess.PIPE, stderr=log) as proc:
        try:
            for i in range(count):
                data = proc.stdout.read(w*h*2)
                require(len(data) == w*h*2, f"Short luma decode at frame {i}")
                y = np.frombuffer(data, "<u2").reshape(h, w)
                counts = np.bincount(y.ravel(), minlength=1024)
                require(len(counts) == 1024, f"Luma outside 10-bit range at frame {i}")
                histogram += counts
                flat = row_runs(np.std(y, axis=1, dtype=np.float32) < 3)
                repeat = row_runs(np.all(y[1:] == y[:-1], axis=1))
                longest_flat = max(longest_flat, flat["longest"])
                longest_repeat = max(longest_repeat, repeat["longest"])
                if max(flat["longest"], repeat["longest"]) >= 16:
                    flagged.append(dict(frame=i, flat=flat, duplicates=repeat))
            require(not proc.stdout.read(1), "Excess frames in luma decode")
            status = proc.wait(timeout=30)
            log.seek(0)
            require(status == 0, log.read(1024).decode(errors="replace"))
        finally:
            if proc.poll() is None:
                proc.kill()
    return dict(frames=count, longest_flat=longest_flat, longest_duplicate=longest_repeat,
                luma=luma_summary(histogram), review=flagged)


def probe(path, meta, offsets, sizes):
    args = ["ffprobe","-v","error","-protocol_whitelist","file","-f","mov","-select_streams","v:0",
            "-show_packets","-show_entries","packet=pts,dts,duration,size,pos,flags:"
            "stream=codec_name,codec_tag_string,width,height,pix_fmt,time_base,nb_frames,avg_frame_rate",
            "-of","json",str(path)]
    ff = json.loads(run(args).stdout)
    video, = ff["streams"]
    require(video["codec_name"]=="hevc" and video["pix_fmt"]=="yuv420p10le" and
            (video["width"],video["height"])==(meta["width"],meta["height"]), "Unexpected video stream")
    require(Fraction(video["time_base"]) == Fraction(1,meta["clock"])
            and Fraction(video["avg_frame_rate"]) == TARGET, "Unexpected track rate")
    packets = ff["packets"]
    require(len(packets)==meta["frames"]==int(video["nb_frames"]), "Unexpected packet count")
    for n,p in enumerate(packets):
        require((int(p["pos"]),int(p["size"]),int(p["duration"])) == (offsets[n],sizes[n],meta["delta"]),
                f"Packet {n} differs from the MOV index")
    dts = [int(p["dts"]) for p in packets]
    pts = [int(p["pts"]) for p in packets]
    require(all(y-x == meta["delta"] for seq in (dts,sorted(pts)) for x,y in zip(seq,seq[1:])),
            "Discontinuous DTS or presentation timeline")
    return dict(count=len(packets), dts_start=dts[0], pts_start=min(pts),
                reordering=pts!=sorted(pts), key_packets=sum("K" in p["flags"] for p in packets),
                index_matches=True, continuous_presentation=True, continuous_dts=True)


def decode_movie(path, meta):
    n,w,h = meta["frames"],meta["width"],meta["height"]
    chosen = sorted({0,n//2,n-1})
    filt = "showinfo,select='"+"+".join(f"eq(n,{i})" for i in chosen)+"'"
    res = run(["ffmpeg","-hide_banner","-nostdin","-loglevel","info","-xerror","-err_detect","explode",
               "-threads","4","-protocol_whitelist","file","-f","mov","-i",str(path),"-map","0:v:0",
               "-vf",filt,"-fps_mode","passthrough","-pix_fmt","yuv420p10le","-f","rawvideo","-"])
    report = res.stderr.decode(errors="replace")
    frames = re.findall(r"n:\s*(\d+) pts:\s*(-?\d+) .*?fmt:(\S+).*? s:(\d+)x(\d+) .*?iskey:(\d+) type:(\w+) checksum:([0-9A-F]+)", report)
    require(len(frames) == n, f"Decoded {len(frames)} frames, expected {n}")
    require(len(res.stdout)==len(chosen)*w*h*3, "Wrong selected output count")
    for i,(index,pts,fmt,width,height,*_) in enumerate(frames):
        require(int(index)==i and (fmt,int(width),int(height))==("yuv420p10le",w,h),
                "Changed frame size or format")
        require(int(pts) == int(frames[0][1])+i*meta["delta"], f"Presentation discontinuity at {i}")
    types = Counter(f[6] for f in frames)
    checks = [f[7] for f in frames]
    require(sum(types.values())==n and not set(types)-{"I","P","B"}, "Unexpected frame types")
    frame_size = w*h*3
    samples = {str(i):frame_stats(memoryview(res.stdout)[j*frame_size:(j+1)*frame_size], w,h)
               for j,i in enumerate(chosen)}
    return dict(count=n, frame_types=dict(types), coding="All-Intra" if types["I"]==n else "Long GOP",
                keyframes=[i for i,f in enumerate(frames) if f[5]=="1"],
                adjacent_equal_checksums=[i for i in range(1,n) if checks[i]==checks[i-1]],
                observed_checksums=len(set(checks)), decoded_pts_continuous=True,
                sampled_frames=samples)


def decode_sparse(hv, blobs, meta, offsets, sizes, receipt):
    samples = {}
    for suffix,b in blobs.items():
        if suffix!="first" and not re.fullmatch(r"f\d+",suffix):
            continue
        i = 0 if suffix=="first" else int(suffix[1:])
        require(i < len(offsets) and len(b)==sizes[i], "Wrong or unverifiable sparse sample size")
        if receipt:
            require(receipt[suffix] == offsets[i], "Wrong saved frame offset")
        raw = run(["ffmpeg","-v","error","-nostdin","-xerror","-err_detect","explode","-threads","2",
                   "-f","hevc","-i","pipe:0","-frames:v","1","-pix_fmt","yuv420p10le","-f","rawvideo","-"],
                  annexb(hv,b)).stdout
        samples[str(i)] = frame_stats(raw,meta["width"],meta["height"])
    return dict(count=len(samples), sampled_frames=samples, coding="unverified from isolated samples")


def audio_summary(path, seconds):
    ff = json.loads(run(["ffprobe","-v","error","-protocol_whitelist","file","-f","mov","-select_streams","a:0",
                         "-show_entries","stream=codec_name,sample_rate,channels,duration_ts,time_base",
                         "-of","json",str(path)]).stdout)["streams"]
    if not ff:
        return dict(present=False)
    a = ff[0]
    rate = int(a["sample_rate"])
    channels = int(a["channels"])
    require(1 <= channels <= 8 and 8000 <= rate <= 192000, "Unexpected audio format")
    pcm = run(["ffmpeg","-hide_banner","-nostdin","-v","error","-xerror","-err_detect","explode",
               "-protocol_whitelist","file","-f","mov","-i",str(path),"-map","0:a:0","-f","s16le","-"]).stdout
    samples, incomplete = divmod(len(pcm), channels*2)
    require(not incomplete and samples, "Invalid decoded audio length")
    return dict(present=True,codec=a["codec_name"],channels=channels,sample_rate=rate,
                decoded_samples_per_channel=samples,seconds=round(samples/rate,6),
                duration_difference_ms=round(1000*(samples/rate-seconds),3))


def route1_observation(movie, previous):
    """Check the two independent readers for the route V1 used to skip."""
    snap, watch = movie["source_snapshot"], movie["raw_watch"]
    off = watch["buckets"]["off"]
    require(snap["status"] == watch["status"] == "observed" and watch["version"] == 3,
            "Missing active V3 movie observations")
    require(snap["bucket"] == "off" and off["menu_pair_valid"] and
            snap["menu_pair"] == off["menu_pair"] == [1, 0], "Output route differs")
    samples, unmatched = off["samples"], off["unmatched"]
    require(0 <= unmatched - previous[1] < samples - previous[0],
            "No advancing V3 movie observations with a matching notice")
    return samples, unmatched


def encoder_readback(directory, manifest, video, target):
    """Check two live 4K rate-control records against the menu and saved MOV."""
    records = manifest.get("receipts", [])
    if "requested_mbps" not in manifest and not any(
            r["name"].endswith("_rate_control") for r in records):
        return None  # Older recordings have no encoder readback.
    rates = {500: (32, 70000000), 600: (33, 75000000), 720: (34, 90000000),
             50: (35, 6250000), 75: (36, 9375000)}
    mbps = manifest.get("requested_mbps")
    require(type(mbps) is int and mbps in rates and target in (None, mbps),
            "Nominal bitrate differs from the capture")
    require(video["width"] == manifest.get("requested_width") and video["hvcc_level_idc"] == 183,
            "Recorded width or HEVC level differs from requested 4K mode")
    code, expected_peak = rates[mbps]

    def read(name, address, length):
        matches = [r for r in records if r["name"] == name]
        require(len(matches) == 1, f"Missing or duplicate {name} receipt")
        r = matches[0]
        require(r["file"] == name + ".bin" and int(r["address"], 0) == address and
                r["length"] == length, f"Wrong {name} location")
        data = (directory / r["file"]).read_bytes()
        require(len(data) == length and sha(data) == r["sha256"], f"Invalid {name} digest")
        return data

    values = []
    for label in ("rec1", "rec2"):
        mode = read(label+"_br", 0x89e100, 4)[0]
        q16, kind, bps, _, peak = struct.unpack("<5I", read(label+"_rate_control", 0x2a4482c, 20))
        require(mode == code and q16 == 0x1df851 and bps == mbps*1000000,
                "Encoder target, frame rate or menu code differs")
        require(kind in (1, 3) and peak == (expected_peak if kind == 3 else 0),
                "Unexpected encoder rate control or peak")
        values.append(dict(menu_code=mode, rate_q16=q16, target_bps=bps, control=kind, peak_bits=peak))
    require(values[0] == values[1], "Encoder control changed between reads")
    return dict(reads=len(values), **values[0])


def recorded_context(directory, movie, profile, total, data, co, offsets, extracts=None,
                     *, video=None, target=None):
    """Cross-check the full file or extracts against the separate recording receipts."""
    m = json.loads((directory/"manifest.json").read_bytes())
    clip = m["clip"]
    require(m["complete"] and clip["stable"] and (clip["name"],clip["bytes"]) == (movie,total),
            "Wrong or incomplete recording manifest")
    matched = []
    expected = {"header":0, "chunk":co, "co64":co, "first":offsets[0]}
    for record in clip["parts"]:
        f = record["file"]
        suffix = f.split(".")[-1]
        if re.fullmatch(r"f[0-9]+", suffix):
            i = int(suffix[1:])
            require(i < len(offsets), "Sample offset is missing from the MOV index")
            expected[suffix] = offsets[i]
        require(f==movie+"."+suffix and suffix in expected and record["offset"]==expected[suffix],
                "Incorrect extract offset")
        original = (directory/f).read_bytes()
        require((len(original),sha(original))==(record["length"],record["sha256"]), "Extract digest differs")
        if data is not None:
            off = record["offset"]
            require(original == data[off:off+len(original)], "Movie differs from original extract")
        else:
            require(extracts is not None and extracts.get(suffix)==original,
                    f"Supplied {suffix} differs from the recording evidence")
        matched.append(suffix)
    require({"header","chunk","first"} <= set(matched), "Missing movie receipt")
    if data is None:
        require(set(matched)==set(extracts), "Unverified additional sample in sparse input")
    menu, lut = {"hlg":(4,10),"log12":(5,13),"log14":(2,11),"log15":(3,12),
                 "aces":(1,9),"param":(6,14),"route1":(0,0)}[profile]
    require(m["profile"] == menu, "Capture profile differs")
    if profile == "route1":
        require(m.get("restored") and m.get("unchanged_route") == [1, 0],
                "Missing routing or restoration evidence")
    previous = (0, 0)
    records = []
    def info(name):
        return json.loads((directory.parent/(directory.name+"-"+name+".json")).read_bytes())
    for label in ("rec1_live","rec2_live"):
        r = info(label)
        require(not r["crash"]["crashed"] and not r["guard"]["reject_total"], "Capture diagnostics failed")
        state = r["telemetry"]
        color, movie_meta = state["hwlut_stats"], state["formats"]["movie"]
        snap = movie_meta.get("source_snapshot",{})
        require(color["last_mode"]==lut and color["last_lut_idx"]==(4 if menu else 0),
                "LUT telemetry differs from profile")
        records.append(dict(label=label,lut_mode=color["last_mode"],lut_slot=color["last_lut_idx"],
                            route_hits=color["route_hits"],cap_overrides=movie_meta["cap_overrides"],
                            request=movie_meta["sensor_request"],snapshot=snap.get("status"),
                            bucket=snap.get("bucket"),menu_pair=snap.get("menu_pair"),
                            sampled_slots=snap.get("sample",{}).get("seen_slots")))
        if profile == "route1":
            previous = route1_observation(movie_meta, previous)
            records[-1].update(cumulative_off_samples=previous[0], cumulative_unmatched=previous[1])
    if "series" in m:
        series = m["series"]
        require(isinstance(series, str) and re.fullmatch(r"[0-9]+-[0-9]+-profiles[0-9]*", series)
                and directory.name == series+"-"+profile, "Incorrect series folder")
        summary = json.loads((directory.parent/series/"manifest.json").read_bytes())
        require(summary.get("restored") and any(r["folder"] == directory.name and r["clip"] == movie
                for r in summary["results"]), "Series has no confirmed restoration or take")
        end = json.loads((directory.parent/(series+"-final-settings.json")).read_bytes())
    else:
        end = info("final-settings")
    require(all(end[k]==0 for k in ("log","rate","gate","record","cube")), "Overrides remain active")
    report = dict(menu=menu, matched_receipts=matched, active=records,
                  final_settings={key:end[key] for key in ("log","rate","gate","record","cube")})
    if video is not None:
        readback = encoder_readback(directory, m, video, target)
        if readback is not None:
            report["encoder"] = readback
    return report


def inspect(path, profile, width, total=None, target=None, evidence=None, all_rows=False):
    require(profile != "route1" or evidence is not None,
            "Route 1 requires --evidence because the MOV tags do not identify the route")
    path = path.resolve(strict=True)
    sparse = path.suffix == ".header"
    require(not (sparse and all_rows), "Full row scan requires a complete movie")
    blobs = {}
    receipt = {}
    source = dict(name=path.name)
    if sparse:
        stem = path.with_suffix("")
        source["name"] = stem.name
        for p in sorted(path.parent.glob(stem.name+".*")):
            suffix = p.suffix[1:]
            if re.fullmatch(r"(header|chunk|co64|first|f\d+)",suffix):
                blobs[suffix] = p.read_bytes()
        data = blobs["header"]
        manifest = path.parent/"manifest.json"
        if manifest.is_file():
            clip = json.loads(manifest.read_bytes())["clip"]
            require(clip["stable"] and clip["name"]==stem.name and (total is None or total==clip["bytes"]),
                    "Wrong or incomplete clip manifest")
            total = clip["bytes"]
            for part in clip["parts"]:
                suffix = part["file"].split(".")[-1]
                blob = blobs[suffix]
                require(part["file"] == stem.name+"."+suffix and len(blob)==part["length"] and
                        sha(blob)==part["sha256"], "Saved part differs from receipt")
                receipt[suffix] = part["offset"]
            require(set(blobs)==set(receipt), "Missing receipts for one or more extracts")
        source.update(kind="sparse camera extracts", part_hashes={k:sha(b) for k,b in blobs.items()},
                      verified_manifest=bool(receipt))
    else:
        require(total is None or total==path.stat().st_size, "Transfer byte count differs")
        total = path.stat().st_size
        require(0 < total <= 512*1024*1024, "Expected a short clip of at most 512 MiB")
        data = path.read_bytes()
        source.update(kind="complete movie",sha256=sha(data))
    source["bytes"] = total
    meta,hv,offsets,sizes,co = metadata(data,total,blobs)
    require((meta["width"],meta["height"])==(width,2160), "Unexpected video dimensions")
    if receipt:
        require(receipt["header"]==0 and receipt["chunk"]==co and receipt.get("co64",co)==co,
                "Wrong co64 location")
    first = blobs["first"] if sparse else data[offsets[0]:offsets[0]+sizes[0]]
    require(len(first)==sizes[0], "Missing first packet bytes")
    sps = headers(annexb(hv,first))
    require((sps["width"],sps["height"])==(width,2160) and sps["luma_depth"]==sps["chroma_depth"]==10,
            "Unexpected HEVC dimensions or precision")
    checks = color_checks(meta["colr"], sps, profile)
    if target:
        meta.update(nominal_mbps=target, ratio_to_nominal=round(meta["video_mbps"]/target,4))
    out = dict(source=source, expected_profile=profile, expected_tags=PROFILE[profile], video=meta,
               first_sample_hevc=sps, checks=checks)
    if sparse:
        decoded = decode_sparse(hv,blobs,meta,offsets,sizes,receipt)
        out["scope"] = "Only the retrieved video samples were decoded. Playback continuity is unverified."
    else:
        out["packets"] = probe(path,meta,offsets,sizes)
        decoded = decode_movie(path,meta)
        out["audio"] = audio_summary(path,meta["seconds"])
        out["scope"] = "All video samples decoded. Row tests cover the first, middle and last frame."
    out["decoded"] = decoded
    if evidence:
        out["capture"] = recorded_context(evidence, source["name"], profile, total,
                                          None if sparse else data, co, offsets, blobs,
                                          video=meta, target=target)
    checks["no_suspect_row_runs"] = not any(p["inspect_bands"] for p in decoded["sampled_frames"].values())
    if all_rows:
        out["full_row_scan"] = scan_rows(path, meta)
        checks["no_suspect_row_runs"] &= not out["full_row_scan"]["review"]
        out["scope"] = "Decoded all frames and checked every luma row for flat or repeated bands."
    out["row_method"] = ("Flag 16 consecutive luma rows with standard deviation below 3 codes, or 16 exact "
                         "adjacent repeats. Separately report adjacent differences with standard deviation "
                         "below 1 code and the number of pixels changed. All values are 10-bit.")
    out["review"] = [k for k,v in checks.items() if not v]
    out["limits"] = ("Signaling cannot establish the applied tone curve, sensor precision or dynamic range. "
                     "Container cadence cannot establish independent exposures. Flat surfaces can trigger row warnings.")
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("source",type=Path)
    p.add_argument("--profile",choices=PROFILE,required=True)
    p.add_argument("--width",type=int,choices=(3840,4096),default=3840)
    p.add_argument("--bytes",type=int)
    p.add_argument("--target", type=float, help="Nominal Mb/s. Check against live controls when recorded.")
    p.add_argument("--evidence",type=Path,help="Directory of the original completed HIL recording and manifest.")
    p.add_argument("--out",type=Path)
    p.add_argument("--all-rows", action="store_true", help="Check every luma row on a complete movie")
    args = p.parse_args()
    try:
        report = inspect(args.source,args.profile,args.width,args.bytes,args.target,args.evidence,args.all_rows)
        text = json.dumps(report,indent=2)+"\n"
        if args.out:
            with args.out.open("x") as f:
                f.write(text)
        print(text,end="")
        return 2 if report["review"] else 0
    except (OSError, ValueError, KeyError, struct.error, StopIteration, subprocess.TimeoutExpired) as exc:
        print("Validation failed. "+str(exc), file=sys.stderr)
        return 1


if __name__=="__main__":
    sys.exit(main())
