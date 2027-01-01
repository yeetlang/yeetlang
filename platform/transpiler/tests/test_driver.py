#!/usr/bin/env python3
"""
test_driver.py — yeetc.py driver behaviour changed in imports-design phase 0.

  L3 (2d)  _validate_namespace: the `Yeet` author is reserved; bare names are
           rejected; every segment is a capitalised identifier (§11, Q17; step
           3-6); everything else with a dot is accepted.
  L9 (2d)  `yeetc.py init` names the scaffolded test class after the namespace's
           last dotted segment, and the scaffold parses.
  2d       no scaffold template calls the non-existent `assert:equals:`.
  v0.11    `yeetc.py new` is retired and points to the Yeet CLI's `yeet new`.
  2c       YEET_NO_SDK=1 makes _load_sdk_path ignore an installed SDK (so
           build-platform's test phases test the sources being installed);
           W2       YEET_SDK_OVERRIDE names the SDK to use — the gate's scratch
           SDK built from those sources — and wins over YEET_NO_SDK and the
           config file; an unbuilt override yields no SDK, never the installed one.
  batch 1  native_divergence: a flagged native-stage failure makes the process
           exit with NATIVE_DIVERGENCE_EXIT_CODE and lists the reasons.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
_REPO = os.path.dirname(_PLATFORM)
sys.path.insert(0, _PLATFORM)
sys.path.append(_TRANSPILER)
sys.path.insert(0, _HERE)
from _report import Reporter
import yeetc
import yeetp  # the platform driver (P1): build-platform's functions live there
from transpiler.lexer import Lexer
from transpiler.parser import Parser

YEETC = os.path.join(_TRANSPILER, "yeetc.py")

R = Reporter("Driver                (namespaces / scaffolding / SDK / native stages)")


# ── _validate_namespace (L3) ─────────────────────────────────────────────────
R.section("_validate_namespace: the Yeet author is reserved (L3)")


def validate(ns):
    """-> (accepted, stderr text)."""
    err = io.StringIO()
    try:
        with contextlib.redirect_stderr(err):
            yeetc._validate_namespace(ns)
    except SystemExit as e:
        return (e.code in (0, None)), err.getvalue()
    return True, err.getvalue()


for ns in ("Alice.Charts", "Alice.Charts.Axis", "Yeetish.Tools", "YeetFan.Charts", "Alice.Charts2"):
    ok, out = validate(ns)
    R.record(f"accepts {ns}", ok, out)

for ns, needle in (("Yeet.Charts", "reserved for first-party"),
                   ("Yeet.Foundation.UI", "reserved for first-party"),
                   ("Charts", "needs a dot-separator"),
                   # every segment is a capitalised identifier (§11, Q17; step 3-6)
                   ("alice.Charts", "'alice' is not a capitalised identifier"),
                   ("Alice.charts", "'charts' is not a capitalised identifier"),
                   ("Alice.Two_Words", "'Two_Words' is not a capitalised identifier"),
                   ("yeet.Tools", "'yeet' is not a capitalised identifier")):
    ok, out = validate(ns)
    R.record(f"rejects {ns} ({needle})", (not ok) and needle in out, f"ok={ok} err={out!r}")

# ── `yeetc.py init` scaffolding (L9) ─────────────────────────────────────────
R.section("`yeetc.py init` scaffolding (L9)")


def init_project(name):
    d = tempfile.mkdtemp(prefix="yeet_init_test_")
    r = subprocess.run([sys.executable, YEETC, "init", name], cwd=d,
                       capture_output=True, text=True, timeout=60)
    return d, r


for name, want_ns, want_stem in (("Alice.Charts", "Alice.Charts", "Charts"),
                                 ("my-app", "MyApp", "MyApp")):
    d, r = init_project(name)
    try:
        R.record(f"init {name} succeeds", r.returncode == 0, r.stdout + r.stderr)
        try:
            with open(os.path.join(d, "yeet.json")) as f:
                ns = json.load(f).get("namespace")
        except (OSError, ValueError) as e:
            ns = f"<{e}>"
        R.record(f"init {name} -> namespace {want_ns}", ns == want_ns, f"got {ns!r}")
        test_file = os.path.join(d, "tests", f"{want_stem}Tests.yeet")
        exists = os.path.exists(test_file)
        R.record(f"init {name} -> tests/{want_stem}Tests.yeet", exists,
                 f"tests/ = {os.listdir(os.path.join(d, 'tests')) if os.path.isdir(os.path.join(d, 'tests')) else None}")
        if exists:
            try:
                prog = Parser(Lexer(open(test_file).read()).tokenize()).parse()
                names = [getattr(c, "name", None) for c in prog.declarations]
                R.record(f"init {name} -> test class {want_stem}Tests parses",
                         f"{want_stem}Tests" in names, f"classes={names}")
            except Exception as e:  # noqa: BLE001
                R.fail(f"init {name} -> test class {want_stem}Tests parses", f"{type(e).__name__}: {e}")
        else:
            R.fail(f"init {name} -> test class {want_stem}Tests parses", "no test file")   # a real error (§6)
    finally:
        shutil.rmtree(d, ignore_errors=True)

# ── `yeetc.py new` is retired in favour of `yeet new` ───────────────────────
R.section("`yeetc.py new` is retired (points to `yeet new`)")

d = tempfile.mkdtemp(prefix="yeet_new_retired_")
try:
    r = subprocess.run([sys.executable, YEETC, "new", "lib", "Alice.Charts", "--force"],
                       cwd=d, capture_output=True, text=True, timeout=60)
    R.record("`yeetc.py new …` exits 1", r.returncode == 1, f"rc={r.returncode}")
    R.record("the message says it is retired and names `yeet new`",
             "retired" in r.stderr and "yeet new" in r.stderr, r.stderr)
    R.record("nothing is scaffolded", os.listdir(d) == [], f"created {os.listdir(d)}")
finally:
    shutil.rmtree(d, ignore_errors=True)

# ── no scaffold calls assert:equals: (2d) ────────────────────────────────────
R.section("scaffold templates use only real YeetTest selectors (2d)")

sources = [YEETC] + [os.path.join(_REPO, "cli", "src", f)
                     for f in ("CmdInit.yeet", "CmdNew.yeet")]
for path in sources:
    if not os.path.exists(path):
        R.fail(f"{os.path.basename(path)} has no assert:equals:", "file not found")   # a real error (§6)
        continue
    with open(path) as f:
        text = f.read()
    R.record(f"{os.path.basename(path)} has no assert:equals:", "assert:equals:" not in text)

# ── YEET_NO_SDK (2c) and YEET_SDK_OVERRIDE (W2) ──────────────────────────────
R.section("YEET_NO_SDK=1 ignores the installed SDK (2c); YEET_SDK_OVERRIDE names the SDK (W2)")


@contextlib.contextmanager
def env(**kv):
    old = {k: os.environ.get(k) for k in kv}
    try:
        for k, v in kv.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        yield
    finally:
        for k, v in old.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


cfg = tempfile.mkdtemp(prefix="yeet_cfg_test_")
try:
    sdk = os.path.join(cfg, "sdk")
    os.makedirs(os.path.join(sdk, "lib"))
    open(os.path.join(sdk, "lib", "libyeet_core.a"), "w").close()
    os.makedirs(os.path.join(cfg, "yeet"))
    with open(os.path.join(cfg, "yeet", "config"), "w") as f:
        f.write(f"sdk_dir={sdk}\n")
    # Hermetic against the build-platform gate, which exports YEET_SDK_OVERRIDE
    # to the phase this suite runs in: these cases are about the other two rungs.
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK=None, YEET_SDK_OVERRIDE=None):
        R.record("a built SDK is found when YEET_NO_SDK is unset",
                 yeetc._load_sdk_path() == sdk, f"got {yeetc._load_sdk_path()!r}")
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK="1", YEET_SDK_OVERRIDE=None):
        R.record("YEET_NO_SDK=1 returns no SDK", yeetc._load_sdk_path() is None,
                 f"got {yeetc._load_sdk_path()!r}")
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK="0", YEET_SDK_OVERRIDE=None):
        R.record("YEET_NO_SDK=0 does not disable the SDK", yeetc._load_sdk_path() == sdk,
                 f"got {yeetc._load_sdk_path()!r}")

    # W2: the override names the SDK to link — the gate's scratch SDK, built
    # from the sources under test.
    scratch = os.path.join(cfg, "gate-sdk")
    os.makedirs(os.path.join(scratch, "lib"))
    open(os.path.join(scratch, "lib", "libyeet_core.a"), "w").close()
    empty = os.path.join(cfg, "unbuilt-sdk")
    os.makedirs(os.path.join(empty, "lib"))
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK=None, YEET_SDK_OVERRIDE=scratch):
        R.record("YEET_SDK_OVERRIDE=<built dir> is the SDK, not the config file's",
                 yeetc._load_sdk_path() == scratch, f"got {yeetc._load_sdk_path()!r}")
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK="1", YEET_SDK_OVERRIDE=scratch):
        R.record("...and it wins over YEET_NO_SDK=1 (it IS the sources under test)",
                 yeetc._load_sdk_path() == scratch, f"got {yeetc._load_sdk_path()!r}")
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK=None, YEET_SDK_OVERRIDE=empty):
        R.record("an override with no built library yields no SDK — never the installed one",
                 yeetc._load_sdk_path() is None, f"got {yeetc._load_sdk_path()!r}")
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK=None, YEET_SDK_OVERRIDE=os.path.join(cfg, "nowhere")):
        R.record("an override naming a missing directory yields no SDK",
                 yeetc._load_sdk_path() is None, f"got {yeetc._load_sdk_path()!r}")
    with env(XDG_CONFIG_HOME=cfg, YEET_NO_SDK=None, YEET_SDK_OVERRIDE=""):
        R.record("an empty override is no override (the config file's SDK is found)",
                 yeetc._load_sdk_path() == sdk, f"got {yeetc._load_sdk_path()!r}")
finally:
    shutil.rmtree(cfg, ignore_errors=True)

# ── native_divergence (batch 1) ──────────────────────────────────────────────
R.section("native_divergence: a failed native stage fails the run (batch 1)")

import native_divergence as nd  # noqa: E402


def run_py(code, **extra_env):
    e = dict(os.environ)
    e.update(extra_env)
    return subprocess.run([sys.executable, "-c", code], cwd=_TRANSPILER, env=e,
                          capture_output=True, text=True, timeout=60)


r = run_py("import native_divergence as n\n"
           "n._flag_native_divergence('ownership analysis: boom')\n"
           "n._flag_native_divergence('ownership analysis: boom')\n"
           "n._flag_native_divergence('other stage')\n"
           "print('work done')\n")
R.record(f"flagged run exits {nd.NATIVE_DIVERGENCE_EXIT_CODE}",
         r.returncode == nd.NATIVE_DIVERGENCE_EXIT_CODE, f"rc={r.returncode} err={r.stderr!r}")
R.record("the program's own output still completes", "work done" in r.stdout, r.stdout)
R.record("stderr lists each reason, with a repeat count",
         "ownership analysis: boom (x2)" in r.stderr and "- other stage" in r.stderr, r.stderr)

r = run_py("import native_divergence as n\nprint('clean')\n")
R.record("an unflagged run exits 0 with no report",
         r.returncode == 0 and "native Yeet stage failed" not in r.stderr,
         f"rc={r.returncode} err={r.stderr!r}")

for val, want in ((None, True), ("1", True), ("0", False), ("false", False),
                  ("no", False), ("off", False)):
    with env(YEET_PARSER_STRICT=val):
        got = nd._strict_signaling_enabled()
    R.record(f"YEET_PARSER_STRICT={val!r} -> strict={want}", got == want, f"got {got}")

# ── SDK: files of removed/renamed modules are pruned (1c-1; by manifest, 3-4; R1 names, 3-5b) ──
R.section("build-platform copies the files the manifests name and prunes the rest (1c-1, 3-4, 3-5b)")


def _write_manifest(d, module, cpp):
    os.makedirs(os.path.join(d, "manifests"), exist_ok=True)
    with open(os.path.join(d, "manifests", module.lower().replace(".", "_") + ".manifest.json"), "w") as f:
        json.dump({"module": module, "path": module, "cpp": cpp}, f)


_src = tempfile.mkdtemp(prefix="prune_src_")
_ext = tempfile.mkdtemp(prefix="prune_ext_")
_sdk = tempfile.mkdtemp(prefix="prune_sdk_")
try:
    _write_manifest(_src, "Yeet.Core", {"header": "yeet_core.h", "sources": ["yeet_core.cpp"], "lib": "yeet_core"})
    _write_manifest(_src, "Yeet.Foundation.ControlBus", {"header": "yeet_foundation_controlbus.h",
                                                         "sources": ["yeet_foundation_controlbus.cpp"],
                                                         "lib": "yeet_foundation_controlbus"})
    _write_manifest(_src, "Yeet.Graphics.UI", {"header": "yeet_graphics_ui.h", "sources": [], "lib": "yeet_graphics_ui",
                                               "variants": {"headless": {"header": "yeet_graphics_ui_headless.h",
                                                                         "sources": [],
                                                                         "lib": "yeet_graphics_ui_headless"}}})
    _write_manifest(_ext, "Yeet.Hardware.Serial", {"header": "yeet_hardware_serial.h",
                                                   "sources": ["yeet_hardware_serial.cpp"],
                                                   "lib": "yeet_hardware_serial"})
    for d, names in ((_src, ["yeet_core.h", "yeet_core.cpp", "yeet_foundation_controlbus.h",
                             "yeet_foundation_controlbus.cpp", "notes.cpp"]),
                     (_ext, ["yeet_hardware_serial.h", "yeet_hardware_serial.cpp", "notes.cpp"]),
                     # an SDK installed before R1 names (3-5a), with older leftovers too
                     (os.path.join(_sdk, "src"), ["yeet_stdlib_core.cpp", "yeet_stdlib_controlbus.cpp",
                                                  "yeet_stdlib_messaging.cpp", "yeet_stdlib_serial.cpp"]),
                     (os.path.join(_sdk, "include", "yeet"), ["yeet_stdlib.h", "yeet_stdlib_core.h",
                                                               "yeet_stdlib_messaging.h", "yeet_stdlib_serial.h"]),
                     (os.path.join(_sdk, "lib"), ["libyeet_core.a", "libyeet_controlbus.a", "libyeet_messaging.a",
                                                  "libyeet_serial.a", "libyeet_ui.a", "libyeet_ui_headless.a",
                                                  "libyeet_hardware_serial.a", "libyeet_graphics_ui_headless.a"])):
        os.makedirs(d, exist_ok=True)
        for n in names:
            open(os.path.join(d, n), "w").close()
    copied = yeetp._copy_extern_sources(_src, _sdk)
    yeetp._copy_vendored_stb(_sdk)
    R.record("platform-module files are copied as their manifests name them (R1 names; 3-5b), with the vendored headers",
             copied == 2 and all(os.path.exists(os.path.join(_sdk, *p)) for p in (
                 ("src", "yeet_core.cpp"), ("src", "yeet_foundation_controlbus.cpp"),
                 ("include", "yeet", "yeet_core.h"), ("include", "yeet", "yeet_foundation_controlbus.h"),
                 ("include", "yeet", "stb_image_write.h"), ("src", "stb_image.h")))
             and not os.path.exists(os.path.join(_sdk, "src", "notes.cpp")),
             f"copied={copied} src={sorted(os.listdir(os.path.join(_sdk, 'src')))}")
    copied = yeetp._copy_extern_sources(_ext, _sdk)
    R.record("extern files are copied as their manifests name them, not by a name prefix (contract N8)",
             copied == 1 and os.path.exists(os.path.join(_sdk, "src", "yeet_hardware_serial.cpp"))
             and os.path.exists(os.path.join(_sdk, "include", "yeet", "yeet_hardware_serial.h"))
             and not os.path.exists(os.path.join(_sdk, "src", "notes.cpp")),
             f"copied={copied} src={sorted(os.listdir(os.path.join(_sdk, 'src')))}")
    removed = yeetp._prune_sdk_sources(_sdk, [_src, _ext])
    R.record("the old names are removed: the stdlib's yeet_stdlib_* files and libraries, the umbrella header, "
             "and older renames (Messaging, Serial's first names)",
             sorted(removed) == ["libyeet_controlbus.a", "libyeet_messaging.a", "libyeet_serial.a", "libyeet_ui.a",
                                 "libyeet_ui_headless.a", "yeet_stdlib.h", "yeet_stdlib_controlbus.cpp",
                                 "yeet_stdlib_core.cpp", "yeet_stdlib_core.h", "yeet_stdlib_messaging.cpp",
                                 "yeet_stdlib_messaging.h", "yeet_stdlib_serial.cpp", "yeet_stdlib_serial.h"],
             f"removed={removed}")
    left = sorted(os.listdir(os.path.join(_sdk, "lib")))
    R.record("libraries a manifest names stay, the variant's included",
             left == ["libyeet_core.a", "libyeet_graphics_ui_headless.a", "libyeet_hardware_serial.a"], f"left={left}")
    left = sorted(n for n in os.listdir(os.path.join(_sdk, "include", "yeet")) if n.startswith("yeet_"))
    R.record("headers a manifest names stay", left == ["yeet_core.h", "yeet_foundation_controlbus.h",
                                                       "yeet_hardware_serial.h"], f"left={left}")
    R.record("vendored headers stay", os.path.exists(os.path.join(_sdk, "src", "stb_image.h")))
finally:
    for d in (_src, _ext, _sdk):
        shutil.rmtree(d, ignore_errors=True)

# ── the native wad contract gate (3-8c) ───────────────────────────────────────
R.section("build-platform's native wad contract gate (3-8c)")
# The gate runs contract_report.py --strict against the SDK just installed; it
# passes only on exit 0 (findings and a tool that fails to run both exit 1).
# The call is intercepted: test_contract_tools checks the exit statuses and
# the full build-platform runs the real gate.
_calls = []


class _Ran:
    def __init__(self, rc):
        self.returncode = rc


_real_run = yeetc.subprocess.run
try:
    for _rc, _want in ((0, True), (1, False)):
        yeetc.subprocess.run = lambda cmd, _rc=_rc, **kw: (_calls.append((cmd, kw.get("env") or {})), _Ran(_rc))[1]
        with contextlib.redirect_stderr(io.StringIO()):
            _got = yeetp._run_contract_gate("/SDK")
        R.record(f"contract_report exiting {_rc}: the gate {'passes' if _want else 'fails'}", _got is _want, _got)
    _cmd, _env = _calls[0]
    R.record("... it runs contract_report.py --strict against the SDK, which T4 and T5 need, with the "
             "gate's --jobs (YEET_JOBS, else the CPU count; W5)",
             os.path.basename(_cmd[1]) == "contract_report.py"
             and _cmd[2:] == ["--strict", "--sdk", "/SDK", "--jobs", str(yeetp._gate_jobs())]
             and "YEET_NO_SDK" not in _env, _cmd)

    def _no_python(cmd, **kw):
        raise OSError("no such interpreter")
    yeetc.subprocess.run = _no_python
    with contextlib.redirect_stderr(io.StringIO()):
        R.record("... and fails if it can't run at all", yeetp._run_contract_gate("/SDK") is False)
finally:
    yeetc.subprocess.run = _real_run

# ── `yeet test` harness imports what it uses (1c-2) ──────────────────────────
R.section("the generated test runner imports what it uses (1c-2)")

_decls, _imps = yeetc._inject_pure_test_runtime([], [])
_mods = sorted(i.module for i in _imps)
R.record("the harness brings in Time (it times each test with [Date monotonicMicros])",
         "Yeet.Foundation.Time" in _mods, str(_mods))
R.record("harness imports are keyed by the modules' paths (imports step 3-5)",
         all(m.startswith("Yeet.") and m not in ("Yeet.Core", "Yeet.Testing") for m in _mods), str(_mods))
R.record("Testing.yeet's own imports are named (migrated)",
         all(i.names for i in Parser(Lexer(open(os.path.join(_PLATFORM, "Testing.yeet")).read()).tokenize())
             .parse().imports))

sys.exit(R.finish())
