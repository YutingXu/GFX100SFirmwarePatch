# SPDX-License-Identifier: GPL-3.0-only
"""Train or compare the compact Bird detector with CUB and VOC."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib

from tools.bench_subject_cnn import Detector, score, voc_labels


def read_frame(path):
    import numpy as np
    from PIL import Image
    with Image.open(path) as image:
        w, h = image.size
        gray = np.asarray(image.convert("L"))
    # Same floor sampling as the chase path.
    return gray[np.arange(96)[:, None]*h//96, np.arange(96)*w//96].tobytes(), w, h


def cub_rows(root, train):
    def table(name):
        return dict(line.split(maxsplit=1) for line in (root / name).read_text().splitlines())

    paths = table("images.txt")
    splits = table("train_test_split.txt")
    boxes = table("bounding_boxes.txt")
    if paths.keys() != splits.keys() or paths.keys() != boxes.keys():
        raise ValueError("CUB image, split and box IDs differ")
    for key, path in paths.items():
        if splits[key] != ("1" if train else "0"):
            continue
        frame, w, h = read_frame(root / "images" / path)
        x, y, bw, bh = map(float, boxes[key].split())
        left, top = max(0, x), max(0, y)
        right, bottom = min(w, x+bw), min(h, y+bh)
        if left >= right or top >= bottom:
            raise ValueError(f"Invalid CUB box for image {key}")
        yield frame, [(left*96/w, top*96/h, (right-left)*96/w, (bottom-top)*96/h)]


def voc_rows(root, split):
    ids = (root / f"ImageSets/Main/{split}.txt").read_text().split()
    if not ids or len(set(ids)) != len(ids):
        raise ValueError(f"Invalid {split} split")
    for key in ids:
        frame, _, _ = read_frame(root / f"JPEGImages/{key}.jpg")
        yield frame, [box for c, box in voc_labels(root / f"Annotations/{key}.xml") if c == 1]


def training_rows(voc07, voc12, cub, held_out):
    # Retain scene diversity alongside the mostly large single birds in CUB.
    seen = set(held_out)
    rows, extra = [], []
    for source, general_scene in ((voc07, True), (voc12, True), (cub, False)):
        for frame, boxes in source:
            digest = hashlib.sha256(frame).digest()
            if digest in seen:
                continue
            seen.add(digest)
            row = (frame, [(1, box) for box in boxes])
            rows.append(row)
            if boxes and general_scene:
                extra.append(row)
    print(f"{len(rows)} unique training photos, {sum(bool(y) for _, y in rows)} with birds")
    return rows + extra*9


def operating_point(maxima):
    """Smallest INT8 cutoff with at most 4% of negatives reaching it, including ties."""
    if not maxima:
        raise ValueError("No calibration negatives")
    cutoff = sorted(maxima, reverse=True)[len(maxima)*4//100] + 1
    if cutoff > 127:
        raise ValueError("Calibration target unreachable")
    return cutoff


def calibrate(blob, validation):
    det = Detector(blob, "bird")
    if not det.specialist:
        raise ValueError("Calibration requires a Bird GSCS file")
    maxima = []
    for frame, boxes in validation:
        if not boxes:
            det.run(frame)
            # First byte of each five-byte cell is signed INT8 objectness.
            cells = struct.unpack_from("180b", det.arena, det.head_offset)
            maxima.append(max(cells[::5]))
    data = bytearray(blob)
    struct.pack_into("<b", data, 30, operating_point(maxima))
    struct.pack_into("<I", data, 12, zlib.crc32(data[16:]))
    return bytes(data)


def measure(blob, rows):
    det = Detector(blob, "bird")
    counts = [dict(tp=0, fp=0, fn=0)]
    neg = alarms = 0
    for frame, boxes in rows:
        raw = det.run(frame)
        score(raw, [(0, box) for box in boxes], counts)
        if not boxes:
            neg += 1
            alarms += bool(raw)
    return dict(**counts[0], frames=len(rows), negatives=neg, negative_triggers=alarms)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("voc2007", "voc2012", "cub", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--voc-test", type=Path, help="Separate VOC2007 test root")
    parser.add_argument("--coco", type=Path, help="COCO 2017 root for the expanded trial")
    parser.add_argument("--coco128", type=Path, help="COCO128 root for exclusion")
    parser.add_argument("--model", type=Path, help="Evaluate existing weights instead of training")
    parser.add_argument("--baseline", type=Path, help="Compare an earlier Bird specialist")
    args = parser.parse_args()
    if bool(args.coco) != bool(args.coco128):
        parser.error("Supply --coco and --coco128 together")
    files = ["candidate-calibrated.gscs", "measurements.json"]
    if args.baseline:
        files.append("baseline-calibrated.gscs")
    if not args.model:
        files.append("bird.gscs")
    if any((args.output / name).exists() for name in files):
        parser.error("Choose a new output directory to preserve existing trial results")
    args.output.mkdir(parents=True, exist_ok=True)
    datasets = {"voc12_calibration": list(voc_rows(args.voc2012, "val")),
                "voc07_val": list(voc_rows(args.voc2007, "val")),
                "cub_test": list(cub_rows(args.cub, False))}
    if args.voc_test:
        datasets["voc07_test"] = list(voc_rows(args.voc_test, "test"))
    if args.coco:
        from tools.bird_coco import rows as coco_rows, selections
        from tools.bench_subject_cnn import sample
        excluded = {hashlib.sha256(sample(p)).digest()
                    for p in (args.coco128 / "images/train2017").glob("*.jpg")}
        datasets["coco_birds"] = list(coco_rows(
            selections(args.coco, args.coco128, "val"), excluded, False))
    if args.model:
        candidate = args.model.read_bytes()
    else:
        import numpy as np
        import torch
        from tools.train_subject_specialists import train
        held = {hashlib.sha256(x).digest() for rows in datasets.values() for x, _ in rows}
        if args.coco:
            held.update(excluded)
        rows = training_rows(voc_rows(args.voc2007, "train"), voc_rows(args.voc2012, "train"),
                             cub_rows(args.cub, True), held)
        if args.coco:
            held.update(hashlib.sha256(frame).digest() for frame, _ in rows)
            extra = coco_rows(selections(args.coco, args.coco128, "train"), held, True)
            rows.extend((frame, [(1, box) for box in boxes]) for frame, boxes in extra)
        frames = np.frombuffer(b"".join(x for x, _ in rows), dtype=np.uint8).reshape(-1, 96, 96)
        torch.set_num_threads(4)
        train(frames, [y for _, y in rows], args.output, "bird", 220 if args.coco else 180)
        candidate = (args.output / "bird.gscs").read_bytes()

    models = {"candidate": candidate}
    if args.baseline:
        models["baseline"] = args.baseline.read_bytes()
    report = {}
    for name, original in models.items():
        calibrated = calibrate(original, datasets["voc12_calibration"])
        (args.output / f"{name}-calibrated.gscs").write_bytes(calibrated)
        for variant, blob in (("original", original), ("calibrated", calibrated)):
            report[f"{name}_{variant}"] = dict(
                sha256=hashlib.sha256(blob).hexdigest(), threshold=struct.unpack_from("<b", blob, 30)[0],
                results={key: measure(blob, rows) for key, rows in datasets.items()})
    (args.output / "measurements.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
