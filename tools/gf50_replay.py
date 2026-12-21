# SPDX-License-Identifier: GPL-3.0-only
"""Check a local body RAM snapshot without exposing serial numbers."""
import argparse
import json
from pathlib import Path

BLOCKS = {"identity_128b": 128, "telemetry_86b": 96, "fbw_05548000": 8192,
          "opt_05528000": 8192, "opt_0552a000": 8192, "opt_05598000": 8192}


def inspect(root):
    manifest = json.loads((root/"gf50_f35_live_dump.json").read_text())
    data = {}
    for key, size in BLOCKS.items():
        meta = manifest["lens_"+key]
        raw = (root/f"gf50_lens_{key}.bin").read_bytes()
        if len(raw) != size or meta["size"] != size or meta["non_zero"] != sum(map(bool, raw)):
            raise ValueError(f"Snapshot mismatch in {key}")
        data[key] = raw
    lens = data["identity_128b"]
    optics = data["opt_05528000"]
    code, family = lens[:8].rstrip(b"\0"), lens[8:16]
    name = lens[16:80].split(b"\0")[0]
    if (name != b"GF50mmF3.5 R LM WR" or code != b"LR110A" or family != b"FSSNW010" or
            not optics.startswith(family) or not optics[11:].startswith(code+b"\0") or
            not data["fbw_05548000"].startswith(code+b"\0") or
            not optics[58:].startswith(name+b"\0") or not any(lens[80:88]) or
            optics[20:28] != lens[80:88]):
        raise ValueError("Inconsistent or unsupported lens")
    # Do not emit serials, raw RAM, the original record, or inferred motor limits.
    return dict(name=name.decode(), model_code=code.decode(), class_code=family.decode(),
                bytes=sum(map(len, data.values())), samples=1, motor_calibrated=False,
                telemetry_nonzero_offsets=[i for i, value in enumerate(data["telemetry_86b"]) if value])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    args = parser.parse_args()
    report = inspect(args.snapshot)
    print(json.dumps(report, indent=2))
