#!/usr/bin/env python3
"""
test_gate_phases.py — Platform build and test: `yeet-platform build` / `test` run what they say.

Why this suite exists
---------------------
The yeet-platform commands spec splits the old `build` into `build [scope]`
(compile into the scratch area, no tests) and `test [scope] [--from P | --only SUITE]` (build,
then the scope's test phases one at a time), and leaves the active SDK and the tree to install,
rollback and release. What a scope covers, which phases it runs, where the build steps sit
between them, and what the result record says afterwards decide what gets tested before
anything can be installed — so a slip in them is a gate that silently skipped something, or a
test run that wrote what you use. This suite pins the scope resolution, the plan, the control
flow and the record.

It is pure Python: every phase runner and build step is replaced with a recorder, the config
directory is a temporary one, and _run is driven with each argument combination. Nothing is
compiled.

    python3 test_gate_phases.py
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
from codegen_runtime import PLATFORM_DIR  # noqa: E402

R = Reporter("Platform build and test   (scopes, --from / --only, the scratch area, the result record)")

ALL = ["transpiler", "cpp", "tsan", "asan", "compile", "functional", "yeet", "tools", "demos", "sdk-app", "contract"]


def check(name, got, want):
    if got == want:
        R.ok(name)
    else:
        R.fail(name, f"got  {got!r}\n      want {want!r}")


def quiet(fn, *a, **k):
    """fn(*a, **k), or ('exit', code) when it refused."""
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            return fn(*a, **k)
    except SystemExit as e:
        return ("exit", e.code)


def scope(*words):
    got = quiet(yeetp._resolve_scope, list(words), PLATFORM_DIR)
    return got if isinstance(got, tuple) else (got.kind, got.modules, got.tools)


def plan(words=(), testing=True, **kw):
    """The plan as short strings: a build step's name, a phase key, key:part+part."""
    sc = quiet(yeetp._resolve_scope, list(words), PLATFORM_DIR)
    if isinstance(sc, tuple):
        return sc
    got = quiet(yeetp._plan_run, sc, testing=testing, **kw)
    if isinstance(got, tuple):
        return got
    out = []
    for s in got:
        if s[0] == "build":
            out.append("build:" + s[1])
        else:
            out.append(s[1] if s[2] is None else f"{s[1]}:{'+'.join(sorted(s[2]))}")
    return out


R.section("the phases")
check("the eleven test phases, in the order a run takes them", list(yeetp._GATE_PHASE_KEYS), ALL)
check("aliases are accepted", [yeetp._gate_phase_key(n) for n in ("C++", "codegen-compile", "Yeet-level", "SDK")],
      ["cpp", "compile", "yeet", "sdk-app"])

R.section("scopes")
check("no words: every selected module", scope(), ("modules", None, None))
check("a unique tail names a module", scope("Serial"), ("module", ["Yeet.Hardware.Serial"], None))
check("so does a longer tail, and the full path", [scope("Hardware.Serial")[1], scope("Yeet.Hardware.Serial")[1]],
      [["Yeet.Hardware.Serial"], ["Yeet.Hardware.Serial"]])
check("any case", scope("serial")[1], ["Yeet.Hardware.Serial"])
check("several modules", scope("Serial", "MySQL")[1], ["Yeet.Hardware.Serial", "Yeet.Database.MySQL"])
check("a tail matches whole segments only (Net is a package, not a module)", scope("Net"), ("exit", 2))
check("an unknown module is refused", scope("Nope"), ("exit", 2))
check("compiler", scope("compiler"), ("compiler", None, None))
check("tools: all five", scope("tools")[2], yeetp._TOOL_NAMES)
check("tools:<name>, several", scope("tools:lexer", "tools:yeet")[2], ["lexer", "yeet"])
check("an unknown tool is refused", scope("tools:nope"), ("exit", 2))
check("all", scope("all")[0], "all")
check("one kind at a time", scope("Serial", "compiler"), ("exit", 2))

R.section("the plan")
check("build, no scope: the scratch SDK only", plan(testing=False), ["build:sdk"])
check("test, no scope: the scratch SDK, then every module's C++, TSan and Yeet tests",
      plan(), ["build:sdk", "cpp", "tsan", "yeet"])
