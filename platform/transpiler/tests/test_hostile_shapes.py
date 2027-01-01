#!/usr/bin/env python3
"""
test_hostile_shapes.py — programs whose SHAPE is the attack survive, in debug and in release.

Why this suite exists
---------------------
Most tests exercise an API. Some failures have no API to hang a test on: they come from the shape
of a program — a chain 400,000 nodes long, an object shared by nested offloads, a million
children under one parent. found two of these that six earlier reviews
had walked past, because each review went module by module:

  P2-3  freeing a long linked chain overflows the stack (teardown recurses per node);
  P2-2  an object created inside an offload and captured by nested offloads is raced.

Neither is reachable from a decoder fuzzer, a docs example or a scalar differential. The only
defence is a standing file of the shapes themselves, which grows by one every time a review (or
a user) finds a new one.

What it does
------------
Every tests/hostile_shapes/*.yeet is a whole program that prints `ok` as its last line when it
survived. Its first line names the builds it must survive in:

    // shape: debug release      built with `yeetc build` and `yeetc release`, each run
    // shape: tsan               built with YEET_TSAN=1 and run; ThreadSanitizer must stay silent

A shape PASSES when, in every listed mode, it builds, exits 0 within the timeout, prints `ok`
last, and (tsan) produces no ThreadSanitizer report. On a machine that cannot run a
-fsanitize=thread program the tsan mode is skipped, visibly.

Known failures (the ratchet)
----------------------------
tests/hostile_shapes/known_failures.txt lists the shapes that do not survive today:

    <shape file stem> <reason>

A listed shape that fails is reported as skipped. A listed shape that now passes FAILS the suite
("stale known failure — remove it"), so a fix takes its entry out in the same change.

Adding a shape: drop a .yeet file in tests/hostile_shapes/ with the `// shape:` line, a comment
saying what it attacks, and `ok` as its last line of output. If it fails today, add its stem to
known_failures.txt with the finding it belongs to.

    python3 test_hostile_shapes.py              # the gate's run
    python3 test_hostile_shapes.py chain        # only shapes whose name contains "chain"
"""

import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
_SHAPES = os.path.join(_HERE, "hostile_shapes")
_KNOWN = os.path.join(_SHAPES, "known_failures.txt")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Hostile shapes   (structural stress programs, debug + release + TSan)")
FILTERS = [a for a in sys.argv[1:] if not a.startswith("-")]
RUN_TIMEOUT = 180
MODES = ("debug", "release", "tsan")


def _clean(text):
    text = re.sub(r"\x1b\[[0-9;]*m", "", text).replace("\r", "\n")
    return "\n".join(l for l in text.splitlines()
                     if l.strip() and not re.search(r"[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]", l) and "native binary not found" not in l)


def _first_error(text):
    lines = _clean(text).splitlines()
    for l in lines:
        if "✖" in l:
            return l.strip()[:260]
    return "\n".join(lines)[-260:]


def _env(mode):
    env = dict(os.environ, NO_COLOR="1")
    if mode == "tsan":
        # monolithic, so the runtime is instrumented too (TSan only sees synchronisation in
        # instrumented code)
        env.pop("YEET_SDK_OVERRIDE", None)
        env.update(YEET_NO_SDK="1", YEET_TSAN="1")
    elif not env.get("YEET_SDK_OVERRIDE"):
        env.setdefault("YEET_NO_SDK", "1")
    return env


_tsan_ok = None


def tsan_available():
    """True if this machine can build AND run a -fsanitize=thread program (the same probe as
    the gate's C++ TSan phase)."""
    global _tsan_ok
    if _tsan_ok is not None:
        return _tsan_ok
    _tsan_ok = False
    cxx = shutil.which("g++") or shutil.which("c++")
    if cxx:
        d = tempfile.mkdtemp(prefix="yeet_tsanprobe_")
        try:
            src, binp = os.path.join(d, "p.cpp"), os.path.join(d, "p")
            with open(src, "w") as f:
                f.write("#include <thread>\nint main(){ std::thread t([]{}); t.join(); return 0; }\n")
            b = subprocess.run([cxx, "-std=c++17", "-fsanitize=thread", "-g", src, "-o", binp, "-lpthread"],
                               capture_output=True, text=True)
            if b.returncode == 0:
                r = subprocess.run(_tsan_wrap([binp]), capture_output=True, text=True)
                _tsan_ok = r.returncode == 0 and "unexpected memory mapping" not in (r.stderr + r.stdout)
        except Exception:
            _tsan_ok = False
        finally:
            shutil.rmtree(d, ignore_errors=True)
    return _tsan_ok


def _tsan_wrap(cmd):
    return (["setarch", "-R"] + cmd) if shutil.which("setarch") else cmd


