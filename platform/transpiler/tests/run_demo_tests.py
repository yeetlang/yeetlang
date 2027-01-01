#!/usr/bin/env python3
"""
run_demo_tests.py — the Demos phase of the build-platform gate.

The demos under demos/ are the platform's whole-program tests: every one was written as a
bug-finder and found platform defects none of the module suites reach (backlog §3e, §3e′, §3h,
§3i, §3j — fourteen so far). This runner keeps them from rotting: for each demo directory that
carries a `demo.gate.json`, it

  1. runs the demo's own `yeet test` (when it has a tests/ directory with suites),
  2. builds the program once (`yeet build -o <tmp>`),
  3. runs it with each configured argument set, under each configured YEET_LANES value, and
     requires a clean exit (code 0) within the time budget — and, when `expect` is given, that
     substring in the combined output,
  4. with YEET_GATE_DEMO_TSAN=1 (off by default: a TSan build of a demo is minutes), also builds
     under ThreadSanitizer and runs the same matrix, requiring no "WARNING: ThreadSanitizer".

demo.gate.json:
  {
    "runs":  [ { "args": ["--rounds", "3"], "lanes": [1, 2], "timeout": 60, "expect": "Uptime" } ],
    "tsan":  { "lanes": [1, 3], "timeout": 300 }          // optional: the TSan matrix uses runs[*].args
  }

Builds use whatever SDK the environment names (the gate's scratch SDK via YEET_SDK_OVERRIDE, or
YEET_NO_SDK=1); the runner adds nothing of its own. Exit code: 0 = every demo passed, 1 = failures.
Results print in demo order; `##YEETTEST` summary line as the other runners.
"""

import json, os, subprocess, sys, tempfile, time, glob
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import platform_dirs  # noqa: E402  — the module selection (module selection design §3.8)

HERE = os.path.dirname(os.path.abspath(__file__))
YEETC = os.path.join(HERE, "..", "yeetc.py")
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
DEMOS = os.path.join(REPO, "demos")

def _c(code, t): return f"\033[{code}m{t}\033[0m" if sys.stdout.isatty() else t
def red(t):    return _c("1;31", t)
def green(t):  return _c("1;32", t)
def yellow(t): return _c("1;33", t)
def dim(t):    return _c("2", t)

def _run(cmd, cwd, env, timeout):
    try:
        r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, timeout=timeout)
        out = r.stdout.decode("utf-8", "replace") + r.stderr.decode("utf-8", "replace")
        return r.returncode, out
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b"").decode("utf-8", "replace") + (e.stderr or b"").decode("utf-8", "replace")
        return None, out + "\nTIMEOUT"

def _tail(out, n=12):
    lines = [l for l in out.replace("\x1b[H\x1b[2J", "\n").splitlines() if l.strip()]
    return "\n".join("        " + l for l in lines[-n:])