check("test Serial: its own build against the active SDK, its tests only (it has no TSan tests)",
      plan(["Serial"]), ["build:module-sdk", "cpp:Yeet.Hardware.Serial", "yeet:Yeet.Hardware.Serial"])
check("test compiler: transpiler before the scratch SDK, then compile and functional",
      plan(["compiler"]), ["transpiler", "build:sdk", "compile", "functional"])
check("test tools: the tools, then their tests", plan(["tools"]), ["build:tools", "tools"])
check("test tools:lexer tools:yeet: their tests (yeet's are the cli project's)",
      plan(["tools:lexer", "tools:yeet"]), ["build:tools", "tools:cli+lexer"])
check("test all: the spec's order, one phase at a time (no asan unasked)",
      plan(["all"]), ["transpiler", "build:sdk", "cpp", "tsan", "compile", "functional", "yeet",
                      "build:tools", "tools", "demos", "sdk-app", "contract"])
check("--sanitize=address restricts the run to the asan phase", plan(["all"], sanitize="address"),
      ["build:sdk", "asan"])
check("--sanitize=thread adds no phase", "asan" in plan(["all"], sanitize="thread"), False)
check("--from yeet: the build steps still run, the phases before yeet don't",
      plan(["all"], from_phase="yeet"),
      ["build:sdk", "yeet", "build:tools", "tools", "demos", "sdk-app", "contract"])
check("--only fuzz finds the compile suite", plan(["compiler"], only=["fuzz"]), ["build:sdk", "compile:test_fuzz.py"])
check("--only cpp in a module scope keeps the scope's module", plan(["Serial"], only=["cpp"]),
      ["build:module-sdk", "cpp:Yeet.Hardware.Serial"])
check("--only phase:part", plan(["all"], only=["yeet:Sockets"]), ["build:sdk", "yeet:Yeet.Net.Sockets", "build:tools"])
check("--only transpiler:codegen passes the name through", plan(["compiler"], only=["transpiler:codegen"]),
      ["transpiler:codegen", "build:sdk"])
check("--only demos:serial", plan(["all"], only=["demos:serial"]), ["build:sdk", "build:tools", "demos:serial-link"])
check("a functional filter names a program", plan(["compiler"], only=["functional:stdin"]),
      ["build:sdk", "functional:" + "+".join(sorted(p for p in yeetp._functional_programs() if "stdin" in p))])
check("--only a part two phases have is refused", plan(["all"], only=["Serial"]), ("exit", 2))
check("--only a phase the scope doesn't run is refused", plan(["compiler"], only=["yeet"]), ("exit", 2))
check("--only a part that matches nothing is refused", plan(["compiler"], only=["compile:zzzz"]), ("exit", 2))
check("--only a part of a phase that has none is refused", plan(["all"], only=["contract:x"]), ("exit", 2))
check("--from a phase the scope doesn't run is refused", plan(["Serial"], from_phase="demos"), ("exit", 2))
check("--from and --only together are refused", plan(["all"], from_phase="yeet", only=["cpp"]), ("exit", 2))
check("--from an unknown phase is refused", plan(["all"], from_phase="nowhere"), ("exit", 2))

R.section("the compile suites")
missing = [n for n, _ in yeetp._COMPILE_SUITES if not os.path.exists(os.path.join(_HERE, n))]
check("every suite named in _COMPILE_SUITES exists under tests/", missing, [])
check("no suite is listed twice", len({n for n, _ in yeetp._COMPILE_SUITES}), len(yeetp._COMPILE_SUITES))

R.section("the tools phase covers every tool")
_tools = yeetp._tool_test_projects()
check("one test project per tool project: the CLI and each native front-end",
      [l for l, _ in _tools], ["cli"] + [p[0] for p in yeetp._NATIVE_TOOL_PRODUCTS])
check("the CLI project is the one both CLIs build from", os.path.basename(_tools[0][1]), "cli")
check("every build product has a Yeet test project (tests/*Tests.yeet)", yeetp._tools_without_tests(), [])
_empty = tempfile.mkdtemp(prefix="yeet_tool_untested_")
try:
    check("a tool with no tests is reported", yeetp._tools_without_tests([("ghost", _empty)]), ["ghost"])
    _saved_projects, _saved_run = yeetp._tool_test_projects, yeetp._run_yeet_tests
    _ran = []
    yeetp._tool_test_projects = lambda: [("ghost", _empty)]
    yeetp._run_yeet_tests = lambda *a, **k: _ran.append(1) or True
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            _ok = yeetp._run_tool_tests()
    finally:
        yeetp._tool_test_projects, yeetp._run_yeet_tests = _saved_projects, _saved_run
    check("… and fails the phase without running anything", (_ok, _ran), (False, []))
