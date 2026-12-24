"""Exercise the stock rating packet and scan preservation without a camera."""
# SPDX-License-Identifier: GPL-2.0-only
import ctypes as ct
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from xml.etree import ElementTree as ET


XMP = b"http://ns.adobe.com/xap/1.0/\0"
RATING = "{http://ns.adobe.com/xap/1.0/}Rating"
ITEM = "{http://ns.google.com/photos/1.0/container/item/}"
PACKET = (XMP + b'<x:xmpmeta xmlns:x="adobe:ns:meta/">'
          b'<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
          b'<rdf:Description rdf:about="" xmlns:xmp="http://ns.adobe.com/xap/1.0/">'
          b'<xmp:Rating>3</xmp:Rating></rdf:Description></rdf:RDF></x:xmpmeta>')


class Frame(ct.Structure):
    _fields_ = [("capture", ct.c_uint32), ("render", ct.c_uint32),
                ("width", ct.c_uint16), ("height", ct.c_uint16)]


class Source(ct.Structure):
    _fields_ = [("frame", Frame), ("plane", ct.POINTER(ct.c_uint16)),
                ("length", ct.c_uint32), ("pitch", ct.c_uint32),
                ("white", ct.c_uint16), ("scale", ct.c_uint16)]


class Bayer(ct.Structure):
    _fields_ = [("capture", ct.c_uint32), ("active", ct.POINTER(ct.c_uint16)),
                ("length", ct.c_uint32), ("pitch", ct.c_uint32),
                ("width", ct.c_uint16), ("height", ct.c_uint16),
                ("black", ct.c_uint16 * 4), ("green", ct.c_uint32)]


class Registration(ct.Structure):
    _fields_ = [("frame", Frame), ("left", ct.c_uint16), ("top", ct.c_uint16),
                ("coeff", (ct.c_int16 * 2) * 5)]


class Map(ct.Structure):
    _fields_ = [("frame", Frame), ("metadata", ct.c_uint32 * 9),
                ("jpeg", ct.c_void_p), ("length", ct.c_uint32)]


class Fragment(ct.Structure):
    _fields_ = [("data", ct.c_char_p), ("length", ct.c_uint32)]


def app1(packet):
    return b"\xff\xe1" + struct.pack(">H", len(packet) + 2) + packet


def segments(jpeg):
    pos = 2
    while jpeg[pos:pos+2] != b"\xff\xda":
        assert jpeg[pos] == 255
        end = pos + 2 + int.from_bytes(jpeg[pos+2:pos+4], "big")
        yield jpeg[pos+1], pos, jpeg[pos+4:end]
        pos = end
    yield 0xda, pos, jpeg[pos:]


