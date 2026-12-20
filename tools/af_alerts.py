# SPDX-License-Identifier: GPL-3.0-only
"""Measure weaker score floors on exactly the same stationary controls."""
import argparse
import json
from pathlib import Path
import tempfile

from tools.af_specialize import predictor
from tools.bird_refine import local_search
from tools.run_af_stream import engine, static_controls

# Same acquisition candidates as AF_OPTIMIZATION.md.
CANDIDATES = {"bird": ("student", .20), "animal": ("baseline", .34),
              "vehicle": ("baseline", .42)}


def alert_counts(models, voc_test):
    report = {}
    with tempfile.TemporaryDirectory() as tmp:
        step, size = engine(Path(tmp))
        for mode, (name, floor) in CANDIDATES.items():
            graph = (models/(mode+"128")/(name+".onnx")).read_bytes()
            report[mode] = {}
            for threshold in (floor, .10):
                predict = predictor(graph, mode, threshold, threads=1)
                if mode != "vehicle":
                    predict = local_search(predict, (.5, .5))
                report[mode][threshold] = static_controls(voc_test, predict, step, size, 2, mode)
    return report


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--models", type=Path, required=True)
    p.add_argument("--voc-test", type=Path, required=True)
    print(json.dumps(alert_counts(**vars(p.parse_args())), indent=2))
