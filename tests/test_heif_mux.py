"""Single-image and tiled HEIF tests. Set HEIF_FULL_FRAME=1 for optional
102 MP decoding with heif-convert. Otherwise only small images are decoded.
"""
# SPDX-License-Identifier: GPL-2.0-only
import ctypes as ct
import os
import struct
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
# VideoToolbox software Main10, neutral 128x96 P010 ramp. tests/heif_fixture.m
# generated these hvcC payloads and IDR slices. Only the base image is used,
# with no optional type 62 enhancement NAL.
FIXTURES = {
    "hlg": (18, bytes.fromhex("""
        012220000000b000000000001ef000fcfdfafa00000f03a0000100174001
        0c01ffff222000000300b0000003000003001e3c09a10001002342010122
        2000000300b0000003000003001ea01020613673e491226fe5c4dc244824
        02a2000100084401c0252f813240"""), bytes.fromhex("""
        0000005b2601ad0ec23055ed8c524656046815b433c4589d75f87afe9898
        788dc5349ede8016f0a170493aec9d122b0933300ecd0bd3d11b4f3d26f1
        c9b72d86da1bee8df5eb9e7f812456cf510cc47a038f81bf0458edaf6a4c
        15fb11285f""")),
    "pq": (16, bytes.fromhex("""
        012220000000b000000000001ef000fcfdfafa00000f03a0000100174001
        0c01ffff222000000300b0000003000003001e3c09a10001002442010122
        2000000300b0000003000003001ea01020613673e491226fe5c4dc244026
        d808a2000100084401c0252f81b240"""), bytes.fromhex("""
        000000732601ad0ee85ba3ae8524571660d832bac8704e0bea1ffbe2bc74
        b95f1e21dfd35412d850b8573e05bfbd3989619418c774c77ed9d0eb3500
        9433b6460985388623caf6f132556e94a8f3fe2d4ead6ae04c2d18f0b800
        75ffe1fffc0a1264db29ea863a0683cecc7d33fc21595725edbd3d81e0""")),
}


class Fragment(ct.Structure):
    _fields_ = [("data", ct.c_char_p), ("length", ct.c_uint32)]


# Alternate flat Y=128 IDR tiles from the same software encoder and config
# as FIXTURES. A single ramp tile makes incorrect row/column order visible.
DARK = {
    "pq": bytes.fromhex("000000192601ad0ee855f0ad8fef16c64bdd88ea8a082433d6eec53beb"),
    "hlg": bytes.fromhex("0000001a2601ad0ec23055f0ad8fef16c64bdd88ea8a082433d6eec53beb"),
}

# Neutral 512x512 Main10 images generated with tests/heif_fixture.m using
# width = height = 512 and all samples 512. The IDRs share the same suffix.
TAIL = bytes.fromhex("""
    55f2ae4b12ed28e492c887b42ae88f600001d40006580050000003000734a30a
    ba23d800007a800120000ce000000300000300000301c393000140000e200000
    0300000300000300000300000734870000030000030000030000030000030000
    0300000302b20000030000030000030000030000030000030000046400000300
    0003000003000003000003000003000072400000030000030000030000030000
    030000030003e2000003000003000003000003000003000003000e38""")
HEADER = bytes.fromhex("""
    012220000000b000000000005af000fcfdfafa00000f03a00001001740010c01
    ffff222000000300b0000003000003005a3c09a1000100254201012220000003
    00b0000003000003005aa0040200804d9cf924489bf97137""")
LARGE = {
    "hlg": (HEADER + bytes.fromhex("0912090080a2000100084401c0252f853240"),
            bytes.fromhex("000000c82601ad0ec2220bdc5af5ad20") + TAIL),
    "pq": (HEADER + bytes.fromhex("091009b602a2000100084401c0252f85b240"),
           bytes.fromhex("000000c72601ad0ee105ee2d7ad690") + TAIL),
}


def boxes(data):
    result = {}
    while data:
        length = int.from_bytes(data[:4], "big")
        if not 8 <= length <= len(data) or data[4:8] in result:
            raise ValueError("Invalid box size or duplicate")
        result[data[4:8]] = data[8:length]
        data = data[length:]
    return result


