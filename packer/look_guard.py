# SPDX-License-Identifier: GPL-2.0-only
"""The film looks and log profiles are fixed. The build stops when their numbers or their code change.

TABLES holds the hashes of the 15 tables in the original source of NATURAL and NATURAL REPRO. CODE holds the hashes of the code
that uses them, taken after its output was compared with the original for every white balance step. Comments and spaces don't count.
"""

from __future__ import annotations

import hashlib
import re
from pathlib import Path

NATURAL, LOG, FILM = "pro_natural_color_isp.c", "pro_cinema_log_luts.c", "pro_hw_lut_rawconv.c"
TABLES = "1ad92a6e783cc9359abdc23ab2f0a6c1725f9fb5f31ad7ca252176b362eab6ac"
CODE = {
    NATURAL: "599fbbfbae5d1a1fef23a15314581352e074b7664cfc67acc673cd8c7f2b7922",
    LOG: "407aa330a44a38d8e474eaa0cb39a9a8ffa34355f81cf87e89dbea87b6fb46d6",
    FILM: "7a509b29a3b1ef52680a35ad0f84f988adaa1d9e83b96c357f8503a5e515c5ca",
}


def strip(text: str) -> str:
    return re.sub(r"\s+", "", re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S))


def tables(text: str) -> str:
    text = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)
    found = re.findall(r"(k_\w+)(?:\s*\[[^\]]*\])+\s*=\s*(\{.*?\})\s*;", text, flags=re.S)
    return "\n".join(sorted(name + re.sub(r"\s", "", body) for name, body in found))


def parts(src: Path) -> dict[str, str]:
    film = (src / FILM).read_text(encoding="utf-8")
    start, end = film.index("void pro_hwlut_build_identity("), film.index("void pro_hwlut_build_natural_color(")
    return {
        NATURAL: strip((src / NATURAL).read_text(encoding="utf-8")),
        LOG: strip((src / LOG).read_text(encoding="utf-8")),
        FILM: strip(film[start:film.index("\n}\n", end)]),
    }


def sha(text: str) -> str:
    return hashlib.sha256(text.encode()).hexdigest()


def check(src: Path) -> int:
    """Return the number of tables, or raise when a look differs from the original."""
    text = tables((src / NATURAL).read_text(encoding="utf-8"))
    bad = ["the tables of NATURAL and NATURAL REPRO"] if sha(text) != TABLES else []
    bad += [f"the look code in {name}" for name, body in parts(src).items() if sha(body) != CODE[name]]
    if bad:
        raise ValueError("The film looks must stay as the owner supplied them. Changed: " + ", ".join(bad))
    return len(text.splitlines())
