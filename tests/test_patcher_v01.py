#!/usr/bin/env python3
"""Self-contained unit & public-release hygiene tests for GFX100SFirmwarePatch.

SPDX-License-Identifier: GPL-2.0-only

Strictly Python 3.10+ stdlib. Contains zero proprietary firmware bytes, zero
external dependencies, and zero hardcoded local paths.
"""

from __future__ import annotations

import ast
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zlib

REPO_ROOT = Path(__file__).resolve().parent.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from packer import dat_unpack, hyb2_sd_pack  # noqa: E402


def _make_method4_stream(body: bytes, unpacked_len: int, method: int = 4, page_size: int = 0x4000) -> bytes:
    packed = 20 + len(body)
    pages = (packed + page_size - 1) // page_size
    return struct.pack("<5I", unpacked_len, packed, pages, page_size, method) + body


def _make_synthetic_hyb2_boot(id1: bytes, id2: bytes, magic: int = hyb2_sd_pack.HYBRID_MAGIC_HYB2) -> bytearray:
    """Build a minimal synthetic HYB2 ffboot image for container-verifier tests."""
    boot = bytearray(0x0004_0000 + hyb2_sd_pack.HYBRID_HDR_SIZE + len(id1) + len(id2))
    payload_off = 0x0004_0000
    id1_rel = hyb2_sd_pack.HYBRID_HDR_SIZE
    id2_rel = id1_rel + len(id1)
    boot[payload_off + id1_rel : payload_off + id1_rel + len(id1)] = id1
    boot[payload_off + id2_rel : payload_off + id2_rel + len(id2)] = id2
    total = len(boot) - payload_off
    struct.pack_into("<I", boot, payload_off + 0x00, magic)
    struct.pack_into("<I", boot, payload_off + 0x04, total)
    struct.pack_into("<I", boot, payload_off + 0x30, id1_rel)
    struct.pack_into("<I", boot, payload_off + 0x3C, id2_rel)
    crc = zlib.crc32(memoryview(boot)[payload_off + 0x0C :]) & 0xFFFFFFFF
    struct.pack_into("<I", boot, payload_off + 0x08, crc)
    return boot


