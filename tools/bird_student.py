# SPDX-License-Identifier: GPL-3.0-only
"""Distill the selected 320 reference into lower-resolution classification filters."""
import argparse
from pathlib import Path

import numpy as np
import onnx
from onnx import numpy_helper as nh
import onnxruntime as ort
from PIL import Image

from tools.af_specialize import CLASSES, STRIDES, REFERENCE, conv_macs
from tools.bird_coco import selections
from tools.bench_subject_cnn import MODES, voc_labels


def resize_graph(model, side, mode="bird"):
    if side not in (128, 192):
        raise ValueError("Unsupported input side")
    meta = {p.key: p.value for p in model.metadata_props}
    if mode not in CLASSES or meta.get("subject") != mode or meta.get("base_sha256") != REFERENCE:
        raise ValueError(f"Expected the 320 {mode} reference")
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


def transfer(teacher, student, paths, mode="bird"):
    """Fit independent class residuals with bounded memory. Freeze all box filters."""
    for net in (teacher, student):
        if {v.key: v.value for v in net.metadata_props}.get("subject") != mode:
            raise ValueError("Mismatched subject for transfer")
    large, small = session(teacher), session(student, True)
    init = {v.name: v for v in student.graph.initializer}
    stats = {}
    classes = len(CLASSES[mode])
    for path in paths:
        with Image.open(path) as src:
            im = src.convert("RGB")
        ref, low = large(im), small(im)
        for i in range(len(STRIDES)):
            # Each class has different active locations. Do not collapse the group.
            for cls in range(classes):
                logits = low[i][0, cls]
                maps = [out[0, cls] for out in ref[i:i+2]]
                if logits.max() <= -4 and all(x.max() <= -4 for x in maps):
                    continue
                target = np.maximum.reduce([np.asarray(Image.fromarray(x).resize(
                    logits.shape, Image.Resampling.BILINEAR)) for x in maps])
                keep = np.maximum(logits, target) > -4
                if not keep.any():
                    continue
                x = low[i+4][0].transpose(1, 2, 0)[keep]
                x = np.column_stack((x, np.ones(len(x))))
                residual = np.clip(target[keep]-logits[keep], -2, 2)
                if (i, cls) not in stats:
                    dim = x.shape[1]
                    stats[i, cls] = [np.zeros((dim, dim)), np.zeros(dim), 0]
                entry = stats[i, cls]
                entry[0] += x.T@x
                entry[1] += x.T@residual
                entry[2] += len(x)
    if not stats:
        raise ValueError("No active training sites")
    for (i, cls), (gram, rhs, count) in stats.items():
        delta = np.linalg.solve(gram + count*.05*np.eye(len(rhs)), rhs)
        for k, values in (("weight", delta[:-1]), ("bias", delta[-1:])):
            v = init[f"head.gfl_cls.{i}.{k}"]
            a = nh.to_array(v).copy()
            a[cls:cls+1] += .5*values.reshape(a[cls:cls+1].shape)
            v.CopyFrom(nh.from_array(a, v.name))
    onnx.checker.check_model(student)
    return [[stats[i, cls][2] if (i, cls) in stats else 0 for cls in range(classes)]
            for i in range(len(STRIDES))]


def voc_training_images(voc, voc12, mode):
    for root in (voc, voc12):
        ids = (root/"ImageSets/Main/train.txt").read_text().split()
        if not ids or len(ids) != len(set(ids)):
            raise ValueError("Expected unique training IDs")
        for key in ids:
            if root == voc or any(cls in MODES[mode][1] for cls, _ in
                                  voc_labels(root/"Annotations"/f"{key}.xml")):
                yield root/"JPEGImages"/f"{key}.jpg"


def training_images(coco, coco128, voc):
    for path, _ in selections(coco, coco128, "train"):
        yield path
    ids = (voc/"ImageSets/Main/train.txt").read_text().split()
    for key in ids:
        if not any(cls == 1 for cls, _ in voc_labels(voc/"Annotations"/f"{key}.xml")):
            yield voc/"JPEGImages"/f"{key}.jpg"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=MODES, default="bird")
    for field in ("coco", "coco128", "voc12"):
        parser.add_argument("--"+field, type=Path)
    for field in ("reference", "voc", "out"):
        parser.add_argument("--"+field, type=Path, required=True)
    parser.add_argument("--side", type=int, default=128)
    args = parser.parse_args()
    if args.mode == "bird":
        if not args.coco or not args.coco128:
            parser.error("Bird requires --coco and --coco128")
        paths = list(training_images(args.coco, args.coco128, args.voc))
    else:
        if not args.voc12:
            parser.error("Animal and Vehicle require --voc12")
        paths = list(voc_training_images(args.voc, args.voc12, args.mode))
    args.out.mkdir(exist_ok=False)
    teacher = onnx.load(args.reference)
    student = resize_graph(onnx.load(args.reference), args.side, args.mode)
    onnx.save(student, args.out/"baseline.onnx")
    print("Conv MACs", conv_macs(student.SerializeToString()), flush=True)
    print("Training images", len(paths), flush=True)
    print("Active sites per scale and class", transfer(teacher, student, paths, args.mode))
    onnx.save(student, args.out/"student.onnx")
