"""Prepare a private numeric Bayer fixture for the optional ARM writer replay.

Requires NumPy and rawpy only when --hdr-pair is requested. The reference
plane contains green samples in sensor units. No demosaicing or file export.
"""
# SPDX-License-Identifier: GPL-2.0-only
import csv
import hashlib
import io
import json
import struct

import numpy as np
import rawpy


def require(ok, message):
    if not ok:
        raise ValueError(message)


def verified_digest(path):
    receipt = json.loads(path.with_suffix(path.suffix + ".transfer.json").read_text())
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").digest()
    require(receipt["file"] == path.name and receipt["bytes"] == path.stat().st_size and
            receipt["sha256"] == digest.hex(), "Capture transfer receipt mismatch")
    return digest


def inverse_motion(px, py, width, height, coeff):
    """Independent vector evaluation at tile centers in stored JPEG pixels."""
    x = ((2*px)*4096 + width//2)//width - 4096
    y = ((2*py+width-height)*4096 + width//2)//width - 4096
    r2 = (x*x+y*y+2048)//4096
    terms = np.broadcast_arrays(4096, x, y, np.trunc(x*r2/4096), np.trunc(y*r2/4096))
    result = np.stack(terms, axis=-1).astype(np.int64) @ coeff.astype(np.int64)
    return np.sign(result) * ((abs(result) + (1 << 19)) >> 20)


def verify_registration(path, fit, coeff):
    w, h = fit["jpeg"]
    with path.with_name(path.stem+"-tiles.csv").open() as stream:
        rows = [row for row in csv.DictReader(stream) if row["validation"] == "True"]
    require(len(rows) == fit["validation"] and len(rows) >= 8 and
            all(row["train"] == "False" for row in rows), "Missing independent tile observations")
    x, y, dx, dy = (np.array([float(row[key]) for row in rows])
                    for key in ("center_x", "center_y", "raw_dx", "raw_dy"))
    observed = np.column_stack((dx, dy))
    delta = inverse_motion(x, y, w, h, coeff) - observed
    errors = np.linalg.norm(delta, axis=1)
    median, p90 = np.percentile(errors, [50, 90])
    require(np.isfinite(errors).all() and p90 < 4 and
            median < np.median(np.linalg.norm(observed, axis=1)),
            "Registration must improve on center cropping and stay within half a cell at p90")
    print(f"Bayer registration {len(rows)} held-out tiles, integer sample error "
          f"median {median:.3f} px, p90 {p90:.3f} px", flush=True)


def green_reference(active, origin, shape, coeff, green, black):
    w, h = shape
    x = np.arange(0, w, 8)[None, :]
    y = np.arange(0, h, 8)[:, None]
    dx, dy = inverse_motion(x+4, y+4, w, h, coeff).transpose(2, 0, 1)
    sx = x+origin[0]+dx
    sy = y+origin[1]+dy
    require(sx.min() >= 0 and sx.max()+8 <= active.shape[1] and
            sy.min() >= 0 and sy.max()+8 <= active.shape[0], "Fit samples outside active Bayer")
    # Index all 32 samples per cell, with separate per-site black subtraction.
    # Keep the independent sum signed to avoid clipping negative noise early.
    total = np.zeros(sx.shape, np.int32)
    for row in range(8):
        iy = sy+row
        first = sx+((green-sx-iy) % 2)
        bias = np.where(iy % 2, black[3-green], black[green])
        for col in range(0, 8, 2):
            total += active[iy, first+col].astype(np.int32)-bias
    return np.maximum(0, (total+16)//32).astype("<u2")


def write_fixture(path, raf, jpeg, model, white):
    raw_hash = verified_digest(raf)
    jpg_hash = verified_digest(jpeg)
    decode = json.loads(raf.with_suffix(raf.suffix+".decode.json").read_text())
    fit = json.loads(model.read_text())
    require(raf.stem == jpeg.stem and raf.stem.endswith(fit["frame"].split("-")[-1]) and
            raw_hash.hex() == decode["sha256"], "Pair identity mismatch")
    tags = decode["tags"]
    x0, y0 = tags["crop_left"], tags["crop_top"]
    aw, ah = tags["output_width"], tags["output_height"]
    w, h = fit["jpeg"]
    left, top = np.subtract(fit["raw_roi_origin"], [x0, y0])
    require(fit["active"] == [aw, ah] and 16 <= h <= w <= aw <= 11648 and
            ah <= 8736 and 0 <= left <= aw-w and 0 <= top <= ah-h and
            not (w % 8 or h % 8) and fit["grid"] == [w//8, h//8],
            "Unsupported crop geometry")
    coeff = np.rint(np.asarray(fit["linear_radial_coefficients"])*256)
    require(coeff.shape == (5, 2) and np.isfinite(coeff).all() and
            coeff.min() >= -32768 and coeff.max() <= 32767, "Invalid Q8 registration")
    coeff = coeff.astype("<i2")
    verify_registration(model, fit, coeff)
    capture = int.from_bytes(raw_hash[:4], "little")
    digest = hashlib.sha256(jpg_hash + model.read_bytes() + struct.pack("<I", white)).digest()
    render = int.from_bytes(digest[:4], "little")
    with rawpy.imread(str(raf)) as reader:
        full = reader.raw_image
        require(list(full.shape[::-1]) == fit["raw"] and full.dtype == np.dtype("<u2") and
                full.flags.c_contiguous and x0+aw <= full.shape[1] and y0+ah <= full.shape[0] and
                reader.white_level == 65535, "Unexpected RAW layout")
        colors = [reader.raw_color(y0+i//2, x0+i%2) for i in range(4)]
        green = [i for i, c in enumerate(colors) if reader.color_desc[c:c+1] == b"G"]
        require(green in ([0, 3], [1, 2]), "Expected Bayer green diagonals")
        black = [reader.black_level_per_channel[c] for c in colors]
        require(black == [tags["black_level"][2*((y0+i//2)%2)+(x0+i%2)%2] for i in range(4)],
                "Per-site black levels disagree with the capture")
        active = full[y0:y0+ah, x0:x0+aw]
        ref = green_reference(active, (left, top), (w, h), coeff, green[0], black)
        pitch = full.strides[0]
        length = (ah-1)*pitch+2*aw
        start = y0*pitch+2*x0
        # Explicit little-endian ARM32 descriptors. The guest supplies its
        # CPU address. Retain row padding between the first and last samples.
        with path.open("xb") as stream:
            stream.write(struct.pack("<4I6HI", capture, 0, length, pitch, aw, ah, *black, green[0]))
            stream.write(struct.pack("<2I4H", capture, render, w, h, left, top))
            stream.write(coeff.tobytes())
            stream.write(struct.pack("<I", white))
            stream.write(memoryview(full).cast("B")[start:start+length])
            stream.write(ref.tobytes())
    levels = np.maximum(1, ref.astype(float))
    for anchor in sorted({8192, 12288, 16384, white}):
        code = np.clip(np.rint(85*np.log2(levels/anchor)), 0, 255)
        print(f"Reference {anchor} DN, {np.count_nonzero(code)}/{ref.size} boosted cells, "
              f"peak {int(code.max())}/255", flush=True)
    return ref


def verify_gain(path, reference, white):
    """Compare independently decoded gain values to the pre-JPEG ARM grid."""
    from PIL import Image
    data = path.read_bytes()
    codes = np.frombuffer(data, np.uint8, reference.size).reshape(reference.shape).astype(float)
    with Image.open(io.BytesIO(data[reference.size:])) as image:
        require(image.mode == "L" and image.size == reference.shape[::-1],
                "Gain JPEG size or format mismatch")
        decoded = np.asarray(image).astype(float)
    expected = np.clip(85*np.log2(np.maximum(1, reference.astype(float))/white), 0, 255)
    error = np.abs(decoded - codes)
    log_error = np.max(np.abs(codes - expected))
    print(f"Gain grid worst log error {log_error:.3f} codes, decoded JPEG worst error "
          f"{error.max():.0f} codes ({error.max()/85:.4f} EV), "
          f"{np.count_nonzero(error >= 85/4)} cells off by at least 0.25 EV", flush=True)
    require(log_error <= .55 and error.max() <= 4, "Gain map fidelity regression")
