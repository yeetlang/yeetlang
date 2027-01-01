#!/usr/bin/env python3
"""
test_no_stdlib_shadowing.py — guard: no toolchain Python file may shadow a
Python standard-library module.

Python puts a script's own directory first on sys.path, so a file such as
platform/transpiler/tokenize.py silently replaces the stdlib module of the same
name for every import made while the transpiler runs (inspect, traceback,
linecache and dataclasses all import tokenize). That really happened: a stray
theme script named tokenize.py ran on import, wrote files relative to the
working directory, and printed "done" into `yeet emit` output.

This suite fails if any .py file (or package directory) in a directory the
toolchain runs scripts from is named after a stdlib module.
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))          # .../transpiler/tests
TRANSPILER = os.path.dirname(HERE)                           # .../transpiler
PLATFORM = os.path.dirname(TRANSPILER)                       # .../platform
sys.path.insert(0, HERE)

from _report import Reporter  # noqa: E402

# Directories that become sys.path[0] when scripts inside them are run.
DIRS = [
    TRANSPILER,                          # yeetc.py and the transpiler modules
    os.path.join(TRANSPILER, "tools"),   # check_* / codemod_* scripts
    HERE,                                # the test suites themselves
]


def _clashes(directory, stdlib_names):
    out = []
    for entry in sorted(os.listdir(directory)):
        path = os.path.join(directory, entry)
        if entry.endswith(".py") and entry[:-3] in stdlib_names:
            out.append(entry)
        elif (os.path.isdir(path) and entry in stdlib_names
              and os.path.isfile(os.path.join(path, "__init__.py"))):
            out.append(entry + "/")
    return out


def main():
    R = Reporter("Stdlib shadowing guard")
    stdlib_names = getattr(sys, "stdlib_module_names", None)
    if stdlib_names is None:
        R.fail("stdlib module list", "needs Python 3.10+ (sys.stdlib_module_names)")  # a missing dependency fails (module selection design §6)
        return R.finish()
    for directory in DIRS:
        label = os.path.relpath(directory, PLATFORM) + "/ shadows no stdlib module"
        if not os.path.isdir(directory):
            R.fail(label, "directory not present")   # an expected directory missing is a real error (§6)
            continue
        found = _clashes(directory, stdlib_names)
        if found:
            R.fail(label, "rename or move: " + ", ".join(found))
        else:
            R.ok(label)
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