finally:
    shutil.rmtree(_empty, ignore_errors=True)


# ── control flow, with every phase and build step replaced by a recorder ───────

def ns(**kw):
    base = dict(scope=[], sanitize=None, sdk_dir=None, from_phase=None, only=None, list=False)
    base.update(kw)
    return types.SimpleNamespace(**base)


def drive(testing=True, fail=None, fail_build=None, active_libs=True, release=None, **kw):
    """Run _run with recorders in a temporary config directory.
    -> (events, exit code or None, the result record or None, env seen by each phase).
    events: the build steps ('sdk', 'module-sdk', 'tools') and the phase keys that ran (with
    ':<filter>' when one was passed)."""
    events, envs = [], {}
    saved = {}
    cfg = tempfile.mkdtemp(prefix="yeet_gate_cfg_")
    sdk = os.path.join(cfg, "gate-sdk")
    active = os.path.join(cfg, "sdk")
    for d in (sdk, active):
        os.makedirs(os.path.join(d, "lib"))
        with open(os.path.join(d, "version.txt"), "w") as f:
            f.write("9.9.9")

    def patch(name, fn):
        saved[name] = getattr(yeetp, name)
        setattr(yeetp, name, fn)

    def phase(key):
        def run(*a, **k):
            filt = a[0] if a and not isinstance(a[0], (str, type(None))) else k.get("only")
            if key in ("cpp", "tsan", "asan"):
                filt = k.get("only")
            if key == "contract":
                filt = None
            events.append(key if filt is None else f"{key}:{'+'.join(sorted(filt))}")
            envs[key] = (os.environ.get("YEET_SDK_OVERRIDE"), os.environ.get("YEET_NO_SDK"),
                         os.environ.get("YEET_ASAN"))
            return key != fail
        return run

    def step(name, ret=True):
        def run(*a, **k):
            events.append(name)
            return name != fail_build and ret
        return run

    try:
        patch("_yeet_config_dir", lambda: cfg)
        patch("_configured_sdk_dir", lambda: active)
        patch("_sdk_has_libs", lambda d: active_libs or d != active)
        patch("_check_platform_modules", lambda d: [])
        patch("_prepare_gate_sdk", lambda *a, **k: (events.append("sdk"), None if fail_build == "sdk" else sdk)[1])
        patch("_lay_out_as_installed", lambda *a, **k: None)
        patch("_prepare_module_sdk", step("module-sdk"))
        patch("_build_tools", step("tools"))
        patch("_tree_fingerprint", lambda: "tree-1")
        patch("_run_frontend_checks", lambda d, names: events.append("frontend-checks") or fail != "frontend-checks")
        patch("_run_python_tests", phase("transpiler"))
        patch("_run_module_cpp_tests", phase("cpp"))
        patch("_run_tsan_phase", phase("tsan"))
        patch("_run_asan_phase", phase("asan"))
        patch("_run_codegen_compile_tests", phase("compile"))
        patch("_run_yeet_tests", phase("yeet"))
        patch("_run_tool_tests", phase("tools"))
        patch("_run_functional_tests", phase("functional"))
        patch("_run_demo_tests", phase("demos"))
        patch("_run_sdk_app_tests", phase("sdk-app"))
        patch("_run_mysql_live_tests", lambda: True)
        patch("_run_contract_gate", phase("contract"))
        patch("_print_gate_timing", lambda: None)
        patch("_install_record", lambda rec, act, version=None: events.append(f"install:{version}") or version)
        patch("_apply_bump", lambda c: (events.append(f"bump:{c}"), ("1.2.3", yeetp._bumped_version(c)))[1])
        patch("_save_sdk_path", lambda d: None)
        patch("_prune_snapshots", lambda d: [])
        patch("_read_sdk_version", lambda: "1.2.3")
        keep = {k: os.environ.get(k) for k in ("YEET_GATE_NO_PREBUILT", "YEET_GATE_PROFILE", "YEET_SDK_OVERRIDE",
                                                "YEET_NO_SDK", "YEET_ASAN", "YEET_TSAN")}
        for k in keep:
            os.environ.pop(k, None)
        code = None
        sink = io.StringIO()
        try:
            with contextlib.redirect_stderr(sink), contextlib.redirect_stdout(sink):
                yeetp._run(ns(**kw), testing=testing, release=release)
        except SystemExit as e:
            code = e.code
        leaked = {k: os.environ.get(k) for k in keep if os.environ.get(k) is not None}
        for k, v in keep.items():
            if v is not None:
                os.environ[k] = v
            else:
                os.environ.pop(k, None)
        try:
            with open(os.path.join(cfg, "gate-result.json")) as f:
                record = json.load(f)
        except OSError:
            record = None
    finally:
        for name, fn in saved.items():
            setattr(yeetp, name, fn)
        shutil.rmtree(cfg, ignore_errors=True)
    return events, code, record, envs, leaked, sdk, active


