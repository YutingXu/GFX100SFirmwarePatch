"""Recreate the ARM gain-map test fixture from the USB exporter's saved receipts."""
# SPDX-License-Identifier: GPL-2.0-only
import csv
import hashlib
import json
from pathlib import PureWindowsPath
import struct


def require(condition, message):
    if not condition:
        raise ValueError(message)


def stage_inputs(folder, raf, jpeg, receipt_path):
    """Copy only the two supplied paths after checking every offset, length and digest."""
    from tools.card_ultra_hdr import card_path

    records = json.loads(receipt_path.read_bytes())
    require(isinstance(records, list) and len(records) == 2 and all(isinstance(r, dict) for r in records),
            "Expected a paired card export")
    slot = records[0].get("slot")
    require(type(slot) is int and slot in (1, 2), "Invalid card slot")
    names = []
    for record, ext in zip(records, ("RAF", "JPG")):
        path = record.get("path")
        require(type(record.get("slot")) is int and record["slot"] == slot and isinstance(path, str)
                and card_path(slot, path, ext) == path, "Unexpected card path or slot")
        names.append(PureWindowsPath(path))
    require(names[0].with_suffix(".JPG") == names[1], "Card names differ")
    staged = []
    for path, record, dest in zip((raf, jpeg), records, ("frame.RAF", "frame.JPG")):
        size = record.get("bytes")
        require(type(size) is int and 0 < size == path.stat().st_size <= 256*1024**2,
                "Card input size mismatch")
        chunks = record.get("chunks")
        require(isinstance(chunks, list) and chunks, "Missing card chunks")
        copy = folder / dest
        whole = hashlib.sha256()
        with path.open("rb") as source, copy.open("xb") as output:
            for chunk in chunks:
                require(isinstance(chunk, dict) and type(chunk.get("offset")) is int
                        and chunk["offset"] == output.tell() and type(chunk.get("bytes")) is int
                        and 0 < chunk["bytes"] <= 8*1024**2, "Invalid card chunk range")
                data = source.read(chunk["bytes"])
                require(len(data) == chunk["bytes"] and hashlib.sha256(data).hexdigest() == chunk.get("sha256"),
                        "Card chunk digest mismatch")
                whole.update(data)
                output.write(data)
            require(output.tell() == size and not source.read(1) and whole.hexdigest() == record.get("sha256"),
                    "Incomplete or changed card input")
        sidecar = dict(file=dest, bytes=size, sha256=whole.hexdigest())
        copy.with_suffix(copy.suffix+".transfer.json").write_text(json.dumps(sidecar))
        staged.append(copy)
    return tuple(staged)


def prepare(folder, raf, jpeg, receipt_path):
    """Register the actual saved pair. No camera, external fit or precomputed RAW tags."""
    import numpy as np
    import rawpy
    from hw_mcp.media_verify import _parse_fuji_cfa_tags
    from tools import export_ultra_hdr as ex

    folder.mkdir(mode=0o700)
    raf, jpeg = stage_inputs(folder, raf, jpeg, receipt_path)
    with raf.open("rb") as stream:
        preview, crop = ex.read_raf(stream)
    cols, rows, x0, y0, aw, ah = crop
    raw = raf.read_bytes()
    tags = _parse_fuji_cfa_tags(raw, *struct.unpack_from(">II", raw, 0x64))
    native = _parse_fuji_cfa_tags(raw, *struct.unpack_from(">II", raw, 0x5c))
    require([tags.get("raw_width"), tags.get("raw_height")] == [cols, rows]
            and tags.get("lsraw_matches_ifd") and [native.get("crop_left"), native.get("crop_top")] == [x0, y0],
            "RAW geometry or compressed strip mismatch")
    tags.update(crop_left=x0, crop_top=y0, output_width=aw, output_height=ah)
    decode = dict(tags=tags, sha256=hashlib.sha256(raw).hexdigest())
    raf.with_suffix(".RAF.decode.json").write_text(json.dumps(decode))
    del raw
    target = ex.read_jpeg(jpeg.read_bytes(), preview, crop[-2:])
    h, w = (int(d)*8 for d in target.shape)
    capture = int.from_bytes(hashlib.sha256(preview).digest()[:4], "little") or 1
    with rawpy.imread(str(raf)) as reader:
        sensor = ex.bayer(reader, crop, capture)
        ideal = ex.sample(ex.kernels(), sensor, ex.Frame(capture, 1, w, h), np.zeros(10, np.int16))
    matches = ex.match_tiles(ideal, target)
    coeff = ex.registration(matches, w, h)
    fit = dict(frame=raf.stem, jpeg=[w, h], active=[aw, ah], raw=[cols, rows],
               raw_roi_origin=[x0+(aw-w)//2, y0+(ah-h)//2], grid=[w//8, h//8],
               validation=int((matches[:, 4] == 1).sum()),
               linear_radial_coefficients=(coeff.astype(float)/256).tolist())
    model = folder / "fit.json"
    model.write_text(json.dumps(fit))
    # Emit only held-out tiles. The independent replay checks integer sample
    # residuals and compares against a centered crop using these observations.
    with (folder / "fit-tiles.csv").open("x", newline="") as stream:
        out = csv.writer(stream)
        out.writerow(["center_x", "center_y", "raw_dx", "raw_dy", "train", "validation"])
        for x, y, dx, dy, split in matches:
            if split == 1:
                out.writerow([int(x), int(y), float(dx), float(dy), False, True])
    return raf, jpeg, model

