#!/usr/bin/env python3
"""
run_demo_builds.py — the single-file demos, built (and the GUI ones opened) in the gate.

Why this exists: the Demos phase gated only the ten demo *projects* that carry a
demo.gate.json, and none of them imports Yeet.Graphics. The ~80 single-file programs under
demos/ and demos/stress/ — every GUI demo among them — were built by nothing. Two older GUI
apps then failed on the first try: one on a compiler false positive, one on a C++ error that
`yeet check` had passed. Twenty-four of the bundled demos
had the same failures, unseen.

For every demos/*.yeet and demos/stress/*.yeet that declares `+ main`:

  * a program that imports Yeet.Graphics.UI is built with `yeet build --headless` and RUN.
    The headless Window renders one frame and returns from `run`, so "run" means: the program
    builds, constructs its whole default view, lays it out, draws it, and exits 0 — no
    display, no input. A crash, a non-zero exit or a hang (time budget) fails the gate.
  * any other program is BUILT only. Console demos talk to sockets, databases and terminals
    and many never exit by themselves, so running them is each demo project's own business
    (demo.gate.json) — but each one must still get through the compiler.

A build that fails is a failure whatever stage refused it. A failure in the C++ compiler is
reported as such: that is a leak (design §1.6 — a build never speaks C++), not a demo bug.

demos/builds.gate.json lists the exceptions, each with its reason:
  { "skip":     { "name.yeet": "why it cannot be built here" },
    "no_run":   { "name.yeet": "why it builds but cannot be opened headless" } }
A name there that no longer needs to be is itself a failure (the list cannot rot).

Builds use whatever SDK the environment names (the gate's scratch SDK via YEET_SDK_OVERRIDE,
or YEET_NO_SDK=1). YEET_GATE_ONLY=a,b limits the run to names containing a or b.
YEET_DEMO_BUILD_JOBS sets the parallelism (default: the CPU count, at most 8).
Exit code 0 = all passed. `##YEETTEST` summary line as the other runners.
"""

import concurrent.futures as cf
import glob, json, os, re, shutil, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import platform_dirs  # noqa: E402  — the module selection (module selection design §3.8)

HERE = os.path.dirname(os.path.abspath(__file__))
YEETC = os.path.join(HERE, "..", "yeetc.py")
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
DEMOS = os.path.join(REPO, "demos")
RUN_TIMEOUT = 30
BUILD_TIMEOUT = 900
_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
_MAIN = re.compile(r"^\s*\+\s*\(\s*void\s*\)\s*main\b", re.M)
_UI = re.compile(r"^\s*import\s+Yeet\.Graphics\.UI\b", re.M)


def _c(code, t): return f"\033[{code}m{t}\033[0m" if sys.stdout.isatty() else t
def red(t):    return _c("1;31", t)
def green(t):  return _c("1;32", t)
def yellow(t): return _c("1;33", t)
def dim(t):    return _c("2", t)


