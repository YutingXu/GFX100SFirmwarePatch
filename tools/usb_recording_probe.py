"""Decode the GFX100S USB controller role or a held USB-C diagnostic log.

Accept a gfx100s_live_loop read-mem reply, a saved hw_read_mem reply or
a GFX100S 2.13 hardware snapshot. This tool does not open a USB connection.
SPDX-License-Identifier: GPL-2.0-only
"""

import argparse
import json
import struct
import sys


GLOBAL_BASE = 0xFFB0C100
GCTL = GLOBAL_BASE + 0x10
GHWPARAMS0 = GLOBAL_BASE + 0x40


def read_bytes(capture: dict, address: int, size: int) -> bytes:
    if not isinstance(capture, dict):
        raise ValueError("expected a JSON object")
    if "response" in capture:
        response = capture["response"]
        request = capture["args"]
        if (capture["name"] != "hw_read_mem" or response["isError"] is not False
                or int(request["address"], 16) != address or request["size"] != size):
            raise ValueError("failed or mismatched hardware read")
        blocks = response["content"]
        if not isinstance(blocks, list) or len(blocks) != 1 or blocks[0]["type"] != "text":
            raise ValueError("expected a single hardware reply")
        capture = json.loads(blocks[0]["text"])
        if not isinstance(capture, dict):
            raise ValueError("expected a JSON hardware reply")
    if "size" in capture or "hex" in capture:
        if "length" in capture or "data_hex" in capture:
            raise ValueError("ambiguous read format")
        length, payload = capture["size"], capture["hex"]
    else:
        length, payload = capture["length"], capture["data_hex"]
    if int(capture["address"], 16) != address or length != size:
        raise ValueError(f"expected a {size}-byte read at {address:#x}")
    data = bytes.fromhex(payload)
    if len(data) != size:
        raise ValueError(f"expected {size} bytes of data")
    return data


def read_register(capture: dict, address: int) -> int:
    return int.from_bytes(read_bytes(capture, address, 4), "little")


def hardware_params(capture: dict) -> int:
    if not isinstance(capture, dict):
        raise ValueError("expected a JSON object")
    if "mmio_snapshots" in capture:
        if capture.get("camera") != "Fujifilm GFX100S" or capture.get("firmware") != "2.13":
            raise ValueError("expected a GFX100S 2.13 snapshot")
        raw = capture["mmio_snapshots"][f"dwc3_global_0x{GLOBAL_BASE:X}"]["raw"]
        index = (GHWPARAMS0 - GLOBAL_BASE) // 4
        if not isinstance(raw, list) or len(raw) <= index:
            raise ValueError(f"snapshot does not cover GHWPARAMS0 at {GHWPARAMS0:#x}")
        if int(raw[8], 16) >> 16 != 0x5533:
            raise ValueError("unexpected DWC3 core ID")
        return int(raw[index], 16)

    return read_register(capture, GHWPARAMS0)


def selected_role(value: int) -> str:
    mode = (value >> 12) & 3
    if not 0 < value < 0xFFFFFFFF or mode == 0:
        raise ValueError("invalid GCTL or reserved port capability")
    return {1: "host", 2: "device", 3: "OTG (automatic role selection)"}[mode]


def describe(value: int) -> str:
    # GCTL.PRTCAPDIR is the selected role. GHWPARAMS0.MODE describes the IP.
    if not 0 < value < 0xFFFFFFFF or not (value & 0xFF00):
        raise ValueError("invalid GHWPARAMS0 or missing master bus width")
    mode = value & 3
    if mode == 0:
        return "Device-only controller. It cannot host a directly connected SSD."
    if mode == 2:
        return "Dual-role controller. Port wiring, power and SSD recording remain unverified."
    if mode == 1:
        raise ValueError("host-only result conflicts with known USB device operation")
    raise ValueError("reserved controller mode")


def decode_trace(capture: dict, manifest: dict) -> str:
    """Match ProUsbTrace in pro_usb_diag.h. Only decode a frozen run."""
    trace = manifest["usb_trace"]
    address = int(trace["address"], 16)
    if (manifest["target"] != "gfx100s-213" or trace["size"] != 256
            or address % 64 or not 0x89a000 <= address <= 0x89e000 - 256):
        raise ValueError("expected a GFX100S 2.13 diagnostic manifest")
    words = struct.unpack("<64I", read_bytes(capture, address, 256))
    seq, mode, run, start, count, overflow, missed, params = words[:8]
    if seq & 1 or mode != 2 or not run:
        raise ValueError("select ARM TEST, then HOLD LOG and repeat the read")
    if count > 12 or (overflow and count != 12):
        raise ValueError("invalid event count")
    names = ("disconnect", "bus reset", "connect done", "USB init", "unseen")

    def sample(offset, label):
        tick, kind, ctl, dsts = words[offset:offset + 4]
        if kind >= len(names) or (kind == 4 and offset != 8):
            raise ValueError("invalid USB event")
        role = selected_role(ctl) if ctl else "unknown"
        detail = f" DSTS={dsts:#010x}" if kind == 2 else ""
        return f"{label}  LCD={tick}  {names[kind]}  last GCTL={ctl:#010x} ({role}){detail}"

    lines = [f"Run {run} armed at LCD={start}. Kept {count}, overflow {overflow}, missed {missed}.",
             f"GHWPARAMS0={params:#010x}  {describe(params) if params else 'Unknown controller'}",
             sample(8, "Baseline")]
    lines.extend(sample(16 + i * 4, f"Event {i+1:02}") for i in range(count))
    if overflow:
        lines.append(sample(12, "Latest  "))
    lines.append("Device-side events only. CC, VBUS and SSD access are unknown.")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=argparse.FileType("r"), nargs="?", default=sys.stdin,
                        help="JSON capture file (default stdin)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--gctl", type=argparse.FileType("r"),
                      help="matching four-byte GCTL read from the same session")
    mode.add_argument("--trace-manifest", type=argparse.FileType("r"),
                      help="decode a held RAM log using the running build's manifest.json")
    args = parser.parse_args()
    try:
        capture = json.load(args.capture)
        if args.trace_manifest:
            print(decode_trace(capture, json.load(args.trace_manifest)))
            return 0
        value = hardware_params(capture)
        description = describe(value)
        if args.gctl:
            control = read_register(json.load(args.gctl), GCTL)
            role = selected_role(control)
            if value & 3 == 0 and role != "device":
                raise ValueError("GCTL conflicts with device-only hardware")
        print(f"GHWPARAMS0 = {value:#010x}")
        print(description)
        if args.gctl:
            print(f"GCTL = {control:#010x} (port configured as {role})")
    except (KeyError, TypeError, ValueError, OSError) as exc:
        error = "Invalid USB trace" if args.trace_manifest else "USB host capability unknown"
        print(f"{error} ({exc})", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
