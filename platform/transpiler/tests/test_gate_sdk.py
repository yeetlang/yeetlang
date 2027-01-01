#!/usr/bin/env python3
"""
test_gate_sdk.py — the build-platform gate's scratch SDK (COMPILE_REUSE W2).

The gate used to run its five test phases under YEET_NO_SDK=1, so every
`yeet build` in them compiled the stdlib sources into the program — the stdlib
recompiled once per test program. Now the gate builds the stdlib ONCE first,
from the sources under test, into a scratch SDK (~/.config/yeet/gate-sdk), and
exports YEET_SDK_OVERRIDE so the phases link it instead. This suite pins the
plumbing, with a fake builder (no cmake needed) and real cmake where it is cheap:

  1. _prepare_gate_sdk — builds on first use, writes its stamp only on success,
     reuses the libraries when the key (sources fingerprint + cmake defs) is
     unchanged, rebuilds when it changes, and turns a failed / exiting / empty
     build into None (the gate then falls back) with no stamp left behind;
  2. _gate_sdk_env / _apply_env — with a scratch SDK the phases see
     YEET_SDK_OVERRIDE and no YEET_NO_SDK; without one, YEET_NO_SDK=1 as before;
     _apply_env restores exactly what it changed;
  3. _sdk_for_program — a UI program falls back to monolithic when the SDK has
     no UI library (built without Blend2D), header or not; a non-UI program
     links the SDK regardless; a headless program (`yeet test` with UI
     imported, --headless) needs the headless variant's library (W3);
  4. _run_cmake(strict=False) — a broken CMakeLists returns False instead of
     exiting; strict=True still exits (the install step's contract);
  5. the SDK path of `yeet test` and --headless (COMPILE_REUSE W3) — the
     headless program's main.cpp and CMakeLists select UI's headless variant,
     the banners name the unit, and the driver routes a UI suite to the SDK
     when it holds the variant and to the monolithic build when it doesn't;
  6. the platform fingerprint, which keys the scratch SDK and bumps the SDK
     version, covers platform/extern (the W2 gap: the SDK builds extern too).

The `_load_sdk_path` precedence (override > YEET_NO_SDK > config) is in
test_driver.py. The end-to-end proof — a program linked against a real scratch
SDK runs — needs the SDK built, so it lives in the gate itself (the Yeet-level
phase links the scratch SDK; test_sdk_app.py builds a headless UI app against
the installed one).
"""
import contextlib
import io
import os
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.append(_TRANSPILER)
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402
import yeetc  # noqa: E402
import yeetp  # noqa: E402  (the platform driver, P1)

R = Reporter("Gate SDK             (W2/W3: scratch SDK built once, phases and `yeet test` link it; reuse, failures)")


@contextlib.contextmanager
def quiet():
    with contextlib.redirect_stderr(io.StringIO()) as err, contextlib.redirect_stdout(io.StringIO()):
        yield err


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


def stamp_of(scratch):
    try:
        with open(os.path.join(scratch, "sources.hash")) as f:
            return f.read().strip()
    except OSError:
        return None


# ── 1. the scratch SDK: build once, reuse, rebuild, fall back ────────────────
R.section("1. _prepare_gate_sdk builds once, reuses while the key holds, falls back cleanly")

