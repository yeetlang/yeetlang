#!/usr/bin/env python3
"""
test_output_determinism_compile.py — the BINARY does not depend on where it is built (C06.1).

Reaches g++ (and lldb), so it runs in build-platform's Codegen-compile phase. The
path rule and the generated C++ are pinned without a compiler in
test_output_determinism.py.

Pins, for one sample project:
  * built at two absolute paths → byte-identical debug binary (debug info included)
    and byte-identical release binary;
  * the same again when the build is started from another working directory, puts
    its output inside the project, runs under another TMPDIR / locale / time zone,
    or uses a toolchain installed somewhere else;
  * no binary contains the project's, the scratch area's or the toolchain's path;
  * the binary still runs, and a crash frame names its file project-relative;
  * the debugger still works against such a binary: a breakpoint given by real path
    binds and stops, frames come back as real paths — also for a binary that was
    built at ANOTHER location than the sources it is debugged with (two machines);
  * `--remap-path-prefix` reaches the binary.

The debugger checks are skipped when no lldb-dap is installed.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from _report import Reporter

from _determinism_fixture import write_project, PLATFORM, BUMP_LINE, CATCH_LINE

R = Reporter("Output determinism, compiled (C06.1: the binary is the same wherever it is built)")

W = tempfile.mkdtemp(prefix="detbin_")
A = write_project(os.path.join(W, "alice", "proj"))
B = write_project(os.path.join(W, "bob", "some", "where", "deep", "proj"))
HOME = os.path.expanduser("~")


def build(proj, out_dir, *flags, cwd=None, env=None, platform=PLATFORM, name="app"):
    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, name)
    e = dict(os.environ, YEET_NO_SDK="1", NO_COLOR="1", **(env or {}))
    p = subprocess.run([sys.executable, os.path.join(platform, "transpiler", "yeetc.py"), "build",
                        os.path.join(proj, "main.yeet"), "-o", out, *flags],
                       capture_output=True, text=True, cwd=cwd or proj, env=e)
    if p.returncode != 0 or not os.path.exists(out):
        return None, p.stderr[-800:]
    return out, ""


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def leaks(path, *needles):
    with open(path, "rb") as f:
        data = f.read()
    return [n for n in needles if n.encode() in data]


try:
    for mode, flags in (("debug", ()), ("release", ("--release",))):
        R.section(f"{mode} build")
        base, err = build(A, os.path.join(W, f"o_{mode}_a"), *flags)
        if not R.record(f"the sample builds ({mode})", base is not None, err):
            continue
        want = digest(base)
        run = subprocess.run([base], capture_output=True, text=True)
        R.record("... and runs", run.returncode == 0 and run.stdout.endswith("boom\n6\n"), run.stdout[-200:] + run.stderr[-200:])
        R.record("it contains no path of the project, the scratch area, the toolchain or the home directory",
                 leaks(base, W, PLATFORM, HOME + "/") == [], str(leaks(base, W, PLATFORM, HOME + "/")))

        other, err = build(B, os.path.join(W, f"o_{mode}_b"), *flags)
        R.record("built at another absolute path: byte-identical", other is not None and digest(other) == want, err)
        other, err = build(A, os.path.join(W, f"o_{mode}_c"), *flags, cwd=os.path.dirname(A))
        R.record("started from the parent directory: byte-identical", other is not None and digest(other) == want, err)
        other, err = build(A, os.path.join(W, f"o_{mode}_d"), *flags, cwd="/")
        R.record("started from `/` (an ancestor of everything): byte-identical", other is not None and digest(other) == want, err)
        other, err = build(A, os.path.join(A, "build"), *flags)
        R.record("output inside the project: byte-identical", other is not None and digest(other) == want, err)
        shutil.rmtree(os.path.join(A, "build"), ignore_errors=True)
        tmp2 = os.path.join(W, f"tmp_{mode}")
        os.makedirs(tmp2)
        other, err = build(A, os.path.join(W, f"o_{mode}_e"), *flags,
                           env={"TMPDIR": tmp2, "LANG": "de_DE.UTF-8", "LC_ALL": "C", "TZ": "Asia/Tokyo", "STRAY": "1"})
        R.record("another TMPDIR, locale, time zone and a stray variable: byte-identical",
                 other is not None and digest(other) == want, err)
        again, err = build(A, os.path.join(W, f"o_{mode}_a2"), *flags)
        R.record("built twice in place: byte-identical", again is not None and digest(again) == want, err)

    R.section("a toolchain installed somewhere else")
    plat2 = os.path.join(W, "elsewhere", "platform")
    shutil.copytree(PLATFORM, plat2, ignore=shutil.ignore_patterns("__pycache__", "bench", "tests", "docs"))
    a1, _ = build(A, os.path.join(W, "o_tc_a"))
    b2, err = build(B, os.path.join(W, "o_tc_b"), platform=plat2)
    R.record("another project path AND another platform path: the debug binary is byte-identical",
             a1 is not None and b2 is not None and digest(a1) == digest(b2), err)
    R.record("... and names neither platform location", b2 is not None and leaks(b2, plat2, PLATFORM) == [])

    R.section("crash frames")
    crash = os.path.join(W, "crash", "proj")
    write_project(crash)
    with open(os.path.join(crash, "main.yeet"), "w") as f:
        f.write("import Det: Worker;\n\nclass Main {\n    + (Int) main {\n        Worker w = [Worker init];\n"
                "        [w risky];\n        return 0;\n    }\n}\n")
    cbin, err = build(crash, os.path.join(W, "o_crash"))
    if R.record("a program that throws builds", cbin is not None, err):
        p = subprocess.run([cbin], capture_output=True, text=True)
        # (the native trace below the Yeet frames prints the path the binary was RUN
        # from — argv[0], not something the build put in it — so only the Yeet lines count)
        yeet_lines = [l for l in p.stderr.split("\n") if l.startswith(("YEET_CRASH", "YEET_FRAME"))]
        R.record("its crash report names files relative to the project root",
                 any("file=src/Worker.yeet" in l for l in yeet_lines) and any("file=main.yeet" in l for l in yeet_lines)
                 and not any(W in l for l in yeet_lines), "\n".join(yeet_lines))

    R.section("--remap-path-prefix")
    r1, err = build(A, os.path.join(W, "o_rm_a"), "--remap-path-prefix", f"{A}=/src/det")
    r2, err2 = build(B, os.path.join(W, "o_rm_b"), "--remap-path-prefix", f"{B}=/src/det")
    R.record("the mapping reaches the binary (frames and debug info), and the real path does not",
             r1 is not None and leaks(r1, "/src/det/src/Worker.yeet") != [] and leaks(r1, W) == [], err)
    R.record("two locations remapped to one TO: byte-identical", r1 and r2 and digest(r1) == digest(r2), err2)

    # ── the debugger against a path-independent binary ──────────────────────
    R.section("the debugger")
    from transpiler.debug_dap import find_adapter
    if not find_adapter():
        R.fail("breakpoints bind and stop; frames are real paths", "no lldb-dap installed: install lldb")  # a missing dependency fails (module selection design §6)
    else:
        from transpiler.debug_session import DebugSession

        def session_check(label, binary, sources):
            worker = os.path.join(sources, "src", "Worker.yeet")
            main = os.path.join(sources, "main.yeet")
            S = DebugSession(binary, cwd=sources, source_root=sources)
            try:
                S.start()
                b1 = S.add_breakpoint(worker, BUMP_LINE)
                b2 = S.add_breakpoint(main, CATCH_LINE)
                R.record(f"{label}: breakpoints given by real path bind", b1.verified and b2.verified,
                         f"{b1.verified} {b2.verified}")
                stop = S.run()
                top = stop.frames[0] if stop.frames else None
                R.record(f"{label}: the program stops in Worker::bump, the frame's path is the real file",
                         stop.kind == "breakpoint" and top is not None and top.path == worker
                         and top.line == BUMP_LINE and top.name == "Worker::bump",
                         f"{stop.kind} {getattr(top, 'path', None)}:{getattr(top, 'line', None)} {getattr(top, 'name', None)}")
                R.record(f"{label}: the caller's frame is main.yeet, by its real path",
                         len(stop.frames) > 1 and stop.frames[1].path == main, str([f.path for f in stop.frames]))
                names = [v.name for v in S.locals()]
                R.record(f"{label}: locals read there (`n`)", "n" in names, str(names))
                stop = S.cont()
                R.record(f"{label}: continue reaches the catch body in main.yeet",
                         stop.kind == "breakpoint" and stop.frames and stop.frames[0].path == main
                         and stop.frames[0].line == CATCH_LINE, f"{stop.kind}")
            except Exception as e:  # noqa: BLE001
                R.record(f"{label}: the session runs", False, f"{type(e).__name__}: {e}")
            finally:
                try:
                    S.close()
                except Exception:  # noqa: BLE001
                    pass

        dbg_a, err = build(A, os.path.join(W, "o_dbg"))
        if R.record("the sample builds for the debugger", dbg_a is not None, err):
            session_check("built here", dbg_a, A)
            # Two machines: the binary was built from A; the sources it is debugged with are B.
            shutil.rmtree(os.path.join(W, "alice"))
            session_check("built elsewhere (the build location is gone)", dbg_a, B)
finally:
    shutil.rmtree(W, ignore_errors=True)

raise SystemExit(R.finish())
