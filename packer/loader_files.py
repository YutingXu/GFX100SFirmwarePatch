#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Gets the six XP4 loader files that this project uses but does not include.

They belong to the fujimod project. The commit, size and SHA-256 are fixed here, and a file
that differs in any way is never used.
"""

from __future__ import annotations

import hashlib
import os
import tempfile
import urllib.request
from pathlib import Path

COMMIT = "52f503729ff04fd0c4e3a37beb7279fb526cf556"
# The project was renamed. Both addresses serve the same commit.
REPOSITORIES = ("justjake/fujimod", "openfugaku/openfugaku-tools")
UPSTREAM_FOLDER = "crates/recovery/assets"
FOLDER = Path(__file__).resolve().parent / "assets"
FILES = {
    "early-led-arm.generated.bin": (472, "a9575f43f820511050312352e1a618daabc6a079b802e26a7c9563b6e015a0e3"),
    "early-led-arm.generated.json": (84, "cb876ae6027ab7888868d3509875c99c0ff34dfaca5ccdee33e89e691bd2530b"),
    "sd-boot-v1-xp4-loader.generated.bin": (2572, "23f7d63ce004af625c3923b4bef5b1df356e08bb594743ba6a53cc0bc5fe1e36"),
    "sd-boot-v1-xp4-loader.generated.json": (1652, "80420b6350ebd4fd273d7c825a9a117c7cbd8cf2d6c6c924f10dce79cfadf9d3"),
    "sd-boot-v1-xp4-sd-card-fast-read.generated.bin": (5176, "c2dc087045808e9c91c3e285550c1d99be07924d8c901d3b84b7e008d2e7bafd"),
    "sd-boot-v1-xp4-sd-card-fast-read.generated.json": (574, "d18337731eb7075f5850bd4f9587664328e29ac9bb3260745a8b775379b26a4d"),
}


class LoaderFileError(Exception):
    """A loader file is missing, wrong or could not be downloaded."""


def url(name: str, repository: str = REPOSITORIES[0]) -> str:
    return f"https://raw.githubusercontent.com/{repository}/{COMMIT}/{UPSTREAM_FOLDER}/{name}"


def problem(name: str, data: bytes) -> str | None:
    size, sha = FILES[name]
    if len(data) != size:
        return f"{len(data):,} bytes, expected {size:,}"
    if hashlib.sha256(data).hexdigest() != sha:
        return "the SHA-256 does not match"
    return None


def read(name: str, folder: Path = FOLDER) -> bytes:
    """Return one file, checked again on every read."""
    path = Path(folder) / name
    if not path.is_file():
        raise LoaderFileError(f"The loader file {name} is missing. Run patch.py --check with your firmware file to get it.")
    data = path.read_bytes()
    bad = problem(name, data)
    if bad:
        raise LoaderFileError(f"The loader file {path} is wrong: {bad}. Delete it and run again.")
    return data


def _download(name: str) -> tuple[bytes, str]:
    failures = []
    for repository in REPOSITORIES:
        try:
            with urllib.request.urlopen(url(name, repository), timeout=20) as reply:
                data = reply.read(FILES[name][0] + 1)
        except (OSError, ValueError) as error:
            failures.append(f"{repository}: {error}")
            continue
        bad = problem(name, data)
        if not bad:
            return data, repository
        failures.append(f"{repository}: {bad}")
    raise LoaderFileError(
        f"Could not get {name}.\n  " + "\n  ".join(failures) + "\nNothing was saved. You can go online and run again, "
        "or download these files yourself and pass their folder with --loader-dir:\n  "
        + "\n  ".join(url(n) for n in FILES)
    )


def _save(new: dict[str, bytes], folder: Path) -> None:
    folder.mkdir(parents=True, exist_ok=True)
    for name, data in new.items():
        handle, temporary = tempfile.mkstemp(dir=folder, prefix=".loader-")
        try:
            with os.fdopen(handle, "wb") as out:
                out.write(data)
            os.replace(temporary, folder / name)
        except BaseException:
            Path(temporary).unlink(missing_ok=True)
            raise


def ensure(source: Path | None = None, offline: bool = False, folder: Path = FOLDER, say=print) -> None:
    """Check the files in place. Copy missing ones from source, or download them."""
    folder = Path(folder)
    missing = []
    for name in FILES:
        if (folder / name).exists():
            read(name, folder)
        else:
            missing.append(name)
    if not missing:
        return
    if source is not None:
        source = Path(source).expanduser()
        new = {name: read(name, source) for name in missing} if source.is_dir() else None
        if new is None:
            raise LoaderFileError(f"The folder {source} does not exist.")
        _save(new, folder)
        say(f"Copied {len(new)} loader files from {source}. Sizes and SHA-256 match.")
        return
    if offline:
        raise LoaderFileError(
            f"{len(missing)} loader files are missing and --offline is set. Pass a folder that has them with --loader-dir:\n  "
            + "\n  ".join(missing)
        )
    say(f"Getting {len(missing)} small loader files ({sum(FILES[n][0] for n in missing):,} bytes) that this project does not include.")
    say(f"From: https://github.com/{REPOSITORIES[0]} at commit {COMMIT[:9]} (GPL-2.0-only)")
    new = {}
    for name in missing:
        new[name], repository = _download(name)
        say(f"  {name}  {FILES[name][0]:,} bytes, SHA-256 matches" + ("" if repository == REPOSITORIES[0] else f", from {repository}"))
    _save(new, folder)
    say(f"Saved in {folder}. They are only downloaded once.")