PLATFORM = _PLATFORM          # the platform/ dir _prepare_gate_sdk takes (design v0.1 §4.1)
tmp = tempfile.mkdtemp(prefix="yeet_gate_sdk_")
try:
    scratch = os.path.join(tmp, "gate-sdk")
    calls = []

    def fake_build(sd, od):
        calls.append((sd, od))
        os.makedirs(os.path.join(od, "lib"), exist_ok=True)
        open(os.path.join(od, "lib", "libyeet_core.a"), "w").close()
        return True

    with env(YEET_ASAN=None), quiet():
        got = yeetp._prepare_gate_sdk(PLATFORM, build=fake_build, scratch_dir=scratch)
    R.record("first use builds into the scratch dir and returns it",
             got == scratch and len(calls) == 1 and calls[0] == (PLATFORM, scratch), f"got={got!r} calls={calls}")
    key = yeetp._gate_sdk_key()
    R.record("...and stamps it with the key: the sources fingerprint (+ cmake defs)",
             stamp_of(scratch) == key and stamp_of(scratch).split("\n")[0] == yeetp._platform_sources_hash(),
             f"stamp={stamp_of(scratch)!r}")

    with env(YEET_ASAN=None), quiet():
        got = yeetp._prepare_gate_sdk(PLATFORM, build=fake_build, scratch_dir=scratch)
    R.record("an unchanged platform reuses it: no build, same dir", got == scratch and len(calls) == 1,
             f"got={got!r} builds={len(calls)}")

    with open(os.path.join(scratch, "sources.hash"), "w") as f:
        f.write("stale\n")
    with env(YEET_ASAN=None), quiet():
        got = yeetp._prepare_gate_sdk(PLATFORM, build=fake_build, scratch_dir=scratch)
    R.record("a changed key rebuilds (and re-stamps)", got == scratch and len(calls) == 2 and stamp_of(scratch) == key,
             f"got={got!r} builds={len(calls)} stamp={stamp_of(scratch)!r}")

    with env(YEET_ASAN="1"), quiet():
        asan_key = yeetp._gate_sdk_key()
        got = yeetp._prepare_gate_sdk(PLATFORM, build=fake_build, scratch_dir=scratch)
    R.record("YEET_ASAN=1 changes the key, so sanitized phases never reuse plain libraries",
             asan_key != key and "-fsanitize=address" in asan_key and len(calls) == 3 and stamp_of(scratch) == asan_key,
             f"builds={len(calls)} stamp={stamp_of(scratch)!r}")

    # Failure modes: each yields None and leaves no stamp claiming a good SDK.
    def failing_build(sd, od):
        calls.append("fail")
        return False
    with env(YEET_ASAN=None), quiet() as err:
        got = yeetp._prepare_gate_sdk(PLATFORM, build=failing_build, scratch_dir=scratch)
    # the scratch SDK IS the build (yeet-platform commands spec): a failed one fails the run
    R.record("a failed build returns None, and says the scratch SDK did not build (the run then fails)...",
             got is None and "did not build" in err.getvalue(), f"got={got!r}: {err.getvalue()[-200:]}")
    R.record("...and leaves no stamp", stamp_of(scratch) is None, f"stamp={stamp_of(scratch)!r}")

    def exiting_build(sd, od):
        raise SystemExit(1)
    with env(YEET_ASAN=None), quiet():
        try:
            got = yeetp._prepare_gate_sdk(PLATFORM, build=exiting_build, scratch_dir=scratch)
            exited = False
        except SystemExit:
            got, exited = "raised", True
    R.record("a build that exits is contained: None, for the run to report", got is None and not exited,
             f"got={got!r} exited={exited}")

    def raising_build(sd, od):
        raise RuntimeError("boom")
    with env(YEET_ASAN=None), quiet() as err:
        got = yeetp._prepare_gate_sdk(PLATFORM, build=raising_build, scratch_dir=scratch)
    R.record("a build that raises is contained too, and says so", got is None and "boom" in err.getvalue(),
             f"got={got!r}")

    def empty_build(sd, od):
        shutil.rmtree(os.path.join(od, "lib"), ignore_errors=True)
        return True
    with env(YEET_ASAN=None), quiet():
        got = yeetp._prepare_gate_sdk(PLATFORM, build=empty_build, scratch_dir=scratch)
    R.record("a 'successful' build that produced no library is not an SDK", got is None and stamp_of(scratch) is None,
             f"got={got!r} stamp={stamp_of(scratch)!r}")

    with env(YEET_ASAN=None), quiet():
        got = yeetp._prepare_gate_sdk(PLATFORM, build=fake_build, scratch_dir=scratch)
    R.record("the next good build recovers", got == scratch and stamp_of(scratch) == key, f"got={got!r}")
finally:
    shutil.rmtree(tmp, ignore_errors=True)

R.record("the default scratch dir is a sibling of the installed SDK (~/.config/yeet/gate-sdk)",
         os.path.basename(yeetp._gate_sdk_dir()) == "gate-sdk"
         and os.path.dirname(yeetp._gate_sdk_dir()) == yeetc._yeet_config_dir(), yeetp._gate_sdk_dir())


# ── 2. the environment the phases run under ──────────────────────────────────
R.section("2. _gate_sdk_env / _apply_env: what the phases see, restored afterwards")

R.record("with a scratch SDK: YEET_SDK_OVERRIDE=<dir>, YEET_NO_SDK unset",
         yeetp._gate_sdk_env("/x/gate-sdk") == {"YEET_SDK_OVERRIDE": "/x/gate-sdk", "YEET_NO_SDK": None})
R.record("without one: YEET_NO_SDK=1, no override (the gate as it always was)",
         yeetp._gate_sdk_env(None) == {"YEET_SDK_OVERRIDE": None, "YEET_NO_SDK": "1"})

with env(YEET_SDK_OVERRIDE=None, YEET_NO_SDK="1"):
    prev = yeetp._apply_env(yeetp._gate_sdk_env("/x/gate-sdk"))
    during = (os.environ.get("YEET_SDK_OVERRIDE"), os.environ.get("YEET_NO_SDK"))
    yeetp._apply_env(prev)
    after = (os.environ.get("YEET_SDK_OVERRIDE"), os.environ.get("YEET_NO_SDK"))
R.record("_apply_env sets the override and unsets an inherited YEET_NO_SDK=1 for the phases",
         during == ("/x/gate-sdk", None), during)
R.record("...and restores exactly what was there (YEET_NO_SDK=1 back, override gone)",
         after == (None, "1") and prev == {"YEET_SDK_OVERRIDE": None, "YEET_NO_SDK": "1"}, (after, prev))

with env(YEET_SDK_OVERRIDE="/user/sdk", YEET_NO_SDK=None):
    prev = yeetp._apply_env(yeetp._gate_sdk_env(None))
    during = (os.environ.get("YEET_SDK_OVERRIDE"), os.environ.get("YEET_NO_SDK"))
    yeetp._apply_env(prev)
    after = (os.environ.get("YEET_SDK_OVERRIDE"), os.environ.get("YEET_NO_SDK"))
