# SPDX-License-Identifier: GPL-2.0-only
"""How large RAW pictures may be: the functions of pro_movie_raw.c on this computer, tests/test_movie_raw_budget.c."""
import re, shutil, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Budget(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "no C compiler")
    def test_budget(self):
        src = (ROOT / "payload/src/pro_movie_raw.c").read_text()
        cut = lambda a, b: src[src.index(a):src.index(b, src.index(a))]
        names = re.findall(r"^    ((?:BUDGET|BUDGET_MIN|BUDGET_SLOW) = \d+,)", src, re.M); self.assertEqual(len(names), 3)
        body = "enum { %s };\n" % " ".join(names) + cut("#define LINES_4K", "static uint32_t wanted") + cut("static uint32_t full_budget", "/* A RAW clip stays")
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "body.inc").write_text(body); exe = Path(d) / "t"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", f'-DBODY="{d}/body.inc"', str(ROOT / "tests/test_movie_raw_budget.c"), "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True); print(r.stdout, end="")
            self.assertEqual(r.returncode, 0, r.stderr); self.assertTrue(r.stdout.endswith("budget: OK\n"))


if __name__ == "__main__": unittest.main()
