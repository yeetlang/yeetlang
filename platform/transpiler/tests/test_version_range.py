#!/usr/bin/env python3
"""
test_version_range.py — a module's "platform" range.

A platform module's yeet.json may say which platforms it works on ("platform": "^0.100").
`yeet-platform add` refuses one the tree's version doesn't take (the CLI's Version.yeet), a
platform build's pre-flight refuses a tree with one in it, and `yeet wad check` checks it
against the SDK — the last two through version_range.py, which must read ranges exactly as
the CLI does. This suite pins those rules and the pre-flight's use of them.

    python3 test_version_range.py
"""

import contextlib
import io
import json
import os
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
sys.path.insert(0, _HERE)
sys.path.insert(0, _TRANSPILER)
sys.path.insert(0, os.path.dirname(_TRANSPILER))
from _report import Reporter  # noqa: E402
import version_range as vr  # noqa: E402

_argv, sys.argv = sys.argv, [sys.argv[0]]
import yeetp  # noqa: E402
sys.argv = _argv

R = Reporter("Platform ranges       (a module's yeet.json \"platform\": the CLI's rules, the pre-flight)")


def check(name, got, want):
    if got == want:
        R.ok(name)
    else:
        R.fail(name, f"got  {got!r}\n      want {want!r}")


R.section("the rules (as cli/src/Version.yeet)")
CASES = [
    ("0.100.971", "^0.100", True), ("0.101.0", "^0.100", False), ("0.99.9", "^0.100", False),
    ("1.2.3", "^1.2", True), ("1.9.0", "^1.2.3", True), ("2.0.0", "^1", False), ("1.2.2", "^1.2.3", False),
    ("1.2.9", "~1.2.3", True), ("1.3.0", "~1.2", False),
    ("1.2.3", "1.2.3", True), ("1.2.4", "1.2.3", False), ("1.2.0", "1.2", True), ("1.3.0", "1.2", True),
    ("0.0.3", "^0.0.3", True), ("0.0.4", "^0.0.3", False),
]
for version, rng, want in CASES:
    check(f"{version} {'is' if want else 'is not'} in {rng}", vr.satisfies(version, rng), want)
check("an installed SDK's fourth segment doesn't count: 0.100.971.4 is in ^0.100",
      vr.satisfies("0.100.971.4", "^0.100"), True)
check("a range written another way is not a range", [vr.is_range(r) for r in (">=1.2.0, <2", "main", "1", "^1")],
      [False, False, False, True])
check("the message names the range and the version",
      vr.problem("Yeet.X", "^0.99", "0.100.1"), "Yeet.X works on platform ^0.99; this one is 0.100.1")
check("no range: nothing to say", vr.problem("Yeet.X", None, "0.100.1"), None)

R.section("the pre-flight")
d = tempfile.mkdtemp(prefix="yeet_range_")
saved = yeetp._read_sdk_version
try:
    def module(path, lib, deps=(), platform=None):
        root = os.path.join(d, "modules", path)
        os.makedirs(os.path.join(root, "extern", "manifests"))
        with open(os.path.join(root, "extern", "manifests", "m.manifest.json"), "w") as f:
            json.dump({"module": path, "cpp": {"lib": lib}, "build": {"dependencies": list(deps)}}, f)
        meta = {"name": lib, "namespace": path, "version": "1.0.0"}
        if platform is not None:
            meta["platform"] = platform
        with open(os.path.join(root, "yeet.json"), "w") as f:
            json.dump(meta, f)
    module("Yeet.Core", "yeet_core")
    module("Yeet.Foundation.Time", "yeet_foundation_time", ["yeet_core"])
    module("Yeet.Extra.Fits", "yeet_extra_fits", ["yeet_core"], platform="^0.100")
    yeetp._read_sdk_version = lambda: "0.100.5"
    with contextlib.redirect_stderr(io.StringIO()):
        check("a module whose range takes the tree's version passes", yeetp._check_platform_modules(d), [])
    module("Yeet.Extra.Later", "yeet_extra_later", ["yeet_core"], platform="^0.101")
    with contextlib.redirect_stderr(io.StringIO()):
        check("one whose range doesn't is refused, by name",
              yeetp._check_platform_modules(d), ["Yeet.Extra.Later works on platform ^0.101; this one is 0.100.5"])
finally:
    yeetp._read_sdk_version = saved
    shutil.rmtree(d, ignore_errors=True)

R.section("yeet wad check")
import subprocess  # noqa: E402
w = tempfile.mkdtemp(prefix="yeet_range_wad_")
try:
    tree_version = yeetp._read_sdk_version()
    major, minor = tree_version.split(".")[:2]

    def wad_check(rng):
        with open(os.path.join(w, "yeet.json"), "w") as f:
            json.dump({"name": "w", "namespace": "Bob.Gizmo", "version": "1.0.0", "platform": rng}, f)
        p = subprocess.run([sys.executable, os.path.join(_TRANSPILER, "yeetc.py"), "wad", "check", w],
                           env=dict(os.environ, YEET_NO_SDK="1"), capture_output=True, text=True, timeout=120)
        return p.returncode, p.stdout + p.stderr
    rc, out = wad_check(f"^{major}.{minor}")
    check("a wad whose range takes the platform passes the check", (rc, "satisfies it" in out), (0, True))
    rc, out = wad_check(f"^{int(major) + 1}.0")
    check("one whose range doesn't fails it, saying why", (rc, "works on platform" in out), (1, True))
finally:
    shutil.rmtree(w, ignore_errors=True)

raise SystemExit(R.finish())
