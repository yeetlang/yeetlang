#!/usr/bin/env python3
"""
test_platform_install.py — `yeet-platform install`, `history` and `rollback`.

Why this suite exists
---------------------
install is the one command that changes the SDK every `yeet build` links (yeet-platform
commands spec). It must take only a build that finished, from a tree that hasn't
moved on, never a sanitized one, and for a module or tools build only onto the SDK it was
built against; it must swap in one step, keep what it replaced, give every SDK its own
version, and never write a file that a snapshot shares. rollback must give the old SDK back
exactly. This suite drives them over small fake SDKs in a temporary config directory: no
compiler runs.

    python3 test_platform_install.py
"""

import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import types

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
sys.path.insert(0, _HERE)
sys.path.insert(0, _TRANSPILER)
sys.path.insert(0, os.path.dirname(_TRANSPILER))
from _report import Reporter  # noqa: E402

_argv, sys.argv = sys.argv, [sys.argv[0]]
import yeetp  # noqa: E402
sys.argv = _argv

R = Reporter("Platform install      (install / history / rollback: refusals, the swap, versions, snapshots)")


def check(name, got, want):
    if got == want:
        R.ok(name)
    else:
        R.fail(name, f"got  {got!r}\n      want {want!r}")


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def read(path):
    with open(path) as f:
        return f.read()


def fake_sdk(root, *, core="core-1", serial="serial-1", header="h-1"):
    write(os.path.join(root, "lib", "libyeet_core.a"), core)
    write(os.path.join(root, "lib", "libyeet_hardware_serial.a"), serial)
    write(os.path.join(root, "include", "yeet", "yeet_core.h"), header)
    write(os.path.join(root, "include", "yeet", "yeet_core.h.gch"), "scratch-gch")
    write(os.path.join(root, "build", "obj.o"), "object")
    write(os.path.join(root, "sources.hash"), "stamp")
    write(os.path.join(root, "CMakeLists.txt"), "all modules")
    write(os.path.join(root, "version.txt"), "1.2.3")
    write(os.path.join(root, "modules.json"), json.dumps({"version": "1.2.3", "modules": ["Yeet.Core"]}))


def fake_tools(root, tag="t1"):
    for _n, _s, _t, out in yeetp._NATIVE_TOOL_PRODUCTS:
        write(os.path.join(root, out), f"{out}-{tag}")
        os.chmod(os.path.join(root, out), 0o755)
    for _n, _t, out in yeetp._CLI_PRODUCTS:
        write(os.path.join(root, out), f"{out}-{tag}")
        os.chmod(os.path.join(root, out), 0o755)


cfg = tempfile.mkdtemp(prefix="yeet_install_cfg_")
active = os.path.join(cfg, "sdk")
saved = {}


def patch(name, fn):
    saved.setdefault(name, getattr(yeetp, name))
    setattr(yeetp, name, fn)


tree = {"fp": "tree-1"}
patch("_yeet_config_dir", lambda: cfg)
patch("_configured_sdk_dir", lambda: active)
patch("_tree_fingerprint", lambda: tree["fp"])
patch("_read_sdk_version", lambda: "1.2.3")
patch("_build_core_pch", lambda sdk: write(os.path.join(sdk, "include", "yeet", "yeet_core.h.gch"), "pch:" + sdk))
patch("_sdk_has_libs", lambda d: os.path.isdir(os.path.join(d, "lib")) and bool(os.listdir(os.path.join(d, "lib"))))


def record(kind="all", sdk=None, tools=True, tested="passed", **kw):
    rec = {"scope": {"kind": kind, "modules": kw.pop("modules", None), "tools": None,
                     "words": kw.pop("words", [kind])},
           "tree": tree["fp"], "mode": "debug", "sanitize": kw.pop("sanitize", None), "sdk": sdk,
           "active": kw.pop("against", None), "platform_version": "1.2.3", "built": "2026-12-23T18:00:00",
           "tested": tested, "phases": [],
           "tools": ({"dir": os.path.join(cfg, "gate-tools"), "names": yeetp._TOOL_NAMES} if tools else None)}
    rec.update(kw)
    yeetp._write_result_record(rec)
    return rec


