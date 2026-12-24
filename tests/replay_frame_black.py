# SPDX-License-Identifier: GPL-2.0-only
"""The black level LIVE GND reads belongs to the photo it is filtering.

  python3 tests/replay_frame_black.py --stock-ram RAM --cfgdata CFGDATA --lib LIBUNICORN

Stock's own step scheduler runs here for the part of a still from the RAW to the picture. Its step 217 (0x022F0344)
writes the four words at job+0xED0. Step 59 sends the RAW to the picture task, where the filter sits.
Modelled: the measurement behind step 217, the engines, and the messages to other tasks.
"""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests.replay_clarity import CONTROL, DONE, EVENTS, PHOTO, SCHEDULED, Camera, Guest, library  # noqa: E402
from tests.replay_clarity_playback import ACTIONS  # noqa: E402

LEVEL, SEND = 217, 59
WAYS = {"development": (10,), "development, second way": (10, 66)}   # the two step lists of stock that hold step 59
# What engines and earlier steps report, in stock's numbering: the ends of steps 57, 67, 69 and 53 among them.
REPORTS = (1, 3, 5, 7, 18, 20, 21, 22, 23, 24, 25, 29, 30, 31, 32, 36, 40, 42, 44, 50, 191)
ENDS = {57: 58, 67: 68, 69: 70, 53: 54}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for o in ("--stock-ram", "--cfgdata"): p.add_argument(o, type=Path, required=True)
    p.add_argument("--lib", required=True)
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        c = Camera(Guest(library(a.lib, tmp), a.stock_ram.read_bytes(), a.cfgdata.read_bytes())); g = c.g
        ran, sent, level, hold = [], [], {}, []
        for f in (0x022C7E38, 0x022E4A60, 0x0229110C, 0x012E40F4, 0x021A49F8, 0x0239A91C, 0x0238FD08, 0x0229A5B0):
            g.on(f, lambda *_: 0)
        g.call(0x022912A4, 0)
        jobs = [g.call(0x022DF174, n) for n in range(4)]
        assert len(set(jobs)) == 4                              # every photo in work has its own job
        for n in (0, 1): c.photo(n, 0)

        def step(n, s, *_):
            ran.append((n, s))
            if s == SEND: sent.append((n, [g.w32(jobs[n] + 0xED0 + 4 * i) >> 9 for i in range(4)]))
            return 1
        for h in {g.w32(ACTIONS + 24 * i + 20) for i in range(241) if i != LEVEL} - {0}: g.on(h, step)

        def measured(j, *_):
            n = jobs.index(j); ran.append((n, LEVEL))
            for i, v in enumerate(level[n]): g.u32(j + 0x4074 + 4 * i, v << 9)
            return 0
        g.on(0x02315718, measured)                              # called by stock's step 217

        def begin(n, black, way):
            """A new photo in record n. Its job keeps whatever the last photo left there."""
            level[n] = black; g.u8(jobs[n] + 0xD45, 1)
            for f in (SCHEDULED, DONE, EVENTS): g.put(CONTROL + n * PHOTO + f, bytes(32))
            for e in WAYS[way]: c.flag(n, EVENTS, e)

        def report(n, r):
            c.flag(n, DONE, r); before = len(ran)
            g.call(0x022D3FF4, n); g.call(0x022D4BA8, n)
            for m, s in ran[before:]:
                if m == n and s in ENDS: report(n, ENDS[s])     # that engine finishes as well

        def check(n, black):
            mine = [s for m, s in ran if m == n]
            assert SEND in mine, ("never sent", mine)
            assert LEVEL in mine[:mine.index(SEND)], ("sent without its own level", mine)
            assert [s for s in sent if s[0] == n] == [(n, list(black))], sent

        one, two, old = (4101, 4100, 4104, 4105), (4090, 4091, 4092, 4093), (3950, 3951, 3952, 3953)
        for way in WAYS:
            for turn in range(len(REPORTS)):
                order = REPORTS[turn:] + REPORTS[:turn]
                ran.clear(); sent.clear(); begin(0, one, way)
                for i in range(4): g.u32(jobs[0] + 0xED0 + 4 * i, old[i] << 9)      # left by an earlier photo
                for r in order: report(0, r)
                check(0, one)
            print(f"{way}: {len(REPORTS)} orders of the reports, the level is always written before the RAW is sent")

            ran.clear(); sent.clear(); begin(0, one, way); begin(1, two, way)
            for r in REPORTS: report(1, r); report(0, r)
            check(0, one); check(1, two)
            print(f"{way}: two photos in work at once, each sent with its own level")

            for stop in range(len(REPORTS)):                    # cancelled after any number of reports, record used again
                ran.clear(); sent.clear(); begin(0, old, way)
                for r in REPORTS[:stop]: report(0, r)
                ran.clear(); sent.clear(); begin(0, two, way)
                for r in REPORTS: report(0, r)
                check(0, two)
            print(f"{way}: a photo after one cancelled at any point, sent with its own level")

        g.on(0x022F0344, lambda *_: 0)                          # step 217 cannot be done yet
        for way in WAYS:
            ran.clear(); sent.clear(); begin(0, one, way)
            for r in REPORTS: report(0, r)
            assert not sent, ran
        print("Step 217 still open: the RAW is not sent")
        print("PASS black level of the frame")


if __name__ == "__main__":
    main()
