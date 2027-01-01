#!/usr/bin/env python3
"""
test_sdk_app.py — an app built against the installed SDK compiles and runs.

build-platform runs this last, after it has installed the SDK: every earlier
test phase links the gate's scratch SDK or builds monolithically (never the
installed SDK), so this is the one gate on the installed SDK — the generated
main.cpp's #includes and the app CMakeLists' libraries. The app (sdk_app/)
imports modules whose headers and libraries that path must find, among them
Bitmap, whose header and library the SDK build missed until imports step 3-2 (a
hardcoded module table in codegen listed 23 of the 34 modules), and uses a
yeet.json payload constant (Payload is emitted differently in the SDK's
main.cpp).

The second app (sdk_app_headless/) is built with `yeet build --headless`: a
headless program links the SDK's headless UI library in UI's place — Blend2D,
no XCB — exactly as `yeet test` does for a UI suite (COMPILE_REUSE W3), and runs
with no display. It is skipped when the SDK has no UI libraries (built on a
machine without Blend2D).

    python3 test_sdk_app.py      # needs a configured SDK (yeet build-platform)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.append(_TRANSPILER)
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
APP = os.path.join(_HERE, "sdk_app")
HEADLESS_APP = os.path.join(_HERE, "sdk_app_headless")
R = Reporter("SDK app          (an app built against the installed SDK runs)")

EXPECTED = """args: sdk
bitmap: 2x3
bytes: 4
json: 42
vec3: 5.0
payload: hello from the payload
"""

env = dict(os.environ)
env.pop("YEET_NO_SDK", None)          # this test is about the SDK path


def clean(text):
    return re.sub(r"\x1b\[[0-9;]*m", "", text)


# ── the app ───────────────────────────────────────────────────────────────────
work = tempfile.mkdtemp(prefix="yeet_sdk_app_")
try:
    proj = os.path.join(work, "sdk_app")
    shutil.copytree(APP, proj)
    exe = os.path.join(work, "sdk_app.bin")
    r = subprocess.run([sys.executable, YEETC, "build", "main.yeet", "-o", exe], cwd=proj, env=env,
                       capture_output=True, text=True, timeout=600)
    out = clean(r.stdout + r.stderr)
    built = r.returncode == 0 and os.path.exists(exe)
    R.record("the app builds", built, out[-2000:])
    R.record("... through the SDK, not monolithically", "[SDK]" in out,
             "no [SDK] marker: is an SDK configured? (yeet build-platform)\n" + out[-800:])
    if built:
        run = subprocess.run([exe, "sdk"], capture_output=True, text=True, timeout=60)
        R.record("it runs and prints what the monolithic build prints",
                 run.returncode == 0 and run.stdout == EXPECTED,
                 f"rc={run.returncode}\n{run.stdout}{run.stderr}")
finally:
    shutil.rmtree(work, ignore_errors=True)


# ── the headless UI app (W3) ──────────────────────────────────────────────────
R.section("a headless UI app links the SDK's headless UI library (W3)")
try:
    import yeetc  # noqa: E402
    with open(os.devnull, "w") as _null:
        _stderr, sys.stderr = sys.stderr, _null
        try:
            _sdk = yeetc._load_sdk_path()
        finally:
            sys.stderr = _stderr
    _hl_lib = yeetc._module_lib("Yeet.Graphics.UI", "headless")
    _has_headless = bool(_sdk and _hl_lib and os.path.exists(os.path.join(_sdk, "lib", _hl_lib)))
except Exception as _e:  # the driver didn't import: the build below will say why
    _sdk, _has_headless = None, True

if R.left_out("the headless app builds", "import Yeet.Graphics.UI;\n"):
    pass                                   # UI is excluded: not part of this platform build (§3.8)
elif not _has_headless:
    R.fail("the headless app builds", f"the SDK has no headless UI library (built without Blend2D): {_sdk}")  # a missing dependency fails (module selection design §6)
else:
    work = tempfile.mkdtemp(prefix="yeet_sdk_app_hl_")
    try:
        proj = os.path.join(work, "sdk_app_headless")
        shutil.copytree(HEADLESS_APP, proj)
        exe = os.path.join(work, "sdk_app_headless.bin")
        r = subprocess.run([sys.executable, YEETC, "build", "main.yeet", "--headless", "-o", exe], cwd=proj,
                           env=env, capture_output=True, text=True, timeout=600)
        out = clean(r.stdout + r.stderr)
        built = r.returncode == 0 and os.path.exists(exe)
        R.record("the headless app builds", built, out[-2000:])
        R.record("... through the SDK, headless (the [SDK] [headless] banner)",
                 "[SDK]" in out and "[headless]" in out, out[-800:])
        if built:
            run = subprocess.run([exe], cwd=proj, capture_output=True, text=True, timeout=60)
            m = re.search(r"headless pixel: (\d+)", run.stdout)
            R.record("it runs with no display and renders offscreen: an opaque pixel and a PNG",
                     run.returncode == 0 and m is not None and int(m.group(1)) >= 0xFF000000
                     and os.path.getsize(os.path.join(proj, "snap.png")) > 0,
                     f"rc={run.returncode}\n{run.stdout}{run.stderr}")
    finally:
        shutil.rmtree(work, ignore_errors=True)

sys.exit(R.finish())