class TestHdrJpeg(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        lib = Path(work.name) / "hdr.so"
        src = Path(__file__).resolve().parents[1] / "payload/src/pro_hdr_heif_neon.c"
        stub = Path(work.name) / "menu.c"
        stub.write_text("unsigned gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }")
        subprocess.run(["clang", "-std=c11", "-O2", "-shared", "-fPIC", src, stub,
                        "-o", lib], check=True)
        cls.code = ct.CDLL(str(lib))
        gray = bytes(range(32)) * 24
        buf = ct.create_string_buffer(4096)
        size = cls.code.gfx_ultrahdr_encode_gray_jpeg(gray, 32, 24, buf, len(buf))
        assert size
        cls.sample = buf[:2] + app1(b"Exif\0\0" + bytes(256)) + buf[2:size]

    def pack(self, jpeg, split=0, capacity=None):
        sof = next(s for mark, _, s in segments(jpeg) if mark == 0xc0)
        h, w = struct.unpack_from(">HH", sof, 1)
        gw, gh = (w + 7) // 8, (h + 7) // 8
        row = [4096 << (4*x//gw) for x in range(gw)]
        plane = (ct.c_uint16 * (gw*gh))(*(row*gh))
        source = Source(Frame(5, 11, w, h), plane, ct.sizeof(plane), 2*gw, 4096, 8)
        gray = ct.create_string_buffer(gw*gh)
        gain = ct.create_string_buffer(2*gw*gh + 2048)
        gainmap = Map()
        self.assertTrue(self.code.gfx_pro_uhdr_prepare(
            ct.byref(source), gray, len(gray), gain, len(gain), ct.byref(gainmap)))
        chunks = (jpeg[:split], jpeg[split:]) if split else (jpeg,)
        parts = (Fragment * len(chunks))(*(Fragment(c, len(c)) for c in chunks))
        out = ct.create_string_buffer(capacity or len(jpeg) + gainmap.length + 4096)
        length = self.code.gfx_pro_uhdr_finish(
            ct.byref(source.frame), ct.byref(gainmap), parts, len(parts), out, len(out))
        return out[:length]

    def check_packet(self, jpeg):
        result = self.pack(jpeg)
        self.assertGreater(len(result), len(jpeg))
        mpf, = [pos+8 for m, pos, s in segments(result) if m == 0xe2 and s.startswith(b"MPF\0")]
        end = struct.unpack_from(">I", result, mpf+54)[0]
        length, offset = struct.unpack_from(">II", result, mpf+70)
        self.assertEqual((mpf+offset, end+length), (end, len(result)))
        self.assertEqual(result[end-2:end+2], b"\xff\xd9\xff\xd8")

        def metadata(data):
            packets, others = [], []
            for marker, _, content in segments(data):
                if marker == 0xe1 and content.startswith(XMP):
                    packets.append(ET.fromstring(content[len(XMP):]))
                elif marker != 0xe2 or not content.startswith((b"MPF\0", b"urn:iso:std:iso:ts:21496")):
                    others.append((marker, content))
            self.assertEqual(len(packets), 1)
            return packets[0], others

        before, original = metadata(jpeg)
        after, preserved = metadata(result[:end])
        self.assertEqual(preserved, original)  # Includes Exif, FPXR and the entire scan.
        self.assertIsNotNone(before.findtext(".//"+RATING))
        self.assertEqual(after.findtext(".//"+RATING), before.findtext(".//"+RATING))
        lengths = [node.get(ITEM+"Length") for node in after.iter()
                   if node.get(ITEM+"Semantic") == "GainMap"]
        self.assertEqual(lengths, [str(length)])
        return result

    def test_rating_and_split_markers(self):
        jpeg = self.sample[:2] + app1(PACKET + b" "*12000) + self.sample[2:]
        expected = self.check_packet(jpeg)
        for split in (1, 5, 23, 12000, len(jpeg)-1):
            self.assertEqual(self.pack(jpeg, split, len(expected)), expected)
        self.assertFalse(self.pack(jpeg, 5, len(expected)-1))

    def test_gain_quantization(self):
        result = self.pack(self.sample)
        mpf, = [pos+8 for m, pos, s in segments(result) if m == 0xe2 and s.startswith(b"MPF\0")]
        end = struct.unpack_from(">I", result, mpf+54)[0]
        tables = [next(s for m, _, s in segments(data) if m == 0xdb)
                  for data in (result[:end], result[end:])]
        self.assertEqual(tables[0][:3], bytes([0, 8, 6]))
        self.assertEqual(tables[1], bytes([0, 8]) + bytes([1])*63)

    def test_bayer_phases_and_padding(self):
        pitch = 29
        for parity in (0, 1):
            raw = (ct.c_uint16 * (pitch*22))(*([65535]*(pitch*22)))
            src = Bayer(5, raw, ct.sizeof(raw), 2*pitch, 22, 22, (4000, 4200, 4400, 4600), parity)
            fit = Registration(Frame(5, 7, 16, 16), 2, 2)
            for y in range(22):
                for x in range(22):
                    if (x+y) % 2 == parity:
                        # Negative samples test subtraction before clipping.
                        bias = src.black[2*(y%2)+x%2]
                        raw[y*pitch+x] = bias + x*13 + y*20 - 245
            original = bytes(raw)
            for dx, dy in ((0, 0), (1, -1), (1, 0), (-2, -2), (2, 2)):
                fit.coeff[0][:] = (256*dx, 256*dy)
                grid = (ct.c_uint16 * 5)(0, 0, 0, 0, 0xaaaa)
                self.assertEqual(self.code.gfx_pro_uhdr_bayer_grid(
                    ct.byref(src), ct.byref(fit), grid, 8), 4)
                expected = [max(0, int((x+dx+5.5)*13 + (y+dy+5.5)*20 - 245 + .5))
                            for y in (0, 8) for x in (0, 8)]
                self.assertEqual(list(grid), expected + [0xaaaa])
                self.assertEqual(bytes(raw), original)

    def test_bayer_invalid_inputs(self):
        raw = (ct.c_uint16 * 256)(*([4000]*256))
        src = Bayer(5, raw, ct.sizeof(raw), 32, 16, 16, (1, 2, 3, 4), 0)
        fit = Registration(Frame(5, 7, 16, 16), 0, 0)
        grid = (ct.c_uint16 * 4)()

        def reject(dest=grid, capacity=8):
            self.assertFalse(self.code.gfx_pro_uhdr_bayer_grid(
                ct.byref(src), ct.byref(fit), dest, capacity))

        reject(capacity=7)
        reject(raw)
        reject(ct.byref(fit))
        reject(ct.byref(src))
        for obj, field, invalid in ((src, "capture", 4), (fit.frame, "render", 0),
                                    (src, "pitch", 31), (src, "pitch", 30),
                                    (src, "green", 2), (src, "length", 511),
                                    (fit.frame, "width", 15), (fit, "top", 1)):
            saved = getattr(obj, field)
            setattr(obj, field, invalid)
            reject()
            setattr(obj, field, saved)
        for shift in (-32768, -128, 128, 32767):
            fit.coeff[0][0] = shift
            reject()
        self.assertEqual(list(raw), [4000]*256)

    def test_ambiguous_or_oversize_metadata(self):
        for extra in (app1(PACKET)*2, app1(PACKET.ljust(65533)),
                      app1(PACKET.replace(b"</rdf:RDF>", b"")),
                      app1(PACKET.replace(b">3<", b">http://ns.adobe.com/hdr-gain-map/1.0/<")),
                      app1(b"http://ns.adobe.com/xmp/extension/\0")):
            self.assertFalse(self.pack(self.sample[:2]+extra+self.sample[2:]))

    @unittest.skipUnless(os.environ.get("HDR_STOCK_JPEG"), "optional stock rating JPEG")
    def test_supplied_photo(self):
        jpeg = Path(os.environ["HDR_STOCK_JPEG"]).read_bytes()
        package = self.check_packet(jpeg)
        print(f"Supplied {len(jpeg)} byte JPEG with synthetic map, {len(package)} bytes, "
              "single XMP, rating, Exif, scan and MPF verified")


if __name__ == "__main__":
    unittest.main()