class TestHeifMux(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        cls.work = Path(work.name)
        src = ROOT / "payload/src/pro_hdr_heif_neon.c"
        stub = cls.work / "menu.c"
        stub.write_text("unsigned gfx_pro_native_menus_get_jpeg_hdr(void) { return 0; }")
        lib = cls.work / "mux.so"
        subprocess.run(["clang", "-std=c11", "-O2", "-shared", "-fPIC", src, stub, "-o", lib], check=True)
        cls.lib = ct.CDLL(str(lib))

    def mux(self, name):
        mux = getattr(self.lib, f"gfx_heif_write_{name}_hif")
        mux.argtypes = [ct.c_uint16, ct.c_uint16, ct.c_void_p, ct.c_uint32,
                        ct.c_void_p, ct.c_uint32, ct.c_void_p, ct.c_uint32]
        mux.restype = ct.c_uint32
        return mux

    def image(self, name):
        _, cfg, item = FIXTURES[name]
        size = 258 + len(cfg) + len(item)
        buf = ct.create_string_buffer(size+2)
        self.assertEqual(self.mux(name)(128, 96, cfg, len(cfg), item, len(item), ct.byref(buf, 1), size), size)
        self.assertEqual(buf[0] + buf[-1], bytes(2))
        return buf.raw[1:-1]

    def grid_writer(self):
        fn = self.lib.gfx_heif_write_grid_hif
        fn.argtypes = [ct.c_uint16]*4 + [ct.c_void_p, ct.c_uint32, ct.c_void_p,
                                        ct.c_uint32, ct.c_void_p, ct.c_uint32, ct.c_uint32]
        fn.restype = ct.c_uint32
        return fn

    def grid(self, name, width=242, height=180, large=False):
        transfer, cfg, ramp = FIXTURES[name]
        if large:
            cfg, flat = LARGE[name]
            tw = th = 512
            items = [flat]*414
        else:
            tw, th = 128, 96
            items = [DARK[name], ramp, DARK[name], DARK[name]]
        count = len(items)
        tiles = (Fragment*count)(*(Fragment(x, len(x)) for x in items))
        cap = 309 + 44*count + len(cfg) + sum(map(len, items))
        out = ct.create_string_buffer(cap+2)
        self.assertEqual(self.grid_writer()(width, height, tw, th, cfg, len(cfg), tiles, count,
                                            ct.byref(out, 1), cap, transfer), cap)
        self.assertEqual(out[0]+out[-1], bytes(2))
        image = out.raw[1:-1]
        top = boxes(image)
        descriptor = struct.pack(">HBBHH", 0, (height-1)//th, (width-1)//tw, width, height)
        self.assertEqual(top[b"mdat"], descriptor + b"".join(items))
        meta = boxes(top[b"meta"][4:])
        refs = boxes(meta[b"iref"][4:])[b"dimg"]
        self.assertEqual(refs, struct.pack(f">{count+2}H", 1, count, *range(2, count+2)))
        offset = len(image) - len(top[b"mdat"])
        for i, item in enumerate([descriptor, *items]):
            self.assertEqual(struct.unpack_from(">HHHII", meta[b"iloc"], 8 + 14*i),
                             (i+1, 0, 1, offset, len(item)))
            info = meta[b"iinf"][6+21*i:6+21*(i+1)]
            self.assertEqual(info[11], int(i > 0))
            self.assertEqual(info[16:20], b"hvc1" if i else b"grid")
            offset += len(item)
        self.assertEqual(offset, len(image))
        return image

    def test_grid(self):
        for name in FIXTURES:
            self.grid(name)
            self.grid(name, 256, 192)
            self.grid(name, 11648, 8736, True)

    def test_invalid_grid(self):
        transfer, cfg, item = FIXTURES["pq"]
        tiles = (Fragment*4)(*(Fragment(item, len(item)) for _ in range(4)))
        size = 309 + 44*4 + len(cfg) + 4*len(item)
        out = ct.create_string_buffer(size)

        def reject(w=242, h=180, tw=128, th=96, count=4, cap=size, t=transfer):
            before = out.raw
            self.assertFalse(self.grid_writer()(w, h, tw, th, cfg, len(cfg), tiles, count,
                                                out, cap, t))
            self.assertEqual(out.raw, before)

        reject(cap=size-1)
        reject(w=0)
        reject(th=0)
        reject(tw=127)
        reject(count=3)
        reject(count=5)
        reject(t=1)
        reject(w=514, tw=2, count=514)
        reject(w=512, h=512, tw=2, th=2, count=65536)
        for n in (0, 1, len(item)-1, 0xffffffff):
            tiles[3].length = n
            reject()
        tiles[3] = Fragment(None, len(item))
        reject()
        ct.memmove(out, item, len(item))
        tiles[3] = Fragment(ct.cast(out, ct.c_char_p), len(item))
        reject()
        tiles[3] = Fragment(item, len(item))
        ct.memmove(out, tiles, ct.sizeof(tiles))
        tiles = ct.cast(out, ct.POINTER(Fragment))
        reject()

    @unittest.skipUnless(shutil.which("heif-convert"), "needs libheif with HEVC decoder")
    def test_external_grid(self):
        for name in FIXTURES:
            src, dst = self.work / f"grid-{name}.hif", self.work / f"grid-{name}.y4m"
            src.write_bytes(self.grid(name))
            subprocess.run(["heif-convert", src, dst], check=True, stdout=subprocess.DEVNULL)
            header, frame, pixels = dst.read_bytes().split(b"\n", 2)
            self.assertIn(b"W242 H180", header)
            self.assertTrue(frame.startswith(b"FRAME"))

            def y(x, row):
                return pixels[row*242+x]

            self.assertLess(y(100, 40), 80)
            self.assertGreater(y(228, 40), 160)
            self.assertLess(y(100, 140), 80)
            self.assertLess(y(228, 140), 80)

    @unittest.skipUnless(os.environ.get("HEIF_FULL_FRAME") and shutil.which("heif-convert"),
                         "set HEIF_FULL_FRAME=1 to decode 102 MP grids via libheif")
    def test_external_full_grid(self):
        for name in FIXTURES:
            src, dst = self.work / f"large-{name}.hif", self.work / f"large-{name}.y4m"
            src.write_bytes(self.grid(name, 11648, 8736, True))
            subprocess.run(["heif-convert", src, dst], check=True, stdout=subprocess.DEVNULL)
            with dst.open("rb") as stream:
                self.assertIn(b"W11648 H8736", stream.readline())
                self.assertTrue(stream.readline().startswith(b"FRAME"))
                start = stream.tell()
                self.assertGreaterEqual(dst.stat().st_size - start, 11648*8736*3//2)
                # Verify decoded neutral luma at each corner, including the
                # cropped lower-right tile, without loading the full image.
                for row in (0, 8735):
                    for col in (0, 11647):
                        stream.seek(start + 11648*row + col)
                        self.assertAlmostEqual(stream.read(1)[0], 128, delta=5)
            dst.unlink()

    def test_containers(self):
        for name, (transfer, cfg, item) in FIXTURES.items():
            image = self.image(name)
            top = boxes(image)
            self.assertEqual(top[b"ftyp"], b"heix" + bytes(4) + b"mif1heix")
            self.assertEqual(top[b"mdat"], item)
            meta = boxes(top[b"meta"][4:])
            self.assertEqual(meta[b"pitm"], bytes(5) + b"\1")
            self.assertEqual(boxes(meta[b"iinf"][6:])[b"infe"][8:], b"hvc1\0")
            self.assertEqual(meta[b"iloc"][-8:], (len(image)-len(item)).to_bytes(4, "big") + len(item).to_bytes(4, "big"))
            props = boxes(meta[b"iprp"])
            self.assertEqual(props[b"ipma"][-7:], bytes([0, 1, 4, 129, 2, 3, 132]))
            attrs = boxes(props[b"ipco"])
            self.assertEqual(list(attrs), [b"hvcC", b"ispe", b"pixi", b"colr"])
            self.assertEqual(attrs[b"hvcC"], cfg)
            self.assertEqual(attrs[b"ispe"], bytes(7) + b"\x80" + bytes(3) + b"\x60")
            self.assertEqual(attrs[b"pixi"], bytes(4) + bytes([3, 10, 10, 10]))
            self.assertEqual(attrs[b"colr"], b"nclx" + bytes([0, 9, 0, transfer, 0, 9, 128]))

    def test_rejects_before_writing(self):
        for name, (_, cfg, item) in FIXTURES.items():
            mux = self.mux(name)
            buf = ct.create_string_buffer(1024)
            def reject(w=128, h=96, c=cfg, i=item, cap=1024):
                self.assertFalse(mux(w, h, c, len(c), i, len(i), buf, cap))
                self.assertEqual(buf.raw, bytes(1024))
            reject(w=0)
            reject(h=95)
            reject(w=130)
            reject(h=94)
            reject(c=FIXTURES["pq" if name == "hlg" else "hlg"][1])
            # Corrupt an emulation prevention byte inside the SPS.
            pos = cfg.index(b"\0\0\3", cfg.index(b"\x42\x01"))
            reject(c=cfg[:pos+2] + b"\x01" + cfg[pos+3:])
            reject(cap=257+len(cfg)+len(item))
            reject(i=item+item)
            reject(i=b"\0\0\0\1" + item[4:])
            reject(i=b"\xff"*4+item[4:])
            reject(i=item[:4]+b"\x40"+item[5:])
            for j in range(len(cfg)):
                reject(c=cfg[:j])
            for j in range(len(item)):
                reject(i=item[:j])
            for j, value in ((0, 0), (1, 1), (16, 0xfc), (17, 0xf8), (18, 0xf8), (23, 32)):
                reject(c=cfg[:j] + bytes([value]) + cfg[j+1:])
            self.assertFalse(mux(128, 96, cfg, 0xffffffff, item, len(item), buf, 0xffffffff))
            buf.value = b""
            ct.memmove(buf, cfg, len(cfg))
            before = buf.raw
            self.assertFalse(mux(128, 96, buf, len(cfg), item, len(item), buf, 1024))
            self.assertEqual(buf.raw, before)

    @unittest.skipUnless(shutil.which("heif-convert"), "needs libheif with HEVC decoder")
    def test_external_decode(self):
        for name in FIXTURES:
            src, dst = self.work / f"{name}.hif", self.work / f"{name}.png"
            src.write_bytes(self.image(name))
            subprocess.run(["heif-convert", src, dst], check=True, stdout=subprocess.DEVNULL)
            png = dst.read_bytes()
            self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
            self.assertEqual(png[16:24], bytes.fromhex("0000008000000060"))


if __name__ == "__main__":
    unittest.main()
