# SPDX-License-Identifier: GPL-2.0-only
"""The loader download: pinned address, exact files only, clear stops. No network is used."""

import hashlib
import io
import tempfile
import unittest
import urllib.error
from pathlib import Path
from unittest import mock

from packer import loader_files as lf


class LoaderFiles(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name) / "assets"
        self.source = Path(tmp.name) / "mine"
        self.good = {f"file{i}.bin": bytes([i]) * (20 + i) for i in range(6)}
        table = {n: (len(d), hashlib.sha256(d).hexdigest()) for n, d in self.good.items()}
        patch = mock.patch.object(lf, "FILES", table)
        patch.start()
        self.addCleanup(patch.stop)
        self.asked, self.said = [], []

    def get(self, answers, **more):
        """answers(repository, name) gives the bytes or an error."""
        def urlopen(address, timeout):
            self.asked.append(address)
            repository = next(r for r in lf.REPOSITORIES if f"/{r}/" in address)
            result = answers(repository, address.rsplit("/", 1)[1])
            if isinstance(result, Exception):
                raise result
            return io.BytesIO(result)
        with mock.patch.object(lf.urllib.request, "urlopen", urlopen):
            lf.ensure(folder=self.folder, say=self.said.append, **more)

    def saved(self):
        return {p.name: p.read_bytes() for p in self.folder.glob("*")} if self.folder.exists() else {}

    def test_downloads_once_from_the_pinned_commit(self):
        self.get(lambda r, n: self.good[n])
        self.assertEqual(self.saved(), self.good)
        self.assertEqual(len(self.asked), 6)
        for address in self.asked:
            self.assertRegex(address, r"^https://raw\.githubusercontent\.com/justjake/fujimod/[0-9a-f]{40}/")
        self.assertIn(lf.REPOSITORIES[0], "\n".join(self.said))
        self.get(lambda r, n: self.fail("downloaded twice"))

    def test_second_address(self):
        gone = urllib.error.HTTPError("", 404, "Not Found", None, None)
        for first in (gone, b"wrong", urllib.error.URLError("no route")):
            with self.subTest(first=first):
                for p in self.folder.glob("*"):
                    p.unlink()
                self.get(lambda r, n: self.good[n] if r == lf.REPOSITORIES[1] else first)
                self.assertEqual(self.saved(), self.good)

    def test_nothing_is_saved_when_one_file_fails(self):
        same_size = bytes(len(self.good["file5.bin"]))
        for bad in (urllib.error.URLError("offline"), TimeoutError("slow"), b"", same_size, self.good["file5.bin"] + b"x"):
            with self.subTest(bad=bad), self.assertRaisesRegex(lf.LoaderFileError, "(?s)file5.bin.*Nothing was saved.*--loader-dir"):
                self.get(lambda r, n: bad if n == "file5.bin" else self.good[n])
            self.assertEqual(self.saved(), {})

    def test_wrong_file_in_place_stops(self):
        self.folder.mkdir()
        (self.folder / "file2.bin").write_bytes(b"other")
        with self.assertRaisesRegex(lf.LoaderFileError, "file2.bin is wrong"):
            self.get(lambda r, n: self.good[n])
        self.assertEqual(self.saved(), {"file2.bin": b"other"})
        with self.assertRaises(lf.LoaderFileError):
            lf.read("file2.bin", self.folder)

    def test_files_the_user_already_has(self):
        no_network = lambda r, n: self.fail("used the network")
        with self.assertRaisesRegex(lf.LoaderFileError, "does not exist"):
            self.get(no_network, source=self.source)
        self.source.mkdir()
        for name, data in self.good.items():
            (self.source / name).write_bytes(data)
        (self.source / "file3.bin").write_bytes(b"other")
        with self.assertRaisesRegex(lf.LoaderFileError, "file3.bin is wrong"):
            self.get(no_network, source=self.source)
        self.assertEqual(self.saved(), {})
        (self.source / "file3.bin").write_bytes(self.good["file3.bin"])
        self.get(no_network, source=self.source)
        self.assertEqual(self.saved(), self.good)

    def test_offline_option(self):
        with self.assertRaisesRegex(lf.LoaderFileError, "--offline"):
            self.get(lambda r, n: self.fail("used the network"), offline=True)


if __name__ == "__main__":
    unittest.main()