def shape_modes(text):
    m = re.search(r"^//\s*shape:\s*(.+)$", text, re.M)
    if not m:
        return None
    modes = m.group(1).split()
    return modes if modes and all(x in MODES for x in modes) else None


def run_mode(src, stem, mode, work):
    """-> None when the shape survived this mode, 'skip:<why>' when the mode cannot run here,
    else what went wrong."""
    if mode == "tsan" and not tsan_available():
        return "skip:a -fsanitize=thread program does not run on this machine"
    out = os.path.join(work, f"{stem}_{mode}")
    cmd = "release" if mode == "release" else "build"
    b = subprocess.run([sys.executable, _YEETC, cmd, src, "-o", out],
                       capture_output=True, text=True, cwd=work, env=_env(mode))
    if b.returncode != 0:
        return f"does not build ({mode}): {_first_error(b.stdout + b.stderr)}"
    # `yeetc release -o X` makes X a release FOLDER holding the binary, named after the source
    binp = os.path.join(out, stem) if mode == "release" else out
    if not os.path.isfile(binp):
        return f"{mode}: the build reported success but left no binary at {binp}"
    run = _tsan_wrap([binp]) if mode == "tsan" else [binp]
    env = dict(os.environ)
    if mode == "tsan":
        env["TSAN_OPTIONS"] = "halt_on_error=0:second_deadlock_stack=1"
    try:
        r = subprocess.run(run, capture_output=True, text=True, errors="replace",
                           cwd=work, timeout=RUN_TIMEOUT, env=env)
    except subprocess.TimeoutExpired:
        return f"{mode}: no result within {RUN_TIMEOUT}s"
    out_lines = [l for l in r.stdout.splitlines() if l.strip()]
    said = f" — printed: {out_lines[-1][:120]}" if out_lines else ""
    if mode == "tsan":
        races = r.stderr.count("WARNING: ThreadSanitizer")
        if races:
            first = next((l.strip() for l in r.stderr.splitlines() if "WARNING: ThreadSanitizer" in l), "")
            return f"tsan: {races} ThreadSanitizer report(s); first: {first[:160]}{said}"
    if r.returncode != 0:
        why = next((l.strip() for l in r.stderr.splitlines()
                    if "yeet: crash" in l or "signal" in l.lower() or "corruption" in l or "Unhandled" in l), "")
        return f"{mode}: exit {r.returncode} {why[:160]}{said}".rstrip()
    if not out_lines or out_lines[-1].strip() != "ok":
        return f"{mode}: exited 0 without printing `ok` last{said}"
    return None


def load_known():
    known = {}
    if os.path.exists(_KNOWN):
        with open(_KNOWN, encoding="utf-8") as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if line:
                    key, _, reason = line.partition(" ")
                    known[key] = reason.strip() or "known failure"
    return known


def main():
    known = load_known()
    files = sorted(glob.glob(os.path.join(_SHAPES, "*.yeet")))
    if not files:
        R.fail("hostile shapes", "no .yeet programs under tests/hostile_shapes/")
        return R.finish()
    seen = set()
    for path in files:
        stem = os.path.splitext(os.path.basename(path))[0]
        if FILTERS and not any(f in stem for f in FILTERS):
            continue
        seen.add(stem)
        with open(path, encoding="utf-8") as f:
            text = f.read()
        modes = shape_modes(text)
        if modes is None:
            R.fail(stem, "needs a `// shape: <debug|release|tsan …>` line naming the builds it must survive in")
            continue
        problems, skipped, ran = [], [], 0
        with tempfile.TemporaryDirectory(prefix="yeet_shape_") as work:
            src = os.path.join(work, os.path.basename(path))
            shutil.copy(path, src)
            for mode in modes:
                res = run_mode(src, stem, mode, work)
                if res is None:
                    ran += 1
                elif res.startswith("skip:"):
                    skipped.append(f"{mode}: {res[5:]}")
                else:
                    ran += 1
                    problems.append(res)
        label = f"{stem}  [{' '.join(modes)}]"
        if problems:
            if stem in known:
                R.skip(label, f"known failure ({known[stem]}): " + "; ".join(problems))
            else:
                R.fail(label, "\n        ".join(problems))
        elif ran == 0:
            R.skip(label, "; ".join(skipped))
        elif stem in known:
            R.fail(label, f"stale known failure: this shape now survives — remove `{stem}` from "
                          f"hostile_shapes/known_failures.txt ({known[stem]})")
        else:
            R.ok(label + (f"  (skipped {'; '.join(skipped)})" if skipped else ""))
    if not FILTERS:
        for stem in sorted(set(known) - seen):
            R.fail(f"known failure {stem}", "names no shape under tests/hostile_shapes/ — remove the entry, or fix its name")
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
