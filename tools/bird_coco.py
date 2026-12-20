# SPDX-License-Identifier: GPL-3.0-only
"""COCO 2017 Bird extension for the offline specialist trial."""
import hashlib
import json


def selections(root, coco128, split):
    """Read the official instances JSON before constructing frame tensors."""
    excluded = {int(p.stem) for p in (coco128 / "images/train2017").glob("*.jpg")}
    if len(excluded) != 128:
        raise ValueError("Expected all 128 COCO128 photos for exclusion")
    records = {}
    path = root / "annotations" / f"instances_{split}2017.json"
    with path.open() as stream:
        for item in json.load(stream)["annotations"]:
            if item["category_id"] != 16:
                continue
            key = item["image_id"]
            if item["iscrowd"]:
                excluded.add(key)
            else:
                records.setdefault(key, []).append(item["bbox"])
    return [(root / f"{split}2017" / f"{key:012d}.jpg", boxes)
            for key, boxes in sorted(records.items()) if key not in excluded]


def rows(records, held, train):
    """Yield floor-sampled whole frames and, for training only, jittered crops."""
    import numpy as np
    from PIL import Image
    rng = np.random.default_rng(913)
    grid = np.arange(96)
    for path, boxes in records:
        with Image.open(path) as im:
            gray = np.asarray(im.convert("L"))
            w, h = im.size
        image = gray[grid[:, None]*h//96, grid*w//96].tobytes()
        digest = hashlib.sha256(image).digest()
        if digest in held:
            continue
        held.add(digest)
        truth = [(x*96/w, y*96/h, a*96/w, b*96/h) for x, y, a, b in boxes]
        if not train or any(min(a, b) >= 4 for _, _, a, b in truth):
            yield image, truth
        if not train:
            continue
        for x, y, a, b in sorted(boxes, key=lambda box: box[2]*box[3], reverse=True)[:3]:
            if min(a, b) < 7 or max(a, b) > .45*min(w, h):
                continue
            size = min(w, h, max(96, int(max(a, b)*rng.uniform(2, 4.5))))
            left = int(np.clip(x+a/2-size*rng.uniform(.25, .75), 0, w-size))
            top = int(np.clip(y+b/2-size*rng.uniform(.25, .75), 0, h-size))
            crop = gray[top+grid[:, None]*size//96, left+grid*size//96].tobytes()
            digest = hashlib.sha256(crop).digest()
            if digest in held:
                continue
            visible = []
            for x0, y0, bw, bh in boxes:
                x1, x2 = max(0, x0-left), min(size, x0+bw-left)
                y1, y2 = max(0, y0-top), min(size, y0+bh-top)
                if min(x2-x1, y2-y1)*96/size >= 4:
                    visible.append(tuple(v*96/size for v in (x1, y1, x2-x1, y2-y1)))
            if visible:
                held.add(digest)
                yield crop, visible
