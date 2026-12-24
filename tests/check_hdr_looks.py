"""Optional macOS 15+ ImageIO interoperability test. Run with PYTHONPATH=.
SPDX-License-Identifier: GPL-2.0-only
"""
from pathlib import Path
import argparse
import subprocess
import tempfile

from packer.user_looks import write_user_looks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--full-frame", action="store_true", help="Also measure 102 MP file sizes")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        cube = work / "swap.cube"
        cube.write_text("LUT_3D_SIZE 2\n" + "".join(
            f"{i >> 2} {i >> 1 & 1} {i & 1}\n" for i in range(8)))
        write_user_looks(work / "cube.c", cube, None)
        exe = work / "check"
        subprocess.run(["clang", "-std=c11", "-O2", "-Ipayload/src", "-DPRO_HWLUT_HOST_TEST",
                        "tests/imageio_hdr.c", "payload/src/pro_hdr_heif_neon.c",
                        "payload/src/pro_still_export.c",
                        "payload/src/pro_hw_lut_rawconv.c", "payload/src/pro_cinema_log_luts.c",
                        "payload/src/pro_natural_color_isp.c",
                        work / "cube.c", "-framework", "ImageIO", "-framework", "CoreGraphics",
                        "-framework", "CoreFoundation", "-o", exe], check=True)
        subprocess.run([exe] + (["--full-frame"] if args.full_frame else []), cwd=work, check=True)


if __name__ == "__main__":
    main()
