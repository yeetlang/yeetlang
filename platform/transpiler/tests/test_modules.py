#!/usr/bin/env python3
"""
test_modules.py — module isolation: every module's header compiles on its own.

A generated program includes Core's header and then the header of each module
it imports, nothing else (codegen._program_headers; imports step 3-2): a module
that UI depends on, such as Theme or Timer, isn't included unless the program
imports it, and the headers come in dependency order rather than a fixed one.
That is sound only if each header compiles on its own after Core's (native wad
contract R3). This gate checks it for every platform module whose manifest is
present (platform/modules/<Path>/extern; design v0.1 §4.1) and for each build
variant (the headless UI, with its preamble), with `g++ -fsyntax-only`.

    python3 test_modules.py            # all modules
    python3 test_modules.py ui sqlite  # only the named manifests
"""

import glob
import json
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(_HERE))     # platform_dirs: where the hosted modules live (design v0.1)
from _report import Reporter
import platform_dirs  # noqa: E402

R = Reporter("Module isolation   (each module's header compiles alone after Core's)")
FILTER = [a.lower() for a in sys.argv[1:] if not a.startswith("-")]
STB = os.path.join(_PLATFORM, "vendor", "stb")


def manifests():
    # Every native module the platform hosts: each platform module's extern/
    # (platform/modules/<Path>/extern; design v0.1 §4.1).
    for d, _origin in platform_dirs.platform_extern_dirs(_PLATFORM):
        for p in sorted(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))):
            with open(p) as f:
                yield d, json.load(f)


def has_ui_deps():
    return (any(os.path.exists(p) for p in ("/usr/local/include/blend2d/blend2d.h", "/usr/include/blend2d/blend2d.h"))
            and os.path.exists("/usr/include/xcb/xcb.h"))


def cases():
    core = None
    out = []
    for d, m in manifests():
        cpp = m.get("cpp") or {}
        if (m.get("path") or "") == "Yeet.Core":
            core = cpp.get("header")
        name = m.get("module")
        if FILTER and name.lower() not in FILTER:
            continue
        if cpp.get("header"):
            out.append((name, d, cpp["header"], [], m))
        for vname, v in sorted((cpp.get("variants") or {}).items()):
            if v.get("header"):
                out.append((f"{name} ({vname})", d, v["header"], list(v.get("preamble") or []), m))
    return core, out


def compile_alone(core, label, d, header, preamble, needs_ui):
    src = "\n".join(preamble + [f'#include "{core}"', f'#include "{header}"', "int main() { return 0; }", ""])
    with tempfile.NamedTemporaryFile("w", suffix=".cpp", delete=False) as f:
        f.write(src)
        path = f.name
    flags = ["-I" + STB]
    for hd, _o in platform_dirs.platform_extern_dirs(_PLATFORM):
        if "-I" + hd not in flags:
            flags.append("-I" + hd)
    if "-I" + d not in flags:
        flags.append("-I" + d)
    if needs_ui:
        flags += ["-I/usr/local/include/blend2d"]
        if os.path.exists("/usr/include/xcb/xinput.h"):
            flags.append("-DHAVE_XCB_XINPUT")
    try:
        r = subprocess.run(["g++", "-std=c++17", "-fsyntax-only", path] + flags,
                           capture_output=True, text=True, timeout=300)
        return r.returncode == 0, r.stderr
    finally:
        os.unlink(path)


core, todo = cases()
R.record("Core's manifest names its header", bool(core))
ui_ok = has_ui_deps()
jobs = []
for label, d, header, preamble, m in todo:
    needs_ui = "xcb" in ((m.get("build") or {}).get("system_libraries") or []) or "blend2d" in ((m.get("build") or {}).get("system_libraries") or [])
    if needs_ui and not ui_ok:
        R.fail(f"{label}: {header}", "blend2d/XCB headers not installed (the module is selected)")  # a missing dependency fails (module selection design §6)
        continue
    jobs.append((label, d, header, preamble, needs_ui))

with ThreadPoolExecutor(max_workers=max(2, os.cpu_count() or 2)) as pool:
    results = list(pool.map(lambda j: (j, compile_alone(core, *j)), jobs))
for (label, d, header, preamble, needs_ui), (ok, err) in results:
    R.record(f"{label}: {header}", ok, err[-1500:])

sys.exit(R.finish())
