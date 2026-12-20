# SPDX-License-Identifier: GPL-3.0-only
"""Train independent one-target detectors on VOC2007 and export INT8."""
import argparse
import struct
import zlib
from pathlib import Path

import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

from tools.bench_subject_cnn import MODES, sample, voc_labels, voc_pairs

DIMS = (8, 16, 32, 48, 64, 64)


def model():
    def block(a, b, k, stride, groups=1):
        return nn.Sequential(nn.Conv2d(a, b, k, stride, k//2, groups=groups, bias=False),
                             nn.BatchNorm2d(b), nn.ReLU6())

    layers = [block(1, DIMS[0], 3, 2)]
    for i, (a, b) in enumerate(zip(DIMS, DIMS[1:])):
        layers.extend([block(a, a, 3, 2 if i < 3 else 1, a), block(a, b, 1, 1)])
    # One objectness logit and four box parameters. No classification branch.
    layers.append(nn.Conv2d(DIMS[-1], 5, 1))
    return nn.Sequential(*layers).to(memory_format=torch.channels_last)


def epoch_data(frames, boxes, pos, neg, rng):
    # Guarantee a useful number of positive examples even for the rarer bird mode.
    indices = rng.permutation(np.concatenate([rng.choice(pos, 1024), rng.choice(neg, 1024)]))
    n = len(indices)
    images = np.empty((n, 96, 96), dtype=np.float32)
    target = np.zeros((n, 6, 6, 5), dtype=np.float32)
    scales = rng.uniform(.78, 1.28, (n, 1))
    shift = rng.uniform(-13, 13, (n, 2)) + 48*(1-scales)
    flip = rng.random(n) < .5
    grid = np.arange(96) + .5
    xx = np.floor((grid - shift[:, :1])/scales).astype(int).clip(0, 95)
    yy = np.floor((grid - shift[:, 1:])/scales).astype(int).clip(0, 95)
    xx[flip] = 95 - xx[flip]
    images[:] = frames[indices[:, None, None], yy[:, :, None], xx[:, None, :]]
    for j, i in enumerate(indices):
        dx, dy = shift[j]
        s = scales[j, 0]
        for x, y, w, h in boxes[i]:
            if flip[j]:
                x = 96-x-w
            x, y, w, h = x*s+dx, y*s+dy, w*s, h*s
            l, t, r, b = max(0, x), max(0, y), min(96, x+w), min(96, y+h)
            if r-l < 4 or b-t < 4:
                continue
            cx, cy = (l+r)/2, (t+b)/2
            gx, gy = int(cx//16), int(cy//16)
            target[j, gy, gx] = [1, (cx-8-16*gx)/8, (cy-8-16*gy)/8, (r-l-24)/36, (b-t-24)/36]
    x = torch.from_numpy(images).unsqueeze(1)/128 - 1
    x = x * torch.empty(n, 1, 1, 1).uniform_(.75, 1.25) + torch.empty(n, 1, 1, 1).uniform_(-.18, .18)
    return x.clamp(-1, 1), torch.from_numpy(target)


def loss(prediction, truth):
    out = prediction.permute(0, 2, 3, 1)
    z, pos = out[..., 0], truth[..., 0]
    prob = z.sigmoid()
    obj = pos*F.softplus(-z)*(1-prob)**2*3 + (1-pos)*F.softplus(z)*prob**2
    loc = F.smooth_l1_loss(out[..., 1:], truth[..., 1:], beta=.22, reduction="none").sum(-1)
    return (obj + 1.25*loc*pos).sum()/pos.sum().clamp(min=1)


@torch.no_grad()
def export(net, mode):
    weights, biases, mults, shifts = [], [], [], []
    prev = 1/128
    for layer in net:
        if isinstance(layer, nn.Conv2d):
            scale = torch.tensor([24, 64, 64, 64, 64])
            w, b = layer.weight*scale[:, None, None, None], layer.bias*scale
            b[0] += 24
            dst = 1.
        else:
            conv, bn, _ = layer
            scale = bn.weight / torch.sqrt(bn.running_var + bn.eps)
            w = conv.weight*scale[:, None, None, None]
            b = bn.bias - bn.running_mean*scale
            dst = 6/127
        src = w.numpy().reshape(len(b), -1).astype(float)
        step = np.maximum(np.abs(src).max(axis=1)/127, 1e-8)
        weights.append(np.rint(src/step[:, None]).astype("i1").tobytes())
        biases.extend(np.rint(b.numpy()/(prev*step)).astype(int))
        for s in prev*step/dst:
            if not 0 < s < 1:
                raise ValueError("Weight scale out of range")
            shift = min(30, int(np.floor(-np.log2(s))))
            shifts.append(shift)
            mults.append(min(2**31-1, round(s*2**(31+shift))))
        prev = dst
    body = struct.pack("<HH4B6BbBI28x", 96, 96, 6, 6, 1, 5, *DIMS, 24, 45, mode)
    body += b"".join(weights) + np.array(biases+mults, dtype="<i4").tobytes()
    body += bytes(shifts) + bytes((-len(shifts)) % 4)
    return struct.pack("<4sIII", b"GSCS", 1, len(body)+16, zlib.crc32(body)) + body


def training_data(root):
    ids = (root / "ImageSets/Main/train.txt").read_text().split()
    val = {image.stem for image, _ in voc_pairs(root)}
    if (len(ids) != 2501 or len(set(ids)) != len(ids) or val.intersection(ids)
            or not all(i.isdigit() for i in ids)):
        raise ValueError("Expected 2,501 distinct train IDs disjoint from validation")
    frames = np.empty((len(ids), 96, 96), dtype=np.uint8)
    labels = []
    for i, key in enumerate(ids):
        pixels = sample(root / f"JPEGImages/{key}.jpg")
        frames[i] = np.frombuffer(pixels, dtype=np.uint8).reshape(96, 96)
        labels.append(voc_labels(root / f"Annotations/{key}.xml"))
    return frames, labels


def train(frames, labels, output, name, epochs):
    mode, classes = MODES[name]
    torch.manual_seed(2026+mode)
    rng = np.random.default_rng(2026+mode)
    boxes = [sorted([b for c, b in row if c in classes], key=lambda a: a[2]*a[3]) for row in labels]
    pos = np.array([i for i, row in enumerate(boxes) if row])
    neg = np.array([i for i, row in enumerate(boxes) if not row])
    device = "mps" if torch.backends.mps.is_available() else "cpu"
    print(name, device, len(pos), "positive images", len(neg), "negatives")
    net = model().to(device)
    opt = torch.optim.AdamW(net.parameters(), lr=.004)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, epochs, eta_min=.0004)
    for e in range(epochs):
        x, y = epoch_data(frames, boxes, pos, neg, rng)
        losses = []
        for a, b in zip(x.to(device).split(64), y.to(device).split(64)):
            opt.zero_grad(set_to_none=True)
            value = loss(net(a), b)
            value.backward()
            opt.step()
            losses.append(value.detach())
        sched.step()
        if (e+1) % 10 == 0:
            print(name, e+1, torch.stack(losses).mean().item())
    blob = export(net.cpu().eval(), mode)
    (output / f"{name}.gscs").write_bytes(blob)
    print(name, len(blob), "bytes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--voc2007", type=Path, required=True, help="Extracted VOCdevkit/VOC2007")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mode", choices=MODES)
    parser.add_argument("--epochs", type=int, default=60)
    args = parser.parse_args()
    if args.epochs < 1:
        parser.error("--epochs must be positive")
    torch.set_num_threads(4)
    images, annotations = training_data(args.voc2007)
    args.output.mkdir(exist_ok=True, parents=True)
    for subject in [args.mode] if args.mode else MODES:
        train(images, annotations, args.output, subject, args.epochs)
