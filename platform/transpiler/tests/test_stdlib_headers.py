#!/usr/bin/env python3
"""
test_stdlib_headers.py — stdlib C++ sources never #include inside a Yeet namespace.

A system header first included inside `namespace Yeet::Foundation::OS { … }`
declares its types in that namespace in that translation unit, so the same type
can end up with two identities depending on include order (net.h once carried a
comment working around exactly that for in_addr_t). Every stdlib and extern
source therefore includes at global scope, before it opens its module's
namespace (`namespace Yeet::Foundation::OS {`, Core's `namespace Yeet::Core {`,
or the nested form `namespace Yeet { namespace Hardware { …`).

The namespace region is found by the stdlib's closing marker convention,
`}  // namespace Yeet::Foundation::OS`, naming the namespace the file opened; a
file that opens the namespace without that marker is reported too, so the
check can't silently stop looking.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import glob
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(_HERE))     # platform_dirs: every hosted module's directory (design v0.1)
from _report import Reporter
import platform_dirs  # noqa: E402

R = Reporter("Stdlib headers        (no #include inside a Yeet namespace)")

OPEN = re.compile(r'^\s*namespace\s+(Yeet(?:::\w+)*)\s*\{')
CLOSE = re.compile(r'^\s*\}\s*//\s*namespace\s+(Yeet(?:::\w+)*)\s*$')
INCLUDE = re.compile(r'^\s*#\s*include\b')

files = sorted(
    p for d, _origin in platform_dirs.platform_extern_dirs(_PLATFORM)
    for p in glob.glob(os.path.join(d, "*.h")) + glob.glob(os.path.join(d, "*.cpp")))

R.record("found stdlib sources to check", len(files) > 20, f"found {len(files)}")

opened_files = 0
for path in files:
    rel = os.path.relpath(path, _PLATFORM)
    inside, opened_at, bad = None, None, []
    with open(path, errors="ignore") as f:
        for n, line in enumerate(f, 1):
            m = OPEN.match(line)
            c = CLOSE.match(line)
            if m and inside is None:
                inside, opened_at = m.group(1), n
                opened_files += 1
            elif c and c.group(1) == inside:
                inside = None
            elif inside is not None and INCLUDE.match(line):
                bad.append(f"line {n}: {line.strip()}")
    if inside is not None:
        R.fail(f"{rel}", f"namespace {inside} opened at line {opened_at} has no "
                         f"'}}  // namespace {inside}' closing marker")
    else:
        R.record(f"{rel}", not bad, "\n".join(bad))

# Guard against a marker convention change making the check vacuous.
R.record("most sources open a Yeet namespace", opened_files > 60, f"{opened_files} of {len(files)}")

sys.exit(R.finish())
