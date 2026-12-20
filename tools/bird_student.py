# SPDX-License-Identifier: GPL-3.0-only
"""Distill the 320 Bird reference into the class filters of a lower resolution graph."""
import argparse
from pathlib import Path

import numpy as np
import onnx
from onnx import numpy_helper as nh, helper
import onnxruntime as ort
from PIL import Image

from tools.af_specialize import STRIDES, REFERENCE, conv_macs
from tools.bird_coco import selections
from tools.bench_subject_cnn import voc_labels


def resize_graph(model, side):
    if side not in (128, 192):
        raise ValueError("Unsupported input side")
    meta = {p.key: p.value for p in model.metadata_props}
    if meta.get("subject") != "bird" or meta.get("base_sha256") != REFERENCE:
        raise ValueError("Expected the 320 Bird reference")
    graph = model.graph
    for info, stride in zip([graph.input[0], *graph.output], [1, *STRIDES], strict=True):
        for dim in info.type.tensor_type.shape.dim[2:]:
            if dim.dim_value != 320//stride:
                raise ValueError("Unexpected shape")
            dim.dim_value = side//stride
    shapes = {n.input[1] for n in graph.node if n.op_type == "Reshape"}
    for v in graph.initializer:
        if v.name in shapes:
            shape = nh.to_array(v).copy()
            shape[-2:] = shape[-2:]*side//320
            v.CopyFrom(nh.from_array(shape, v.name))
    onnx.checker.check_model(model)
    return model


def session(model, features=False):
    if features:
        model = onnx.shape_inference.infer_shapes(model)
        graph = model.graph
        infos = {p.name: p for p in graph.value_info}
        for i in range(4):
            node, = [n for n in graph.node if n.op_type == "Conv" and
                     n.input[1] == f"head.gfl_cls.{i}.weight"]
            graph.output.append(infos[node.input[0]])
    opts = ort.SessionOptions()
    opts.intra_op_num_threads = 1
    opts.log_severity_level = 3
    net = ort.InferenceSession(model.SerializeToString(), opts, providers=["CPUExecutionProvider"])
    inp, = net.get_inputs()

    def run(im):
        data = np.array(im.resize(tuple(inp.shape[2:]), Image.Resampling.BILINEAR))[:, :, ::-1]
        x = (data-[103.53, 116.28, 123.675])/[57.375, 57.12, 58.395]
        return net.run(None, {inp.name: x.astype("f").transpose(2, 0, 1)[None]})
    return run


def transfer(teacher, student, paths):
    """Fit regularized residual logits at active sites. Preserve all localization filters."""
    large, small = session(teacher), session(student, True)
    data = [[] for _ in STRIDES]
    for path in paths:
        with Image.open(path) as src:
            im = src.convert("RGB")
        ref, low = large(im), small(im)
        for i in range(4):
            logits = low[i][0, 0]
            # Larger input puts a given object on a coarser pyramid level.
            target = np.maximum.reduce([np.asarray(Image.fromarray(out[0, 0]).resize(
                logits.shape, Image.Resampling.BILINEAR)) for out in ref[i:i+2]])
            keep = np.maximum(logits, target) > -4.
            if keep.any():
                x = low[i+4][0].transpose(1, 2, 0)[keep]
                data[i].append(np.column_stack((x, np.ones(len(x)), logits[keep], target[keep])))
    init = {v.name: v for v in student.graph.initializer}
    for i, rows in enumerate(data):
        if not rows:
            continue
        samples = np.concatenate(rows)
        x = samples[:, :-2]
        residual = np.clip(samples[:, -1]-samples[:, -2], -2, 2)
        delta = np.linalg.solve(x.T@x+len(x)*.05*np.eye(x.shape[1]), x.T@residual)
        for k, values in (("weight", delta[:-1]), ("bias", delta[-1:])):
            v = init[f"head.gfl_cls.{i}.{k}"]
            a = nh.to_array(v).copy()
            a[0:1] += .5*values.reshape(a[0:1].shape)
            v.CopyFrom(nh.from_array(a, v.name))
    onnx.checker.check_model(student)


def training_images(coco, coco128, voc):
    for path, _ in selections(coco, coco128, "train"):
        yield path
    ids = (voc/"ImageSets/Main/train.txt").read_text().split()
    for key in ids:
        if not any(cls == 1 for cls, _ in voc_labels(voc/"Annotations"/f"{key}.xml")):
            yield voc/"JPEGImages"/f"{key}.jpg"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("reference", "coco", "coco128", "voc", "out"):
        parser.add_argument("--"+field, type=Path, required=True)
    parser.add_argument("--side", type=int, default=128)
    args = parser.parse_args()
    args.out.mkdir(exist_ok=False)
    teacher = onnx.load(args.reference)
    student = resize_graph(onnx.load(args.reference), args.side)
    onnx.save(student, args.out/"baseline.onnx")
    print("Conv MACs", conv_macs(student.SerializeToString()), flush=True)
    paths = list(training_images(args.coco, args.coco128, args.voc))
    print("Training images", len(paths), flush=True)
    transfer(teacher, student, paths)
    onnx.save(student, args.out/"student.onnx")
