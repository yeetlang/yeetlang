#!/usr/bin/env python3
"""
test_version_stamp_r1.py — a project's versionFile carries the platform version (1.0 readiness
handoff R1).

  `yeet-platform build`  builds the CLI with the platform's X.Y.Z exactly (YEET_VERSION_EXACT=1);
  `yeet build`           stamps X.Y.Z.N, N one higher on each build since that platform version;
  `yeet release`         stamps the platform's X.Y.Z.

The CLI opts in with `"versionFile": "assets/version.txt"` in cli/yeet.json. Runs in-process with
the compile stubbed: what is tested is the stamping, not the build.
"""
import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_REPO = os.path.dirname(os.path.dirname(_TRANSPILER))
sys.path.insert(0, os.path.dirname(_TRANSPILER))
sys.path.insert(0, _TRANSPILER)
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402
import transpiler.yeetc as yeetc  # noqa: E402

R = Reporter("R1 version stamping   (build: X.Y.Z.N; release and the platform build: X.Y.Z)")

PLATFORM = "0.100.972"


def project(version_text=None, version_file="assets/version.txt"):
    d = tempfile.mkdtemp(prefix="yeet_r1_")
    cfg = {"name": "t", "namespace": "Test.R1", "targets": {"_": {"input": "main.yeet", "output": "t"}}}
    if version_file:
        cfg["versionFile"] = version_file
    with open(os.path.join(d, "yeet.json"), "w") as f:
        json.dump(cfg, f)
    with open(os.path.join(d, "main.yeet"), "w") as f:
        f.write("class App { + (void) main { } }\n")
    if version_text is not None:
        os.makedirs(os.path.join(d, "assets"), exist_ok=True)
        with open(os.path.join(d, "assets", "version.txt"), "w") as f:
            f.write(version_text)
    return d


def read(d):
    try:
        with open(os.path.join(d, "assets", "version.txt")) as f:
            return f.read()
    except OSError:
        return None


def run(cmd, d, fail=False, exact=False):
    """Run cmd_build / cmd_release in `d` with the compile stubbed. Returns the exit code."""
    orig = (yeetc._do_build, yeetc._platform_version, yeetc._run_tests_after_build)
    yeetc._platform_version = lambda: PLATFORM

    def _fake(*a, **k):
        if fail:
            sys.exit(1)
    yeetc._do_build = _fake
    yeetc._run_tests_after_build = lambda *a, **k: None
    env_before = os.environ.get("YEET_VERSION_EXACT")
    if exact:
        os.environ["YEET_VERSION_EXACT"] = "1"
    cwd, code = os.getcwd(), 0
    args = type("A", (), {"target": None, "input": None, "output": None, "test": False, "sanitize": None,
                          "debug": False, "release": False, "name": None, "naming": None})()
    try:
        os.chdir(d)
        with contextlib.redirect_stderr(io.StringIO()):
            try:
                cmd(args)
            except SystemExit as e:
                code = e.code
            except Exception:
                code = "exception"
    finally:
        os.chdir(cwd)
        yeetc._do_build, yeetc._platform_version, yeetc._run_tests_after_build = orig
        if exact and env_before is None:
            os.environ.pop("YEET_VERSION_EXACT", None)
    return code


R.section("yeet build: a fourth segment, one higher each build")
d = project(PLATFORM)
run(yeetc.cmd_build, d)
R.record("after a platform build (X.Y.Z), the first build is X.Y.Z.1", read(d) == PLATFORM + ".1", read(d))
run(yeetc.cmd_build, d)
run(yeetc.cmd_build, d)
R.record("... and the third is X.Y.Z.3", read(d) == PLATFORM + ".3", read(d))
d = project("0.100.900.7")
run(yeetc.cmd_build, d)
R.record("a file from an older platform version restarts at .1", read(d) == PLATFORM + ".1", read(d))
d = project(None)
run(yeetc.cmd_build, d)
R.record("a missing file is created", read(d) == PLATFORM + ".1", read(d))
d = project(PLATFORM + ".4")
code = run(yeetc.cmd_build, d, fail=True)
R.record("a failed build puts the file back", code == 1 and read(d) == PLATFORM + ".4", f"{code} {read(d)}")

R.section("yeet release and the platform build: X.Y.Z exactly")
d = project(PLATFORM + ".5")
run(yeetc.cmd_release, d)
R.record("yeet release stamps the platform version", read(d) == PLATFORM, read(d))
d = project(PLATFORM + ".5")
run(yeetc.cmd_build, d, exact=True)
R.record("a build with YEET_VERSION_EXACT=1 (the platform build) stamps it too", read(d) == PLATFORM, read(d))

import yeetp  # noqa: E402
seen = {}
_orig_run = subprocess.run


def _spy(cmd, **k):
    seen["env"] = k.get("env") or {}
    return subprocess.CompletedProcess(cmd, 0, "", "")


subprocess.run = _spy
try:
    yeetp._run_product_build(_REPO, None, None, dict(os.environ))
finally:
    subprocess.run = _orig_run
R.record("yeet-platform build's product builds set YEET_VERSION_EXACT=1",
         seen.get("env", {}).get("YEET_VERSION_EXACT") == "1", str(seen.get("env", {}).get("YEET_VERSION_EXACT")))

R.section("only a project that asks is stamped, and only inside itself")
d = project(PLATFORM, version_file=None)
run(yeetc.cmd_build, d)
R.record("no versionFile: nothing is written", read(d) == PLATFORM, read(d))
d = project(PLATFORM, version_file="../outside.txt")
code = run(yeetc.cmd_build, d)
R.record("a versionFile outside the project is refused", code == 1
         and not os.path.exists(os.path.join(os.path.dirname(d), "outside.txt")), str(code))
with open(os.path.join(_REPO, "cli", "yeet.json")) as f:
    R.record("the CLI opts in with assets/version.txt", json.load(f).get("versionFile") == "assets/version.txt")

sys.exit(R.finish())