R.record("the fallback shape unsets a user's override and sets YEET_NO_SDK=1, then restores both",
         during == (None, "1") and after == ("/user/sdk", None), (during, after))


def stock_sdk_libs(sdk, but=()):
    """Put every selected module's library into a fake SDK's lib/, except the modules in
    `but`: an SDK that lacks a module a program imports builds it from source
    (_sdk_for_program, module selection design §3.7), so a fake SDK must hold what a
    real one would — here the case under test is only UI's libraries."""
    import platform_dirs as _pd
    for _r in _pd.module_roots():
        _p = _pd.module_path(_r)
        _lib = None if _p in but else yeetc._module_lib(_p)
        if _lib:
            open(os.path.join(sdk, "lib", _lib), "w").close()


# ── 3. UI programs and an SDK without UI ─────────────────────────────────────
R.section("3. _sdk_for_program: a UI program needs the UI library, not just its header")

# UI excluded: not part of this platform build (module selection design §3.8)
if not R.left_out("3. a UI program against an SDK without UI's library", "import Yeet.Graphics.UI;\n"):
    tmp = tempfile.mkdtemp(prefix="yeet_sdk_ui_")
    try:
        sdk = os.path.join(tmp, "sdk")
        os.makedirs(os.path.join(sdk, "lib"))
        os.makedirs(os.path.join(sdk, "include", "yeet"))
        open(os.path.join(sdk, "lib", "libyeet_core.a"), "w").close()
        stock_sdk_libs(sdk, but={"Yeet.Graphics.UI"})     # every other module's library, as a real SDK has
        ui_h = yeetc._module_header("Yeet.Graphics.UI")
        ui_lib = yeetc._module_lib("Yeet.Graphics.UI")
        open(os.path.join(sdk, "include", "yeet", ui_h), "w").close()   # headers are always copied
        UI = {"Yeet.Graphics.UI"}
        OS_ = {"Yeet.Foundation.OS"}
        with quiet():
            no_lib = yeetc._sdk_for_program(sdk, UI)
            non_ui = yeetc._sdk_for_program(sdk, OS_)
        R.record("UI program + SDK with the UI header but no UI library (built without Blend2D) -> monolithic",
                 no_lib is None, repr(no_lib))
        R.record("a non-UI program links that same SDK", non_ui == sdk, repr(non_ui))
        open(os.path.join(sdk, "lib", ui_lib), "w").close()
        with quiet():
            with_lib = yeetc._sdk_for_program(sdk, UI)
        R.record("UI program + SDK with the UI library -> links the SDK", with_lib == sdk, repr(with_lib))
        R.record("no SDK stays no SDK", yeetc._sdk_for_program(None, UI) is None)

        # W3: a headless program links UI's headless variant, so that is what the SDK must hold.
        hl_h = yeetc._module_header("Yeet.Graphics.UI", "headless")
        hl_lib = yeetc._module_lib("Yeet.Graphics.UI", "headless")
        R.record("the manifest names the headless variant's own header and library",
                 hl_h == "yeet_graphics_ui_headless.h" and hl_lib == "libyeet_graphics_ui_headless.a", (hl_h, hl_lib))
        R.record("... and without a variant the module's own (the helpers' default is unchanged)",
                 (yeetc._module_header("Yeet.Graphics.UI"), yeetc._module_lib("Yeet.Graphics.UI")) == (ui_h, ui_lib))
        open(os.path.join(sdk, "include", "yeet", hl_h), "w").close()   # copied regardless, like every header
        with quiet() as err:
            hl_no = yeetc._sdk_for_program(sdk, UI, headless=True)
        R.record("headless + SDK with UI's windowed library but not the headless one -> monolithic, and says so",
                 hl_no is None and "headless UI" in err.getvalue(), f"got={hl_no!r}: {err.getvalue()[-200:]}")
        open(os.path.join(sdk, "lib", hl_lib), "w").close()
        with quiet():
            hl_yes = yeetc._sdk_for_program(sdk, UI, headless=True)
            hl_win = yeetc._sdk_for_program(sdk, UI)
            hl_os = yeetc._sdk_for_program(sdk, OS_, headless=True)
        R.record("headless + SDK with the headless library -> links the SDK", hl_yes == sdk, repr(hl_yes))
        R.record("the windowed program still only needs UI's own library", hl_win == sdk, repr(hl_win))
        R.record("a headless program that doesn't import UI has nothing to check", hl_os == sdk, repr(hl_os))
        os.remove(os.path.join(sdk, "lib", ui_lib))
        with quiet():
            hl_only = yeetc._sdk_for_program(sdk, UI, headless=True)
            win_gone = yeetc._sdk_for_program(sdk, UI)
        R.record("the check is per variant: an SDK with only the headless library serves a headless program...",
                 hl_only == sdk, repr(hl_only))
        R.record("... and not a windowed one", win_gone is None, repr(win_gone))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


# ── 4. _run_cmake's non-exiting mode ─────────────────────────────────────────
R.section("4. _run_cmake(strict=False) reports failure instead of exiting")

