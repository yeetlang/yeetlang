#!/usr/bin/env python3
"""
test_import_check.py — the module registry and import validation (step 1b-2).

  registry.py      built from the manifests present (no central list, §12 Q11):
                   modules keyed by their paths (step 3-5), name owners, the
                   prelude, Yeet.Testing, extern modules, dependency order, the
                   old bare names (for the removed forms' errors). A platform
                   tree missing a manifest simply lacks that module.
  import_check.py  unknown modules and names are errors with the fix in the
                   hint; the package-level form expands per owning module.
  yeetc.py         `check` reports every import problem with file:line, in
                   the src/ files too, and exits 1.
  codegen.py       module order and static-link order come from build.dependencies.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
sys.path.insert(0, _PLATFORM)
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler import platform_dirs  # noqa: E402
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.registry import Registry
from transpiler.import_check import check
from transpiler.codegen import CppCodeGen

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Import check          (1b-2: registry from manifests, validation, link order)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)
MANIFESTS = {json.load(open(p))["path"]
             for r in platform_dirs.present_roots(_PLATFORM)            # the tree's source (§3.10)
             for p in glob.glob(os.path.join(r, "extern", "manifests", "*.json"))}
# Every native module the platform HOSTS: each platform module's under
# platform/modules/. Since P6 that is every module, Core and Foundation
# included — there is no stdlib/ — so codegen's MODULE_KEYS / _MODULE_META is
# this whole set (platform modules design v0.1 §4.1).
HOSTED = {k for k, m in REG.by_path.items() if m.origin in ("stdlib", "extern", "modules")}

# ── registry ─────────────────────────────────────────────────────────────────
R.section("registry built from the manifests present")

eq("one module per platform-module manifest (keyed by its path; step 3-5)",
   {k for k, m in REG.by_path.items() if m.origin == "modules"}, MANIFESTS)
eq("Yeet.Graphics.UI resolves, and its key is its path", REG.module_for("Yeet.Graphics.UI").key, "Yeet.Graphics.UI")
eq("Core's key is Yeet.Core", (REG.core.key, REG.module_for("Yeet.Core") is REG.core), ("Yeet.Core", True))
eq("paths come from the manifests: Sockets is Yeet.Net.Sockets", REG.by_path["Yeet.Net.Sockets"].path,
   "Yeet.Net.Sockets")
eq("packages present", REG.packages, {"Yeet.Foundation", "Yeet.Net", "Yeet.Database", "Yeet.Graphics",
                                      "Yeet.Hardware", "Yeet.Media", "Yeet.System"})
eq("a module path is not a package", REG.is_package("Yeet.Graphics.UI"), False)
eq("Serial's key is its path (contract R1, imports step 3-4)", REG.module_for("Yeet.Hardware.Serial").key,
   "Yeet.Hardware.Serial")
eq("... and it is a platform module (platform/modules/Yeet.Hardware.Serial; design v0.1 P2)",
   REG.module_for("Yeet.Hardware.Serial").origin, "modules")
eq("a module's old bare name still resolves (the removed forms' errors, yeet migrate)",
   REG.module_for("UI"), REG.module_for("Yeet.Graphics.UI"))
eq("... Serial's too", REG.module_for("Serial"), REG.module_for("Yeet.Hardware.Serial"))
eq("Yeet.Testing is a module with Testing.yeet's classes, keyed Yeet.Testing",
   ({"YeetTest", "YeetTestRunner"} <= REG.module_for("Yeet.Testing").exports, REG.testing.key),
   (True, "Yeet.Testing"))
eq("unknown path -> None", REG.module_for("Yeet.Foundation.Nope"), None)
eq("Core has no bare name", (REG.module_for("core"), REG.module_for("Core")), (None, None))
eq("owner of Window", REG.owner["Window"].path, "Yeet.Graphics.UI")
eq("owner of FileStream", REG.owner["FileStream"].path, "Yeet.Foundation.Stream")
eq("prelude contains String and StringBuilder", {"String", "StringBuilder"} <= REG.prelude, True)
eq("UI depends on ControlBus, Theme, Timer, Bitmap, Core",
   set(REG.by_path["Yeet.Graphics.UI"].deps),
   {"Yeet.Core", "Yeet.Foundation.ControlBus", "Yeet.Graphics.Theme", "Yeet.Foundation.Timer",
    "Yeet.Graphics.Bitmap"})

order = REG.link_order({"Yeet.Graphics.UI", "Yeet.Database.MySQL", "Yeet.Foundation.Stream"})
R.record("link_order: every module before its dependencies",
         all(order.index(m) < order.index(d) for m in order for d in REG.by_path[m].deps if d in order),
         f"order={order}")
R.record("link_order includes transitive dependencies (Timer -> EventLoop)", "Yeet.Foundation.EventLoop" in order,
         f"order={order}")

# Opt-in modules: a platform tree without a manifest has no such module.
tmp = tempfile.mkdtemp(prefix="reg_optin_")
try:
    shutil.copytree(os.path.join(_PLATFORM, "modules"), os.path.join(tmp, "modules"))
    shutil.copy(os.path.join(_PLATFORM, "Testing.yeet"), tmp)
    # A platform module (design v0.1 P5): removing its directory removes the module —
    # presence is installation (§3.1). SQLite: a leaf, nothing else needs it.
    shutil.rmtree(os.path.join(tmp, "modules", "Yeet.Database.SQLite"))
    small = Registry.for_platform(tmp)
    eq("platform without the SQLite module: Yeet.Database.SQLite not found", small.module_for("Yeet.Database.SQLite"), None)
    eq("... and DB has no owner", small.owner.get("DB"), None)
    eq("... other modules unaffected", small.module_for("Yeet.Graphics.UI").key, "Yeet.Graphics.UI")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
# Excluded by the module selection (module selection design §3.7): present on disk, not in
# the registry, and importing it says "excluded", not "not found" with a near name.
tmp = tempfile.mkdtemp(prefix="reg_excl_")
try:
    shutil.copytree(os.path.join(_PLATFORM, "modules"), os.path.join(tmp, "modules"))
    shutil.copy(os.path.join(_PLATFORM, "Testing.yeet"), tmp)
    with open(os.path.join(tmp, "modules.local.json"), "w") as f:
        f.write('{"exclude": ["Yeet.Database.SQLite"]}')
    excl = Registry.for_platform(tmp)
    eq("SQLite excluded by the selection: not in the registry", excl.module_for("Yeet.Database.SQLite"), None)
    eq("... remembered as excluded", "Yeet.Database.SQLite" in excl.excluded, True)
    _prog = Parser(Lexer("import Yeet.Database.SQLite: DB;\nclass A {\n}\n").tokenize()).parse()
    _out, _issues = check(_prog.imports, excl)
    eq("... importing it is one issue", len(_issues), 1)
    if _issues:
        eq("... that says excluded", "is excluded from this platform build" in _issues[0].message, True)
        eq("... and how to select it again",
           "yeet-platform modules --include Yeet.Database.SQLite" in (_issues[0].hint or ""), True)
finally:
    shutil.rmtree(tmp, ignore_errors=True)
eq("the real tree's registry excludes nothing when there is no selection file",
   REG.excluded == set() or os.path.exists(os.path.join(_PLATFORM, "modules.local.json")), True)

# ── import_check ─────────────────────────────────────────────────────────────
R.section("import validation")


def run(src):
    prog = Parser(Lexer(src + "\nclass A {\n}\n").tokenize()).parse()
    return check(prog.imports, REG)


def one_issue(label, src, msg_needles, hint_needles=()):
    out, issues = run(src)
    if len(issues) != 1:
        R.fail(label, f"expected 1 issue, got {issues}")
        return
    i = issues[0]
    missing = [n for n in msg_needles if n not in i.message] + \
              [n for n in hint_needles if n not in (i.hint or "")]
    R.record(label, not missing, f"missing {missing}: message={i.message!r} hint={i.hint!r}")


out, issues = run("import Yeet.Graphics.UI: Window;\nimport Yeet.Foundation.OS: File, Path;\nimport Yeet.Testing: YeetTest;\n"
                  "import Yeet.Core: String;\nimport Yeet.Hardware.Serial: SerialPort;\nimport Alice.Charts: Plot;")
eq("valid imports: no issues", issues, [])
eq("valid imports: all kept, in order, each module key its path", [i.module for i in out],
   ["Yeet.Graphics.UI", "Yeet.Foundation.OS", "Yeet.Testing", "Yeet.Core", "Yeet.Hardware.Serial", "Alice.Charts"])

# Removed in step 1d: the module form, bare keys, retired modules. They still
# parse (so `yeet migrate` can read them) and are accepted with legacy=True.
one_issue("1d: `import UI;` must list names, and gives the full path", "import UI;",
          ["'import UI;' must list the names this file uses"], ["import Yeet.Graphics.UI: <names>;", "yeet migrate"])
one_issue("1d: the module form with a full path too", "import Yeet.Foundation.OS;",
          ["must list the names"], ["import Yeet.Foundation.OS: <names>;"])
one_issue("1d: a wad's module form", "import Alice.Charts;", ["'import Alice.Charts;' must list"])
one_issue("1d: `import Text;` is an error saying it does nothing", "import Text;",
          ["'import Text;' does nothing", "folded into Core"], ["remove the line"])
one_issue("1d: a module's old bare name with names gives the path", "import UI: Window;",
          ["'UI' is not an import path"], ["import Yeet.Graphics.UI: …;"])
one_issue("... Serial's too (it was accepted silently until 3-5)", "import Serial: SerialPort;",
          ["'Serial' is not an import path"], ["import Yeet.Hardware.Serial: …;"])
one_issue("... and Yeet.Testing's", "import Testing: YeetTest;",
          ["'Testing' is not an import path"], ["import Yeet.Testing: …;"])
out, issues = run("import UI;\nimport Text;\nimport Serial;")
eq("legacy=True (yeet migrate) still accepts the old forms", check(Parser(Lexer(
    "import UI;\nimport Text;\nimport Serial;\nclass A {\n}\n").tokenize()).parse().imports, REG, legacy=True)[1], [])

# Bytes joined Core, and so the prelude, in step 3-8a: its module is gone.
one_issue("3-8a: the Bytes module is gone; Bytes is in the prelude", "import Yeet.Foundation.Bytes: Bytes;",
          ["module 'Yeet.Foundation.Bytes' is gone", "folded into Core (step 3-8a)"],
          ["Bytes is in the prelude", "remove the import", "yeet migrate"])
one_issue("... and its old form says it does nothing", "import Bytes;",
          ["'import Bytes;' does nothing", "folded into Core"], ["remove the line"])
one_issue("... a package-level import of Bytes says it's in the prelude", "import Yeet.Foundation: Bytes, File;",
          ["'Bytes' is in the prelude (Yeet.Core), not Yeet.Foundation"], ["no import"])
_, found = check(Parser(Lexer("import Yeet.Foundation.Bytes: Bytes;\nimport Yeet.Foundation: Bytes, File;\n"
                              "class A {\n}\n").tokenize()).parse().imports, REG, legacy=True)
eq("... and `yeet migrate` accepts all three (it drops them)", found, [])
eq("Bytes is Core's", (REG.owner["Bytes"].path, "Bytes" in REG.prelude), ("Yeet.Core", True))

one_issue("unknown bare module", "import Nope;", ["module 'Nope' not found in this platform build"])
one_issue("misspelled qualified module suggests the right one", "import Yeet.Database.Sqlite: DB;",
          ["'Yeet.Database.Sqlite' not found"], ["Yeet.Database.SQLite"])
one_issue("unknown Yeet.* path", "import Yeet.Stuff: X;", ["'Yeet.Stuff' not found"])
one_issue("name from another module names that module and the fix",
          "import Yeet.Graphics.UI: ThemeRegistry;",
          ["'ThemeRegistry' is not in Yeet.Graphics.UI", "it's in Yeet.Graphics.Theme"],
          ["import Yeet.Graphics.Theme: ThemeRegistry;"])
one_issue("prelude name in a module list says no import is needed",
          "import Yeet.Graphics.UI: String;", ["prelude (Yeet.Core)"], ["need no import"])
one_issue("misspelled name suggests the right one", "import Yeet.Graphics.UI: Buton;",
          ["'Buton' is not in Yeet.Graphics.UI"], ["Button"])
one_issue("non-prelude name under Yeet.Core", "import Yeet.Core: Window;",
          ["'Window' is not in Yeet.Core", "Yeet.Graphics.UI"], ["import Yeet.Graphics.UI: Window;"])
one_issue("package-level form needs names", "import Yeet.Foundation;", ["needs a list of names"])
one_issue("package-level: unknown name", "import Yeet.Foundation: Nothing;", ["'Nothing' is not in Yeet.Foundation"])
one_issue("package-level: prelude name", "import Yeet.Foundation: String;", ["prelude"])
one_issue("package-level: a name not under Foundation (Testing)", "import Yeet.Foundation: YeetTest;",
          ["'YeetTest' is not in Yeet.Foundation", "Yeet.Testing"])

# Renamed in step 1c: the old names are errors pointing at `yeet migrate`.
one_issue("`import Messaging;` names its new module and `yeet migrate`", "import Messaging;",
          ["'Messaging' was renamed to ControlBus", "Yeet.Foundation.ControlBus"], ["yeet migrate"])
one_issue("`import Yeet.Foundation.Messaging: …` too", "import Yeet.Foundation.Messaging: ControlBus;",
          ["renamed to ControlBus"], ["yeet migrate"])
one_issue("`import Net;` names Sockets", "import Net;", ["'Net' was renamed to Sockets", "Yeet.Net.Sockets"],
          ["yeet migrate"])
one_issue("an old ControlBus name in a list says what it became",
          "import Yeet.Foundation.ControlBus: MessageBus;", ["'MessageBus' was renamed to ControlBus"],
          ["yeet migrate"])
out, issues = run("import Yeet.Net.Sockets: Socket;\n"
                  "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, PacketHandler, Subscription;")
eq("the new module names and their four exports are accepted", issues, [])

_, issues = run("import Nope;\nimport Yeet.Graphics.UI: Buton, ThemeRegistry;")
eq("every problem is reported, not just the first", len(issues), 3)
eq("issues point at the offending name", [(i.line, i.col) for i in issues], [(1, 1), (2, 26), (2, 33)])

out, issues = run("import Yeet.Foundation: File, Date, Path;")
eq("package-level: no issues", issues, [])
eq("package-level: one import per owning module",
   sorted((i.module, i.path, tuple(n.name for n in i.names)) for i in out),
   [("Yeet.Foundation.OS", "Yeet.Foundation.OS", ("File", "Path")),
    ("Yeet.Foundation.Time", "Yeet.Foundation.Time", ("Date",))])
out, issues = run("import Yeet.Graphics: Window, Bitmap;")
eq("package-level works for any package present (Yeet.Graphics)",
   (issues, sorted(i.path for i in out)), ([], ["Yeet.Graphics.Bitmap", "Yeet.Graphics.UI"]))
one_issue("package-level: a name from another package names its module",
          "import Yeet.Foundation: DB;", ["'DB' is not in Yeet.Foundation", "Yeet.Database.SQLite"],
          ["import Yeet.Database.SQLite: DB;"])

# ── driver ───────────────────────────────────────────────────────────────────
R.section("yeetc reports import errors with locations")


def project(files):
    root = tempfile.mkdtemp(prefix="import_check_")
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def yeetc(root, *args):
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True, timeout=120)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


MAIN = "class App {\n    + (void) main { }\n}\n"
root = project({"yeet.json": '{ "name": "ic", "namespace": "Test.ImportCheck" }\n',
                "main.yeet": "import Test.ImportCheck: Helper;\nimport Yeet.Graphics.UI: Buton;\n" + MAIN,
                "src/Helper.yeet": "import Nope;\nclass Helper {\n}\n"})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    eq("`yeetc check` exits 1 on import errors", rc, 1)
    R.record("error in the entry file names the file, line and name", "main.yeet  line 2, col 26" in out, out[-800:])
    R.record("error in a src/ file names that file", "src/Helper.yeet  line 1" in out, out[-800:])
    R.record("both are reported (1 of 2, 2 of 2)", "(1 of 2)" in out and "(2 of 2)" in out, out[-800:])
finally:
    shutil.rmtree(root, ignore_errors=True)

BODY = ('class App {\n    + (void) main {\n'
        '        Bool e = [File exists:"/tmp"];\n'
        '        Date d = [Date now];\n    }\n}\n')
emitted = []
for head in ("import Yeet.Foundation.OS: File; import Yeet.Foundation.Time: Date;\n",
             "import Yeet.Foundation: File, Date;\n"):  # same line count
    root = project({"main.yeet": head + BODY})
    try:
        rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
        emitted.append(open(os.path.join(root, "out.cpp")).read().replace(root, "<ROOT>") if rc == 0 else None)
        if rc != 0:
            R.fail(f"emit with {head.strip()!r}", out[-600:])
    finally:
        shutil.rmtree(root, ignore_errors=True)
if None not in emitted:
    R.record("package-level import emits the same C++ as the module imports", emitted[0] == emitted[1])
    R.record("... including both module headers",
             '"yeet_foundation_os.h"' in emitted[1] and '"yeet_foundation_time.h"' in emitted[1])

# ── codegen order from build.dependencies ────────────────────────────────────────────
R.section("module and link order come from build.dependencies")

g = CppCodeGen()
keys = g.MODULE_KEYS
eq("the output streams are core, testing, build, user", g.STREAMS, ["core", "testing", "build", "user"])
# codegen builds the platform, so its modules are the SELECTED ones (module selection design §1)
_SELECTED = HOSTED - set(platform_dirs.selection(_PLATFORM)["excluded"])
eq("Core first, then every selected module, by path", (keys[0], set(keys)), ("Yeet.Core", _SELECTED))
R.record("modules are dependency-sorted",
         all(keys.index(d) < keys.index(k) for k in keys for d in g._module_deps(k)), f"keys={keys}")
if not R.left_out("link order of UI and MySQL", "import Yeet.Graphics.UI;\nimport Yeet.Database.MySQL;\n"):
    lo = g._link_order({"Yeet.Graphics.UI", "Yeet.Database.MySQL"})
    R.record("link order: dependents before dependencies",
             all(lo.index(k) < lo.index(d) for k in lo for d in g._module_deps(k)), f"order={lo}")
    R.record("link order pulls in transitive dependencies (UI -> Timer -> EventLoop)",
             {"Yeet.Foundation.Timer", "Yeet.Foundation.EventLoop", "Yeet.Core"} <= set(lo),
             f"order={lo}")
    eq("link order ends with Core", lo[-1], "Yeet.Core")

sys.exit(R.finish())
