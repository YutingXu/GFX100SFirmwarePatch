"""Offline host regressions for Wi-Fi, Auto Power Off, wake and manual gain."""
# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
SRC = HERE.parent / "payload/src"


def mock_wrappers(source, names, guard):
    """Select only the wrapper bodies that are otherwise stubs on the host.

    Their hardware interfaces are replaced by the test translation unit.
    Leave every other platform guard intact so the host HAL stays selected.
    """
    text = (SRC / source).read_text()
    for name in names:
        begin = text.index(" " + name + "(")
        end = text.index("\n}", begin)
        body = text[begin:end]
        if body.count(guard) != 1:
            raise ValueError(f"Review changed host guard in {name}")
        text = text[:begin] + body.replace(guard, "#if 1") + text[end:]
    return text


@unittest.skipUnless(shutil.which("clang"), "needs host Clang")
class HostPolicies(unittest.TestCase):
    def check_program(self, name, source=None, **includes):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / name
            for label, body in includes.items():
                (Path(tmp) / (label + ".inc")).write_text(body)
            cmd = ["clang", "-O1", "-std=c11", "-Wall", "-Wextra",
                   "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                   "-I", SRC, "-I", tmp, HERE / f"test_{name}.c"]
            if source:
                cmd.append(SRC / source)
            subprocess.run([*cmd, "-o", exe], check=True)
            subprocess.run([exe], check=True, timeout=15)

    def test_wifi(self):
        wifi = mock_wrappers("pro_wifi_bcm43438_accel.c", (
            "gfx_pro_wifi_hook_osl_delay", "gfx_pro_wifi_hook_kasago_tx",
            "gfx_pro_wifi_hook_sdioh_req_buf",
        ), "#if !defined(PRO_WIFI_HOST_TEST) && defined(__arm__)")
        self.check_program("wifi_policy", wifi=wifi)

    def test_sleep(self):
        sleep = mock_wrappers("pro_soft_sleep.c", ("gfx_pro_soft_sleep_ui_event_hook",),
                              "#if defined(__arm__) && !defined(PRO_SOFT_SLEEP_HOST_TEST)")
        self.check_program("sleep_policy", sleep=sleep)

    def test_manual_gain(self):
        self.check_program("manual_gain", "pro_live_nd_dgo_hook.c")


if __name__ == "__main__":
    unittest.main()
