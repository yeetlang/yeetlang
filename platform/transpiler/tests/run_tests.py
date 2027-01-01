#!/usr/bin/env python3
"""
Yeet functional test runner — builds and runs the app-style programs in
tests/functional/ (the build-platform Functional phase).

The files are independent — each build writes into its own temp dir and its
own temp binary — so they are checked, built and run on a bounded pool:
YEET_JOBS workers when set, else the CPU count; YEET_JOBS=1 is the original
one-at-a-time run (COMPILE_REUSE W5). Results are reported in file order
whatever the completion order, so the output is the same either way.

Exit codes: 0 = all passed, 1 = failures
"""

import os, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import platform_dirs  # noqa: E402  — the module selection (module selection design §3.8)

# ── ANSI color helpers ────────────────────────────────────────────────────────
def _c(code, t): return f"\033[{code}m{t}\033[0m" if sys.stdout.isatty() else t
def red(t):   return _c("1;31", t)
def green(t): return _c("1;32", t)
def yellow(t): return _c("1;33", t)

PASS = green("✓")
FAIL = red("✗")
SKIP = yellow("–")

# Programs that need a real display (a window that waits for input, a dialog): with
# neither DISPLAY nor WAYLAND_DISPLAY set they are skipped, with that reason — the
# only skip there is (module selection design §6). Everything else runs, headless
# where it is a UI program. Each name must be a program in functional/ (a stale name
# fails the run, as builds.gate.json's do). None today: file_dialog_test is built
# (COMPILE_CHECK), and the old entries — programs that "needed blend2d", a server or
# MySQL — had moved into the modules' YeetTest suites and the demos.
NEEDS_DISPLAY = {
}

# Files that need g++ compile verification but can't be run (need display/GPU).
# These go through `yeetc build` (which calls g++) but the binary is discarded.
# Use this for tests that guard codegen correctness — C++ field names, string
# escaping, generated API shapes — where yeetc check alone is insufficient.
COMPILE_CHECK = {
    "component_style_getters_test.yeet",  # guards ComponentStyle field names
    "theme_registry_api_test.yeet",       # guards ThemeRegistry method names
    "file_dialog_test.yeet",              # guards FileDialog render/theming C++
}

STDIN_INPUT = {
    "stdin_test.yeet":          b"alpha\nbeta\ngamma\n",
    "stdin_readline_test.yeet": b"alpha\nbeta\ngamma\n",
    "binary_io_test.yeet":      bytes([0xde, 0xad, 0xbe, 0xef]),
}

# Output a run must contain, beyond having no FAIL line: (stdout, stderr).
# binary_io_test writes raw bytes to both streams ([out writeBytes:], Core's
# Bytes since imports step 3-8a), which no PASS line can check.
EXPECT_OUTPUT = {
    "binary_io_test.yeet":      ("Hi\n", "stderr_ok\n"),
}

# Files without class App — check only
CHECK_ONLY_PATTERNS = ["artgen.yeet", "charclass_test.yeet", "ownership_test.yeet",
                       "uigen.yeet"]

def run_check(path):
    r = subprocess.run(
        ["python3", os.path.join(os.path.dirname(__file__), "..", "yeetc.py"), "check", path],
        capture_output=True, text=True
    )
    return r.returncode == 0, r.stdout + r.stderr

def run_compile(path):
    """Build with g++ but don't run — catches C++ codegen errors without needing a display."""
    with tempfile.NamedTemporaryFile(delete=False, suffix="") as f:
        bin_path = f.name
    try:
        r = subprocess.run(
            ["python3", os.path.join(os.path.dirname(__file__), "..", "yeetc.py"), "build", path, "-o", bin_path],
            capture_output=True, text=True
        )
        return r.returncode == 0, r.stdout + r.stderr
    finally:
        try: os.unlink(bin_path)
        except: pass

