# SPDX-License-Identifier: GPL-3.0-only
"""Train a small cached appearance descriptor per AF mode on VOC train boxes."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image
import torch
from torch import nn
from torch.nn import functional as F

from tools.bench_subject_cnn import MODES
from tools.eval_af_students import records


def patch(image, box):
    """Box coordinates use the detector's 96-unit frame."""
    x, y, w, h = box
    edges = (x*image.width/96, y*image.height/96,
             (x+w)*image.width/96, (y+h)*image.height/96)
    return np.asarray(image.resize((32, 32), Image.Resampling.BILINEAR, box=(
        max(0., edges[0]), max(0., edges[1]),
        min(float(image.width), edges[2]), min(float(image.height), edges[3]))))


def pixels(patches):
    return torch.from_numpy(np.stack(patches)).permute(0, 3, 1, 2).float()/128-1


def dataset(roots, split, mode):
    samples = []
    for root in roots:
        for path, boxes in records(root, split, mode):
            if boxes:
                with Image.open(path) as src:
                    rgb = src.convert("RGB")
                    samples.extend(patch(rgb, b) for b in boxes if min(b[2:]) >= 3)
    if not samples:
        raise ValueError("No eligible crops")
    return pixels(samples)


def fake_weight(w):
    step = w.detach().abs().flatten(1).amax(1).clamp_min(1e-8).view(-1, 1, 1, 1)/127
    rounded = (w/step).round().clamp(-127, 127)*step
    return w + (rounded-w).detach()


class Descriptor(nn.Module):
    def __init__(self, wide=False):
        super().__init__()
        widths = [3, 8, 16, 24, 32]
        if wide:
            widths[1:] = [v*2 for v in widths[1:]]
        self.layers = nn.ModuleList([
            nn.Sequential(nn.Conv2d(a, b, 3, 2, 1, bias=False), nn.BatchNorm2d(b))
            for a, b in zip(widths, widths[1:])])
        self.out = nn.Conv2d(widths[-1], 16, 1, bias=False)
        self.quant = False

    def forward(self, x):
        for conv, bn in self.layers:
            y = F.conv2d(x, fake_weight(conv.weight), stride=2, padding=1) if self.quant else conv(x)
            x = F.relu6(bn(y))
            if self.quant:
                x = torch.fake_quantize_per_tensor_affine(x, 6/127, 0, 0, 127)
        x = x.mean((2, 3), keepdim=True)
        z = F.conv2d(x, fake_weight(self.out.weight)) if self.quant else self.out(x)
        return F.normalize(z.flatten(1), dim=1)


@torch.no_grad()
def prune(teacher):
    """Retain half the channels per stage, keeping input indices aligned."""
    net = Descriptor()
    prev = torch.arange(3)
    for (conv, bn), (src, norm) in zip(net.layers, teacher.layers, strict=True):
        chosen = norm.weight.abs().topk(conv.out_channels).indices
        conv.weight.copy_(src.weight[chosen][:, prev])
        for key in ("weight", "bias", "running_mean", "running_var"):
            getattr(bn, key).copy_(getattr(norm, key)[chosen])
        prev = chosen
    net.out.weight.copy_(teacher.out.weight[:, prev])
    return net


def view(x):
    n = len(x)
    theta = torch.zeros(n, 2, 3)
    theta[:, 0, 0] = torch.where(torch.rand(n) > .5, 1., -1.)*torch.empty(n).uniform_(.80, 1.15)
    theta[:, 1, 1].uniform_(.80, 1.15)
    theta[:, :, 2].uniform_(-.14, .14)
    x = F.grid_sample(x, F.affine_grid(theta, x.shape, align_corners=False),
                      padding_mode="border", align_corners=False)
    return (x*torch.empty(n, 1, 1, 1).uniform_(.85, 1.15)
            + torch.empty(n, 1, 1, 1).uniform_(-.12, .12)).clamp(-1, 1)


def fit(net, data, epochs, teacher=None, quant=False):
    opt = torch.optim.AdamW(net.parameters(), lr=.002)
    net.train()
    for epoch in range(epochs):
        net.quant = quant and epoch >= epochs//2
        for _ in range(16):
            batch = data[torch.randperm(len(data))[:64]]
            x = torch.cat((view(batch), view(batch)))
            z = net(x)
            a, b = z.chunk(2)
            logits = a @ b.T / .08
            ids = torch.arange(len(a))
            loss = (F.cross_entropy(logits, ids)+F.cross_entropy(logits.T, ids))/2
            if teacher is not None:
                with torch.no_grad():
                    ref = teacher(x)
                loss += 2*(1-(z*ref).sum(1)).mean()
            opt.zero_grad(set_to_none=True)
            loss.backward()
            opt.step()
    return net.eval()


@torch.no_grad()
def retrieval(net, data):
    # A proxy task. Real temporal correspondence is evaluated separately.
    torch.manual_seed(910)
    correct = total = 0
    for x in data.split(64):
        if len(x) != 64:
            continue
        pred = net(view(x)) @ net(view(x)).T
        correct += int((pred.argmax(1) == torch.arange(len(x))).sum())
        total += len(x)
    return dict(hits=correct, crops=total)


def train(voc, voc12, mode, output, epochs):
    torch.set_num_threads(2)
    torch.manual_seed(2027+MODES[mode][0])
    data = dataset((voc, voc12), "train", mode)
    val = dataset((voc,), "val", mode)
    teacher = fit(Descriptor(True), data, epochs)
    report = dict(train=len(data), epochs=epochs, teacher=retrieval(teacher, val),
                  pruned=retrieval(prune(teacher).eval(), val))
    for name, distill, quant in (("plain", False, False), ("transfer", True, False),
                                 ("qat", True, True)):
        torch.manual_seed(546)
        model = fit(prune(teacher), data, epochs, teacher if distill else None, quant)
        report[name] = retrieval(model, val)
        if quant:
            path = output / (mode+".pt")
            with path.open("xb") as dest:
                torch.save(dict(mode=mode, weights=model.state_dict()), dest)
    return report


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("voc", "voc12", "output"):
        p.add_argument("--"+key, type=Path, required=True)
    p.add_argument("--mode", choices=MODES, required=True)
    p.add_argument("--epochs", type=int, default=12)
    args = p.parse_args()
    if args.epochs < 2:
        p.error("Need at least two epochs")
    args.output.mkdir(exist_ok=True, parents=True)
    print(json.dumps(train(**vars(args)), indent=2))