def run(fn, **kw):
    out = io.StringIO()
    code = None
    try:
        with contextlib.redirect_stderr(out), contextlib.redirect_stdout(out):
            fn(types.SimpleNamespace(sdk_dir=None, **kw))
    except SystemExit as e:
        code = e.code
    return code, out.getvalue()


try:
    scratch = os.path.join(cfg, "gate-sdk")
    fake_sdk(scratch)
    fake_tools(os.path.join(cfg, "gate-tools"))

    R.section("refusals")
    yeetp._drop_result_record()
    code, out = run(yeetp.cmd_install)
    check("no build in the scratch area: refused", (code, "no successful build" in out), (1, True))
    record(sanitize="address", sdk=scratch)
    code, out = run(yeetp.cmd_install)
    check("a sanitized build: refused", (code, "sanitized" in out), (1, True))
    record(sdk=scratch)
    tree["fp"] = "tree-2"
    code, out = run(yeetp.cmd_install)
    check("the tree changed since the build: refused", (code, "tree changed" in out), (1, True))
    tree["fp"] = "tree-1"
    record(kind="compiler", sdk=scratch, tools=False)
    code, out = run(yeetp.cmd_install)
    check("a compiler build: nothing to install, said plainly", (code, "nothing to install" in out), (0, True))
    check("... and nothing was installed", os.path.lexists(active), False)

    R.section("the first install")
    record(sdk=scratch, tested="untested")
    code, out = run(yeetp.cmd_install)
    check("installs, and says the build was untested", (code, "Installed 1.2.3.1 (untested)" in out), (None, True))
    check("the active SDK is a link to its version", (os.path.islink(active), read(os.path.join(active, "version.txt"))),
          (True, "1.2.3.1"))
    check("the module record carries the new version", json.loads(read(os.path.join(active, "modules.json")))["version"],
          "1.2.3.1")
    check("the libraries, headers and CMakeLists came from the scratch SDK",
          [read(os.path.join(active, p)) for p in ("lib/libyeet_core.a", "include/yeet/yeet_core.h", "CMakeLists.txt")],
          ["core-1", "h-1", "all modules"])
    check("the cmake build tree and the scratch stamp did not",
          [os.path.exists(os.path.join(active, p)) for p in ("build", "sources.hash")], [False, False])
    check("the tools went to bin/", read(os.path.join(active, "bin", "yeet")), "yeet-t1")
    check("Core's header was precompiled for the active path, not copied from scratch",
          read(os.path.join(active, "include", "yeet", "yeet_core.h.gch")), "pch:" + active)
    check("nothing installed is a link into the scratch area (a later build rewrites it in place)",
          os.stat(os.path.join(active, "lib", "libyeet_core.a")).st_ino
          != os.stat(os.path.join(scratch, "lib", "libyeet_core.a")).st_ino, True)
    code, out = run(yeetp.cmd_install)
    check("the same build twice: refused", (code, "already installed" in out), (1, True))

    R.section("a second install, of a module build")
    msdk = os.path.join(cfg, "gate-sdk-module")
    fake_sdk(msdk, serial="serial-2")
    write(os.path.join(msdk, "CMakeLists.txt"), "Serial only")
    against = {"dir": active, "version": "1.2.3.1", "identity": yeetp._hash_text(yeetp._sdk_identity(active))}
    record(kind="module", sdk=msdk, tools=False, modules=["Yeet.Hardware.Serial"], words=["Serial"], against=against)
    first = os.path.realpath(active)
    code, out = run(yeetp.cmd_install)
    check("installs as 1.2.3.2 and names the one it kept", (code, "1.2.3.2" in out, "kept as 1.2.3.1" in out),
          (None, True, True))
    check("Serial's library is the module build's, the rest is unchanged",
          [read(os.path.join(active, "lib", n)) for n in ("libyeet_hardware_serial.a", "libyeet_core.a")],
          ["serial-2", "core-1"])
    check("the module build's CMakeLists (only Serial) did not replace the SDK's",
          read(os.path.join(active, "CMakeLists.txt")), "all modules")
    check("the tools stayed", read(os.path.join(active, "bin", "yeet")), "yeet-t1")
    check("an unchanged file is shared with the snapshot (a hard link), a changed one is not",
          [os.stat(os.path.join(active, "lib", n)).st_ino == os.stat(os.path.join(first, "lib", n)).st_ino
           for n in ("libyeet_core.a", "libyeet_hardware_serial.a")], [True, False])
    check("so is the precompiled header, Core's header being the same",
          os.stat(os.path.join(active, "include/yeet/yeet_core.h.gch")).st_ino
          == os.stat(os.path.join(first, "include/yeet/yeet_core.h.gch")).st_ino, True)
    check("the snapshot is untouched", read(os.path.join(first, "lib", "libyeet_hardware_serial.a")), "serial-1")
    check("the version stamp is not shared (a new file per version)",
          (read(os.path.join(first, "version.txt")), read(os.path.join(active, "version.txt"))), ("1.2.3.1", "1.2.3.2"))
    record(kind="module", sdk=msdk, tools=False, modules=["Yeet.Hardware.Serial"], words=["Serial"], against=against)
    code, out = run(yeetp.cmd_install)
    check("a module build made against another SDK (1.2.3.1, now replaced): refused",
          (code, "another SDK" in out), (1, True))

    R.section("history and rollback")
    code, out = run(yeetp.cmd_history)
    lines = [l for l in out.splitlines() if l.strip()]
    check("history: newest first, the active one marked", [lines[0].split()[:2], lines[1].split()[0]],
          [["active", "1.2.3.2"], "1.2.3.1"])
    check("... with the scope and how it was tested", ("Serial" in lines[0], "untested" in lines[1]), (True, True))
    code, out = run(yeetp.cmd_rollback, version=None)
    check("rollback: the newest snapshot is active again", (code, read(os.path.join(active, "version.txt"))),
          (None, "1.2.3.1"))
    check("... exactly as it was", read(os.path.join(active, "lib", "libyeet_hardware_serial.a")), "serial-1")
    check("... and the SDK it replaced is kept", sorted(v[0] for v in yeetp._version_dirs(active)), ["1.2.3.1", "1.2.3.2"])
    code, out = run(yeetp.cmd_rollback, version="1.2.3.2")
    check("rollback VERSION: that one", read(os.path.join(active, "version.txt")), "1.2.3.2")
    code, out = run(yeetp.cmd_rollback, version="9.9.9")
    check("an unknown version: refused, with the choices", (code, "1.2.3.1" in out), (1, True))
    yeetp._point_active_at(active, os.path.join(yeetp._versions_dir(active), "1.2.3.1"))
    record(sdk=scratch, tested="passed")
    code, out = run(yeetp.cmd_install)
    check("after a rollback, N still never repeats a kept version", read(os.path.join(active, "version.txt")),
          "1.2.3.3")
    check("... and the label says the tests passed", "(tests passed)" in out, True)

    R.section("at most ten snapshots")
    for i in range(10):
        fake_sdk(scratch, core=f"core-{i + 10}")
        record(sdk=scratch, tested="passed")
        run(yeetp.cmd_install)
    names = [v[0] for v in yeetp._version_dirs(active)]
    check("eleven kept: the active one and ten snapshots", len(names), 11)
    check("the oldest went first", "1.2.3.1" in names or "1.2.3.2" in names, False)

    R.section("an SDK installed before versions were kept")
    old = os.path.join(cfg, "plain-sdk")
    fake_sdk(old)
    write(os.path.join(old, "version.txt"), "0.100.972")
    yeetp._adopt_plain_sdk(old)
    check("it becomes a version of its own, linked", (os.path.islink(old), [v[0] for v in yeetp._version_dirs(old)]),
          (True, ["0.100.972"]))
    check("... with its files as they were", read(os.path.join(old, "lib", "libyeet_core.a")), "core-1")
finally:
    for name, fn in saved.items():
        setattr(yeetp, name, fn)
    shutil.rmtree(cfg, ignore_errors=True)

raise SystemExit(R.finish())
