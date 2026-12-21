# SPDX-License-Identifier: GPL-3.0-only
"""Run recognition on demand, then replay the same timestamped events on XP4."""
import argparse
import ctypes as ct
from collections import Counter
import io
import json
from pathlib import Path
import statistics
import subprocess
import tempfile
import time
from zipfile import ZipFile

from tools.af_specialize import predictor
from tools.bench_subject_cnn import DETECTION, Detector, MODES
from tools.bird_reference import negatives, normalized
from tools.replay_af_follow import SEQUENCES, SOURCE, frames, iou, rectangle

Input, Reply, Display = (ct.c_uint32 * n for n in (5, 47, 13))
SOURCES = ["pro_af_stream.c", "pro_af_follow.c", "pro_af_shift.c"]


def engine(folder, *, shift_source=None):
    path = folder / "stream.so"
    sources = [shift_source if shift_source and name == "pro_af_shift.c" else SOURCE.parent/name
               for name in SOURCES]
    subprocess.run(["clang", "-O3", "-std=c11", "-shared", "-fPIC",
                    "-I", SOURCE.parent, *sources, "-o", path], check=True)
    lib = ct.CDLL(str(path))
    lib.gfx_af_stream_bytes.restype = ct.c_uint32
    step = lib.gfx_af_stream_step
    step.argtypes = [ct.c_void_p, Input, ct.c_char_p, ct.c_void_p, Display]
    step.restype = None
    return step, lib.gfx_af_stream_bytes()