def run_binary(path, stdin_data=None):
    with tempfile.NamedTemporaryFile(delete=False, suffix="") as f:
        bin_path = f.name

    try:
        # Build
        r = subprocess.run(
            ["python3", os.path.join(os.path.dirname(__file__), "..", "yeetc.py"), "build", path, "-o", bin_path],
            capture_output=True, text=True
        )
        if r.returncode != 0:
            return False, r.stdout + r.stderr, ""

        # Run, with glibc heap perturbation: a field the generated code never
        # initialises reads as garbage, not a lucky zero.
        run_env = dict(os.environ)
        run_env.setdefault("MALLOC_PERTURB_", "165")
        run_env.setdefault("GLIBC_TUNABLES", "glibc.malloc.perturb=165")
        r2 = subprocess.run(
            [bin_path],
            input=stdin_data,
            capture_output=True,
            timeout=10,
            env=run_env
        )
        stdout = r2.stdout.decode("utf-8", errors="replace")
        stderr = r2.stderr.decode("utf-8", errors="replace")
        return r2.returncode == 0, stdout, stderr
    except subprocess.TimeoutExpired:
        return False, "", "TIMEOUT"
    finally:
        try: os.unlink(bin_path)
        except: pass

def assess(name, stdout, stderr):
    """
    Determine pass/fail from output.
    - If output contains FAIL → fail
    - If EXPECT_OUTPUT names output the run lacks → fail
    - If output contains PASS → pass
    - Otherwise → pass (no assertions, just runs cleanly)
    """
    combined = stdout + stderr
    if "FAIL" in combined:
        return False
    want_out, want_err = EXPECT_OUTPUT.get(name, ("", ""))
    if want_out not in stdout or want_err not in stderr:
        return False
    return True

def program_source(full_path):
    """A test program's source: its file, or every .yeet file of its package (a
    directory with a yeet.json) — what its imports are read from."""
    d = os.path.dirname(full_path)
    if os.path.exists(os.path.join(d, "yeet.json")):
        out = []
        for root, _dirs, files in os.walk(d):
            out += [os.path.join(root, f) for f in files if f.endswith(".yeet")]
    else:
        out = [full_path]
    text = []
    for f in sorted(out):
        try:
            with open(f, encoding="utf-8") as fh:
                text.append(fh.read())
        except OSError:
            pass
    return "\n".join(text)


def evaluate(name, full_path):
    """Check, build and run one functional test; returns ("ok" | "fail" | "skip",
    label, detail) for the reporter. Pure: it touches only its own temp files,
    so any number of these can run at once. A program that imports a module the
    selection excludes is not part of this platform build: it is left out, with
    the module named (module selection design §3.8). With no selection file
    nothing is left out."""
    excluded = platform_dirs.excluded_imports(program_source(full_path))
    if excluded:
        return "skip", name, platform_dirs.excluded_note(excluded)
    # Check-only (no App.main)
    if name in CHECK_ONLY_PATTERNS:
        ok, output = run_check(full_path)
        return ("ok", f"{name}  (check)", "") if ok else ("fail", f"{name}  (check)", output.strip()[:200])

    # Compile check first
    ok, check_output = run_check(full_path)
    if not ok:
        return "fail", f"{name}  (parse/check)", check_output.strip()[:200]

    # Build+compile check (no run) — catches C++ codegen errors
    if name in COMPILE_CHECK:
        ok, output = run_compile(full_path)
        return ("ok", f"{name}  (compile)", "") if ok else ("fail", f"{name}  (compile)", output.strip()[:400])

    # Skip runtime
    if name in NEEDS_DISPLAY and not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        return "skip", name, f"no display: {NEEDS_DISPLAY[name]}"

    # Run
    stdin_data = STDIN_INPUT.get(name)
    ok, stdout, stderr = run_binary(full_path, stdin_data)
    if not ok:
        return "fail", f"{name}  (runtime error)", (stdout + stderr).strip()[:200]

    if assess(name, stdout, stderr):
        n_pass = stdout.count("PASS")
        return "ok", (f"{name}  ({n_pass} assertions)" if n_pass else f"{name}  (ok)"), ""
    fail_lines = [l for l in (stdout + stderr).splitlines() if "FAIL" in l]
    if not fail_lines:
        fail_lines = [f"expected output missing: {EXPECT_OUTPUT.get(name)!r}; "
                      f"stdout={stdout[-120:]!r} stderr={stderr[-120:]!r}"]
    return ("fail", f"{name}  ({len(fail_lines)} failure(s))",
            "\n".join(l.strip() for l in fail_lines[:3]))


