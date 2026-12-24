# SPDX-License-Identifier: GPL-2.0-only
"""The looks of a RAW conversion are compiled from the very file that shooting uses. The build stops when they are not."""

from __future__ import annotations

import hashlib
import re
from pathlib import Path

LOOK = "pro_natural_color_isp.c"
FILE = "31a70a325d7bf72bb251bce3c817f9f82ebf17b4ba9db678b7bd2f67e35a48fe"  # SHA-256 of the whole file
COPIES = {"pro_natcolor_convert_std.c": ("std", "PRO_NATCOLOR_STD"), "pro_natcolor_convert_repro.c": ("repro", "PRO_NATCOLOR_REPRO")}
NAMES = (("gfx_pro_natcolor_post_ccm", "ccm"), ("gfx_pro_natcolor_post_tone", "tone"), ("gfx_pro_natcolor_post_chroma", "chroma"),
         ("pro_natcolor_srgb_u12", "srgb"), ("pro_natcolor_wb_alpha_q10", "alpha"), ("pro_natcolor_build_unity_lut", "lut"),
         ("gfx_pro_tramp_natcolor_ccm", "unused_ccm"), ("gfx_pro_tramp_natcolor_tone", "unused_tone"),
         ("gfx_pro_tramp_natcolor_chroma", "unused_chroma"))


def lines(copy: str) -> list[str]:
    """All that a copy may hold: new names, its fixed look, and the file itself."""
    look, value = COPIES[copy]
    return ['#include "pro_natural_color_isp.h"', '#include "pro_hdr_still.h"', '#include "pro_picture.h"',
            "#undef PRO_NATCOLOR_OFF", f"#define PRO_NATCOLOR_OFF {value}",
            *(f"#define {name} natcolor_conv_{look}_{new}" for name, new in NAMES), f'#include "{LOOK}"']


def check(src: Path) -> str:
    digest = hashlib.sha256((src / LOOK).read_bytes()).hexdigest()
    if digest != FILE:
        raise ValueError(f"{LOOK} is not the guarded file: {digest}")
    for copy in COPIES:
        text = re.sub(r"/\*.*?\*/", "", (src / copy).read_text(encoding="utf-8"), flags=re.S)
        if [" ".join(line.split()) for line in text.splitlines() if line.strip()] != lines(copy):
            raise ValueError(f"{copy} holds more than the guarded file and its fixed look")
    return digest
