# SPDX-License-Identifier: GPL-3.0-only
"""Build offline, per-mode NanoDet references from a local pretrained model."""
import argparse
import hashlib
import math
from pathlib import Path

from tools.bench_subject_cnn import iou

# Contiguous COCO class indices. Match the existing GSCS evaluation groups.
CLASSES = {"bird": (14,), "animal": tuple(range(15, 24)), "vehicle": (2, 3, 4, 6)}
STRIDES = (8, 16, 32, 64)
REFERENCE = "4f12723cce3d48e47ca92cb925ba74d97a965c069208edca660bbb9f7ce2c610"


def conv_macs(blob):
    """Count convolution MACs only, with filter depth already adjusted for groups."""
    import onnx
    graph = onnx.shape_inference.infer_shapes(onnx.load_from_string(blob)).graph
    shapes = {v.name: tuple(d.dim_value for d in v.type.tensor_type.shape.dim)
              for v in [*graph.value_info, *graph.output]}
    weights = {v.name: tuple(v.dims) for v in graph.initializer}
    total = 0
    for node in graph.node:
        if node.op_type == "Conv":
            n, channels, h, w = shapes[node.output[0]]
            kernel = weights[node.input[1]]
            if n != 1 or channels != kernel[0] or min(h, w) <= 0:
                raise ValueError("Expected static single-image convolution")
            total += h*w*math.prod(kernel)
    return total


def specialize(path, mode):
    """Retain the selected class filters and all four 8-bin box distributions."""
    import onnx
    from onnx import helper, numpy_helper, TensorProto
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != REFERENCE:
        raise ValueError("Expected the NanoDet-Plus-m 320 export in BIRD_REFERENCE.md")
    model = onnx.load_from_string(raw)
    graph = model.graph
    rows = [*CLASSES[mode], *range(80, 112)]
    del graph.value_info[:]
    del graph.input[1:]
    del graph.output[:]
    params = {v.name: v for v in graph.initializer}
    for i, stride in enumerate(STRIDES):
        prefix = f"head.gfl_cls.{i}."
        node, = (n for n in graph.node if n.op_type == "Conv" and n.input[1] == prefix+"weight")
        for key in node.input[1:]:
            tensor = params[key]
            tensor.CopyFrom(numpy_helper.from_array(numpy_helper.to_array(tensor)[rows], key))
        graph.output.append(helper.make_tensor_value_info(
            node.output[0], TensorProto.FLOAT, [1, len(rows), 320//stride, 320//stride]))
    keep = {v.name for v in graph.output}
    nodes = []
    for node in reversed(graph.node):
        if keep.intersection(node.output):
            nodes.append(node)
            keep.update(node.input)
    del graph.node[:]
    graph.node.extend(reversed(nodes))
    del graph.initializer[:]
    graph.initializer.extend(v for k, v in params.items() if k in keep)
    helper.set_model_props(model, {"subject": mode, "base_sha256": REFERENCE})
    onnx.checker.check_model(model)
    return model.SerializeToString()


def predictor(blob, mode, threshold=.35, *, threads=2):
    """Return scored xywh boxes in the common 96-unit coordinate system."""
    import numpy as np
    import onnxruntime as ort
    from PIL import Image
    if not 0 < threshold < 1:
        raise ValueError("Invalid score floor")
    opts = ort.SessionOptions()
    opts.intra_op_num_threads = threads
    opts.log_severity_level = 3
    net = ort.InferenceSession(blob, opts, providers=["CPUExecutionProvider"])
    if net.get_modelmeta().custom_metadata_map.get("subject") != mode:
        raise ValueError("Model mode mismatch")
    name = net.get_inputs()[0].name
    width = net.get_inputs()[0].shape[-1]
    if width not in (128, 192, 320) or net.get_inputs()[0].shape != [1, 3, width, width]:
        raise ValueError("Expected a supported square input")
    classes = len(CLASSES[mode])

    def predict(image, *, per_scale=False):
        bgr = np.asarray(image.resize((width, width), Image.Resampling.BILINEAR))[:, :, ::-1]
        data = (bgr - [103.53, 116.28, 123.675]) / [57.375, 57.12, 58.395]
        outputs = net.run(None, {name: data.astype("f").transpose(2, 0, 1)[None]})
        levels = []
        for stride, raw in zip(STRIDES, outputs, strict=True):
            candidates = []
            side = width//stride
            if raw.shape != (1, classes+32, side, side):
                raise ValueError("Unexpected output dimensions")
            scores = 1/(1+np.exp(-raw[0, :classes].max(axis=0)))
            for y, x in zip(*np.where(scores >= threshold)):
                z = raw[0, classes:, y, x].reshape(4, 8)
                weights = np.exp(z-z.max(1, keepdims=True))
                l, t, r, b = weights @ np.arange(8) / weights.sum(1)
                left, top = max(0, x-l), max(0, y-t)
                rect = left, top, min(side, x+r)-left, min(side, y+b)-top
                candidates.append((float(scores[y, x])*1000, tuple(float(p*96/side) for p in rect)))
            levels.append(candidates)
        if per_scale:
            return levels
        candidates = [box for level in levels for box in level]
        boxes = []
        for score, box in sorted(candidates, reverse=True):
            if all(iou(box, prev) <= .45 for _, prev in boxes):
                boxes.append((score, box))
            if len(boxes) == 8:
                break
        return boxes
    return predict


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True, parents=True)
    for subject in CLASSES:
        data = specialize(args.reference, subject)
        predictor(data, subject)
        with (args.output / f"{subject}.onnx").open("xb") as fp:
            fp.write(data)
        print(subject, len(data), hashlib.sha256(data).hexdigest(), conv_macs(data), "Conv MACs")
