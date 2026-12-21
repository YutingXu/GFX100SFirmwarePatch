# SPDX-License-Identifier: GPL-3.0-only
"""Compare student acquisition with full frames and tracked AF-point crops."""
import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from tools.af_specialize import predictor
from tools.bird_coco import selections
from tools.bird_reference import photos
from tools.run_af_stream import engine, replay, static_controls, SEQUENCES


def local_search(model, point, fraction=.5):
    """Search a fraction of both axes around a normalized AF point."""
    if not 0 < fraction <= 1:
        raise ValueError("Invalid crop fraction")
    def detect(im):
        w, h = im.size
        cw, ch = max(1, int(w*fraction)), max(1, int(h*fraction))
        x = min(w-cw, max(0, round(w*point[0]-cw/2)))
        y = min(h-ch, max(0, round(h*point[1]-ch/2)))
        local = im.crop((x, y, x+cw, y+ch))
        return [(score, ((96*x+u*cw)/w, (96*y+v*ch)/h, a*cw/w, b*ch/h))
                for score, (u, v, a, b) in model(local)]
    return detect


def evaluate(args):
    records = selections(args.coco, args.coco128, "val")
    report = {}
    floors = json.loads(args.calibration.read_text()) if args.calibration else {}
    with TemporaryDirectory() as tmp, ZipFile(args.davis) as archive:
        step, size = engine(Path(tmp))
        for variant in ("baseline", "student"):
            floor = floors[variant]["threshold"] if floors else .35
            model = predictor((args.models/f"{variant}.onnx").read_bytes(), "bird", floor)
            for local in (False, True):
                key = variant+("_crop" if local else "")
                run = local_search(model, (.5, .5)) if local else model
                results = photos(records, {key: run})[key]
                results["threshold"] = floor
                results["controls"] = static_controls(args.voc_test, run, step, size, 2)
                clips = {}
                for name in SEQUENCES:
                    clips[name] = replay(archive, name, model, step, size, 2,
                                         cropper=local_search if local else None)[0]
                results["clips"] = clips
                report[key] = results
            report[variant+"_mixed"] = {"threshold": floor, "clips": {
                name: replay(archive, name, model, step, size, 2, cropper=local_search,
                             full_until_lock=True)[0] for name in SEQUENCES}}

    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("coco", "coco128", "voc-test", "models", "davis"):
        parser.add_argument("--"+flag, type=Path, required=True)
    parser.add_argument("--calibration", type=Path)
    print(json.dumps(evaluate(parser.parse_args()), indent=2))