class TestDatUnpack(unittest.TestCase):
    def test_constants_sanity(self) -> None:
        self.assertEqual(dat_unpack.OFFICIAL_DAT_BYTES, 50_197_040)
        self.assertEqual(len(dat_unpack.OFFICIAL_DAT_SHA256), 64)
        self.assertEqual(dat_unpack.OFFICIAL_DAT_OFFSET, 0x274)
        self.assertEqual(dat_unpack.OFFICIAL_DAT_XOR, 0xFF)
        self.assertEqual(len(dat_unpack.IDENTITY_CHECKS), 2)
        for name, addr, size, digest in dat_unpack.IDENTITY_CHECKS:
            self.assertTrue(name)
            self.assertGreater(size, 0)
            self.assertLessEqual(addr + size, dat_unpack.GFX100S_RAM_SIZE)
            self.assertEqual(len(digest), 64)

    def test_invert_bytes_involution(self) -> None:
        sample = bytes(range(256))
        inv = dat_unpack.invert_bytes(sample)
        self.assertEqual(inv, bytes(b ^ 0xFF for b in sample))
        self.assertEqual(dat_unpack.invert_bytes(inv), sample)

    def test_method4_literal_and_rle_and_overlap(self) -> None:
        # 1) Plain literal "HELLO"
        stream = _make_method4_stream(bytes([5]) + b"HELLO", 5)
        self.assertEqual(dat_unpack.decompress_method4(stream), b"HELLO")

        # 2) dist==1 run: literal 'A', then match(dist=1, len=6) -> "AAAAAAA"
        # cmd=0x80 | (dist>>4), second=((dist&0xF)<<4)|len
        rle_stream = _make_method4_stream(bytes([1, ord("A"), 0x80, 0x16]), 7)
        self.assertEqual(dat_unpack.decompress_method4(rle_stream), b"AAAAAAA")

        # 3) Overlapping alternating backref: "AB" + match(dist=2, len=5) -> "ABABABA"
        ov_stream = _make_method4_stream(bytes([2, ord("A"), ord("B"), 0x80, 0x25]), 7)
        self.assertEqual(dat_unpack.decompress_method4(ov_stream), b"ABABABA")

        # 4) Non-overlapping backref: "WXYZ" + match(dist=4, len=3) -> "WXYZWXY"
        nov_stream = _make_method4_stream(bytes([4]) + b"WXYZ" + bytes([0x80, 0x43]), 7)
        self.assertEqual(dat_unpack.decompress_method4(nov_stream), b"WXYZWXY")

    def test_method4_rejects_malformed_inputs(self) -> None:
        # Truncated header
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(b"\x00" * 19)
        # Wrong page size
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(b"\x01X", 1, page_size=0x1000))
        # Wrong compression method
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(b"\x01X", 1, method=3))
        # Zero-length literal
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(b"\x00", 0))
        # Match distance == 0
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(bytes([1, ord("A"), 0x80, 0x01]), 2))
        # Match distance > output size
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(bytes([1, ord("A"), 0x80, 0x21]), 2))
        # Declared unpacked size mismatch
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(bytes([2]) + b"HI", 3))
        # Overflow literal beyond declared size
        with self.assertRaises(ValueError):
            dat_unpack.decompress_method4(_make_method4_stream(bytes([3]) + b"ABC", 2))

    def test_read_and_verify_dat_rejects_bad_files(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "missing.DAT"
            with self.assertRaises(ValueError):
                dat_unpack.read_and_verify_dat(missing)

            short = Path(tmp) / "short.DAT"
            short.write_bytes(b"not firmware")
            with self.assertRaises(ValueError):
                dat_unpack.read_and_verify_dat(short)

    def test_verify_identity_checks_rejects_bad_ram(self) -> None:
        with self.assertRaises(ValueError):
            dat_unpack.verify_identity_checks(b"\x00" * 16)
        # Valid length, zeroed bytes must fail identity check SHA-256
        fake = bytearray(dat_unpack.ID_CHECK_2_ADDR + dat_unpack.ID_CHECK_2_SIZE)
        with self.assertRaises(ValueError):
            dat_unpack.verify_identity_checks(fake)


class TestHyb2Packer(unittest.TestCase):
    def test_xp4_crc32_standard_vector(self) -> None:
        self.assertEqual(hyb2_sd_pack.xp4_crc32(b"123456789"), 0xCBF43926)

    def test_arm_branch_roundtrip(self) -> None:
        for pc, target, link in (
            (0x0000_0154, 0x0002_0000, True),
            (0x0000_0678, 0x0002_0100, True),
            (0x0000_0180, 0x0002_0400, False),
        ):
            word = hyb2_sd_pack._arm_branch_cond(pc, target, 0xE, link)
            expected_hi = 0xEB if link else 0xEA
            self.assertEqual((word >> 24) & 0xFF, expected_hi)
            # Decode signed 24-bit ARM branch offset relative to pc
            buf = bytearray(target + 4)
            struct.pack_into("<I", buf, pc, word)
            decoded = hyb2_sd_pack._decode_branch(buf, pc, expected_hi)
            self.assertEqual(decoded, target)

    def test_verify_hybrid_ffboot_checks(self) -> None:
        id1 = bytes(range(dat_unpack.ID_CHECK_1_SIZE))
        id2 = bytes(range(dat_unpack.ID_CHECK_2_SIZE))
        s1 = hashlib.sha256(id1).hexdigest()
        s2 = hashlib.sha256(id2).hexdigest()
        boot = _make_synthetic_hyb2_boot(id1, id2)

        with (
            mock.patch.object(hyb2_sd_pack, "ID_CHECK_1_SHA256", s1),
            mock.patch.object(hyb2_sd_pack, "ID_CHECK_2_SHA256", s2),
        ):
            hyb2_sd_pack.verify_hybrid_ffboot(bytes(boot))

            # Flip 1 byte in identity span -> CRC-32 mismatch
            corrupt_crc = bytearray(boot)
            corrupt_crc[0x0004_0000 + hyb2_sd_pack.HYBRID_HDR_SIZE] ^= 0x01
            with self.assertRaises(ValueError):
                hyb2_sd_pack.verify_hybrid_ffboot(bytes(corrupt_crc))

            # Bad magic
            bad_magic = _make_synthetic_hyb2_boot(id1, id2, magic=0xDEADBEEF)
            with self.assertRaises(ValueError):
                hyb2_sd_pack.verify_hybrid_ffboot(bytes(bad_magic))

            # Wrong declared total length
            bad_len = bytearray(boot)
            struct.pack_into("<I", bad_len, 0x0004_0004, len(boot) - 0x0004_0000 + 4)
            with self.assertRaises(ValueError):
                hyb2_sd_pack.verify_hybrid_ffboot(bytes(bad_len))

        # With real expected SHA-256 values, synthetic identity spans must fail
        with self.assertRaises(ValueError):
            hyb2_sd_pack.verify_hybrid_ffboot(bytes(boot))

    def test_loader_files_are_pinned_and_checked(self) -> None:
        from packer import loader_files

        for stem in ("early-led-arm", "sd-boot-v1-xp4-loader", "sd-boot-v1-xp4-sd-card-fast-read"):
            for kind in ("bin", "json"):
                name = f"{stem}.generated.{kind}"
                self.assertIn(name, loader_files.FILES)
                if (loader_files.FOLDER / name).exists():
                    loader_files.read(name)


class TestFeaturesAndCli(unittest.TestCase):
    def test_shortened_options_are_refused(self):
        import contextlib
        import io
        import patch as patch_cli
        for words in (["--with", "mjpeg"], ["--feat", "core"]):
            with self.subTest(words), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                patch_cli.build_parser().parse_args(words)
        self.assertEqual(patch_cli.build_parser().parse_args(["--without", "mjpeg"]).without, ["mjpeg"])

    def test_clarity_ahead_needs_messages(self):
        """AHEAD must be able to say that a photo is unfinished."""
        import features
        kit = features.resolve_features("full", ["menus,hwlut,stills,picture,messages,clarity_ahead"])
        self.assertIn("clarity_ahead", kit)
        self.assertIn("messages", kit)
        with self.assertRaisesRegex(ValueError, "needs 'messages'"):
            features.resolve_features("full", ["menus,hwlut,stills,picture,clarity_ahead"])
        with self.assertRaisesRegex(ValueError, "needs 'messages'"):
            features.resolve_features("full", ["all"], without=["messages"])
        modes = ["series_nd", "series_trails", "series_hdr", "series_focus"]
        with self.assertRaisesRegex(ValueError, "'series' alone"):
            features.resolve_features("full", ["all"], without=modes)
        self.assertNotIn("series", features.resolve_features("full", without=modes))

    def test_features_module_and_graph(self) -> None:
        import features  # type: ignore[import-not-found]

        self.assertEqual(features.OFFICIAL_DAT_BYTES, dat_unpack.OFFICIAL_DAT_BYTES)
        self.assertEqual(features.OFFICIAL_DAT_SHA256, dat_unpack.OFFICIAL_DAT_SHA256)

        # Verify A/B slot bounds do not overlap each other or identity checks
        slot_a = (features.SLOT_A_BASE, features.SLOT_A_BASE + features.SLOT_CAP_BYTES)
        slot_b = (features.SLOT_B_BASE, features.SLOT_B_BASE + features.SLOT_CAP_BYTES)
        self.assertLessEqual(slot_a[1], slot_b[0])
        for _name, addr, size, _sha in dat_unpack.IDENTITY_CHECKS:
            span = (addr, addr + size)
            for s in (slot_a, slot_b):
                self.assertTrue(span[1] <= s[0] or span[0] >= s[1])

        # Verify all named profiles resolve cleanly
        for prof in ("minimal", "stills", "cinema", "full"):
            self.assertIn(prof, features.PROFILES)
            resolved = features.resolve_features(profile=prof)
            self.assertTrue(resolved, f"Profile {prof} resolved empty")

        # Verify feature dependency graph is closed & acyclic
        feats = getattr(features, "FEATURES", None)
        self.assertTrue(feats, "features.FEATURES missing or empty")
        by_id = {f.id: f for f in feats} if not isinstance(feats, dict) else feats
        visiting: set[str] = set()
        visited: set[str] = set()

        def dfs(fid: str) -> None:
            self.assertIn(fid, by_id, f"Unknown dependency {fid}")
            if fid in visited:
                return
            self.assertNotIn(fid, visiting, f"Cycle detected involving {fid}")
            visiting.add(fid)
            for dep in getattr(by_id[fid], "requires", ()):
                dfs(dep)
            visiting.remove(fid)
            visited.add(fid)

        for fid in by_id:
            dfs(fid)

    def test_patch_cli_list_features_and_check_missing(self) -> None:
        patch_py = REPO_ROOT / "patch.py"
        self.assertTrue(patch_py.is_file(), "patch.py missing")
        res = subprocess.run(
            [sys.executable, str(patch_py), "--list-features"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(res.returncode, 0, msg=res.stderr)
        self.assertTrue(res.stdout.strip())

        bad = subprocess.run(
            [sys.executable, str(patch_py), "/nonexistent/FWUP0026.DAT", "--check"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(bad.returncode, 0)

    def test_verify_py_is_independent_of_builders(self) -> None:
        verify_py = REPO_ROOT / "verify.py"
        self.assertTrue(verify_py.is_file(), "verify.py missing")
        tree = ast.parse(verify_py.read_text(encoding="utf-8"), filename=str(verify_py))
        forbidden = {"patch", "build_payload", "menu_builder", "hyb2_sd_pack"}
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    top = alias.name.split(".")[0]
                    self.assertNotIn(top, forbidden, f"verify.py must not import {alias.name}")
            elif isinstance(node, ast.ImportFrom):
                mod = node.module or ""
                parts = set(mod.split("."))
                names = {a.name for a in node.names}
                self.assertFalse(
                    (parts | names) & forbidden,
                    f"verify.py must not import from {mod}: {sorted(names)}",
                )

        res = subprocess.run(
            [sys.executable, str(verify_py), "--help"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(res.returncode, 0, msg=res.stderr)


class TestGenLogPreset(unittest.TestCase):
    def test_generate_and_verify_flog_profiles(self) -> None:
        gen_py = REPO_ROOT / "tools" / "gen_log_preset.py"
        self.assertTrue(gen_py.is_file(), "tools/gen_log_preset.py missing")
        with tempfile.TemporaryDirectory() as tmp:
            cases = (
                ("openlog-14", "param", 88, 1),
                ("hlg-bt2020", "lut10", 2080, 2),
                ("acescct", "lut12", 2080, 3),
            )
            for preset, kind, exp_len, exp_kind in cases:
                out_path = Path(tmp) / f"{preset}_{kind}.flog"
                res = subprocess.run(
                    [
                        sys.executable,
                        str(gen_py),
                        "--preset",
                        preset,
                        "--kind",
                        kind,
                        "--out",
                        str(out_path),
                        "--verify",
                    ],
                    cwd=REPO_ROOT,
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(res.returncode, 0, msg=f"{preset}/{kind}: {res.stderr}")
                raw = out_path.read_bytes()
                self.assertEqual(len(raw), exp_len)
                self.assertEqual(raw[:4], b"FLOG")
                (
                    _magic,
                    version,
                    actual_kind,
                    _vui_p,
                    _vui_t,
                    _vui_m,
                    _flags,
                    _rsv,
                    payload_len,
                    payload_crc,
                    _lin_max,
                    _mid_g,
                    _blk,
                ) = struct.unpack_from("<IBBBBBBHIIfHH", raw, 0)
                self.assertEqual(version, 1)
                self.assertEqual(actual_kind, exp_kind)
                self.assertEqual(32 + payload_len, len(raw))
                self.assertEqual(zlib.crc32(raw[32:]) & 0xFFFFFFFF, payload_crc)
                hdr_crc = struct.unpack_from("<I", raw, 28)[0]
                self.assertEqual(zlib.crc32(raw[:28]) & 0xFFFFFFFF, hdr_crc)


class TestPublicReleaseHygiene(unittest.TestCase):
    def _iter_repo_files(self) -> list[Path]:
        files: list[Path] = []
        for path in REPO_ROOT.rglob("*"):
            if not path.is_file():
                continue
            rel = path.relative_to(REPO_ROOT)
            if any(part in {".git", "__pycache__", ".pytest_cache"} for part in rel.parts):
                continue
            files.append(path)
        return sorted(files)

    def test_no_forbidden_dirs_or_dumps(self) -> None:
        for forbidden_dir in ("crates", "hw_mcp", "research", "target", "sd_images", ".build"):
            self.assertFalse(
                (REPO_ROOT / forbidden_dir).exists(),
                f"Forbidden workspace directory present: {forbidden_dir}",
            )
        self.assertFalse(
            (REPO_ROOT / "payload" / "src" / "pro_menu_ui.c").exists(),
            "Dead pro_menu_ui.c must not be bundled",
        )
        forbidden_suffixes = {".dat", ".rom", ".fw", ".elf", ".o", ".rs", ".toml"}
        for path in self._iter_repo_files():
            rel = path.relative_to(REPO_ROOT)
            self.assertNotIn(
                path.suffix.lower(),
                forbidden_suffixes,
                f"Forbidden file type in public repo: {rel}",
            )
            if path.suffix.lower() == ".bin":
                self.assertEqual(
                    rel.parts[:2],
                    ("packer", "assets"),
                    f"Unexpected .bin outside packer/assets/: {rel}",
                )
            self.assertLessEqual(
                path.stat().st_size,
                512 * 1024,
                f"Oversized file (>512 KiB) in public repo: {rel}",
            )

    def test_no_local_paths_or_trademarks(self) -> None:
        # Construct regex/needles from fragments so this test file itself stays grep-clean.
        local_path_re = re.compile(
            r"(?:/" + "Us" + "ers/|/" + "ho" + "me/|/" + "Vol" + "umes/)[A-Za-z0-9._-]+/"
        )
        brand_needles = (
            "NOSTAL" + "GIC NEG",
            "Cine" + "maDNG",
            "CDNG" + " 12B",
            "F-L" + "OG2",
            "F-GA" + "MUT",
            "PRO" + "VIA",
            "AS" + "TIA",
            "VEL" + "VIA",
            "AC" + "ROS",
            "Fuji-X-" + "Weekly",
            "OM" + "-1",
            "AR" + "RI",
            "SO" + "NY",
            "LEI" + "CA",
            "HASSEL" + "BLAD",
            "DaV" + "inci",
            "Prem" + "iere Pro",
            "Tent" + "acle",
            "Iri" + "das",
        )
        text_exts = {".py", ".c", ".h", ".S", ".md", ".txt", ".json", ".yml", ".yaml", ""}
        hits: list[str] = []
        for path in self._iter_repo_files():
            if path.suffix not in text_exts:
                continue
            rel = path.relative_to(REPO_ROOT)
            if rel.parts[:2] == ("packer", "assets") or rel.parts[0] == ".githooks":
                continue
            try:
                content = path.read_text(encoding="utf-8")
            except UnicodeDecodeError:
                continue
            if rel.as_posix() == "README.md":  # one warning must name the two films that replace the stored one
                content = content.replace("replaces the film stored there with PRO" + "VIA or AS" + "TIA;", "", 1)
            upper = content.upper()
            if local_path_re.search(content):
                hits.append(f"{rel}: local path")
            if path.suffix in {".c", ".h"}:
                # Scan all string literals verbatim; ignore ABI-stable ALL_CAPS_ENUM
                # C identifiers containing underscores in unquoted code/comments.
                lits = " ".join(re.findall(r'"(?:\\.|[^"\\])*"', content))
                scrubbed = re.sub(r"\b[A-Za-z0-9]*_[A-Za-z0-9_]*\b", " ", content)
                scan_upper = (lits + " " + scrubbed).upper()
            else:
                scan_upper = upper
            for needle in brand_needles:
                pat = r"(?<![A-Z0-9])" + re.escape(needle.upper()) + r"(?![A-Z0-9])"
                if re.search(pat, scan_upper):
                    hits.append(f"{rel}: term match ({needle[:3]}...)")
        self.assertEqual(hits, [], f"Hygiene violations found:\n" + "\n".join(hits))

    def test_required_repo_files_exist(self) -> None:
        for name in (
            "LICENSE",
            "NOTICE.md",
            "README.md",
            "CHANGELOG.md",
            ".gitignore",
            "requirements.txt",
            "features.py",
            "patch.py",
            "verify.py",
        ):
            self.assertTrue((REPO_ROOT / name).is_file(), f"Missing required repo file: {name}")


if __name__ == "__main__":
    unittest.main()