def recognizer(path, mode):
    if path.suffix.lower() == ".onnx":
        return predictor(path.read_bytes(), mode)
    import numpy as np
    net = Detector(path.read_bytes(), mode, packed=True)

    def run(image):
        pixels = np.asarray(image.convert("L"))
        grid = np.arange(96)
        sample = pixels[grid[:, None]*image.height//96, grid*image.width//96]
        return [(s, (x, y, w, h)) for x, y, w, h, s, _, _ in
                DETECTION.iter_unpack(net.run(sample.tobytes()))]
    return run


def verify_arm(runner, folder, events, worker=None):
    from tools.bench_af_stream import compile_arm, run_arm, STATE, INPUT, OUTPUT, MODEL
    batch = folder / "replay.c"
    batch.write_text("""
#include "pro_af_stream.h"
typedef struct { AfInput in; AfReply reply; uint8_t luma[AF_LUMA_BYTES]; } Event;
void replay(AfStream *s, const Event *rows, AfDisplay *out, unsigned n) {
    for (unsigned i=0; i<n; ++i) {
        const AfReply *r = &rows[i].reply;
        gfx_af_stream_step(s, &rows[i].in, rows[i].luma, r->ticket ? r : 0, out+i);
    }
}
""")
    if worker:
        batch = Path(__file__).resolve().with_name("af_arm_replay.c")
        entries = compile_arm(folder, [batch, *SOURCES, "pro_subject_cnn.c", "pro_af_worker.c"],
                              ["-DGFX_SUBJECT_SPECIALIST_BENCH", "-DGFX_SUBJECT_PACKED_BENCH"])
        (folder / "model").write_bytes(worker.read_bytes())
    else:
        entries = compile_arm(folder, [batch, *SOURCES])
    counts = {}
    for name, rows in events.items():
        (folder / "events").write_bytes(b"".join(x for x, _ in rows))
        expected = b"".join(y for _, y in rows)
        if (folder / "events").stat().st_size > 0x200000:
            raise ValueError("Clip exceeds replay arena")
        args = [STATE, INPUT, OUTPUT]
        files = [(INPUT, "events")]
        if worker:
            args.append(MODEL)
            files.append((MODEL, "model"))
        result = run_arm(runner, folder, entries["replay"], [*args, len(rows)], files,
                         [(OUTPUT, len(expected), "markers")], limit=200000000)
        if worker and result["r0"]:
            raise RuntimeError("ARM worker failure")
        if (folder / "markers").read_bytes() != expected:
            raise RuntimeError(f"ARM stream mismatch in {name}")
        counts[name] = result["avg_instructions"]
    return counts


def replay(archive, name, predict, step, size, delay, worker=False, *, cropper=None,
           full_until_lock=False, mode=3, adaptive=False, clip=None, search=None):
    from PIL import Image
    state = (ct.c_uint32 * ((size+3)//4))()
    pending, events, timings, trace = {}, [], [], []
    stats = Counter(frames=0, requests=0, received=0, expired=0, shown=0,
                    matches=0, shifted=0, accepted=0)
    if mode not in (3, 4, 5):
        raise ValueError("Expected a selected subject mode")
    if search is not None and (worker or cropper or adaptive or full_until_lock):
        raise ValueError("Custom search owns host crop and model selection")
    if worker and (cropper or adaptive):
        raise ValueError("ARM worker consumes full frames")
    source = frames(archive, name) if clip is None else clip
    for i, sample in enumerate(source):
        truth, gray = sample[:2]
        if not i:
            tap = truth[:2]
        now = i*40
        inp, out = Input(now, mode, *tap, 0), Display()
        luma = Image.fromarray(gray).resize((128, 128), Image.Resampling.BILINEAR).tobytes()
        reply = pending.pop(i, None)
        step(state, inp, luma, reply, out)
        if worker:
            import numpy as np
            grid = np.arange(96)
            y96 = gray[grid[:, None]*gray.shape[0]//96, grid*gray.shape[1]//96]
            event = bytes(inp)+luma+y96.tobytes()
        else:
            event = bytes(inp)+bytes(reply or Reply())+luma
        events.append((event, bytes(out)))
        request, received, expired, _, shown, age, shifts, accepted = out[:8]
        if request:
            if clip is None:
                key = f"DAVIS/JPEGImages/480p/{name}/{i:05}.jpg"
                with Image.open(io.BytesIO(archive.read(key))) as im:
                    image = im.convert("RGB")
            else:
                image = sample[2]
            start = time.perf_counter_ns()
            point = out[8:10] if shown else tap
            detector = predict
            if cropper and (shown or not full_until_lock):
                center = point[0]/4096, point[1]/4096
                if adaptive and shown:
                    fraction = min(1., max(.5, 2*max(out[10:12])/4096))
                    if fraction < 1:
                        detector = cropper(predict, center, fraction)
                else:
                    detector = cropper(predict, center)
            if search is not None:
                results = search(image, now, tap, out[8:] if shown else None)
            else:
                results = detector(image)
            boxes = [normalized(p, s) for s, p in results]
            timings.append((time.perf_counter_ns()-start)/1e6)
            pending[i+delay] = Reply(request, now, mode, *tap, 0, len(boxes),
                                     *(x for box in boxes for x in box))
        ok = bool(shown) and iou(rectangle(truth), rectangle(out[8:])) >= .5
        stats.update(frames=1, requests=bool(request), received=bool(received), expired=bool(expired),
                     shown=shown, matches=ok, shifted=shifts, accepted=accepted)
        trace.append(dict(ms=now, request=request, received=received, expired=expired,
                          age=age if shown else None, correct=ok, shifts=shifts))
    return stats, events, timings, trace


def static_controls(root, predict, step, size, delay, mode="bird"):
    """Stationary false detections can survive two-hit confirmation."""
    from PIL import Image
    counts = Counter(scenes=0, triggered=0, marked=0)
    mode_id, classes = MODES[mode]
    for path, _ in negatives(root, 500, classes):
        with Image.open(path) as im:
            image = im.convert("RGB")
        boxes = [normalized(p, s) for s, p in predict(image)]
        counts["scenes"] += 1
        if not boxes:
            continue
        counts["triggered"] += 1
        state = (ct.c_uint32 * ((size+3)//4))()
        luma = image.convert("L").resize((128, 128), Image.Resampling.BILINEAR).tobytes()
        pending = {}
        for i in range(4+delay):
            inp, out = Input(40*i, mode_id, 2048, 2048, 0), Display()
            step(state, inp, luma, pending.pop(i, None), out)
            if out[0]:
                pending[i+delay] = Reply(out[0], *inp, len(boxes), *(x for box in boxes for x in box))
            if out[4]:
                counts["marked"] += 1
                break
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bird", type=Path, required=True)
    parser.add_argument("--davis", type=Path, required=True)
    parser.add_argument("--runner", type=Path)
    parser.add_argument("--delay", type=int, choices=(40, 80, 120), default=80, help="simulated ms")
    parser.add_argument("--trace", type=Path)
    parser.add_argument("--voc-test", type=Path, help="host-only center-point static controls")
    args = parser.parse_args()
    worker = args.bird if args.runner and args.bird.suffix.lower() == ".gscs" and args.delay == 80 else None
    predict = recognizer(args.bird, "bird")
    totals, events, timings, trace, clips = Counter(), {}, [], {}, {}
    with tempfile.TemporaryDirectory() as tmp, ZipFile(args.davis) as archive:
        folder = Path(tmp)
        step, size = engine(folder)
        for name in SEQUENCES:
            stats, events[name], times, trace[name] = replay(
                archive, name, predict, step, size, args.delay//40, bool(worker))
            totals.update(stats)
            timings.extend(times)
            clips[name] = stats
        report = dict(delay_ms=args.delay, stream_bytes=size, totals=totals, clips=clips,
                      host_median_ms=statistics.median(timings))
        if args.voc_test:
            report["static_controls"] = static_controls(args.voc_test, predict, step, size, args.delay//40)
        if args.runner:
            report["arm_stream_instructions"] = verify_arm(args.runner, folder, events, worker)
            report["arm_includes_inference"] = bool(worker)
    if args.trace:
        args.trace.write_text(json.dumps(trace, indent=2))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
