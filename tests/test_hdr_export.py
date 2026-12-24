"""Offline regressions for the RAF and JPEG export command."""
# SPDX-License-Identifier: GPL-2.0-only
from contextlib import nullcontext, redirect_stdout
import hashlib
import io
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import export_ultra_hdr as hdr

try:
    import numpy as np
    from PIL import Image
except ImportError:
    np = None


def raf_header(preview, width, height):
    # The odd top margin swaps the green diagonal. The active crop also
    # gives the registration a small margin around the centered JPEG.
    header = bytearray(148)
    header[:16] = b"FUJIFILMCCD-RAW "
    header[28:35] = b"GFX100S"
    dims = [(0x100, height+30, width+40), (0x110, 7, 8), (0x111, height+16, width+16)]
    tags = struct.pack(">I", 3)+b"".join(struct.pack(">4H", tag, 4, h, w) for tag, h, w in dims)
    pos = len(header)+len(preview)
    struct.pack_into(">6I", header, 84, len(header), len(preview), pos, len(tags), pos+len(tags), 1)
    return header+preview+tags+b"\0"


class FileHandling(unittest.TestCase):
    def test_odd_origin_without_decode_sidecar(self):
        data = raf_header(b"preview", 1536, 1024)
        self.assertEqual(hdr.read_raf(io.BytesIO(data)), (b"preview", (1576, 1054, 8, 7, 1552, 1040)))
        for bad in (data[:-1], b"", bytes(148)):
            with self.assertRaises(ValueError):
                hdr.read_raf(io.BytesIO(bad))

    def test_exclusive_publish_and_existing_cli_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"existing image.JPG"
            path.write_bytes(b"prior")
            with self.assertRaises(FileExistsError):
                hdr.publish(path, b"new")
            result = subprocess.run([sys.executable, hdr.__file__, path, path, path],
                                    text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("already exists", result.stderr)
            self.assertEqual(path.read_bytes(), b"prior")
            self.assertEqual(list(path.parent.iterdir()), [path])

    def test_invalid_arguments(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name, white in (("no.jpg", 0), ("no.jpg", 65536), ("no.raf", 10)):
                path = Path(tmp)/name
                with self.assertRaises(ValueError):
                    hdr.export(path, path, path, white)
                self.assertFalse(path.exists())
            same = Path(tmp)/"same.jpg"
            with self.assertRaisesRegex(ValueError, "separate SDR and HDR"):
                hdr.export(same, None, same, sdr_out=same)
            with self.assertRaisesRegex(ValueError, "requires --embedded"):
                hdr.export(same, same, same, sdr_out=same)
            for extra in ([], ["--embedded", "unwanted.jpg"]):
                command = [sys.executable, hdr.__file__, "source.raf", *extra, same]
                result = subprocess.run(command, text=True, capture_output=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("--embedded", result.stderr)
            self.assertFalse(same.exists())


@unittest.skipIf(np is None, "Install NumPy and Pillow for the image tests")
class Export(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.code = hdr.kernels()
        cls.w, cls.h = 1536, 1024
        rng = np.random.default_rng(23)
        cls.sdr = rng.integers(32, 240, (cls.h//8, cls.w//8), np.uint8)
        cls.grid = cls.sdr.astype(np.uint16)**2
        cls.frame = hdr.Frame(1, 2, cls.w, cls.h)
        cls.base = cls.jpeg(123)
        cls.raf = raf_header(cls.jpeg(123, True), cls.w, cls.h)

    @classmethod
    def jpeg(cls, counter, preview=False):
        exif = Image.Exif()
        exif[272] = "GFX100S"
        exif[274] = 1
        maker = b"FUJIFILM"+struct.pack("<IHHHII", 12, 1, 0x1438, 3, 1, counter)
        exif[34665] = {0x9003: "2024:01:01 00:00:00", 0xa431: "body", 0x829a: 1,
                       0x829d: 4, 0x8827: 100, 0x927c: maker}
        out = io.BytesIO()
        image = Image.fromarray(cls.sdr).convert("RGB")
        if not preview:
            image = image.resize((cls.w, cls.h), Image.Resampling.NEAREST)
        image.save(out, "JPEG", quality=95, exif=exif)
        return out.getvalue()

    def test_full_export_with_stubbed_unpacker(self):
        # The only substitute is the RAW decompressor. Exercise metadata,
        # registration, the C kernels, the file writer and the decoder.
        black = [4130, 4111, 4028, 4090]
        colors = [0, 1, 3, 2]
        sensor = np.zeros((self.h+30, self.w+40), np.uint16)
        def site(y, x):
            return colors[2*(y % 2)+x % 2]

        for y in range(2):
            for x in range(2):
                sensor[y::2, x::2] = black[site(y, x)]
        pixels = self.grid.repeat(4, 0).repeat(4, 1)
        for phase in (0, 1):
            sensor[15+phase:15+self.h:2, 16+phase:16+self.w:2] += pixels
        reader = SimpleNamespace(raw_image=sensor, raw_color=site, color_desc=b"RGBG",
                                 black_level_per_channel=black, white_level=65535)
        unpacker = SimpleNamespace(imread=lambda _: nullcontext(reader))
        with tempfile.TemporaryDirectory() as tmp, patch.dict(sys.modules, {"rawpy": unpacker}), \
                patch.object(hdr, "kernels", return_value=self.code), redirect_stdout(io.StringIO()):
            root = Path(tmp)
            raw, base, output = root/"sensor file.RAF", root/"renamed.jpg", root/"new image.jpg"
            raw.write_bytes(self.raf)
            base.write_bytes(self.jpeg(124))
            with self.assertRaisesRegex(ValueError, "different captures"):
                hdr.export(raw, base, output)
            self.assertFalse(output.exists())
            base.write_bytes(self.base)
            with self.assertRaisesRegex(ValueError, "No highlights"):
                hdr.export(raw, base, output, 65535)
            self.assertFalse(output.exists())
            hdr.export(raw, base, output)
            self.assertEqual(raw.read_bytes(), self.raf)
            self.assertEqual(base.read_bytes(), self.base)
            with Image.open(output) as exported, Image.open(base) as original:
                self.assertEqual(exported.tobytes(), original.tobytes())
            codes = np.clip(np.rint(85*np.log2(self.grid.astype(float)/12288)), 0, 255)
            hdr.verify_package(self.base, output.read_bytes(), codes)

    def test_held_out_registration_and_failures(self):
        x, y = np.meshgrid(np.arange(12), np.arange(10))
        rows = np.column_stack((x.ravel()*100+80, y.ravel()*90+40,
                                np.full(x.size, 5), np.full(y.size, -3), ((x+y) % 2).ravel()))
        coeff = hdr.registration(rows, self.w, self.h)
        self.assertEqual(list(coeff[0]), [1280, -768])
        rows[rows[:, 4] == 1, 2] += 7
        with self.assertRaisesRegex(ValueError, "independent tiles"):
            hdr.registration(rows, self.w, self.h)
        with self.assertRaisesRegex(ValueError, "Insufficient"):
            hdr.registration(rows[:24], self.w, self.h)
        with self.assertRaisesRegex(ValueError, "Too few"):
            hdr.match_tiles(self.grid, np.ones_like(self.sdr))

    def test_preview_bounds_do_not_round_half_pixels_outside(self):
        coeff = np.zeros((5, 2), dtype=np.int16)
        coeff[0] = [-128, 128]
        fit = hdr._bound_preview_translation(coeff, self.w, self.h)
        self.assertEqual(list(fit[0]), [-127, 127])
        self.assertEqual(list(coeff[0]), [-128, 128])
        coeff[1, 0] = 256
        with self.assertRaisesRegex(ValueError, "both sensor edges"):
            hdr._bound_preview_translation(coeff, self.w, self.h)

    def test_preview_lens_fit_on_full_active_area(self):
        # This radial fit missed the top edge by one pixel near its midpoint.
        model = np.array([[-76, -291], [6536, 312], [537, 7221],
                          [-12247, -608], [-524, -12854]], dtype=np.int16)
        w, h = 11648, 8736
        fit = hdr._bound_preview_translation(model, w, h)
        np.testing.assert_array_equal(fit[1:], model[1:])
        self.assertEqual(fit[0, 0], model[0, 0])
        self.assertGreater(fit[0, 1], model[0, 1])
        self.assertLess(fit[0, 1] - model[0, 1], 256)
        y = np.full(w//8, 4)
        terms = hdr._sampler_terms(np.column_stack((np.arange(4, w, 8), y)), w, h)
        self.assertLessEqual(min(terms @ model[:, 1]), -(1 << 19))
        self.assertGreater(min(terms @ fit[:, 1]), -(1 << 19))

    def test_preview_bounds_preserve_independent_error_limit(self):
        x, y = np.meshgrid(np.arange(12), np.arange(10))
        rows = np.column_stack((x.ravel()*100+80, y.ravel()*90+40,
                                np.full(x.size, 5), np.zeros(x.size), ((x+y) % 2).ravel()))
        with self.assertRaisesRegex(ValueError, "independent tiles"):
            hdr.registration(rows, self.w, self.h, full_preview=True)

    def test_embedded_preview_export(self):
        # A 2:1 linear downscale and the padded XMP trailer seen on the body.
        packet = (hdr.XMP + b'<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF '
                  b'xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
                  b'<rdf:Description xmlns:xmp="http://ns.adobe.com/xap/1.0/">'
                  b'<xmp:Rating>3</xmp:Rating></rdf:Description></rdf:RDF></x:xmpmeta>'
                  b"<?xpacket end='w'?>\0\0")
        marker = b"\xff\xe1"+struct.pack(">H", len(packet)+2)+packet
        pos = next(pos for mark, pos, _ in hdr.jpeg_parts(self.base) if mark == 0xdb)
        preview = self.base[:pos]+marker+self.base[pos:]
        self.assertEqual(hdr.preview_base(preview), preview.replace(packet, packet[:-2]+b"  "))
        self.assertEqual(hdr.preview_base(self.base), self.base)
        w, h = self.w*2, self.h*2
        raw = raf_header(preview, w-16, h-16)
        sensor = np.zeros((h+14, w+24), np.uint16)
        sensor[7:7+h, 8:8+w] = self.grid.repeat(16, 0).repeat(16, 1)
        reader = SimpleNamespace(raw_image=sensor, raw_color=lambda y,x: (0,1,3,2)[2*(y%2)+x%2],
                                 color_desc=b"RGBG", black_level_per_channel=[0]*4, white_level=65535)
        stub = SimpleNamespace(imread=lambda _: nullcontext(reader))
        with tempfile.TemporaryDirectory() as tmp, patch.dict(sys.modules, {"rawpy": stub}), \
                patch.object(hdr, "kernels", return_value=self.code), redirect_stdout(io.StringIO()):
            src, out, sdr = [Path(tmp)/p for p in ("frame.RAF", "hdr.jpg", "sdr.jpg")]
            src.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "No highlights"):
                hdr.export(src, None, out, 65535, sdr_out=sdr)
            self.assertFalse(sdr.exists() or out.exists())
            hdr.export(src, None, out, sdr_out=sdr)
            self.assertEqual(src.read_bytes(), raw)
            self.assertEqual(sdr.read_bytes(), preview)
            self.assertIn(b"<xmp:Rating>3</xmp:Rating>", out.read_bytes())
            with Image.open(out) as image, Image.open(sdr) as base:
                self.assertEqual(image.size, (self.w, self.h))
                self.assertEqual(image.tobytes(), base.tobytes())
            with self.assertRaisesRegex(ValueError, "already exists"):
                hdr.export(src, None, Path(tmp)/"another.jpg", sdr_out=sdr)
            with self.assertRaisesRegex(ValueError, "proportional"):
                hdr.preview_grid(self.code, SimpleNamespace(width=w, height=h+8), self.frame, self.grid)

    def test_bad_gain_and_modified_scan(self):
        with redirect_stdout(io.StringIO()):
            data = hdr.package(self.code, self.frame, self.base, self.grid, 12288)
        codes = np.zeros_like(self.sdr)
        with self.assertRaisesRegex(ValueError, "gain map"):
            hdr.verify_package(self.base, data, codes)
        with self.assertRaisesRegex(ValueError, "SDR data"):
            hdr.verify_package(self.base[:-3]+b"\0\xff\xd9", data, codes)
        with self.assertRaisesRegex(ValueError, "offset or length"):
            hdr.verify_package(self.base, data[:-1], codes)
        with self.assertRaisesRegex(ValueError, "No highlights"):
            hdr.package(self.code, self.frame, self.base, self.grid, 65535)


@unittest.skipUnless(os.getenv("HDR_EMBEDDED_RAF"), "Optional original RAF with a scaled preview")
class EmbeddedCapture(unittest.TestCase):
    def test_command_and_original_preview(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(os.environ["HDR_EMBEDDED_RAF"]).resolve()
            out, sdr = Path(tmp)/"example HDR.jpg", Path(tmp)/"original.jpg"
            subprocess.run([sys.executable, hdr.__file__, "--embedded", src, out,
                            "--sdr-out", sdr, "--white", "6144"], cwd=tmp, check=True)
            with src.open("rb") as stream:
                preview, _ = hdr.read_raf(stream)
            self.assertEqual(preview, sdr.read_bytes())
            hdr.verify_preview_sdr(preview, out.read_bytes())


@unittest.skipUnless(os.getenv("HDR_EXPORT_RAF") and os.getenv("HDR_EXPORT_JPEG"),
                     "Optional original capture pair")
class RealCapture(unittest.TestCase):
    def test_command_and_all_sdr_pixels(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)/"ultra hdr.jpg"
            base = os.environ["HDR_EXPORT_JPEG"]
            subprocess.run([sys.executable, hdr.__file__, os.environ["HDR_EXPORT_RAF"],
                            base, out], cwd=tmp, check=True)

            def rgb_digest(path):
                with Image.open(path) as image:
                    digest = hashlib.sha256()
                    for y in range(0, image.height, 128):
                        rect = (0, y, image.width, min(y+128, image.height))
                        digest.update(image.crop(rect).tobytes())
                    return image.mode, image.size, digest.digest()

            with patch.object(Image, "MAX_IMAGE_PIXELS", 11648*8736):
                self.assertEqual(rgb_digest(out), rgb_digest(base))


if __name__ == "__main__":
    unittest.main()
