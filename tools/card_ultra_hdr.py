#!/usr/bin/env python3
"""Read a named, already saved GFX100S capture through hw_mcp and export Ultra HDR locally."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
from xml.etree import ElementTree as ET

if __package__:
    from . import export_ultra_hdr as hdr
else:
    import export_ultra_hdr as hdr


CHUNK = 8 * 1024**2


def card_folder(slot, value):
    """Accept a DCIM directory, with an optional drive matching the selected slot."""
    hdr.require(type(slot) is int and slot in (1, 2) and isinstance(value, str),
                "Select slot 1 or 2 and a DCIM folder")
    drive = "AB"[slot-1] + ":"
    name = value.replace("\\", "/")
    if name.startswith(drive + "/"):
        name = name[3:]
    hdr.require(re.fullmatch(r"DCIM/[A-Za-z0-9_-]{1,8}", name),
                f"Expected an explicit {drive}/DCIM/folder path")
    return drive + "\\" + name.replace("/", "\\")


def card_path(slot, value, suffix):
    hdr.require(isinstance(value, str), "Expected a saved card filename")
    folder, _, name = value.replace("\\", "/").rpartition("/")
    hdr.require(re.fullmatch(r"[A-Za-z0-9_-]{1,8}\." + suffix, name),
                f"Expected an explicit DCIM/folder/image.{suffix} path")
    return card_folder(slot, folder) + "\\" + name


def request(server, slot, path, cap, **read):
    action = "card_read" if read else "card_list"
    args = dict(slot=slot, path=path, **read)
    if cap is not None:
        args["cap"] = str(cap)
    return unpack(server.handle_tool("hw_" + action, args), action, slot, path)


def unpack(response, action, slot, path):
    try:
        item, = response["content"]
        if not isinstance(item, dict) or not isinstance(item.get("text"), str):
            raise ValueError("Expected a text result")
        if response["isError"] is not False or item["type"] != "text":
            raise RuntimeError(f"{action} failed for {path}. {item['text']}")
        result = json.loads(item["text"])
    except (TypeError, KeyError, ValueError) as exc:
        raise ValueError(f"Malformed {action} response") from exc
    hdr.require(isinstance(result, dict) and result.get("status") == action + "_ok"
                and type(result.get("slot")) is int and result["slot"] == slot
                and result.get("path") == path, f"{action} receipt mismatch for {path}")
    return result


def index_entries(listing):
    entries = listing.get("entries")
    hdr.require(isinstance(entries, list), "Missing directory entries")
    index, names = {}, set()
    for e in entries:
        hdr.require(isinstance(e, dict) and isinstance(e.get("name"), str) and e["name"]
                    and type(e.get("directory")) is bool and type(e.get("bytes")) is int
                    and e["bytes"] >= 0 and type(e.get("read_only", False)) is bool,
                    "Malformed directory entry")
        name = e["name"]
        hdr.require(name.casefold() not in names, f"Ambiguous card entry {name}")
        names.add(name.casefold())
        index[name] = (e["directory"], e["bytes"], e.get("read_only"))
    return index


def snapshot(server, slot, folder, output, cap=None):
    """Save only directory metadata for a subsequent --since export."""
    folder = card_folder(slot, folder)
    output = Path(output)
    hdr.require(output.suffix.lower() == ".json" and output.parent.is_dir()
                and not os.path.lexists(output), "Choose a new local inventory .json path")
    listing = request(server, slot, folder, cap)
    entries = index_entries(listing)
    hdr.publish(output, json.dumps(listing, indent=2).encode())
    print(f"Saved {len(entries)} entries from {folder} to {output}")
    return listing


def baseline(slot, source):
    """Accept our own snapshot or a successful hw_mcp controller log."""
    record = json.loads(Path(source).read_bytes())
    hdr.require(isinstance(record, dict), "Expected a saved directory listing")
    if "response" in record:
        args = record.get("args")
        hdr.require(record.get("name") == "hw_card_list" and isinstance(args, dict)
                    and type(args.get("slot")) is int and args["slot"] == slot,
                    "Expected a card list receipt for this slot")
        folder = card_folder(slot, args.get("path"))
        record = unpack(record["response"], "card_list", slot, folder)
    folder = card_folder(slot, record.get("path"))
    hdr.require(record.get("status") == "card_list_ok" and type(record.get("slot")) is int
                and record["slot"] == slot and record["path"] == folder, "Wrong inventory or slot")
    return folder, index_entries(record)


def inventory(server, slot, paths, cap, before=None):
    directories = {}
    sizes = {}
    if before is not None:
        folder, prior = before
        current = index_entries(request(server, slot, folder, cap))
        directories[folder] = current
        hdr.require(prior.items() <= current.items(), "Existing card entries changed or disappeared")
        added = current.keys() - prior.keys()
        raw = [name for name in added if name.endswith(".RAF")]
        hdr.require(len(added) == 2 and len(raw) == 1 and raw[0][:-4]+".JPG" in added,
                    "Expected exactly one new RAF and matching JPG with no other additions")
        stem = folder + "\\" + raw[0][:-4]
        paths = [card_path(slot, stem+"."+ext, ext) for ext in ("RAF", "JPG")]
    for path in paths:
        folder, name = path.rsplit("\\", 1)
        if folder not in directories:
            directories[folder] = index_entries(request(server, slot, folder, cap))
        entry = directories[folder].get(name)
        hdr.require(entry and not entry[0], f"Missing card file {path}")
        length = entry[1]
        hdr.require(0 < length <= 256*1024**2, f"Unsupported file size for {path}")
        sizes[path] = length
    return sizes


def transfer(server, slot, path, length, dest, cap):
    digest = hashlib.sha256()
    chunks = []
    with dest.open("xb") as output:
        for offset in range(0, length, CHUNK):
            count = min(CHUNK, length-offset)
            part = dest.with_suffix(f".{offset}.part")
            r = request(server, slot, path, cap, offset=offset, length=count,
                        output=str(part), inspect=False)
            hdr.require(type(r.get("offset")) is int and r["offset"] == offset == output.tell()
                        and type(r.get("bytes_read")) is int and r["bytes_read"] == count
                        and r.get("out_file") == str(part), f"Wrong slice for {path} at {offset}")
            hdr.require(not part.is_symlink() and part.is_file() and part.stat().st_size == count,
                        f"Wrong local slice size for {path} at {offset}")
            data = part.read_bytes()
            sha = hashlib.sha256(data).hexdigest()
            hdr.require(len(data) == count and r.get("sha256") == sha,
                        f"Digest mismatch for {path} at {offset}")
            output.write(data)
            digest.update(data)
            chunks.append(dict(offset=offset, bytes=count, sha256=sha))
            part.unlink()
    check = hashlib.sha256()
    with dest.open("rb") as stream:
        while block := stream.read(CHUNK):
            check.update(block)
        hdr.require(stream.tell() == length and check.digest() == digest.digest(),
                    f"Assembled file mismatch for {path}")
    print(f"Verified {path} ({length:,} bytes, {len(chunks)} chunks) SHA-256 {digest.hexdigest()}")
    return dict(slot=slot, path=path, bytes=length, sha256=digest.hexdigest(), chunks=chunks)


def export(server, slot, raf, jpeg, output, white=None, *, cap=None, since=None):
    """Borrow an existing HilMcpServer. Only list and read card files. Return verified receipts."""
    hdr.require(type(slot) is int and slot in (1, 2), "Select slot 1 or 2")
    before = None
    paths = []
    if since is not None:
        hdr.require(raf is None and jpeg is None, "Choose explicit files or a saved inventory")
        before = baseline(slot, since)
    else:
        paths.append(card_path(slot, raf, "RAF"))
        if jpeg is not None:
            paths.append(card_path(slot, jpeg, "JPG"))
    output = Path(output)
    hdr.require(output.suffix.lower() in (".jpg", ".jpeg") and output.parent.is_dir(),
                "Use a local .jpg path in an existing directory")
    hdr.require(not os.path.lexists(output), "Output already exists. Choose a new path.")
    hdr.require(white is None or type(white) is int and 1 <= white <= 65535,
                "White must be between 1 and 65535")
    with tempfile.TemporaryDirectory(prefix="card-hdr-") as work:
        root = Path(work).resolve()
        local = [root / "source.RAF", root / "base.JPG"]
        sizes = inventory(server, slot, paths, cap, before)
        receipts = [transfer(server, slot, path, sizes[path], local[i], cap)
                    for i, path in enumerate(sizes)]
        hdr.require(inventory(server, slot, paths, cap, before) == sizes, "Card file or size changed")
        hdr.export(local[0], local[1] if len(sizes) == 2 else None, output, white)
    return receipts


def main(argv=None, *, server=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--slot", type=int, choices=(1, 2), required=True)
    parser.add_argument("raf", nargs="?", help="card path, e.g. DCIM/103_FUJI/DSCF0001.RAF")
    parser.add_argument("jpeg", nargs="?", help="card path of the matching full-size .JPG")
    parser.add_argument("output", type=Path, help="new local .jpg or --snapshot .json path")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--embedded", action="store_true", help="use the RAF preview for SDR")
    mode.add_argument("--stem", help="require both .RAF and .JPG, e.g. DCIM/103_FUJI/DSCF0002")
    mode.add_argument("--snapshot", metavar="FOLDER", help="save a DCIM listing for --since")
    mode.add_argument("--since", type=Path, metavar="BEFORE.json", help="require one new matching pair")
    parser.add_argument("--white", type=int, help="highlight threshold in black-subtracted counts")
    parser.add_argument("--cap", type=Path, help="optional hw_mcp card-files capability JSON")
    if server is None:
        parser.add_argument("--live-loop-bin", type=Path, required=True,
                            help="local gfx100s_live_loop executable for a standalone session")
    args = parser.parse_args(argv)
    if args.stem is not None or args.snapshot is not None or args.since is not None:
        if args.raf is not None or args.jpeg is not None:
            parser.error("Use only one selection mode with a single output path")
        if args.stem is not None:
            args.raf, args.jpeg = args.stem+".RAF", args.stem+".JPG"
        if args.snapshot is not None and args.white is not None:
            parser.error("--white applies only to HDR images")
    elif args.raf is None or args.embedded != (args.jpeg is None):
        parser.error("Provide the matching camera JPEG or use --embedded alone")
    owned = None
    try:
        if server is None:
            from hw_mcp.server import HilMcpServer
            from hw_mcp.transport import FujimodUsbTransport
            owned = FujimodUsbTransport(live_loop_bin=args.live_loop_bin.resolve(strict=True))
            server = HilMcpServer(owned)
        if args.snapshot is not None:
            return snapshot(server, args.slot, args.snapshot, args.output, args.cap)
        return export(server, args.slot, args.raf, args.jpeg, args.output, args.white,
                      cap=args.cap, since=args.since)
    except (ImportError, ValueError, OSError, struct.error, ET.ParseError,
            subprocess.CalledProcessError, RuntimeError, SyntaxError) as exc:
        parser.error(str(exc))
    finally:
        if owned is not None:
            owned.close()


if __name__ == "__main__":
    main()
