#!/usr/bin/env python3
"""
test_module_data.py — the toolchain takes module facts from the manifests
(imports design L2, L14, L11; step 3-2).

  * the generated program includes Core's header and the header of each module
    it imports, in dependency order; a module's own header brings in what it
    needs (UI: Theme, Timer, xcb, blend2d), so Theme is included only by the
    programs that link it (L14);
  * UI's headers and its headless variant come from the UI manifest, and the
    monolithic build compiles none of UI's sources (`inline`); a variant's
    preamble, which UI's headless variant had until step 3-8b, is emitted
    ahead of the headers;
  * the SDK build's main.cpp includes the same headers and its CMakeLists links
    each imported module and its dependencies — every module, not the 23 a
    hardcoded table used to list (Bitmap's header and library were missing);
  * codegen and the driver name modules by path, never by key: the OS argument
    capture, the EventLoop drain (now also for WebSocket, and for UI and any other
    module that reaches EventLoop transitively through its manifest deps),
    the UI/HTTP/SQLite link flags, Testing, and the Data/Reflect additions;
  * a protocol a program declares is emitted whatever its name (the name-based
    skips left over from the inline-UI codegen are gone), and the dead codegen
    is gone;
  * the SDK's own CMakeLists builds each module's library, and each variant's,
    from its manifest's `cpp` block, the libraries that link Blend2D inside its
    availability check (UI and its headless backend; step 3-5b).

Pure Python: yeetc's driver functions in-process, the g++ call intercepted.
"""
import contextlib
import io
import os
import re
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
os.environ["YEET_NO_SDK"] = "1"
from _report import Reporter
from transpiler import yeetc, platform_dirs

