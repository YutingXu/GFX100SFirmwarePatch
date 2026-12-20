# SPDX-License-Identifier: GPL-3.0-only
"""Train a crop-only head and visible-eye localizer on the CUB 2011 split."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image
import torch
from torch import nn


def network():
    blocks = []
    channels = 3
    for width, stride in [(12, 2), (20, 2), (24, 1), (32, 1), (32, 1), (32, 1)]:
        blocks.extend([nn.Conv2d(channels, width, 3, stride, 1, bias=False),
                       nn.BatchNorm2d(width), nn.ReLU()])
        channels = width
    return nn.Sequential(*blocks, nn.Conv2d(channels, 2, 1))


def crop(image, box):
    x, y, w, h = box
    edges = tuple(round(t) for t in (x-.1*w, y-.1*h, x+1.1*w, y+1.1*h))
    patch = image.crop(edges).resize((80, 80), Image.Resampling.BILINEAR)
    l, t, r, b = edges
    return np.asarray(patch), np.array([l, t]), np.array([r-l, b-t])


def records(root):
    names = dict(line.split() for line in (root/"images.txt").read_text().splitlines())
    split = dict(line.split() for line in (root/"train_test_split.txt").read_text().splitlines())
    parts = {key: {} for key in names}
    for line in (root/"parts/part_locs.txt").read_text().splitlines():
        key, part, x, y, visible = line.split()
        if int(visible):
            parts[key][int(part)] = (float(x)-1, float(y)-1)
    for line in (root/"bounding_boxes.txt").read_text().splitlines():
        key, *box = line.split()
        x, y, w, h = map(float, box)
        yield root/"images"/names[key], (x-1, y-1, w, h), parts[key], int(split[key])


def landmarks(parts):
    head = [parts[p] for p in (2, 5, 6, 10, 15) if p in parts]
    eyes = [parts[p] for p in (7, 11) if p in parts]
    missing = [-10000, -10000]
    return np.array([np.mean(head, axis=0) if len(head) >= 2 else missing,
                     *(eyes+[missing, missing])[:2]])


def prepare(root):
    images, labels, train = [], [], []
    for path, box, parts, split in records(root):
        with Image.open(path) as im:
            pixels, offset, size = crop(im.convert("RGB"), box)
        images.append(pixels)
        labels.append((landmarks(parts)-offset)/size)
        train.append(split)
    return torch.tensor(np.stack(images)), torch.tensor(np.stack(labels)).float(), torch.BoolTensor(train)


def grid():
    return torch.stack(torch.meshgrid(*[(torch.arange(20)+.5)/20]*2, indexing="xy"), -1)


def targets(points):
    dist = (grid()[None, None] - points[:, :, None, None]).square().sum(-1)
    return torch.stack([(-dist[:, 0]/.009).exp(), (-dist[:, 1:].amin(1)/.0032).exp()], 1)


def forward(net, pixels):
    return net(pixels.permute(0, 3, 1, 2).float()/127.5-1)


def decode(logits):
    scores = logits.sigmoid()
    head = grid().flatten(0, 1)[scores[:, 0].flatten(1).argmax(1)]
    within = (grid()-head[:, None, None]).square().sum(-1) <= .2**2
    eye_scores = scores[:, 1]*within
    conf, idx = eye_scores.flatten(1).max(1)
    return head, grid().flatten(0, 1)[idx], conf


@torch.no_grad()
def evaluate(net, pixels, points):
    pred = torch.cat([forward(net, b) for b in pixels.split(128)])
    head, eye, conf = decode(pred)
    has_head = points[:, 0, 0] > -1
    visible = points[:, 1, 0] > -1
    head_error = (head-points[:, 0]).norm(dim=-1)
    errors = lambda xy: (xy[:, None]-points[:, 1:]).norm(dim=-1).amin(1)
    return dict(crops=len(points), heads=int(has_head.sum()), head10=int((head_error <= .1).sum()),
                visible=int(visible.sum()), center05=int((errors(torch.full_like(eye, .5)) <= .05).sum()),
                eye05=int((errors(eye) <= .05).sum()), eye10=int((errors(eye) <= .1).sum()),
                confident=int((conf >= .5).sum()), confident05=int(((conf >= .5) & (errors(eye) <= .05)).sum()),
                hidden_fires=int(((conf >= .5) & ~visible).sum()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cub", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--epochs", type=int, default=20)
    args = parser.parse_args()
    torch.set_num_threads(4)
    torch.manual_seed(243)
    x, y, train = prepare(args.cub)
    net = network().to(memory_format=torch.channels_last)
    optimizer = torch.optim.AdamW(net.parameters(), lr=.003)
    schedule = torch.optim.lr_scheduler.CosineAnnealingLR(optimizer, args.epochs)
    ids = train.nonzero().flatten()
    for epoch in range(args.epochs):
        net.train()
        for ix in ids[torch.randperm(len(ids))].split(96):
            pixels, points = x[ix], y[ix]
            flip = torch.rand(len(ix)) < .5
            pixels[flip] = pixels[flip].flip(2)
            points[flip, :, 0] = 1-points[flip, :, 0]
            logits = forward(net, pixels)
            target = targets(points)
            loss = (nn.functional.binary_cross_entropy_with_logits(
                logits, target, reduction="none")*(1+12*target)).mean()
            optimizer.zero_grad()
            loss.backward()
            optimizer.step()
        schedule.step()
        print(epoch+1, float(loss.detach()), flush=True)
    torch.save(net.state_dict(), args.output)
    print(json.dumps(evaluate(net.eval(), x[~train], y[~train]), indent=2))


if __name__ == "__main__":
    main()