R.section("control flow and the result record")
ev, code, rec, envs, leaked, sdk, active = drive(testing=False)
check("build: the scratch SDK, no phase", (ev, code), (["sdk"], None))
check("... the record says untested, names the scope, the tree and the scratch SDK",
      (rec["tested"], rec["scope"]["kind"], rec["tree"], rec["sdk"]), ("untested", "modules", "tree-1", sdk))
check("... and the environment is left as it was", leaked, {})

ev, code, rec, envs, leaked, sdk, active = drive(scope=["all"])
check("test all: every phase but asan, the build steps in their places",
      ev, ["transpiler", "sdk", "cpp", "tsan", "compile", "functional", "yeet", "tools", "tools", "frontend-checks",
           "demos", "sdk-app", "contract"])
check("... passed", (code, rec["tested"], len(rec["phases"])), (None, "passed", 10))
check("... transpiler ran before the scratch SDK existed: sources compiled in", envs["transpiler"][:2], (None, "1"))
check("... the later phases link the scratch SDK", envs["yeet"][:2], (sdk, None))
check("... sdk-app and contract test the scratch SDK, never the active one",
      (envs["sdk-app"][0], envs["contract"][0]), (sdk, sdk))
check("... and the environment is restored afterwards", leaked, {})

ev, code, rec, *_ = drive(scope=["all"], fail="cpp")
check("a failing phase before the tools are built: exit 1, no record (the build didn't finish)",
      (ev[-1], code, rec), ("cpp", 1, None))
ev, code, rec, *_ = drive(scope=["all"], fail="demos")
check("a failing phase after the build finished: exit 1, the record says tests failed and where",
      (ev[-1], code, rec["tested"], rec["failed"]), ("demos", 1, "tests failed", "demos"))
ev, code, rec, *_ = drive(scope=["all"], fail_build="sdk")
check("a failed build: exit 1, nothing after it, no record", (ev, code, rec), (["transpiler", "sdk"], 1, None))
ev, code, rec, *_ = drive(scope=["all"], only=["compile:fuzz"])
check("--only: the record says partial", (ev, rec["tested"]), (["sdk", "compile:test_fuzz.py", "tools"], "partial"))
ev, code, rec, *_ = drive(scope=["all"], from_phase="demos")
check("--from: partial too", (ev, rec["tested"]), (["sdk", "tools", "demos", "sdk-app", "contract"], "partial"))
ev, code, rec, *_ = drive(scope=["all"], fail="frontend-checks")
check("the tools phase also holds the fresh front-ends to their Python twins, and a mismatch fails it",
      (ev[-2:], code, rec["failed"]), (["tools", "frontend-checks"], 1, "tools"))

ev, code, rec, envs, leaked, sdk, active = drive(scope=["Serial"])
check("test Serial: the module build, then its phases", ev,
      ["module-sdk", "cpp:Yeet.Hardware.Serial", "yeet:Yeet.Hardware.Serial"])
check("... the record names the active SDK it was built against",
      (rec["scope"]["modules"], rec["active"]["dir"], rec["active"]["version"]),
      (["Yeet.Hardware.Serial"], active, "9.9.9"))
ev, code, rec, *_ = drive(scope=["Serial"], active_libs=False)
check("a module scope with no active SDK is refused before anything builds", (ev, code, rec), ([], 1, None))
ev, code, rec, envs, leaked, sdk, active = drive(scope=["tools"])
check("test tools: built and tested against the active SDK", (ev, envs["tools"][0]),
      (["tools", "tools", "frontend-checks"], active))

