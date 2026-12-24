"""SECOND LOOK: OFF, and a model file without the extra cutoffs, must give exactly what a build without the group gives.

The real pro_subject.c runs on the host. Only the ways to the camera are replaced: stock addresses, cache instructions and
the network. No camera timing is shown by this. SPDX-License-Identifier: GPL-2.0-only"""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "payload/src"
WAYS = (                                                           # what is replaced, by what, how often in the two files together
    (r"\*\)\(uintptr_t\)\(a\)\)", "*)mem(a))", 3),
    (r'__asm__ volatile\("mrs[^;]*;', "cpsr = 0x13u;", 1),
    (r"__asm__ volatile\([^;]*;", ";", 1),
    (r"\(uintptr_t\)\((image \+ [^;]*)\);", r"host(\1);", 2),
    (r"\(uintptr_t\)r->image", "host(r->image)", 1),
)


def host_sources(names):
    text = {n: (SRC / n).read_text() for n in names}
    for pattern, new, least in WAYS:
        count = 0
        for n in names:
            text[n], k = re.subn(pattern, new, text[n])
            count += k
        assert count >= least, f"{pattern}: {count} found"
    return text


@unittest.skipUnless(shutil.which("clang"), "host Clang unavailable")
class SecondLook(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        d = Path(cls.tmp.name)
        for name, text in host_sources(("pro_subject.c", "pro_subject_look.inc")).items():
            (d / name).write_text(text)
        cls.exe = {}
        for name, flags in (("without", ()), ("with", ("-DPRO_SECOND_LOOK=1",))):
            cls.exe[name] = d / name
            subprocess.run(["clang", "-DGFX_HOST_BUILD", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-int-to-pointer-cast", "-Wno-pointer-to-int-cast", *flags,
                            f'-DSUBJECT_C="{d / "pro_subject.c"}"', f"-I{d}", f"-I{SRC}", str(ROOT / "tests/test_second_look.c"),
                            "-o", str(cls.exe[name])], check=True)

    def out(self, name, *args):
        r = subprocess.run([str(self.exe[name]), *map(str, args)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout[-1500:] + r.stderr[-1500:])
        return r.stdout

    def test_off_is_todays_behaviour(self):
        for seed in range(4):
            for mode in (3, 4, 5):
                want = self.out("without", "trace", seed, mode, 120)
                self.assertGreater(len({line.split()[1] for line in want.splitlines()}), 1, "the trace never had a target")
                self.assertTrue(self.out("with", "trace", seed, mode, 120, 0) == want, "OFF differs")
                self.assertTrue(self.out("with", "trace", seed, mode, 32767, 1) == want, "a file without the cutoffs differs")

    def test_on_does_something(self):
        self.assertFalse(self.out("with", "trace", 1, 4, 120, 1) == self.out("without", "trace", 1, 4, 120))

    def test_rules(self):
        self.assertIn("rules hold", self.out("with", "rules"))


if __name__ == "__main__":
    unittest.main()