if shutil.which("cmake"):
    tmp = tempfile.mkdtemp(prefix="yeet_cmake_fail_")
    try:
        with open(os.path.join(tmp, "CMakeLists.txt"), "w") as f:
            f.write("cmake_minimum_required(VERSION 3.16)\nproject(broken CXX)\n"
                    "message(FATAL_ERROR \"deliberately broken\")\n")
        with quiet() as err:
            got = yeetp._run_cmake(tmp, label="broken", strict=False)
        R.record("a failing configure returns False and prints the cmake diagnostic",
                 got is False and "deliberately broken" in err.getvalue(), f"got={got!r}")
        with quiet():
            try:
                yeetp._run_cmake(tmp, label="broken", strict=True)
                exited = False
            except SystemExit as e:
                exited = (e.code == 1)
        R.record("strict=True (the install step) still exits 1", exited is True, f"exited={exited!r}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
else:
    R.fail("a failing configure returns False", "cmake not installed")  # a missing dependency fails (module selection design §6)
    R.fail("strict=True still exits 1", "cmake not installed")


# ── 5. the SDK path of a headless program: `yeet test`, --headless (W3) ──────
R.section("5. a headless program's SDK build selects UI's headless variant; `yeet test` routes to it (W3)")

UI_TEST = ("import Yeet.Graphics.UI: Window;\n\n"
           "class UiTests : YeetTest {\n"
           "    - (void) testWindow {\n"
           "        Window win = [Window headlessWidth:4 height:4];\n"
           "        [self assert:([win pixelAt:0 y:0] == 0) message:\"blank\"];\n"
           "    }\n}\n")
PLAIN_TEST = ("class PlainTests : YeetTest {\n"
              "    - (void) testOne {\n        [self assert:(1 == 1) message:\"one\"];\n    }\n}\n")
UI_APP = ("import Yeet.Graphics.UI: Label, Window;\n\n"
          "class App {\n    + (void) main {\n"
          "        Window win = [Window headlessWidth:4 height:4];\n"
          "        Label l = [Label initWithText:\"x\"];\n"
          "        [win addChild:l atX:0 y:0 width:4 height:4];\n"
          "    }\n}\n")

if not R.left_out("5. a headless program's SDK build (UI's headless variant)", UI_APP):
    tmp = tempfile.mkdtemp(prefix="yeet_w3_")
    try:
        # 5a. _compile_sdk on a headless program, with the cmake runs faked: what it
        # writes and what it says. (A real link is the gate's job: the Yeet-level
        # phase and test_sdk_app.py's headless app.)
        entry = os.path.join(tmp, "ui.yeet")
        with open(entry, "w") as f:
            f.write(UI_APP)
        with quiet():
            source, _, cg, cpp, imported = yeetc._parse_and_codegen(entry, headless=True)
        labels = []
        real_spinner = yeetc._run_with_spinner

        def fake_spinner(cmd, label):
            labels.append(label)

            class _R:
                returncode, stdout, stderr = 0, "", ""
            return _R(), 0.0

        app_dir = os.path.join(tmp, "app")
        os.makedirs(app_dir)
        yeetc._run_with_spinner = fake_spinner
        try:
            with quiet() as err:
                yeetc._compile_sdk(cg, os.path.join(tmp, "yeet_tests"), app_dir, "/SDK", cpp, source, entry,
                                   source_map={entry: source}, unit_label="test suite (3 tests)")
        finally:
            yeetc._run_with_spinner = real_spinner
        main_cpp = open(os.path.join(app_dir, "main.cpp")).read()
        cmake = open(os.path.join(app_dir, "CMakeLists.txt")).read()
        link = cmake.split("target_link_libraries(yeet_tests PRIVATE", 1)[1].split(")", 1)[0].split()
        R.record("main.cpp includes UI's headless header, not the windowed one",
                 '#include "yeet_graphics_ui_headless.h"' in main_cpp and '#include "yeet_graphics_ui.h"' not in main_cpp,
                 main_cpp[:300])
        R.record("the CMakeLists links the headless library, Blend2D and threads, and no XCB",
                 "yeet_graphics_ui_headless" in link and "yeet_graphics_ui" not in link
                 and "blend2d" in link and "xcb" not in link, link)
        R.record("... as the target named after the binary (the unit's name is only in the banners)",
                 "add_executable(yeet_tests main.cpp)" in cmake, cmake[:400])
        banner = err.getvalue()
        R.record("the banners name the unit, not the first file: 'Configuring test suite (3 tests)' ...",
                 any(l.strip().startswith("Configuring test suite (3 tests)") for l in labels)
                 and any(l.strip().startswith("Compiling test suite (3 tests)") for l in labels), labels)
        R.record("... and the result says [SDK] [headless], as the monolithic banner says [headless]",
                 "Compiled test suite (3 tests)" in banner and "[SDK]" in banner and "[headless]" in banner, banner)

        # 5b. `yeet test` itself: which compile it reaches, with both compiles faked.
        # A fake SDK (a core library, UI's header but no headless library) sends a
        # UI suite to the monolithic build and a plain suite to the SDK; the
        # headless library added, the UI suite links the SDK too.
        sdk = os.path.join(tmp, "sdk")
        os.makedirs(os.path.join(sdk, "lib"))
        os.makedirs(os.path.join(sdk, "include", "yeet"))
        open(os.path.join(sdk, "lib", "libyeet_core.a"), "w").close()
        stock_sdk_libs(sdk, but={"Yeet.Graphics.UI"})     # every other module's library, as a real SDK has
        open(os.path.join(sdk, "lib", yeetc._module_lib("Yeet.Graphics.UI")), "w").close()
        for h in (yeetc._module_header("Yeet.Graphics.UI"), yeetc._module_header("Yeet.Graphics.UI", "headless")):
            open(os.path.join(sdk, "include", "yeet", h), "w").close()

        def run_yeet_test(test_text, **environ):
            """(which compile, headless, unit label, had a source map) for `yeet test`
            in a fresh project holding one test file, with the compiles and the run
            of the binary faked."""
            root = os.path.join(tmp, "proj_%d" % len(os.listdir(tmp)))
            os.makedirs(os.path.join(root, "tests"))
            with open(os.path.join(root, "yeet.json"), "w") as f:
                f.write('{ "name": "proj", "namespace": "Proj", "version": "0.1.0" }')
            with open(os.path.join(root, "tests", "XTests.yeet"), "w") as f:
                f.write(test_text)
            seen = {}
            real = (yeetc._compile_sdk, yeetc._compile_monolithic, yeetc.subprocess.run)

            def fake_sdk(codegen, bin_path, app_dir, sdk_dir, cpp_source, source, input_file,
                         build_mode='debug', source_map=None, unit_label=None):
                seen.update(which="sdk", sdk=sdk_dir, headless=bool(codegen.headless),
                            label=unit_label, mapped=source_map is not None)

            def fake_mono(cpp_source, bin_path, imported_modules, source, input_file, headless=False,
                          build_mode='debug', source_map=None, unit_label=None, externals=None):
                seen.update(which="monolithic", sdk=None, headless=headless, label=unit_label,
                            mapped=source_map is not None)

            class _Run:
                returncode = 0

            def fake_run(*a, **k):
                # Only the run of the (never built) test binary is faked; codegen's
                # own subprocess calls (the native ownership analysis) go through.
                if a and isinstance(a[0], list) and a[0] and str(a[0][0]).endswith(os.sep + "yeet_tests"):
                    return _Run()
                return real[2](*a, **k)

            import types
            args = types.SimpleNamespace(coverage=False, tests=None, tests_dir=None, src=None, seed=None)
            cwd = os.getcwd()
            yeetc._compile_sdk, yeetc._compile_monolithic = fake_sdk, fake_mono
            yeetc.subprocess.run = fake_run
            try:
                os.chdir(root)
                with env(**environ), quiet():
                    try:
                        yeetc._run_tests(args)
                    except SystemExit as e:
                        seen["exit"] = e.code
            finally:
                os.chdir(cwd)
                yeetc._compile_sdk, yeetc._compile_monolithic, yeetc.subprocess.run = real
            return seen

        got = run_yeet_test(UI_TEST, YEET_SDK_OVERRIDE=sdk, YEET_NO_SDK=None)
        R.record("a UI suite + an SDK without the headless library: the monolithic build, headless",
                 got.get("which") == "monolithic" and got.get("headless") is True and got.get("exit") == 0, got)
        R.record("... with the suite's banner label and the per-file source map, as before",
                 got.get("label") == "test suite (1 tests)" and got.get("mapped") is True, got)
        got = run_yeet_test(PLAIN_TEST, YEET_SDK_OVERRIDE=sdk, YEET_NO_SDK=None)
        R.record("a suite without UI + that SDK: the SDK build, not headless",
                 got.get("which") == "sdk" and got.get("sdk") == sdk and got.get("headless") is False, got)
        open(os.path.join(sdk, "lib", yeetc._module_lib("Yeet.Graphics.UI", "headless")), "w").close()
        got = run_yeet_test(UI_TEST, YEET_SDK_OVERRIDE=sdk, YEET_NO_SDK=None)
        R.record("a UI suite + an SDK with the headless library: the SDK build, headless (the gate's case)",
                 got.get("which") == "sdk" and got.get("sdk") == sdk and got.get("headless") is True, got)
        R.record("... with the suite's banner label and the source map too",
                 got.get("label") == "test suite (1 tests)" and got.get("mapped") is True, got)
        got = run_yeet_test(UI_TEST, YEET_SDK_OVERRIDE=None, YEET_NO_SDK="1")
        R.record("YEET_NO_SDK=1 (the gate without a scratch SDK): the monolithic build, headless",
                 got.get("which") == "monolithic" and got.get("headless") is True, got)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


# ── 6. the fingerprint covers every platform module ──────────────────────────
R.section("6. the platform fingerprint covers every platform module, which the SDK builds too (W2 gap)")

import platform_dirs
dirs = yeetp._platform_source_dirs()
R.record("transpiler and every PRESENT platform module directory are the fingerprinted directories (design v0.1 §4.1; excluded ones too, so toggling an exclusion cannot bump version.txt)",
         [os.path.basename(d) for d in dirs] == [os.path.basename(r) for r in platform_dirs.present_roots()] + ["transpiler"],
         dirs)
R.record("... Serial's among them (platform/modules/Yeet.Hardware.Serial, P2), the directory _build_sdk_libraries copies into the SDK",
         any(os.path.normpath(d) == os.path.normpath(os.path.join(_PLATFORM, "modules", "Yeet.Hardware.Serial")) for d in dirs),
         dirs)

tmp = tempfile.mkdtemp(prefix="yeet_fp_")
try:
    fake = []
    for name in ("stdlib", "transpiler", "extern"):
        d = os.path.join(tmp, name)
        os.makedirs(d)
        with open(os.path.join(d, "a.txt"), "w") as f:
            f.write(name)
        fake.append(d)
    real_dirs = yeetp._platform_source_dirs
    yeetp._platform_source_dirs = lambda: list(fake)
    try:
        before = yeetp._platform_sources_hash()
        with open(os.path.join(fake[2], "yeet_hardware_serial.cpp"), "w") as f:
            f.write("// an edit to a built-in native module\n")
        after = yeetp._platform_sources_hash()
        os.makedirs(os.path.join(fake[2], "tests"))
        with open(os.path.join(fake[2], "tests", "serial_test.yeet"), "w") as f:
            f.write("// a test, not a platform change\n")
        after_test = yeetp._platform_sources_hash()
        os.remove(os.path.join(fake[2], "a.txt"))
        shutil.rmtree(fake[2])
        gone = yeetp._platform_sources_hash()
    finally:
        yeetp._platform_source_dirs = real_dirs
    R.record("an edit under extern changes the fingerprint (so the scratch SDK is rebuilt and the version bumped)",
             before != after, (before, after))
    R.record("extern's tests/ doesn't count, like stdlib's", after_test == after, (after, after_test))
    R.record("a missing extern directory contributes nothing (no error)", isinstance(gone, str) and len(gone) == 32, gone)
finally:
    shutil.rmtree(tmp, ignore_errors=True)


# ── 7. YEET_JOBS reaches every parallel step (W5 residual) ───────────────────
R.section("7. _gate_jobs: one reading of YEET_JOBS, and the contract gate gets it as --jobs")

with env(YEET_JOBS=None):
    unset = yeetp._gate_jobs()
with env(YEET_JOBS="3"):
    three = yeetp._gate_jobs()
with env(YEET_JOBS="1"):
    one = yeetp._gate_jobs()
with env(YEET_JOBS="0"):
    zero = yeetp._gate_jobs()
with env(YEET_JOBS="lots"):
    junk = yeetp._gate_jobs()
R.record("unset -> the CPU count", unset == (os.cpu_count() or 4), unset)
R.record("YEET_JOBS=3 -> 3; YEET_JOBS=1 -> 1 (the whole gate serial)", (three, one) == (3, 1), (three, one))
R.record("0 or junk -> the CPU count, not an error", zero == unset and junk == unset, (zero, junk))

calls = []
real_run = yeetc.subprocess.run


def fake_run(cmd, *a, **k):
    calls.append(list(cmd))

    class _R:
        returncode = 0
    return _R()


yeetc.subprocess.run = fake_run
try:
    with env(YEET_JOBS="3", YEET_SDK_OVERRIDE="/scratch", YEET_NO_SDK="1"), quiet():
        ok = yeetp._run_contract_gate("/some/sdk")
finally:
    yeetc.subprocess.run = real_run
cmd = calls[0] if calls else []
R.record("_run_contract_gate runs contract_report.py --strict --sdk <dir> --jobs <YEET_JOBS>",
         ok is True and cmd[1:2] == [yeetc._CONTRACT_REPORT] and "--strict" in cmd
         and cmd[cmd.index("--sdk") + 1] == "/some/sdk" and cmd[cmd.index("--jobs") + 1] == "3", cmd)

# ── 8. a platform module's C++ tests: the generated CMakeLists (design v0.1 §4.5) ──
R.section("8. a platform module's tests/cpp: link set and generated CMakeLists (design v0.1 §4.5 P3, §4.1 P5)")

idx = yeetp._hosted_manifest_index()
R.record("the index holds every hosted library, Core's and the modules' (Audio, OTLP, Serial among them)",
         {"yeet_core", "yeet_media_audio", "yeet_net_otlp", "yeet_hardware_serial"} <= set(idx), sorted(idx)[:6])
libs, sys_libs = yeetp._link_set("yeet_media_audio", idx)
R.record("Audio's link set: its library first, Core's after it, asound from its sys_libs",
         libs == ["yeet_media_audio", "yeet_core"] and sys_libs == ["asound"], (libs, sys_libs))
fake = {"a": {"deps": ["b", "c"], "sys_libs": ["x"], "dir": "/a", "sources": [], "inline": False, "variants": {}},
        "b": {"deps": ["c"], "sys_libs": [], "dir": "/b", "sources": [], "inline": False, "variants": {}},
        "c": {"deps": [], "sys_libs": ["y"], "dir": "/c", "sources": [], "inline": False, "variants": {}}}
R.record("link order is dependents before dependencies (a, b, c for a→b→c, a→c); sys_libs of the closure",
         yeetp._link_set("a", fake) == (["a", "b", "c"], ["x", "y"]), yeetp._link_set("a", fake))
mods = {label: (root, files) for label, root, files in yeetp._module_cpp_tests()}
R.record("Audio's and Serial's tests/cpp are found", {"Yeet.Media.Audio", "Yeet.Hardware.Serial"} <= set(mods), sorted(mods))
audio_root, audio_files = mods["Yeet.Media.Audio"]
text = yeetp._emit_module_tests_cmake(audio_root, audio_files, "/SDK", idx)
R.record("against an SDK: the test links the SDK's archives by file, module first, then asound",
         "add_executable(test_audio " in text
         and "/SDK/lib/libyeet_media_audio.a /SDK/lib/libyeet_core.a asound" in text
         and "include_directories(/SDK/include/yeet)" in text, text)
R.record("... a standalone harness (its own main) doesn't link Catch2", "Catch2" not in text, text)

# hosted-on-hosted (design v0.1 §4.1, P5): OTLP's dependency HTTP is itself a
# platform module — the link gap this step closed. Its link set must contain
# HTTP, and its C++ test must link it in both modes. (Render -> Bitmap was the
# example until Render left the tree,.)
rlibs, rsys = yeetp._link_set("yeet_net_otlp", idx)
R.record("a hosted module's hosted dependency is in its link set, dependents first (OTLP -> HTTP)",
         {"yeet_net_otlp", "yeet_net_http", "yeet_core"} <= set(rlibs)
         and rlibs.index("yeet_net_otlp") < rlibs.index("yeet_net_http"),
         (rlibs, rsys))
R.record("OTLP's C++ tests are found", "Yeet.Net.OTLP" in mods, sorted(mods))
if "Yeet.Net.OTLP" in mods:
    rroot, rfiles = mods["Yeet.Net.OTLP"]
    rtext = yeetp._emit_module_tests_cmake(rroot, rfiles, "/SDK", idx)
    R.record("against an SDK: OTLP's C++ test links the hosted HTTP archive",
             "/SDK/lib/libyeet_net_http.a" in rtext, rtext[:400])
    rtext_ns = yeetp._emit_module_tests_cmake(rroot, rfiles, None, idx)
    R.record("without an SDK: the hosted dependency's sources compile into the test (HTTP)",
             "yeet_net_http.cpp" in rtext_ns, rtext_ns[:400])
# include-driven seeding (§3.4): a C++ test links the modules it INCLUDES, beyond
# its own manifest deps — FFI's manifest depends only on Core, but test_ffi.cpp
# uses Sockets, so the test links Sockets.
if "Yeet.System.FFI" in mods:
    froot, ffiles = mods["Yeet.System.FFI"]
    ftext = yeetp._emit_module_tests_cmake(froot, ffiles, "/SDK", idx)
    R.record("a C++ test links a module it includes but doesn't declare (FFI's test uses Sockets)",
             "/SDK/lib/libyeet_net_sockets.a" in ftext, ftext[:500])

text2 = yeetp._emit_module_tests_cmake(audio_root, audio_files, None, idx)
R.record("without an SDK: the module's and Core's sources are compiled in",
         "yeet_media_audio.cpp" in text2 and "yeet_core.cpp" in text2 and "/lib/lib" not in text2, text2)
# The TSan lane (§4.5): the code under test must be INSTRUMENTED, so even against an SDK
# the closure's sources are compiled into the test TU, never linked from the (uninstrumented)
# archives — TSan cannot see synchronization in uninstrumented code and reports a spurious
# race on every acquire/release handoff that straddles the archive boundary (ControlBus's
# Broker stress exposed this: 8–10 false "data race in operator delete" per run when linked
# prebuilt, clean when compiled in). Headers still come from the SDK's include dir.
text_t = yeetp._emit_module_tests_cmake(audio_root, audio_files, "/SDK", idx, sanitize="thread")
R.record("TSan lane against an SDK: the module's and Core's sources are compiled in, no archive is linked",
         "yeet_media_audio.cpp" in text_t and "yeet_core.cpp" in text_t and "/SDK/lib/lib" not in text_t
         and "include_directories(/SDK/include/yeet)" in text_t, text_t)
R.record("TSan lane: every target is compiled and linked with -fsanitize=thread, and run under setarch -R when present",
         "add_compile_options(-fsanitize=thread -g -O1)" in text_t and "add_link_options(-fsanitize=thread)" in text_t
         and "${YEET_TSAN_RUN} $<TARGET_FILE:test_audio>" in text_t, text_t)
R.record("the plain C++ lane against an SDK is unchanged by the TSan rule (still links the archives)",
         "/SDK/lib/libyeet_media_audio.a" in text and "yeet_media_audio.cpp" not in text, text)
tmpc = tempfile.mkdtemp(prefix="yeet_cpp_")
try:
    with open(os.path.join(tmpc, "test_x.cpp"), "w") as f:
        f.write('#include <catch2/catch_test_macros.hpp>\nTEST_CASE("x") { REQUIRE(1 == 1); }\n')
    text3 = yeetp._emit_module_tests_cmake(audio_root, [os.path.join(tmpc, "test_x.cpp")], "/SDK", idx)
    R.record("a file with TEST_CASEs links Catch2::Catch2WithMain and finds Catch2",
             "find_package(Catch2 3 REQUIRED)" in text3 and "Catch2::Catch2WithMain" in text3, text3)
finally:
    shutil.rmtree(tmpc, ignore_errors=True)

# ── 9. a module's `requires`: the probe, the wrap and the failure (design v0.1 §3.4, P4; §6) ──
R.section("9. _module_requires: dbus-session by a bus address, by dbus-run-session, or a failure (§3.4; selection §6)")
tmpr = tempfile.mkdtemp(prefix="gate_requires_")
try:
    def module(name, project):
        root = os.path.join(tmpr, name)
        os.makedirs(os.path.join(root, "tests"), exist_ok=True)
        with open(os.path.join(root, "yeet.json"), "w") as f:
            f.write(project)
        with open(os.path.join(root, "tests", "SomeTests.yeet"), "w") as f:
            f.write("class SomeTests : YeetTest {\n}\n")
        return root

    dbus = module("Yeet.System.Fake", '{"name": "fake", "namespace": "Yeet.System.Fake", "version": "0.1.0", '
                                      '"requires": ["dbus-session"]}')
    plain = module("Yeet.Media.Plain", '{"name": "plain", "namespace": "Yeet.Media.Plain", "version": "0.1.0"}')
    typo = module("Yeet.System.Typo", '{"name": "typo", "namespace": "Yeet.System.Typo", "version": "0.1.0", '
                                      '"requires": ["dbus-sesion"]}')
    R.record("no `requires`: nothing unmet, no prefix", yeetp._module_requires(plain) == ([], [], []),
             yeetp._module_requires(dbus))
    with env(DBUS_SESSION_BUS_ADDRESS="unix:path=/tmp/some-bus"):
        got = yeetp._module_requires(dbus)
    R.record("dbus-session with a bus address in the environment: met, nothing to wrap", got == ([], [], []), got)
    import shutil as _shutil
    _real = _shutil.which
    try:
        _shutil.which = lambda name: "/usr/bin/dbus-run-session" if name == "dbus-run-session" else None
        with env(DBUS_SESSION_BUS_ADDRESS=None):
            got = yeetp._module_requires(dbus)
        R.record("... no address but dbus-run-session on PATH: met by wrapping the run, and said",
                 got == ([], ["/usr/bin/dbus-run-session", "--"], ["dbus-session: under dbus-run-session"]), got)
        _shutil.which = lambda name: None
        with env(DBUS_SESSION_BUS_ADDRESS=None):
            got = yeetp._module_requires(dbus)
        R.record("... neither: unmet", got == (["dbus-session"], [], []), got)
        R.record("an unknown entry is unmet (so a typo fails, as an unmet entry does)",
                 yeetp._module_requires(typo) == (["dbus-sesion (unknown requirement)"], [], []),
                 yeetp._module_requires(typo))
        with env(DBUS_SESSION_BUS_ADDRESS=None):
            R.record("_module_requires_unmet is the first part", yeetp._module_requires_unmet(dbus) == ["dbus-session"],
                     None)
        # the Yeet-level runner: the failure line, and the wrapped command
        runs = []

        def fake_test_run(cmd, *a, **k):
            runs.append((list(cmd), k.get("cwd")))

            class _R:
                returncode = 0
                stdout = "ok\n"
            return _R()

        real_projects, real_run2 = yeetp._module_test_projects, yeetp.subprocess.run
        yeetp._module_test_projects = lambda: [("Yeet.Media.Plain", plain), ("Yeet.System.Fake", dbus)]
        yeetp.subprocess.run = fake_test_run
        try:
            with env(DBUS_SESSION_BUS_ADDRESS=None, YEET_JOBS="1"), quiet() as err:
                ok = yeetp._run_yeet_tests()
            text = err.getvalue()
            R.record("without a bus the phase FAILS, naming the module and what it needs; the others still run",
                     ok is False and "Yeet.System.Fake: needs dbus-session" in text and "skipped" not in text
                     and [c for c, _ in runs] == [[sys.executable, yeetp._YEETC, "test"]], text)
            runs.clear()
            _shutil.which = lambda name: "/usr/bin/dbus-run-session" if name == "dbus-run-session" else None
            with env(DBUS_SESSION_BUS_ADDRESS=None, YEET_JOBS="1"), quiet() as err:
                ok = yeetp._run_yeet_tests()
            text = err.getvalue()
            R.record("with dbus-run-session its `yeet test` runs under it, and the gate says so",
                     ok is True and "Yeet.System.Fake: dbus-session: under dbus-run-session" in text
                     and [c for c, _ in runs][1] == ["/usr/bin/dbus-run-session", "--", sys.executable, yeetp._YEETC, "test"]
                     and "skipped" not in text, (text, runs))
        finally:
            yeetp._module_test_projects, yeetp.subprocess.run = real_projects, real_run2
    finally:
        _shutil.which = _real
finally:
    shutil.rmtree(tmpr, ignore_errors=True)

sys.exit(R.finish())