ev, code, rec, envs, leaked, *_ = drive(scope=["all"], sanitize="address")
check("--sanitize=address: the asan phase, YEET_ASAN=1 for the whole run, and the record says so",
      ("asan" in ev, envs["asan"][2], rec["sanitize"]), (True, "1", "address"))
check("... and YEET_ASAN is gone afterwards", leaked, {})
check("--sanitize on a scope with no modules is refused", drive(scope=["compiler"], sanitize="thread")[:2], ([], 2))

R.section("release")
ev, code, rec, envs, leaked, *_ = drive(release="minor")
check("release minor: every phase, asan included, then the install as 1.3.0, then the bump",
      ev, ["transpiler", "sdk", "cpp", "tsan", "asan", "compile", "functional", "yeet", "tools", "tools",
           "frontend-checks", "demos", "sdk-app", "contract", "install:1.3.0", "bump:minor"])
check("... the record says release mode, tests passed, and the version it was built as",
      (code, rec["mode"], rec["tested"], rec["platform_version"], rec["installed_as"]),
      (None, "release", "passed", "1.3.0", "1.3.0"))
ev, code, rec, *_ = drive(release="patch", fail="demos")
check("a release whose phase fails: no install, no bump", (ev[-1], code), ("demos", 1))
os.environ["YEET_DOT_QUERY_REPORT"] = "1"
try:
    ev, code, rec, *_ = drive(release="major")
finally:
    os.environ.pop("YEET_DOT_QUERY_REPORT", None)
check("a release refuses a diagnostic switch in the environment, before anything runs", (ev, code), ([], 2))
os.environ["YEET_ASAN"] = "1"
try:
    ev, code, rec, envs, *_ = drive(release="patch")
finally:
    os.environ.pop("YEET_ASAN", None)
check("... and clears YEET_ASAN rather than build an instrumented release", (envs["yeet"][2], code), (None, None))
_saved_rv = yeetp._read_sdk_version
yeetp._read_sdk_version = lambda: "1.2.3"
try:
    check("the bumped version: the segment up, the lower ones cleared",
          [yeetp._bumped_version(c) for c in ("major", "minor", "patch")], ["2.0.0", "1.3.0", "1.2.4"])
finally:
    yeetp._read_sdk_version = _saved_rv
check("a release builds in folders of its own, emptied first",
      [os.path.basename(yeetp._gate_sdk_dir(release=True)), os.path.basename(yeetp._gate_tools_dir(release=True))],
      ["gate-sdk-release", "gate-tools-release"])

R.section("the scratch area")
check("the scratch SDK sits beside the active one", os.path.basename(yeetp._gate_sdk_dir()), "gate-sdk")
check("a sanitized build has a scratch SDK of its own",
      [os.path.basename(yeetp._gate_sdk_dir(s)) for s in ("address", "thread")], ["gate-sdk-asan", "gate-sdk-tsan"])
check("so do a module-scope build and the tools",
      [os.path.basename(yeetp._module_sdk_dir()), os.path.basename(yeetp._gate_tools_dir())],
      ["gate-sdk-module", "gate-tools"])

R.section("the ASan/UBSan lane's opt-out marker")
_d = tempfile.mkdtemp(prefix="yeet_gate_noasan_")
try:
    def _f(name, text):
        p = os.path.join(_d, name)
        with open(p, "w") as fh:
            fh.write(text)
        return p
    check("a file with no marker runs under the lane",
          yeetp._no_asan_reason(_f("a.cpp", "// a test\n#include <x>\n")), None)
    check("a marker with a reason opts the file out, and the reason is what gets printed",
          yeetp._no_asan_reason(_f("b.cpp", "// b\n// yeet-gate: no-asan — measures time\n")), "measures time")
    check("a marker without a reason is not honoured: the file still runs",
          yeetp._no_asan_reason(_f("c.cpp", "// yeet-gate: no-asan\n")), None)
    check("a marker below the first 40 lines is not a marker",
          yeetp._no_asan_reason(_f("d.cpp", "\n" * 60 + "// yeet-gate: no-asan — too late\n")), None)
finally:
    shutil.rmtree(_d, ignore_errors=True)

raise SystemExit(R.finish())
