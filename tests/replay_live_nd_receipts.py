"""Compare saved Playback controller receipts to both packaged ARM slots.

Set PYTHONPATH to this project and the sibling gfx100s-pro directory for
hw_mcp.gnd_trace. All files are local. No transport or RAW plane is opened.
Use --compare-previous only when the observed card predates the candidate.
"""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import verify
from packer.build_payload import read_elf_syms


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read(path):
    return json.loads(path.read_bytes())


def reply(path, name):
    item = read(path)
    response = item["response"]
    require(item["name"] == name and response["isError"] is False, f"Failed {name} receipt")
    [body] = response["content"]
    require(body["type"] == "text", "Missing JSON response")
    return item["args"], json.loads(body["text"])


def region(payload, address):
    hdr = struct.unpack_from("<20I", payload)
    items = [struct.unpack_from("<3I", payload, hdr[17]+12*i) for i in range(hdr[5])]
    [(size, off)] = [(size, off) for va, size, off in items if va == address]
    require(0 < size <= len(payload)-off, "Invalid HYB2 region")
    return payload[off:off+size]


def observed(loader):
    """Check earlier reads of both card files and the active code checks."""
    require(loader.name.endswith("-loader.json"), "Expected a loader receipt")
    stem = loader.name.removesuffix("loader.json")

    def file(name):
        return loader.with_name(stem+name)

    pair = read(loader)
    for name in ("ffboot.bin", "ffinit.bin"):
        data = file(name).read_bytes()
        args, r = reply(file("check-"+name+"-reply.json"), "hw_card_read")
        digest = sha256(data).hexdigest()
        require(r["status"] == "card_read_ok" and r["slot"] == args["slot"] == 1 and
                args["path"] == r["path"] == "A:\\"+name and args["offset"] == r["offset"] == 0 and
                args["length"] == r["bytes_read"] == len(data) == pair[name]["bytes"] and
                r["out_file"] == args["output"] and Path(r["out_file"]).name == file(name).name and
                r["sha256"] == pair[name]["sha256"] == digest and pair[name]["matched"] is True,
                f"Invalid {name} transfer")
    live = read(file("build.json"))
    checks = read(file("active-build.json"))
    slot = live["slot"]
    require(slot in ("a", "b") and all(live[k] is True for k in ("matches", "code", "trampoline"))
            and checks.get("pro_trial_commit") is True and checks.get("g_pro_trial_counts_v4") is True
            and all(v is True for v in checks.values()), "Incomplete active build check")
    payload = file("ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
    table = region(payload, 0x899000)
    offset = 1024 if slot == "b" else 0
    require(int(live["table"], 0) == 0x899000+offset and
            int(live["entry"], 0) == struct.unpack_from("<I", table, offset)[0],
            "Observed slot disagrees with the card dispatch table")
    return slot, {n: pair[n]["sha256"] for n in ("ffinit.bin", "ffboot.bin")}


def status(path, slot):
    args, v = reply(path, "hw_status")
    require(args.get("include_formats") is True and v["sys_mode"] == 2 and v["ui_mode"] == 4
            and v["hil_ping"]["available"] is True and v["crash"]["crashed"] is False
            and v["guard"]["valid"] is True and v["guard"]["stack_warn"] == 0,
            "Expected a clean Playback status with formats")
    telem = v["telemetry"]
    ab = telem["ab_header"]
    require(ab["magic"] == "0x314d4241" and ab["version"] == 1 and
            ab["active_slot"] == "ab".index(slot) and ab["last_err"] == 0,
            "Unmatched active slot")
    job = telem["raw_job"]
    require(job["status"] == "no_attempt" or
            (job["status"] == "complete" and job["slot"] == slot and
             0 < job["sequence"] <= 0xfffffffe and not job["sequence"] & 1),
            "Missing or unstable RAW job trace")
    tests = telem["formats"]["feature_tests"]
    require(tests["scope"] == "playback_self_tests" and tests["version"] == 4,
            "Expected Playback layout 4")
    return telem, tests


def fresh(first, last):
    return not (first & 1 or last & 1) and 0 <= first < 2**32 and 0 < last < 2**32 and (
        0 < (last-first) % 2**32 < 2**31)


def compare(before, after):
    old, new = before[0], after[0]
    for key in ("ab_header", "lnd_dgo_state", "raw_job", "live_nd"):
        require(old[key] == new[key], f"Changed {key} during Playback")
    require(new["live_nd"]["status"] == "no_attempt", "Native ND trace was active")
    first, last = before[1], after[1]
    require(last["status"] == "observed" and first["status"] in ("observed","no_attempt"),
            "Unreadable Playback results")
    raw = last["groups"]["raw"]
    require(fresh(first["groups"]["raw"]["sequence"], raw["sequence"]) and
            raw["name"] == "RAW TEST" and raw["last_status"] == "pass" and
            raw["last_selection"] == 9 and raw["tested_mask"] == raw["passed_mask"] == 255,
            "Stale or failed RAW TEST")
    if last["run_all"]["status"] == "pass":
        all_tests = last["run_all"]
        require(fresh(first["run_all"]["sequence"], all_tests["sequence"]) and
                all_tests["tested_mask"] ==
                all_tests["passed_mask"] == 8191, "Stale or failed ALL TESTS")
    else:
        require(last["run_all"]["status"] in ("not_run", "cleared") and
                last["run_all"]["tested_mask"] == last["run_all"]["passed_mask"] == 0,
                "Unexpected aggregate test status")
    names = ("ND2", "ND4", "ND8", "ND16", "ND32", "ND64", "DGO", "GND")
    details = []
    for i, (label, test) in enumerate(zip(names, raw["tests"], strict=True), 1):
        detail = test["detail"]
        require(test["option"] == i and test["name"] == label and test["status"] == "pass"
                and len(detail) == 8 and all(type(x) is int and 0 <= x < 2**32 for x in detail),
                f"Invalid {label} receipt")
        if i <= 6:
            # Nine integer lanes. Check the sums and means independently of
            # the candidate binary to avoid accepting two identical mistakes.
            m = 1 << i
            require(detail == [m, 9, 1024+m//2, 4095+3*m//2, 32768, 65537-3*m//2,
                               65535*m, 0], f"Wrong {label} answer")
        details.append(detail)
    return details


def inspect_slot(folder, exe, card, slot, image, observed_rows):
    from hw_mcp.gnd_trace import decode_live_nd_trace

    name = f"gfx100s_pro_slot_{slot}"
    src = card / "_build" / name
    require(image == src.with_suffix(".bin").read_bytes(), "Packaged slot mismatch")
    (folder / (name+".bin")).write_bytes(image)
    sym = read_elf_syms(src.with_suffix(".elf"))
    names = ("gfx_pro_lnd_dgo_init", "gfx_pro_hook_menu_commit", "gfx_pro_native_menus_get_val",
             "gfx_pro_live_nd_scratch_words", "g_pro_lnd_dgo_state", "g_pro_live_nd_trace",
             "gfx_pro_lnd_dgo_arm_live_nd",
             "g_pro_trial_results", "g_pro_raw_job_trace_v2")
    # Check for newly introduced direct calls or address constants. This
    # screen cannot rule out a register-indirect call on arbitrary firmware.
    owners = ("pro_nd_owner_bind", "pro_nd_owner_handoff", "pro_nd_owner_return",
              "gfx_pro_lnd_dgo_set_ops")
    base = 0xe80000 if slot == "a" else 0xf80000
    targets = {sym[k] for k in owners}
    require(all(base <= x < base + len(image) and struct.pack("<I", x) not in image for x in targets),
            "Review changed owner references")
    for i, (word,) in enumerate(struct.iter_unpack("<I", image)):
        if word & 0x0e000000 == 0x0a000000:
            disp = ((word & 0xffffff) ^ 0x800000) - 0x800000
            require(base+4*i+8+4*disp not in targets, "Review new capture-owner branch")
    p = subprocess.run([exe, slot, *(hex(sym[k]) for k in names)], cwd=folder,
                       check=True, stdout=subprocess.PIPE, timeout=20)
    require(len(p.stdout) == 256 + 6*52, "Incomplete guest answer")
    rows = [list(row) for row in struct.iter_unpack("<8I", p.stdout[:256])]
    require(observed_rows == rows, "Playback answers differ from the controller")
    sizes = []
    for i in range(6):
        pos = 256 + 52*i
        size, = struct.unpack_from("<I", p.stdout, pos)
        trace = decode_live_nd_trace(p.stdout[pos+4:pos+52])
        require(size == 11808*8754*(2 if i == 0 else 3) and trace["target"] == 2 << i and
                trace["result"] == "no_producer" and trace["accepted"] == 0 and
                trace["sequence"] == 2*(i+1), "Unexpected native arming result")
        sizes.append(size)
    return dict(sha256=sha256(image).hexdigest(), raw_test_details_matched=len(rows),
                nd_options_matched=6, scratch_bytes=sizes, native_arm_refusals=6)


def run(args):
    require(args.before.resolve().parent == args.after.resolve().parent ==
            args.loader.resolve().parent, "Keep the loader and status receipts in the same session")
    slot, pair = observed(args.loader)
    before, after = status(args.before, slot), status(args.after, slot)
    rows = compare(before, after)
    card = args.card.resolve()
    errors, _ = verify.verify_card_dir(card)
    require(not errors, str(errors))
    candidate = {name: sha256((card/name).read_bytes()).hexdigest() for name in pair}
    require(pair == candidate or args.compare_previous,
            "Different hardware pair. Use --compare-previous for an explicit cross-build comparison.")
    payload = (card / "ffboot.bin").read_bytes()[verify.HYB2_OFFSET:]
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder/"gfx100s_pro_shared_state.bin").write_bytes(region(payload, 0x89a000))
        exe = folder / "nd"
        subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-std=c11", "-O2",
                        *(["-I", args.include] if args.include else []),
                        Path(__file__).with_name("arm_live_nd_receipts.c"),
                        args.lib or "-lunicorn", "-o", exe], check=True)
        results = {s: inspect_slot(folder, exe, card, s, image, rows)
                   for s, image in zip("ab", verify.hyb2_slots(payload), strict=True)}
    return dict(hardware_pair=pair, candidate_pair=candidate, same_build=pair == candidate,
                hardware_slot=slot, hardware_playback_sequence=after[1]["groups"]["raw"]["sequence"],
                receipts={path.name: sha256(path.read_bytes()).hexdigest()
                          for path in (args.before, args.after, args.loader)},
                hardware_details=rows, native_nd_verified=False, slots=results,
                scope="Playback uses private samples. Native selections refused without a producer.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("card", "loader", "before", "after"):
        parser.add_argument("--"+name, type=Path, required=True)
    parser.add_argument("--compare-previous", action="store_true")
    parser.add_argument("--include", type=Path)
    parser.add_argument("--lib", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(run(args), indent=2))
    except (KeyError, ValueError, OSError, IndexError, TypeError, struct.error,
            subprocess.SubprocessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
