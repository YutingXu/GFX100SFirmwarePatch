#!/usr/bin/env python3
"""Export Ultra HDR from a GFX100S RAF with a matching JPEG or its embedded preview."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import ctypes as ct
import hashlib
import io
import os
from pathlib import Path
import struct
import subprocess
import tempfile
from xml.etree import ElementTree as ET


def require(ok, message):
    if not ok:
        raise ValueError(message)


class Frame(ct.Structure):
    _fields_ = [("capture", ct.c_uint32), ("render", ct.c_uint32),
                ("width", ct.c_uint16), ("height", ct.c_uint16)]


class Bayer(ct.Structure):
    _fields_ = [("capture", ct.c_uint32), ("active", ct.c_void_p),
                ("length", ct.c_uint32), ("pitch", ct.c_uint32),
                ("width", ct.c_uint16), ("height", ct.c_uint16),
                ("black", ct.c_uint16 * 4), ("green", ct.c_uint32)]


class Registration(ct.Structure):
    _fields_ = [("frame", Frame), ("left", ct.c_uint16), ("top", ct.c_uint16),
                ("coeff", ct.c_int16 * 10)]


def kernels():
    source = Path(__file__).resolve()
    payload = source.parents[1] / "payload/src"
    with tempfile.TemporaryDirectory() as work:
        lib = Path(work) / "hdr.so"
        subprocess.run(["cc", "-std=c11", "-O2", "-fPIC", "-shared", "-I", payload,
                        source.with_suffix(".c"), payload / "pro_hdr_heif_neon.c",
                        payload / "pro_still_export.c", "-o", lib], check=True)
        code = ct.CDLL(str(lib))
    ptr, u32 = ct.c_void_p, ct.c_uint32
    code.gfx_pro_uhdr_bayer_grid.argtypes = [
        ct.POINTER(Bayer), ct.POINTER(Registration), ptr, u32]
    code.gfx_pro_uhdr_bayer_grid.restype = u32
    code.export_ultra_hdr.argtypes = [
        ct.POINTER(Frame), ptr, u32, u32, ptr, u32, ct.c_char_p, u32, ptr, u32]
    code.export_ultra_hdr.restype = u32
    return code


def read_raf(stream):
    """Read the original active crop. Decoder margins can round the Bayer phase."""
    length = stream.seek(0, os.SEEK_END)
    stream.seek(0)
    header = stream.read(108)
    require(len(header) == 108 and header.startswith(b"FUJIFILMCCD-RAW ") and
            header[28:60].rstrip(b"\0 ") == b"GFX100S", "Expected a GFX100S RAF file")
    start, size, offset, count, raw, n = struct.unpack_from(">6I", header, 84)
    require(108 <= start < start+size <= offset < offset+count <= raw < raw+n <= length
            and length <= 256*1024**2 and size <= 32*1024**2 and 4 <= count <= 1024**2,
            "Invalid or incomplete RAF data")
    stream.seek(start)
    preview = stream.read(size)
    stream.seek(offset)
    data = stream.read(count)
    pos, tags = 4, {}
    entries, = struct.unpack_from(">I", data)
    require(entries <= (count-4)//4, "Invalid RAF tag count")
    for _ in range(entries):
        tag, length = struct.unpack_from(">HH", data, pos)
        pos += 4
        require(pos+length <= len(data), "Truncated RAF metadata")
        if tag in (0x100, 0x110, 0x111):
            require(length == 4 and tag not in tags, "Ambiguous RAF crop")
            tags[tag] = struct.unpack_from(">HH", data, pos)
        pos += length
    require(len(tags) == 3, "RAF active crop missing")
    rows, cols = tags[0x100]
    top, left = tags[0x110]
    h, w = tags[0x111]
    require(0 < left+w <= cols <= 12000 and 0 < top+h <= rows <= 9000
            and 0 < w <= 11648 and 0 < h <= 8736, "Invalid RAF active crop")
    return preview, (cols, rows, left, top, w, h)


def shot_identity(image):
    """Compare the camera counter as well as exposure, even within a burst."""
    tags = image.getexif()
    require(image.format == "JPEG" and tags.get(272) == "GFX100S", "Expected a GFX100S JPEG")
    photo = tags.get_ifd(34665)
    fields = [tags.get(274), *(photo.get(t) for t in (0x9003, 0xa431, 0x829a, 0x829d, 0x8827))]
    maker = photo.get(0x927c)
    require(all(fields) and isinstance(maker, bytes) and maker.startswith(b"FUJIFILM"),
            "Original camera Exif required for matching")
    pos, = struct.unpack_from("<I", maker, 8)
    count, = struct.unpack_from("<H", maker, pos)
    for i in range(count):
        tag, kind, size, val = struct.unpack_from("<HHII", maker, pos+2+i*12)
        if (tag, kind, size) == (0x1438, 3, 1):
            return fields + [val & 65535]
    raise ValueError("Camera shot counter missing")


def read_jpeg(jpeg, preview, active_size):
    import numpy as np
    from PIL import Image

    # Limit the larger decode to a checked sensor-sized JPEG. No Exif rotation.
    prior_limit = Image.MAX_IMAGE_PIXELS
    try:
        Image.MAX_IMAGE_PIXELS = 11648 * 8736
        with Image.open(io.BytesIO(preview)) as image:
            shot = shot_identity(image)
        with Image.open(io.BytesIO(jpeg)) as image:
            require(shot == shot_identity(image), "RAF and JPEG belong to different captures")
            w, h = image.size
            aw, ah = active_size
            require(image.mode == "RGB" and w <= aw and h <= ah and 1024 <= h <= w
                    and not (w % 8 or h % 8), "Expected a large, unscaled landscape JPEG")
            plane = np.asarray(image.getchannel("G")).reshape(h//8, 8, w//8, 8)
            return plane.mean(axis=(1, 3))
    except Image.DecompressionBombError as exc:
        raise ValueError("Image dimensions exceed the supported sensor size") from exc
    finally:
        Image.MAX_IMAGE_PIXELS = prior_limit


def bayer(reader, crop, capture):
    import numpy as np
    cols, rows, x, y, w, h = crop
    sensor = reader.raw_image
    require(sensor.shape == (rows, cols) and sensor.dtype == np.uint16 and
            sensor.flags.c_contiguous, "Unsupported RAF pixel layout")
    sites = [reader.raw_color(y+i//2, x+i%2) for i in range(4)]
    green = [i for i, c in enumerate(sites) if reader.color_desc[c:c+1] == b"G"]
    require(green in ([0, 3], [1, 2]), "Expected Bayer green diagonals")
    levels = tuple(reader.black_level_per_channel[c] for c in sites)
    require(all(0 <= v < reader.white_level <= 65535 for v in levels), "Invalid RAW black levels")
    pitch = sensor.strides[0]
    return Bayer(capture, sensor.ctypes.data+y*pitch+x*2, (h-1)*pitch+2*w,
                 pitch, w, h, levels, green[0])


def sample(code, sensor, frame, coeff):
    import numpy as np
    fit = Registration(frame, (sensor.width-frame.width)//2, (sensor.height-frame.height)//2)
    fit.coeff[:] = coeff.ravel()
    grid = np.empty((frame.height//8, frame.width//8), dtype=np.uint16)
    n = code.gfx_pro_uhdr_bayer_grid(sensor, fit, grid.ctypes.data, grid.nbytes)
    require(n == grid.size, "Registration exceeds the active sensor area")
    return grid


def match_tiles(raw, jpeg):
    """Normalized gradients are less sensitive to the camera's tone curve."""
    import numpy as np

    def gradients(a):
        g = np.stack(np.gradient(a), axis=-1)
        return (g/np.sqrt((g*g).sum(axis=-1, keepdims=True)+4)).astype(np.float32)

    a, b = gradients(np.sqrt(raw.astype(float))), gradients(jpeg)
    gh, gw = jpeg.shape
    radius = min(32, gh//16)
    margin = radius+8
    sy, sx = min(88, (gh-2*margin)//9), min(96, (gw-2*margin)//12)
    require(min(sx, sy) > 0, "Image too small to register")
    oy, ox = margin+min(10, sy//8), margin+min(18, sx//5)
    rows = []
    for j, y in enumerate(range(oy, gh-oy, sy)):
        for i, x in enumerate(range(ox, gw-ox, sx)):
            ref = b[y-radius:y+radius, x-radius:x+radius]
            if (ref*ref).mean() < .016:
                continue
            block = a[y-margin:y+margin, x-margin:x+margin]
            windows = np.lib.stride_tricks.sliding_window_view(block, ref.shape[:2], axis=(0, 1))
            power = np.einsum("xycij,xycij->xy", windows, windows)
            score = np.einsum("xycij,ijc->xy", windows, ref)/np.sqrt(1e-6+(ref*ref).sum()*power)
            dy, dx = np.unravel_index(score.argmax(), score.shape)
            peak = float(score[dy, dx])
            if dx in (0, 16) or dy in (0, 16) or peak < .35:
                continue
            other = score.copy()
            other[max(0, dy-2):dy+3, max(0, dx-2):dx+3] = -1
            if peak-other.max() < .04:
                continue

            def sub(lo, hi):
                denom = float(lo)-2*peak+float(hi)
                return .5*(float(lo)-float(hi))/denom if denom else 0.

            fx = dx-8+sub(score[dy, dx-1], score[dy, dx+1])
            fy = dy-8+sub(score[dy-1, dx], score[dy+1, dx])
            rows.append((x*8, y*8, fx*8, fy*8, (i+j) % 2))
    require(len(rows) >= 24, "Too few matching tiles to register this pair")
    return np.array(rows)


def _sampler_terms(xy, width, height):
    """Match the sampler's Q12 positions, squared radius and signed division."""
    import numpy as np
    fixed = ((2*xy.astype(np.int64)+[0, width-height])*4096+width//2)//width-4096
    r2 = ((fixed*fixed).sum(axis=1, keepdims=True)+2048)//4096
    radial = np.sign(fixed) * (abs(fixed)*r2//4096)
    return np.column_stack((np.full(len(fixed), 4096), fixed, radial))


def _bound_preview_translation(coeff, width, height):
    """Fit one Q8 translation to the outer cells of the full active crop.

    A scaled preview uses the entire native raster. The first and last
    8-pixel windows have no spare margin. Keep the fitted lens correction
    and move its origin only as far as needed for both edges to fit.
    The C sampler still checks every window, including the interior.
    """
    import numpy as np
    adjusted = coeff.astype(np.int64)
    # Q20 displacement rounds half a pixel away from zero in uhdr_motion.
    limit = (1 << 19) - 1
    for axis, (extent, cross) in enumerate(((width, height), (height, width))):
        along = np.arange(4, cross, 8)
        def edge(position):
            xy = np.column_stack((np.full_like(along, position), along))
            if axis == 1:
                xy = xy[:, ::-1]
            return _sampler_terms(xy, width, height) @ adjusted[:, axis]
        lower = -((limit + edge(4).min()) // 4096)
        upper = (limit - edge(extent-4).max()) // 4096
        require(lower <= upper, "Preview registration cannot fit both sensor edges")
        adjusted[0, axis] += min(max(0, lower), upper)
    require(adjusted.min() >= -32768 and adjusted.max() <= 32767,
            "Preview translation exceeds the sampler coefficient range")
    return adjusted


def registration(rows, width, height, *, full_preview=False):
    """Fit affine plus first radial displacement. Test rounded samples on held-out tiles."""
    import numpy as np
    xy = rows[:, :2]
    observed = rows[:, 2:4]
    train = rows[:, 4] == 0
    keep = train.copy()
    z = (xy-[width/2, height/2])/(width/2)
    design = np.column_stack((np.ones(len(z)), z, z*(z*z).sum(axis=1, keepdims=True)))

    def covered(mask):
        require(mask.sum() >= 12 and (np.ptp(xy[mask], axis=0) >= [.5*width, .5*height]).all(),
                "Insufficient independent matches over the image")

    covered(~train)
    for _ in range(4):
        covered(keep)
        model, _, rank, _ = np.linalg.lstsq(design[keep], observed[keep], rcond=None)
        require(rank == 5, "Registration model is underdetermined")
        err = np.linalg.norm(observed-design@model, axis=1)
        keep = train & (err < max(np.median(err[train])*4, 2.5))
    covered(keep)
    coeff = np.rint(model*256)
    require(np.isfinite(coeff).all() and coeff.min() >= -32768 and coeff.max() <= 32767,
            "Registration exceeds the sampler coefficient range")

    # Check the exact Q12 coordinate convention and integer rounding of the C sampler.
    if full_preview:
        coeff = _bound_preview_translation(coeff, width, height)
    q20 = _sampler_terms(xy[~train], width, height) @ coeff.astype(np.int64)
    predicted = np.sign(q20)*((abs(q20)+(1 << 19)) >> 20)
    err = np.linalg.norm(observed[~train]-predicted, axis=1)
    centered = np.linalg.norm(observed[~train], axis=1)
    if np.median(centered) <= np.median(err) and np.percentile(centered, 90) < 4:
        coeff.fill(0)
        err = centered
    median, p90 = np.percentile(err, [50, 90])
    require(p90 < 4 and median <= np.median(centered),
            "Registration fails the half-cell error limit on independent tiles")
    print(f"Registration used {keep.sum()} training and {(~train).sum()} held-out tiles. "
          f"Median error {median:.2f} px, 90th percentile {p90:.2f} px.")
    return coeff.astype(np.int16)


XMP = b"http://ns.adobe.com/xap/1.0/\0"
ISO = b"urn:iso:std:iso:ts:21496:-1\0"
ITEM = "{http://ns.google.com/photos/1.0/container/item/}"
RATING = "{http://ns.adobe.com/xap/1.0/}Rating"


def jpeg_parts(data):
    """Separate marker payloads from the original, uninterpreted scan."""
    require(data.startswith(b"\xff\xd8"), "Missing JPEG header")
    pos = 2
    while pos+4 <= len(data):
        ff, mark, size = struct.unpack_from(">BBH", data, pos)
        end = pos+2+size
        require(ff == 255 and size >= 2 and end <= len(data), "Invalid JPEG marker")
        if mark == 0xda:
            yield mark, pos, memoryview(data)[pos:]
            return
        yield mark, pos, data[pos+4:end]
        pos = end
    raise ValueError("Missing JPEG scan")


def preview_base(preview):
    """Some RAF previews end the XMP packet with two NUL padding bytes.

    Use XML whitespace in the packaged copy. Keep marker sizes, EXIF, the
    compressed image and any separately saved original preview untouched.
    """
    for mark, pos, seg in jpeg_parts(preview):
        if mark == 0xe1 and seg.startswith(XMP) and seg.endswith(b"<?xpacket end='w'?>\0\0"):
            end = pos+4+len(seg)
            return preview[:end-2]+b"  "+preview[end:]
    return preview


def preview_grid(code, sensor, frame, target):
    """Register the scaled SDR preview against the native green grid.

    Both axes must share a single scale. Estimate displacement in preview
    pixels, then convert coordinates and displacements to native pixels
    before applying the existing held-out error checks and C sampler.
    """
    import numpy as np
    from PIL import Image

    w, h = sensor.width, sensor.height
    require(not (w % 8 or h % 8) and frame.width < w and
            w*frame.height == h*frame.width,
            "Embedded preview must be a proportional reduction of the full RAF crop")
    native = Frame(frame.capture, frame.render, w, h)

    def reduced(coeff):
        grid = sample(code, sensor, native, coeff)
        # Downsample linear green values before the nonlinear gain calculation.
        source = Image.fromarray(grid.astype(np.float32))
        scaled = source.resize(target.shape[::-1], Image.Resampling.BILINEAR)
        return np.rint(np.asarray(scaled)).astype(np.uint16)

    matches = match_tiles(reduced(np.zeros(10, np.int16)), target)
    matches[:, :4] *= w/frame.width
    coeff = registration(matches, w, h, full_preview=True)
    grid = reduced(coeff)
    residuals = match_tiles(grid, target)
    error = np.linalg.norm(residuals[:, 2:4], axis=1)
    p90 = np.percentile(error, 90)
    require(p90 < 4, "Final preview registration exceeds half a gain cell")
    print(f"Registered {w} × {h} RAW against the {frame.width} × {frame.height} preview. "
          f"Final 90th-percentile error {p90:.2f} preview pixels.")
    return grid


def verify_preview_sdr(preview, data):
    """Compare the complete RGB decodes, independently of marker validation."""
    from PIL import Image

    with Image.open(io.BytesIO(preview)) as base, Image.open(io.BytesIO(data)) as saved:
        require(base.size == saved.size and base.mode == saved.mode == "RGB",
                "Embedded SDR dimensions or color mode changed")
        for y in range(0, base.height, 128):
            rect = (0, y, base.width, min(y+128, base.height))
            require(base.crop(rect).tobytes() == saved.crop(rect).tobytes(),
                    "Embedded SDR pixels changed")
        print(f"All {base.width*base.height:,} decoded SDR pixels match the RAF preview.")


def verify_package(jpeg, output, codes):
    import numpy as np
    from PIL import Image

    def metadata(data):
        xmp, iso, original = [], [], []
        for mark, _, seg in jpeg_parts(data):
            if mark == 0xe1 and seg.startswith(XMP):
                xmp.append(ET.fromstring(seg[len(XMP):]))
            elif mark == 0xe2 and seg.startswith(ISO):
                iso.append(seg[len(ISO):])
            elif mark != 0xe2 or not seg.startswith(b"MPF\0"):
                original.append((mark, seg))
        return xmp, iso, original

    mpf = [pos+8 for mark, pos, seg in jpeg_parts(output)
           if mark == 0xe2 and len(seg) == 86 and seg.startswith(b"MPF\0MM\0*")]
    require(len(mpf) == 1, "Expected one MPF index")
    start = mpf[0]
    end, = struct.unpack_from(">I", output, start+54)
    length, offset = struct.unpack_from(">II", output, start+70)
    require(end == start+offset and end+length == len(output)
            and output[end-2:end+2] == b"\xff\xd9\xff\xd8" and output.endswith(b"\xff\xd9"),
            "Invalid gain JPEG offset or length")
    prior, _, original = metadata(jpeg)
    after, iso, kept = metadata(output[:end])
    require(kept == original, "SDR data or metadata changed")
    require(len(after) == 1 and iso == [bytes(4)] and
            [node.get(ITEM+"Length") for node in after[0].iter()
             if node.get(ITEM+"Semantic") == "GainMap"] == [str(length)],
            "Incorrect Ultra HDR directory")
    require(not prior or prior[0].findtext(".//"+RATING) == after[0].findtext(".//"+RATING),
            "Original XMP rating changed")
    gain = output[end:]
    _, iso, _ = metadata(gain)
    expected = bytes(4)+b"\x40"+b"".join(struct.pack(">II", v << 16, 65536)
                                        for v in (0, 3, 0, 3, 1, 0, 0))
    require(iso == [expected], "Incorrect ISO gain parameters")
    with Image.open(io.BytesIO(gain)) as image:
        require(image.mode == "L" and image.size == codes.shape[::-1], "Wrong gain map dimensions")
        decoded = np.asarray(image)
        error = int(abs(decoded.astype(np.int16)-codes).max())
        require(decoded.any() and error <= 4, "Decoded gain map is empty or inaccurate")
    print(f"Verified unchanged SDR scan, metadata and {codes.shape[1]} × {codes.shape[0]} "
          f"gain JPEG. Peak {decoded.max()}/255, worst error {error}/255.")


def package(code, frame, jpeg, grid, white):
    import numpy as np
    require(1 <= white <= 65535, "White must be between 1 and 65535")
    require(grid.dtype == np.uint16 and grid.flags.c_contiguous and
            grid.shape == (frame.height//8, frame.width//8), "Invalid registered grid")
    require(grid.max() > white, "No highlights above the selected white level")
    codes = np.empty(grid.shape, dtype=np.uint8)
    out = np.empty(len(jpeg)+8*grid.size+8192, dtype=np.uint8)
    length = code.export_ultra_hdr(frame, grid.ctypes.data, grid.nbytes, white,
                                   codes.ctypes.data, codes.size, jpeg, len(jpeg),
                                   out.ctypes.data, out.size)
    require(len(jpeg) < length <= len(out), "Cannot package this JPEG and gain map")
    result = out[:length].tobytes()
    verify_package(jpeg, result, codes)
    print(f"White {white} counts. Boosted {np.count_nonzero(codes):,} of {grid.size:,} cells.")
    return result


def publish(path, data):
    """The final link is exclusive even if another export wins a race."""
    with tempfile.NamedTemporaryFile(dir=path.parent) as staged:
        staged.write(data)
        staged.flush()
        os.fsync(staged.fileno())
        os.link(staged.name, path)


def export(raf, base, output, white=None, *, sdr_out=None):
    embedded = base is None
    if sdr_out is not None:
        require(embedded, "--sdr-out requires --embedded")
        require(output.resolve() != sdr_out.resolve(), "Choose separate SDR and HDR paths")
    for dest in (output, sdr_out):
        if dest is not None:
            require(dest.suffix.lower() in (".jpg", ".jpeg"), "Output must end in .jpg or .jpeg")
            require(not os.path.lexists(dest), "Output already exists. Choose a new path.")
            require(dest.parent.is_dir(), "Output directory does not exist")
    require(white is None or 1 <= white <= 65535, "White must be between 1 and 65535")
    require(raf.is_file(), "Supply a local RAF file")
    if not embedded:
        require(base.is_file() and 0 < base.stat().st_size <= 256*1024**2,
                "Supply a local camera JPEG of supported size")
    import numpy as np
    import rawpy

    with raf.open("rb") as stream:
        preview, crop = read_raf(stream)
        jpeg = preview_base(preview) if embedded else base.read_bytes()
        target = read_jpeg(jpeg, preview, crop[-2:])
        code = kernels()
        capture = int.from_bytes(hashlib.sha256(preview).digest()[:4], "little") or 1
        h, w = (v*8 for v in target.shape)
        stream.seek(0)
        try:
            decoded = rawpy.imread(stream)
        except rawpy.LibRawError as exc:
            raise ValueError(f"Cannot decode the RAF. {exc}") from exc
        with decoded as reader:
            sensor = bayer(reader, crop, capture)
            if white is None:
                white = round((reader.white_level+1)*3/16)
            identity = hashlib.sha256(jpeg)
            if not embedded:
                initial = Frame(capture, 1, w, h)
                centered = sample(code, sensor, initial, np.zeros(10, dtype=np.int16))
                coeff = registration(match_tiles(centered, target), w, h)
                identity.update(coeff.tobytes())
            identity.update(struct.pack("<H", white))
            render = int.from_bytes(identity.digest()[:4], "little") or 1
            frame = Frame(capture, render, w, h)
            if embedded:
                grid = preview_grid(code, sensor, frame, target)
            else:
                grid = sample(code, sensor, frame, coeff)
    data = package(code, frame, jpeg, grid, white)
    if embedded:
        verify_preview_sdr(preview, data)
    publish(output, data)
    print(f"Saved {output} ({w} × {h}, {len(data):,} bytes).")
    if sdr_out is not None:
        publish(sdr_out, preview)
        print(f"Saved original embedded SDR JPEG to {sdr_out} ({len(preview):,} bytes).")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("raf", type=Path, help="original GFX100S Bayer RAF")
    parser.add_argument("jpeg", nargs="?", type=Path, help="full-size camera JPEG from the same capture")
    parser.add_argument("output", type=Path, help="new .jpg path, never overwritten")
    parser.add_argument("--embedded", action="store_true",
                        help="use the scaled camera preview inside the RAF instead of a separate JPEG")
    parser.add_argument("--sdr-out", type=Path, help="also save the original --embedded preview as a new JPEG")
    parser.add_argument("--white", type=int, help="highlight threshold in black-subtracted RAW "
                        "counts (default 3/16 of the code range, 12288 for 16-bit)")
    args = parser.parse_args()
    if args.embedded != (args.jpeg is None):
        parser.error("Provide the matching camera JPEG or use --embedded without a separate JPEG")
    try:
        export(args.raf, args.jpeg, args.output, args.white, sdr_out=args.sdr_out)
    except ImportError as exc:
        parser.error(f"Install numpy, rawpy and Pillow for this Python interpreter. {exc}")
    except (ValueError, OSError, struct.error, ET.ParseError, subprocess.CalledProcessError,
            RuntimeError, SyntaxError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
