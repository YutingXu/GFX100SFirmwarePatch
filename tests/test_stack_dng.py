"""Verify the RGGB stack DNG stream with TIFF tags, exact samples and optional LibRaw."""
# SPDX-License-Identifier: GPL-2.0-only
import ctypes as c
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import callback_errors  # noqa: F401  an error in a callback fails the test
import unittest


SINK = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_uint)
SOURCE = Path(__file__).resolve().parents[1] / "payload/src/pro_trial_stack.c"


@unittest.skipUnless(shutil.which("clang"), "needs host Clang")
class StackDng(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)
        lib = cls.folder / "stack.so"
        subprocess.run(["clang", "-O2", "-std=c11", "-fPIC",
                        "-dynamiclib" if sys.platform == "darwin" else "-shared",
                        SOURCE, "-o", lib], check=True)
        cls.lib = c.CDLL(str(lib))
        cls.lib.pro_stack_dng.restype = c.c_uint
        cls.lib.pro_stack_dng.argtypes = [c.POINTER(c.c_uint16), c.c_uint, c.c_uint,
                                          c.c_uint, SINK, c.c_void_p]

    def stream(self, width, height, stride, stop=None):
        values = (c.c_uint32 * 8)()
        self.assertEqual(self.lib.pro_trial_stack(7, values), 1)
        tile = tuple(values[1:5])
        self.assertEqual(tile, (1006, 2007, 3007, 4007))
        pixels = [tile[2*(y % 2)+x % 2] for y in range(height) for x in range(width)]
        image = (c.c_uint16 * (height*stride))()
        for y in range(height):
            for x in range(stride):
                image[y*stride+x] = pixels[y*width+x] if x < width else 0xdead
        out = bytearray()

        @SINK
        def sink(ctx, ptr, n):
            if stop is not None and len(out) >= stop:
                return 0
            out.extend(c.string_at(ptr, n))
            return 1

        size = self.lib.pro_stack_dng(image, width, height, stride, sink, None)
        return size, out, pixels

    def test_tags_and_samples(self):
        for w, h in ((2, 2), (18, 12), (64, 64)):
            n, data, pixels = self.stream(w, h, w+3)
            self.assertEqual(n, 416+2*w*h)
            self.assertEqual(n, len(data))
            self.assertEqual(struct.unpack_from("<2sHIH", data), (b"II", 42, 8, 24))
            entries = [struct.unpack_from("<HHII", data, 10+12*i) for i in range(24)]
            tags = {tag: (kind, count, value) for tag, kind, count, value in entries}
            self.assertEqual([row[0] for row in entries], sorted(tags))
            self.assertEqual(struct.unpack_from("<I", data, 10+12*24), (0,))
            expected = {
                254: (4,1,0), 256: (4,1,w), 257: (4,1,h), 258: (3,1,16), 259: (3,1,1),
                262: (3,1,32803), 273: (4,1,416), 274: (3,1,1), 277: (3,1,1),
                278: (4,1,h), 279: (4,1,2*w*h), 284: (3,1,1), 33421: (3,2,0x20002),
                33422: (1,4,0x02010100), 50706: (1,4,0x101), 50707: (1,4,0x101),
                50708: (2,13,304), 50710: (1,3,0x20100), 50711: (3,1,1), 50714: (3,1,0),
                50717: (4,1,65535), 50721: (10,9,320), 50728: (5,3,392), 50778: (3,1,21)
            }
            self.assertEqual(tags, expected)
            self.assertEqual(data[304:317], b"Trial RGGB16\0")
            self.assertEqual(struct.unpack_from("<18i", data, 320)[1::2], (10000,)*9)
            self.assertEqual(struct.unpack_from("<6I", data, 392), (1,)*6)
            self.assertEqual(struct.unpack_from(f"<{w*h}H", data, 416), tuple(pixels))
            if w == h == 2:
                self.assertEqual(sum(i*b for i,b in enumerate(data, 1)), 3164060)

    def test_partial_sink_and_invalid_geometry(self):
        for stop in (0, 10, 298, 416, 420):
            n, data, _ = self.stream(2, 2, 2, stop)
            self.assertEqual((n, len(data)), (0, stop))
        for shape in ((0,2,2), (2,0,2), (2,3,2), (3,2,3), (2,2,1)):
            n, data, _ = self.stream(*shape)
            self.assertEqual((n, len(data)), (0, 0))

    def test_libraw(self):
        try:
            import rawpy
        except ImportError:
            self.skipTest("optional independent LibRaw decoder")
        n, data, pixels = self.stream(64, 64, 68)
        self.assertEqual(n, 8608)
        path = self.folder / "stack.dng"
        path.write_bytes(data)
        with rawpy.imread(str(path)) as image:
            self.assertEqual(image.raw_image.ravel().tolist(), pixels)
            self.assertEqual(image.white_level, 65535)
            self.assertEqual(image.black_level_per_channel, [0]*4)
            self.assertEqual(bytes(image.color_desc[i] for i in image.raw_pattern.ravel()), b"RGGB")


if __name__ == "__main__":
    unittest.main()
