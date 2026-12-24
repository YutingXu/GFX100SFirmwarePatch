"""Offline lossless JPEG component and 12-bit DNG interoperability checks."""
# SPDX-License-Identifier: GPL-2.0-only
import ctypes as c
from pathlib import Path
import shutil
import tempfile
import unittest


@unittest.skipUnless(shutil.which("clang"), "requires clang")
class LosslessDng(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            import numpy as np
            import rawpy
            from replay_ljpeg12 import SINK, encode, library
        except ImportError as exc:
            raise unittest.SkipTest(f"optional LibRaw check needs numpy and rawpy ({exc})")
        cls.np, cls.rawpy = np, rawpy
        cls.sink, cls.encode = SINK, staticmethod(encode)
        directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(directory.cleanup)
        cls.tmp = Path(directory.name)
        cls.lib = library(cls.tmp)

    def test_full_codes_and_entropy(self):
        np = self.np
        chart = np.arange(4096,dtype="<u2").reshape(64,64)
        rng = np.random.default_rng(123)
        images = [chart, chart[::-1,::-1].copy(), np.full_like(chart,2048),
                  np.tile(np.array([0,4095,4095,0],dtype="<u2"),(64,16)),
                  rng.integers(0,4096,size=(128,126),dtype="<u2")]
        for i, image in enumerate(images):
            with self.subTest(image=i):
                result = self.encode(self.lib, image)
                path = self.tmp/f"case{i}.dng"
                path.write_bytes(result)
                with self.rawpy.imread(str(path)) as raw:
                    self.assertEqual(raw.white_level,4095)
                    np.testing.assert_array_equal(raw.raw_image_visible, image)

    def test_abort_and_bounds(self):
        raw = self.np.arange(256,dtype="<u2").reshape(16,16)
        seen = 0
        stop = None
        @self.sink
        def writer(ctx, block, n):
            nonlocal seen
            seen += 1
            return int(stop != seen)
        strip = self.lib.pro_ljpeg12_strip
        def call(w=16,h=16,stride=16,total=256):
            return strip(raw.ctypes.data,total,w,h,stride,writer,None)
        count = call()
        self.assertGreater(count,0)
        for stop in range(1,seen+1):
            seen = 0
            self.assertEqual(call(),0)
            self.assertEqual(stop,seen)
        stop = None
        for dims in ((16,15,16,256),(15,16,16,256),(16,16,15,256),(16,16,16,255),
                     (16,16,0xffffffff,0xffffffff),(0,16,16,256),(16,0,16,256)):
            self.assertEqual(call(*dims),0)
        raw[-1,-1]=4096
        self.assertEqual(call(),0)
        self.assertEqual(self.lib.pro_ljpeg12_header(16,16,0,writer,None),0)
        self.assertEqual(self.lib.pro_ljpeg12_header(16,16,0xffffffff,writer,None),0)

    def test_padded_stride(self):
        raw=self.np.arange(4096,dtype="<u2").reshape(64,64)
        padded=self.np.pad(raw,((0,0),(0,6)),constant_values=65535)
        out=bytearray()
        @self.sink
        def writer(ctx,block,n):
            out.extend(c.string_at(block,n))
            return 1
        count=self.lib.pro_ljpeg12_strip(padded.ctypes.data,padded.size,64,64,70,writer,None)
        self.assertEqual(count,len(out))
        self.assertEqual(out,self.encode(self.lib,raw)[416:])