def discover():
    """(relative name, absolute path, is_gui) for every single-file demo with an entry point."""
    out = []
    for path in sorted(glob.glob(os.path.join(DEMOS, "*.yeet")) + glob.glob(os.path.join(DEMOS, "stress", "*.yeet"))):
        try:
            src = open(path, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        if not _MAIN.search(src):
            continue                      # a test class or a library file: no program to build
        out.append((os.path.relpath(path, DEMOS), path, bool(_UI.search(src))))
    return out


def _first_error(out):
    """The first diagnostic of a failed build, and whether it came from the C++ compiler."""
    text = _ANSI.sub("", out).replace("\r", "\n")
    cxx = "compile error" in text or "link error" in text or "undefined reference" in text
    lines = [l.strip() for l in text.splitlines() if "✖" in l or "→" in l]
    if not lines:
        lines = [l.strip() for l in text.splitlines() if l.strip()][-3:]
    return " ".join(lines[:2])[:400], cxx


def gate_one(item, no_run):
    name, path, gui = item
    tmp = tempfile.mkdtemp(prefix="yeet_demo_build_")
    binary = os.path.join(tmp, "app")
    try:
        cmd = [sys.executable, YEETC, "build", os.path.basename(path), "-o", binary]
        if gui:
            cmd.insert(4, "--headless")
        try:
            r = subprocess.run(cmd, cwd=os.path.dirname(path), capture_output=True, timeout=BUILD_TIMEOUT,
                               stdin=subprocess.DEVNULL)
            out = r.stdout.decode("utf-8", "replace") + r.stderr.decode("utf-8", "replace")
            code = r.returncode
        except subprocess.TimeoutExpired:
            return name, "build", False, f"the build did not finish in {BUILD_TIMEOUT}s"
        if code != 0 or not os.path.exists(binary):
            msg, cxx = _first_error(out)
            return name, "build", False, ("C++ ERROR REACHED THE BUILD (a leak): " if cxx else "") + msg
        if not gui or name in no_run:
            return name, "build", True, ""
        try:
            r = subprocess.run([binary], cwd=os.path.dirname(path), capture_output=True, timeout=RUN_TIMEOUT,
                               stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            return name, "build + open", False, (f"built, but did not return from its first frame in "
                                                  f"{RUN_TIMEOUT}s (headless `run` renders once and returns)")
        if r.returncode != 0:
            tail = (r.stderr.decode("utf-8", "replace") + r.stdout.decode("utf-8", "replace")).strip().splitlines()
            return name, "build + open", False, f"built, but exited {r.returncode}: " + " ".join(tail[-2:])[:300]
        return name, "build + open", True, ""
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    spec_path = os.path.join(DEMOS, "builds.gate.json")
    spec = {}
    if os.path.exists(spec_path):
        with open(spec_path) as f:
            spec = json.load(f)
    skip, no_run = dict(spec.get("skip") or {}), dict(spec.get("no_run") or {})
    items = discover()
    names = {n for n, _, _ in items}
    only = [t.strip().lower() for t in os.environ.get("YEET_GATE_ONLY", "").split(",") if t.strip()]
    passed = failed = skipped = 0
    t0 = time.time()

    # the exception list must name real demos (and GUI ones, for no_run)
    for n in sorted(set(skip) | set(no_run)):
        if n not in names:
            print(red(f"  ✗ builds.gate.json names '{n}', which is not a single-file demo with `+ main`"))
            failed += 1
    gui_names = {n for n, _, g in items if g}
    for n in sorted(set(no_run) - gui_names & names):
        if n in names:
            print(red(f"  ✗ builds.gate.json no_run names '{n}', which is not a GUI demo (only GUI demos are run)"))
            failed += 1

    todo = []
    for it in items:
        if only and not any(t in it[0].lower() for t in only):
            continue
        if it[0] in skip:
            print(yellow(f"  - {it[0]}: skipped — {skip[it[0]]}"))
            skipped += 1
            continue
        # Not part of this platform build: it imports a module the selection excludes.
        _excl = platform_dirs.excluded_imports(open(it[1], encoding="utf-8", errors="replace").read())
        if _excl:
            print(yellow(f"  - {it[0]}: left out — {platform_dirs.excluded_note(_excl)}"))
            skipped += 1
            continue
        todo.append(it)
    # A demo runs in its own directory (its themes and images are relative to it), and some
    # write files there — a snapshot PNG, a log. The gate leaves the tree as it found it:
    # whatever appears under demos/ during the run is removed afterwards, and named.
    def _listing():
        seen = set()
        for d in (DEMOS, os.path.join(DEMOS, "stress")):
            if os.path.isdir(d):
                seen |= {os.path.join(d, n) for n in os.listdir(d)}
        return seen
    before = _listing()
    jobs = max(1, min(8, int(os.environ.get("YEET_DEMO_BUILD_JOBS") or (os.cpu_count() or 2))))
    n_gui = sum(1 for it in todo if it[2])
    print(dim(f"  Single-file demos: {len(todo)} to build ({n_gui} GUI: built headless and opened; "
              f"{len(todo) - n_gui} console: built), {jobs} at a time"))
    with cf.ThreadPoolExecutor(jobs) as ex:
        for name, what, ok, detail in ex.map(lambda it: gate_one(it, no_run), todo):
            if ok:
                passed += 1
                note = f"  ({no_run[name]})" if name in no_run else ""
                print(green(f"  ✓ {name}: {what}") + dim(note))
            else:
                failed += 1
                print(red(f"  ✗ {name}: {what}"))
                print(f"        {detail}")
            sys.stdout.flush()
    left = sorted(_listing() - before)
    for path in left:
        try:
            shutil.rmtree(path) if os.path.isdir(path) else os.remove(path)
        except OSError:
            pass
    if left:
        print(dim("  removed what the demos wrote beside themselves: "
                  + ", ".join(os.path.relpath(x, DEMOS) for x in left)))
    print(dim(f"  ({time.time() - t0:.0f}s)"))
    print(f"##YEETTEST passed={passed} failed={failed} skipped={skipped} "
          f"title=\"Demo builds   (every single-file demo built; GUI demos opened headless)\"")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