R = Reporter("Module data       (3-2, 3-5b: headers, variants, link sets, the SDK CMakeLists from manifests)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def build(src, headless=False, files=None):
    """Transpile `src` as main.yeet of a fresh project through the driver; returns
    (cpp, codegen, imported modules, monolithic g++ command)."""
    root = tempfile.mkdtemp(prefix="moddata_")
    try:
        all_files = dict({"yeet.json": '{ "name": "t", "namespace": "Test.ModData" }\n', "main.yeet": src},
                         **(files or {}))
        for rel, text in all_files.items():
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w") as f:
                f.write(text)
        entry = os.path.join(root, "main.yeet")
        with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            source, _, cg, cpp, imported = yeetc._parse_and_codegen(entry, headless=headless)
        cmd = {}
        real = yeetc._run_with_spinner

        def fake(c, label, **kw):
            cmd["cmd"] = c

            class _R:
                returncode, stdout, stderr = 0, "", ""
            return _R(), 0.0
        yeetc._run_with_spinner = fake
        err = io.StringIO()
        try:
            with contextlib.redirect_stderr(err):
                yeetc._compile_monolithic(cpp, os.path.join(root, "bin"), imported, source, entry,
                                          headless=headless, externals=cg._external_modules)
        except SystemExit:
            # the build refused before the compiler, e.g. a selected module's
            # dependency is missing (UI without Blend2D): say so rather than end the suite with
            # "no per-test totals" and the reason swallowed
            R.fail("the build stopped before the compiler", err.getvalue().strip() or "(no message)")
            sys.exit(R.finish())
        finally:
            yeetc._run_with_spinner = real
        return cpp, cg, imported, cmd.get("cmd") or []
    finally:
        shutil.rmtree(root, ignore_errors=True)


def preamble(text):
    """A generated file's includes: everything before Payload's data, which
    follows them in every generated file (imports step 3-6a)."""
    return re.split(r"^// ── Payload's data", text, maxsplit=1, flags=re.M)[0]


def includes(text):
    """The stdlib headers a generated file includes, in order."""
    return [h for h in re.findall(r'#include "([^"]+)"', preamble(text)) if h.startswith("yeet_")]


def sources(cmd):
    return sorted(os.path.basename(c) for c in cmd if c.endswith(".cpp") and not c.endswith("_src.cpp"))


def app_cmake(cg):
    """The app CMakeLists an SDK build of the program would use."""
    d = tempfile.mkdtemp(prefix="moddata_sdk_")
    try:
        cg.emit_app_cmake(os.path.join(d, "app"), "/SDK")
        return open(os.path.join(d, "app", "CMakeLists.txt")).read()
    finally:
        shutil.rmtree(d, ignore_errors=True)


def app_cmake_libs(cg):
    return re.search(r"target_link_libraries\([^\n]*\n(.*?)\)", app_cmake(cg), re.S).group(1).split()


MAIN = "class App {{\n    + (void) main {{\n{body}    }}\n}}\n"
OUT = "        ConsoleStream out = [Console stdout];\n"

# ── headers ───────────────────────────────────────────────────────────────────
R.section("the generated program includes Core's header and its modules' headers")
cpp, cg, _, cmd = build(MAIN.format(body=OUT + '        [out writeLine:"hi"];\n'))
eq("no imports: Core's header only (Theme isn't included, L14)", includes(cpp), ["yeet_core.h"])
eq("... and only Core's sources are compiled", sources(cmd), ["yeet_core.cpp"])
eq("... and the SDK build links only Core", app_cmake_libs(cg), ["yeet_core"])

cpp, cg, _, cmd = build("import Yeet.Foundation.OS: File;\nimport Yeet.Foundation.Data: JSON;\n"
                        "import Yeet.Net.Sockets: Socket;\nimport Yeet.Foundation.EventLoop: EventLoop;\n\n"
                        + MAIN.format(
                            body=OUT + '        Socket k = [Socket connect:"localhost" port:1];\n'
                                       '        [[EventLoop shared] runUntilEmpty];\n'
                                       '        String s = [JSON stringify:[JSON parse:"1"]];\n'
                                       '        Bool e = [File exists:"/"];\n'))
eq("each imported module's header, every module after the ones it depends on (EventLoop before Sockets)",
   includes(cpp), ["yeet_core.h", "yeet_foundation_data.h", "yeet_foundation_eventloop.h", "yeet_foundation_os.h",
                   "yeet_net_sockets.h"])
eq("the SDK main.cpp includes the same headers", includes(cg.generate_app_main()), includes(cpp))

R.section("UI: its manifest names its headers and its headless variant")
UI = ("import Yeet.Graphics.UI: Label, Window;\n\n" + MAIN.format(
    body='        Window w = [Window initWithTitle:"t" width:10 height:10];\n'
         '        Label l = [Label initWithText:"x"];\n'))
# UI excluded: these programs are not part of this platform build (module selection design §3.8)
if not R.left_out("UI headers, headless variant and its SDK build", UI):
    cpp, cg, imported, cmd = build(UI)
    eq("UI's own header (includes Theme, Timer, xcb and blend2d), plus EventLoop's for the drain",
       includes(cpp), ["yeet_core.h", "yeet_graphics_ui.h", "yeet_foundation_eventloop.h"])
    R.record("no system includes are hoisted into the program", "#include <xcb/xcb.h>" not in cpp and
             "blend2d" not in preamble(cpp), cpp[:600])
    R.record("UI's sources aren't compiled (its manifest says `inline`); its dependencies' are",
             "yeet_graphics_ui.cpp" not in sources(cmd) and "yeet_graphics_theme.cpp" in sources(cmd)
             and "yeet_foundation_timer.cpp" in sources(cmd), sources(cmd))
    R.record("the windowed build links XCB and Blend2D", "-lxcb" in cmd and "-lblend2d" in cmd, cmd)
    libs = app_cmake_libs(cg)
    R.record("the SDK build links UI's library and, through its dependencies, Theme's and Timer's",
             "yeet_graphics_ui" in libs and "yeet_graphics_theme" in libs and "yeet_foundation_timer" in libs, libs)
    eq("the SDK main.cpp includes the windowed header (plus EventLoop's for the drain)", includes(cg.generate_app_main()),
       ["yeet_core.h", "yeet_graphics_ui.h", "yeet_foundation_eventloop.h"])

    cpp, cg, imported, cmd = build(UI, headless=True)
    eq("headless: the variant's header (plus EventLoop's for the drain)", includes(cpp), ["yeet_core.h", "yeet_graphics_ui_headless.h", "yeet_foundation_eventloop.h"])
    R.record("... and no preamble: Bitmap encodes its PNGs (3-8b; stb_image_write's implementation was one)",
             "stb_image_write" not in cpp and "STB_IMAGE_WRITE" not in cpp and cg._program_preamble() == [],
             cpp.split('#include "yeet_core.h"')[0])
    R.record("... Bitmap's sources, which encode them, are compiled", "yeet_graphics_bitmap.cpp" in sources(cmd),
             sources(cmd))
    R.record("... and no XCB", "-lxcb" not in cmd, cmd)
    _headless = cg._bandolier.modules["Yeet.Graphics.UI"]["cpp"]["variants"]["headless"]
    _headless["preamble"] = ["#define YEET_GRAPHICS_UI_PROBE 1"]
    try:
        eq("a variant's preamble, when it has one, is what the program puts ahead of its headers",
           cg._program_preamble(), ["#define YEET_GRAPHICS_UI_PROBE 1"])
    finally:
        del _headless["preamble"]

    # ── the SDK build of a headless program (COMPILE_REUSE W3) ────────────────────
    R.section("headless against the SDK: the variant's header and library, not UI's (W3)")
    eq("the SDK main.cpp includes the headless header, like the monolithic program (plus EventLoop's for the drain)",
       includes(cg.generate_app_main()), ["yeet_core.h", "yeet_graphics_ui_headless.h", "yeet_foundation_eventloop.h"])
    libs = app_cmake_libs(cg)
    R.record("the app CMakeLists links UI's headless library in UI's place (the SDK builds both)",
             "yeet_graphics_ui_headless" in libs and "yeet_graphics_ui" not in libs, libs)
    R.record("... ahead of UI's dependencies (Theme, Timer, Bitmap), which the variant shares",
             all(x in libs for x in ("yeet_graphics_theme", "yeet_foundation_timer", "yeet_graphics_bitmap"))
             and libs.index("yeet_graphics_ui_headless") < min(libs.index("yeet_graphics_theme"),
                                                               libs.index("yeet_foundation_timer"),
                                                               libs.index("yeet_graphics_bitmap")), libs)
    R.record("... with the variant's system libraries: Blend2D and threads, and no XCB",
             "blend2d" in libs and "Threads::Threads" in libs and "xcb" not in libs, libs)
    _text = app_cmake(cg)
    R.record("... and Blend2D's include directory, which the headless header needs as the windowed one does",
             "find_path(BLEND2D_INCLUDE_DIR" in _text and "include_directories(${BLEND2D_INCLUDE_DIR})" in _text,
             _text[:1200])
    eq("a module without a variant in use links as before: the windowed program's libraries hold UI's own",
       [x for x in app_cmake_libs(build(UI)[1]) if x.startswith("yeet_graphics_ui")], ["yeet_graphics_ui"])

# ── the SDK build no longer misses modules ────────────────────────────────────
R.section("the SDK build finds every module (Bitmap was missing)")
cpp, cg, _, cmd = build("import Yeet.Graphics.Bitmap: Bitmap;\n\n" + MAIN.format(
    body="        Bitmap b = [Bitmap blankWidth:2 height:3];\n"))
R.record("main.cpp includes Bitmap's header", "yeet_graphics_bitmap.h" in includes(cg.generate_app_main()),
         cg.generate_app_main()[:400])
eq("the CMakeLists links Bitmap and what it depends on, and not Theme",
   sorted(app_cmake_libs(cg)), ["yeet_core", "yeet_graphics_bitmap"])

# ── the SDK's CMakeLists, from the manifests (3-5b) ───────────────────────────
R.section("the SDK's CMakeLists builds each library its manifests name (3-5b)")
import json as _json
_cg = yeetc.CppCodeGen()
_d = tempfile.mkdtemp(prefix="moddata_sdk_")
try:
    _cg.emit_platform_cmake(_d)
    sdk_cmake = open(os.path.join(_d, "CMakeLists.txt")).read()
finally:
    shutil.rmtree(_d, ignore_errors=True)
_libs = re.findall(r"add_library\((\S+) STATIC ([^)]*)\)", sdk_cmake)
import glob as _glob
_want = {}
# the SDK builds the SELECTED modules (module selection design §1)
for _mp in sorted(_p for _r in platform_dirs.module_roots(_PLATFORM)
                  for _p in _glob.glob(os.path.join(_r, "extern", "manifests", "*.manifest.json"))):
    _cpp = _json.load(open(_mp))["cpp"]
    for _part in [_cpp] + list((_cpp.get("variants") or {}).values()):
        if _part.get("lib") and _part.get("sources"):
            _want[_part["lib"]] = " ".join("src/" + x for x in _part["sources"])
eq("one library per manifest and per variant, built from the sources the manifest names",
   {lib: srcs for lib, srcs in _libs if lib in _want}, _want)
R.record("no stdlib file or library has its old yeet_stdlib_ name", "yeet_stdlib" not in sdk_cmake
         and "yeet_ui " not in sdk_cmake and "(yeet_ui_headless" not in sdk_cmake, sdk_cmake[:300])
if not R.left_out("UI's libraries in the SDK CMakeLists", UI):
    _ui = sdk_cmake[sdk_cmake.index("# yeet_graphics_ui ("):(sdk_cmake.find("\n# yeet_", sdk_cmake.index("# yeet_graphics_ui_headless (")) % (len(sdk_cmake) + 1))]
    R.record("UI's library and its headless variant's are built only when Blend2D is found",
             _ui.count("if(BLEND2D_LIB AND BLEND2D_INCLUDE_DIR)") == 2
             and "add_library(yeet_graphics_ui STATIC src/yeet_graphics_ui.cpp)" in _ui
             and "add_library(yeet_graphics_ui_headless STATIC src/yeet_graphics_ui_headless.cpp)" in _ui, _ui)
    _headless = _ui[_ui.index("# yeet_graphics_ui_headless ("):]
    R.record("... the headless variant links its own system libraries (no XCB)",
             "${BLEND2D_LIB}" in _headless and "${XCB_LIB}" not in _headless, _headless)
    _install = sdk_cmake[sdk_cmake.index("install(TARGETS\n"):]
    R.record("the libraries outside a check are installed together; UI's inside their check",
             "yeet_foundation_os" in _install and "yeet_graphics_ui" not in _install
             and sdk_cmake.count("install(TARGETS yeet_graphics_ui") == 2, _install)
R.record("the system libraries are found before any library uses them",
         sdk_cmake.index("find_library(XCB_LIB xcb)") < sdk_cmake.index("add_library("), sdk_cmake[:1500])

# ── paths, not keys ───────────────────────────────────────────────────────────
R.section("codegen and the driver name modules by path")
cpp, _, _, _ = build("import Yeet.Foundation.OS: OS;\n\n" + MAIN.format(body="        Array s = [OS argsString];\n"))   # argsString is an Array (the assign-type check caught the old `String s`)
R.record("a program importing OS hands it argv", "OS::_yeet_os_args.push_back" in cpp)
cpp, _, _, _ = build(MAIN.format(body=OUT + '        [out writeLine:"x"];\n'))
R.record("... one that doesn't, doesn't", "_yeet_os_args" not in cpp)
cpp, _, _, _ = build("import Yeet.Net.WebSocket: WebSocket;\n\n" + MAIN.format(
    body="        WebSocket? w = null;\n"))
R.record("a WebSocket program drains the EventLoop after main (it depends on EventLoop; the old "
         "key table left it out)", "EventLoop::shared().runUntilEmpty();" in cpp)
if not R.left_out("a UI program drains the EventLoop", UI):
    cpp, _, _, _ = build(UI)
    R.record("a UI program now drains the EventLoop too — UI reaches it transitively "
             "(UI -> Timer -> EventLoop), so the drain is emitted (L0.5: without it a "
             "UI program's BackgroundTimers and sockets never fire)",
             "EventLoop::shared().runUntilEmpty();" in cpp)
cpp, _, imported, cmd = build("import Yeet.Database.SQLite: DB;\n\n" + MAIN.format(
    body='        DB d = [DB open:":memory:"];\n'))
R.record("SQLite links -lsqlite3", "-lsqlite3" in cmd, cmd)

src_dir = _TRANSPILER
leftovers = []
for f in sorted(os.listdir(src_dir)):
    if f.endswith(".py") and (f.startswith("codegen") or f == "yeetc.py"):
        text = open(os.path.join(src_dir, f)).read()
        leftovers += [f"{f}: {m}" for m in re.findall(r"""['"][A-Za-z0-9]+['"]\s+(?:not\s+)?in\s+(?:self\.)?imported_modules""", text)]
        leftovers += [f"{f}: {m}" for m in re.findall(r"""imported_modules\s*\.\s*add\(\s*['"][A-Za-z0-9]+['"]""", text)]
eq("no codegen file or the driver tests a module key literally", leftovers, [])

# ── declared protocols ────────────────────────────────────────────────────────
R.section("a protocol a program declares is emitted, whatever its name")
cpp, _, _, _ = build(MAIN.format(body="") + "\nprotocol Button {\n    - (Int) press\n}\n\n"
                     "class Bell <Button> {\n    - (Int) press { return 1; }\n}\n")
R.record("`protocol Button` (no UI import) is emitted", "class Button {" in cpp, cpp[-1500:])

# ── dead codegen ──────────────────────────────────────────────────────────────
R.section("the dead codegen is gone (L11)")
eq("the inline-UI codegen files",
   [f for f in ("codegen_ui_widgets.py", "codegen_ui_xcb.py", "codegen_ui_headless.py", "codegen_widgets.py")
    if os.path.exists(os.path.join(_TRANSPILER, f))], [])
codegen_src = open(os.path.join(_TRANSPILER, "codegen.py")).read()
eq("codegen.py's fallback copies",
   [n for n in ("_map_type_original", "_is_ref_type_original", "_emit_module_build_original", "except ImportError")
    if n in codegen_src], [])

sys.exit(R.finish())
