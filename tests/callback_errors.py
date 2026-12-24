"""Errors in emulator callbacks must fail the test.
SPDX-License-Identifier: GPL-2.0-only

ctypes cannot pass a Python error through C. It only prints it, and the run goes on. Here the first one is kept.
The guests call raise_first() after each run. If nobody does, the test still ends with exit code 1.
"""
import atexit
import os
import sys

# On sys, because tests load this module both as callback_errors and as tests.callback_errors.
KEPT = sys.__dict__.setdefault("_gfx_callback_errors", [])


def _keep(info):
    KEPT.append(info.exc_value or RuntimeError(str(info.err_msg)))
    if len(KEPT) == 1:
        sys.__unraisablehook__(info)


def raise_first():
    if KEPT:
        first = KEPT[0]
        KEPT.clear()
        raise first


def _at_exit():
    if KEPT:
        print("An error in a callback was never raised, see above.", file=sys.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        os._exit(1)


if sys.unraisablehook.__name__ != "_keep":
    sys.unraisablehook = _keep
    atexit.register(_at_exit)