def gate_demo(demo_dir, spec, tsan):
    """Returns a list of (label, ok, detail)."""
    name = os.path.basename(demo_dir)
    results = []
    env = dict(os.environ)
    env.setdefault("MALLOC_PERTURB_", "165")

    # 1. the demo's own suites
    tests_dir = os.path.join(demo_dir, "tests")
    if os.path.isdir(tests_dir) and glob.glob(os.path.join(tests_dir, "*.yeet")):
        rc, out = _run([sys.executable, YEETC, "test"], demo_dir, env, 900)
        results.append((f"{name}: yeet test", rc == 0, _tail(out)))
        if rc != 0:
            return results

    # 2. build once
    with tempfile.TemporaryDirectory(prefix=f"yeet_demo_{name}_") as td:
        binary = os.path.join(td, name)
        rc, out = _run([sys.executable, YEETC, "build", "-o", binary], demo_dir, env, 1800)
        results.append((f"{name}: build", rc == 0 and os.path.exists(binary), _tail(out)))
        if rc != 0 or not os.path.exists(binary):
            return results

        # 3. the run matrix
        for run in spec.get("runs", []):
            args = [str(a) for a in run.get("args", [])]
            for lanes in run.get("lanes", [1]):
                e = dict(env)
                e["YEET_LANES"] = str(lanes)
                rc, out = _run([binary] + args, demo_dir, e, run.get("timeout", 120))
                ok = rc == 0 and (run.get("expect", "") in out)
                label = f"{name}: run {' '.join(args)} @ YEET_LANES={lanes}"
                results.append((label, ok, _tail(out) if not ok else ""))

        # 4. TSan, opt-in
        if tsan and spec.get("tsan"):
            tbin = os.path.join(td, name + "_tsan")
            e = dict(env); e["YEET_TSAN"] = "1"
            rc, out = _run([sys.executable, YEETC, "build", "-o", tbin], demo_dir, e, 2400)
            results.append((f"{name}: TSan build", rc == 0 and os.path.exists(tbin), _tail(out)))
            if rc == 0 and os.path.exists(tbin):
                tspec = spec["tsan"]
                for run in spec.get("runs", []):
                    args = [str(a) for a in run.get("args", [])]
                    for lanes in tspec.get("lanes", [1]):
                        e2 = dict(env); e2["YEET_LANES"] = str(lanes)
                        rc, out = _run(["setarch", "-R", tbin] + args, demo_dir, e2, tspec.get("timeout", 600))
                        ok = rc == 0 and "WARNING: ThreadSanitizer" not in out
                        label = f"{name}: TSan {' '.join(args)} @ YEET_LANES={lanes}"
                        results.append((label, ok, _tail(out, 40) if not ok else ""))
    return results

def main():
    tsan = os.environ.get("YEET_GATE_DEMO_TSAN") == "1"
    specs = sorted(glob.glob(os.path.join(DEMOS, "*", "demo.gate.json")))
    # `yeet-platform test all --only demos:NAME` names demos to run (substring match).
    _only = [t.strip().lower() for t in os.environ.get("YEET_GATE_ONLY", "").split(",") if t.strip()]
    if _only:
        specs = [s for s in specs if any(t in os.path.basename(os.path.dirname(s)).lower() for t in _only)]
    if not specs:
        print(yellow("  no demos/*/demo.gate.json — nothing to gate"))
        print("##YEETTEST passed=0 failed=0 skipped=0 title=\"Demos   (whole-program tests, built and run)\"")
        return 0
    print(dim(f"  Demos gate: {len(specs)} demo(s)" + (" + TSan" if tsan else "")))
    passed = failed = left_out = 0
    t0 = time.time()
    for spec_path in specs:
        demo_dir = os.path.dirname(spec_path)
        with open(spec_path) as f:
            spec = json.load(f)
        # Not part of this platform build: the demo imports a module the selection excludes.
        _src = ""
        for _f in sorted(glob.glob(os.path.join(demo_dir, "**", "*.yeet"), recursive=True)):
            with open(_f, encoding="utf-8", errors="replace") as _fh:
                _src += _fh.read() + "\n"
        _excl = platform_dirs.excluded_imports(_src)
        if _excl:
            left_out += 1
            print(yellow(f"  - {os.path.basename(demo_dir)}: left out — {platform_dirs.excluded_note(_excl)}"))
            continue
        for label, ok, detail in gate_demo(demo_dir, spec, tsan):
            if ok:
                passed += 1
                print(f"  {green('✓')} {label}")
            else:
                failed += 1
                print(f"  {red('✗')} {label}")
                if detail:
                    print(detail)
    dt = time.time() - t0
    print(f"\n  passed: {passed}   failed: {failed}   ({dt:.1f}s)")
    print(f"##YEETTEST passed={passed} failed={failed} skipped={left_out} title=\"Demos   (whole-program tests, built and run)\"")
    return 0 if failed == 0 else 1

if __name__ == "__main__":
    sys.exit(main())