def package_entry(root):
    """The entry file of a package directory: its `_` target's input, else
    main.yeet."""
    import json
    try:
        with open(os.path.join(root, "yeet.json")) as f:
            project = json.load(f)
    except (OSError, ValueError):
        project = {}
    target = ((project.get("targets") or {}).get("_") or {}).get("input") or "main.yeet"
    return os.path.join(root, target)


def jobs_for(n_files):
    """Workers for the pool: YEET_JOBS when set to a positive integer, else the
    CPU count; never more than there are files, never fewer than one."""
    try:
        jobs = int(os.environ.get("YEET_JOBS", "") or 0)
    except ValueError:
        jobs = 0
    if jobs < 1:
        jobs = os.cpu_count() or 4
    return max(1, min(jobs, n_files or 1))


def main():
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from _report import Reporter
    R = Reporter("Functional tests   (compile + run .yeet files)")

    # Functional .yeet tests live beside this runner in functional/. These are
    # app-style programs that the YeetTest harness (`yeet test`) can't run as
    # unit tests: they need piped stdin (STDIN_INPUT below), a compile-only check
    # (COMPILE_CHECK, e.g. the FileDialog/Blend2D guard), or several files. The
    # headless, deterministic tests that used to live alongside them were
    # migrated into the platform modules' tests/*Tests.yeet as YeetTest suites
    # (design v0.1 §4.4). A multi-file program is a package (imports v0.14,
    # M14): a sub-directory holding a yeet.json is built from its `_` target's
    # input (package_test/), and is named by the directory.
    tests_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "functional")
    yeet_files = sorted(f for f in os.listdir(tests_dir) if f.endswith(".yeet"))
    packages = sorted(d for d in os.listdir(tests_dir)
                      if os.path.isfile(os.path.join(tests_dir, d, "yeet.json")))

    # Bounded pool (W5): each file is independent — its own temp binary, and
    # `yeet build` its own temp dir — so they build and run concurrently;
    # YEET_JOBS=1 is the original one-at-a-time run. The results are recorded
    # in file order, so the report reads the same whatever finished first.
    paths = [(name, os.path.join(tests_dir, name)) for name in yeet_files]
    for d in packages:
        paths.append((d, package_entry(os.path.join(tests_dir, d))))
    # `yeet-platform test all --only functional:NAME` sets this to a comma-separated list
    # of program names (substring match, .yeet optional); run only those.
    _only = [t.strip().lower().removesuffix(".yeet") for t in os.environ.get("YEET_GATE_ONLY", "").split(",") if t.strip()]
    if _only:
        paths = [(n, p) for (n, p) in paths if any(t in n.lower().removesuffix(".yeet") for t in _only)]
    # NEEDS_DISPLAY names real programs, so a stale entry cannot hide anything
    _names = {n for n, _ in paths} | set(yeet_files)
    for _n in sorted(set(NEEDS_DISPLAY) - _names):
        R.fail(f"NEEDS_DISPLAY names '{_n}'", "no such program in functional/ — remove the entry")
    jobs = jobs_for(len(paths))
    if jobs == 1:
        results = [evaluate(name, path) for name, path in paths]
    else:
        from concurrent.futures import ThreadPoolExecutor
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            results = list(pool.map(lambda np: evaluate(*np), paths))

    for kind, label, detail in results:
        if kind == "ok":
            R.ok(label)
        elif kind == "skip":
            R.skip(label, detail)
        else:
            R.fail(label, detail)

    return R.finish()

if __name__ == "__main__":
    sys.exit(main())
