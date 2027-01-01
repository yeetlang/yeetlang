#!/usr/bin/env python3
"""
test_resolver.py — the build model, imports v0.14 (M1–M4, M10, M13–M17; step 1b-3a).

The resolver finds every file of a build once and assigns it a namespace: a
package's declared root (yeet.json, M4) plus the file's folder path under
src/ (M2), one ModuleUnit per namespace; a script (no yeet.json) is one file
rooted at its capitalised stem (M14); a wad is a package found by scanning the
app's flat vendor/ slots, its root read from its own yeet.json (M10), loaded
once, its own imports resolved against the same vendor/. Every segment of a
namespace is a capitalised identifier (M2; a folder that isn't is an error). A
project's own extern/ joins the build as a wad's does, and an import of one of
its native modules is not looked for under vendor/ (step 3-10). A wad of
native modules only, with no src/, is found by its yeet.json + extern/manifests
(step 3-12a). `include` is gone (M5): the parser refuses it with a pointer.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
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
from transpiler.lexer import Lexer
from transpiler.parser import Parser, ParseError
from transpiler.resolver import Resolver, ResolveError
from transpiler import modpaths, qualify

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Resolver              (v0.14: folder namespaces, packages, flat wads; 3-10, 3-12a: native modules)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def project(files, yeet_json=True, namespace="Test.Resolver"):
    root = tempfile.mkdtemp(prefix="resolver_")
    if yeet_json:
        files = dict({"yeet.json": '{ "name": "t", "namespace": "%s" }\n' % namespace}, **files)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def wad(ns, files, kind="local"):
    """The files of a wad at its flat dotted slot (M10), its root declared in
    its own yeet.json (M4)."""
    slot = f"vendor/{kind}/{ns}/"
    out = {slot + "yeet.json": '{ "name": "w", "namespace": "%s", "version": "0.1.0" }\n' % ns}
    for rel, text in files.items():
        out[slot + rel] = text
    return out


PARSED = []


def parse(path):
    PARSED.append(os.path.realpath(path))
    with open(path) as f:
        return Parser(Lexer(f.read()).tokenize()).parse()


def resolve(root, entries=("main.yeet",), check=None, testing=False, namespace="Test.Resolver"):
    PARSED.clear()
    has = os.path.exists(os.path.join(root, "yeet.json"))
    proj = {"_project_file": os.path.join(root, "yeet.json") if has else None,
            "_project_root": root, "src": "src", "tests": "tests", "namespace": namespace, "name": "t"}
    r = Resolver(parse, check or (lambda fu: None), reserved={"Label", "Window"})
    return r.resolve([os.path.join(root, e) for e in entries], proj, testing=testing)


def resolved(label, root, **kw):
    """The build, or None with `label` recorded as failed when the resolver refuses it."""
    try:
        return resolve(root, **kw)
    except ResolveError as e:
        R.fail(label, f"{e.message} | {e.hint}")
        return None


def cls(name, body=""):
    return f"class {name} {{\n{body}}}\n"


MAIN = "import Test.Resolver: Helper;\n\nclass App {\n    + (void) main {\n        Int n = [Helper value];\n    }\n}\n"
HELPER = "class Helper {\n    + (Int) value { return 1; }\n}\n"


def rel_files(build, root):
    return [os.path.relpath(fu.path, root) for m in build.modules for fu in m.files]


def classes(build):
    return [d.name for m in build.modules for fu in m.files for d in fu.program.declarations]


def namespaces(build):
    return [(m.kind, m.name, [os.path.basename(fu.path) for fu in m.files]) for m in build.modules]


# ── folders are namespaces (M2) ──────────────────────────────────────────────
R.section("app package: entry + src/**, one namespace per folder (M2, M3)")

root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER, "src/Deep/More.yeet": cls("More"),
                "src/Deep/Er/Most.yeet": cls("Most"), "src/notes.txt": "ignored"})
try:
    b = resolve(root)
    eq("one package, kind app, rooted at the declared namespace",
       [(p.kind, p.root) for p in b.packages], [("app", "Test.Resolver")])
    eq("a namespace per folder: the root (main.yeet + src/*), and one per sub-folder", namespaces(b),
       [("app", "Test.Resolver", ["Helper.yeet", "main.yeet"]),
        ("app", "Test.Resolver.Deep", ["More.yeet"]),
        ("app", "Test.Resolver.Deep.Er", ["Most.yeet"])])
    eq("the index knows every namespace", sorted(b.index), ["Test.Resolver", "Test.Resolver.Deep", "Test.Resolver.Deep.Er"])
    eq("every declaration knows its namespace",
       sorted((d.name, d._namespace) for m in b.modules for fu in m.files for d in fu.program.declarations),
       [("App", "Test.Resolver"), ("Helper", "Test.Resolver"), ("More", "Test.Resolver.Deep"), ("Most", "Test.Resolver.Deep.Er")])
    eq("the entry at the project root belongs to the root namespace (§8)",
       b.files[os.path.realpath(os.path.join(root, "main.yeet"))].namespace, "Test.Resolver")
    eq("non-.yeet files under src/ are ignored", len(b.files), 4)
    eq("owner_of finds a type's namespaces", b.owner_of("Most"), ["Test.Resolver.Deep.Er"])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"src/main.yeet": MAIN, "src/Helper.yeet": HELPER})
try:
    b = resolve(root, entries=("src/main.yeet",))
    eq("an entry under src/ is a src/ file like any other (parsed once, root namespace)",
       (namespaces(b), PARSED.count(os.path.realpath(os.path.join(root, "src/main.yeet")))),
       ([("app", "Test.Resolver", ["Helper.yeet", "main.yeet"])], 1))
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": MAIN, "src/A.yeet": "import Test.Resolver: B;\nclass A {\n    - (B) b { return [B init]; }\n}\n",
                "src/B.yeet": "import Test.Resolver: A;\nclass B {\n    - (A) a { return [A init]; }\n}\n", "src/Helper.yeet": HELPER})
try:
    b = resolve(root)
    eq("files of a package may import each other in a cycle (M13)", sorted(classes(b)), ["A", "App", "B", "Helper"])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER, "src/Sub/X.yeet": "import Test.Resolver.Other: Y;\n" + cls("X"),
                "src/Other/Y.yeet": "import Test.Resolver.Sub: X;\n" + cls("Y")})
try:
    b = resolve(root)
    eq("... and so may namespaces (M13)", sorted(b.index), ["Test.Resolver", "Test.Resolver.Other", "Test.Resolver.Sub"])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER, "src/Backend/Primary/Client.yeet": cls("Client"),
                "src/Backend/Secondary/Client.yeet": cls("Client")})
try:
    b = resolve(root)
    merged = b.merged_program(lambda d: d)
    eq("two folders may each declare a type of one name (the two-backends case): identity is (namespace, name)",
       sorted(d.name for d in merged.declarations if d.name.endswith("Client")),
       ["::Test::Resolver::Backend::Primary::Client", "::Test::Resolver::Backend::Secondary::Client"])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── tests/ (M15) ─────────────────────────────────────────────────────────────
R.section("tests/ mirrors src/, loaded under `yeet test` only (M15)")

root = project({"src/Helper.yeet": HELPER, "tests/HelperTests.yeet": cls("HelperTests"),
                "tests/Util/Fake.yeet": cls("Fake"), "main.yeet": MAIN})
try:
    b = resolve(root)
    eq("a plain build never sees tests/", sorted(b.index), ["Test.Resolver"])
    b = resolve(root, entries=("tests/HelperTests.yeet",), testing=True)
    eq("`yeet test` loads every file under tests/, folders as namespaces", namespaces(b),
       [("app", "Test.Resolver", ["Helper.yeet", "HelperTests.yeet"]), ("app", "Test.Resolver.Util", ["Fake.yeet"])])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── scripts (M14) ────────────────────────────────────────────────────────────
R.section("script (no yeet.json): one file, rooted at its stem (M14)")

root = project({"main.yeet": MAIN.replace("import Test.Resolver: Helper;\n\n", "").replace("[Helper value]", "1"),
                "src/Stray.yeet": cls("Stray")}, yeet_json=False)
try:
    b = resolve(root)
    eq("kind script, root Main; src/ is not scanned", namespaces(b), [("script", "Main", ["main.yeet"])])
finally:
    shutil.rmtree(root, ignore_errors=True)

eq("a script's root is its capitalised stem", modpaths.script_root("/x/tuidemo.yeet"), "Tuidemo")
eq("... Main when the stem isn't a capitalised identifier", modpaths.script_root("/x/hello_world.yeet"), "Main")
eq("... Main when it would shadow a registry type", modpaths.script_root("/x/label.yeet", reserved={"Label"}), "Main")
eq("... Main for the reserved author", modpaths.script_root("/x/yeet.yeet"), "Main")

# ── errors (M2, M4, M5) ──────────────────────────────────────────────────────
R.section("errors: folders, roots, include (M2, M4, M5)")


def resolve_error(label, files, needles, entries=("main.yeet",), **kw):
    root = project(files, **{k: v for k, v in kw.items() if k in ("yeet_json", "namespace")})
    try:
        resolve(root, entries, **{k: v for k, v in kw.items() if k not in ("yeet_json",)})
        R.fail(label, "resolved without error")
    except ResolveError as e:
        missing = [n for n in needles if n not in e.message + " " + (e.hint or "")]
        R.record(label, not missing, f"missing {missing}: {e.message} | {e.hint}")
        return e
    finally:
        shutil.rmtree(root, ignore_errors=True)


resolve_error("a lowercase folder under src/ is an error (M2)", {"main.yeet": MAIN, "src/util/X.yeet": cls("X")},
              ["'util' is not a capitalised identifier", "every folder under src/"])
resolve_error("an app rooted at bare Yeet is an error (M4)", {"main.yeet": MAIN}, ["reserved for the platform"],
              namespace="Yeet")
resolve_error("a root with a bad segment is an error (M4)", {"main.yeet": MAIN}, ["'two' is not a capitalised identifier"],
              namespace="Test.two")
resolve_error("a root of `app` is an error (the glue's namespace)", {"main.yeet": MAIN}, ["reserved for the generated glue"],
              namespace="app")
resolve_error("yeet.json without a namespace is an error", {"main.yeet": MAIN}, ["declares no namespace"], namespace="")
e = resolve_error("an import under the package's root that names no folder is an error at the import",
                  {"main.yeet": "import Test.Resolver.Helpers: Helper;\n" + MAIN, "src/Helper.yeet": HELPER},
                  ["import Test.Resolver.Helpers - no such namespace in package Test.Resolver"])
eq("... at the import's line", (e.line if e else None), 1)

try:
    Parser(Lexer("include Helper;\n" + MAIN).tokenize()).parse()
    R.fail("`include` is a parse error with a pointer (M5)", "parsed")
except ParseError as e:
    R.record("`include` is a parse error with a pointer (M5)",
             "removed in v0.14" in e.raw_message and "yeet migrate" in e.raw_message and e.token.line == 1, e.raw_message)
prog = Parser(Lexer("class A {\n    - (void) include:(Int)x { }\n    - (void) go { [self include:1]; Int include = 2; }\n}\n").tokenize()).parse()
R.record("... but `include` is an ordinary identifier elsewhere (a selector, a local)", len(prog.declarations) == 1)

# ── wads (M10) ───────────────────────────────────────────────────────────────
R.section("wads: flat dotted slots, root from yeet.json, loaded once, dependencies flat (M10)")

root = project({
    "main.yeet": "import Alice.Charts: Plot;\n" + MAIN,
    "src/Helper.yeet": HELPER,
    "src/Other.yeet": "import Alice.Charts.Axis: Scale;\n" + cls("Other"),
    **wad("Alice.Charts", {"src/Plot.yeet": "import Yeet.Foundation.Time: Date;\nimport Alice.Charts.Axis: Tick;\n" + cls("Plot"),
                           "src/Axis/Scale.yeet": "import Alice.Charts.Axis: Tick;\n" + cls("Scale"),
                           "src/Axis/Tick.yeet": cls("Tick"),
                           "src/Uses.yeet": "import Bob.Units: Unit;\n" + cls("Uses")}),
    **wad("Bob.Units", {"src/Unit.yeet": cls("Unit")}),
})
try:
    b = resolve(root)
    eq("packages: the wad's own wad, the wad, then the app (dependencies first)",
       [(p.kind, p.root) for p in b.packages], [("wad", "Bob.Units"), ("wad", "Alice.Charts"), ("app", "Test.Resolver")])
    eq("namespaces: each wad's folders, then the app's", [(m.kind, m.name) for m in b.modules],
       [("wad", "Bob.Units"), ("wad", "Alice.Charts"), ("wad", "Alice.Charts.Axis"), ("app", "Test.Resolver")])
    eq("the wad is loaded once although imported under two paths",
       sum(1 for p in b.packages if p.root.startswith("Alice")), 1)
    slot = os.path.join(root, "vendor/local/Alice.Charts")
    eq("the wad holds its src/**, by folder",
       sorted(os.path.relpath(fu.path, slot) for m in b.modules if m.kind == "wad" and m.name.startswith("Alice") for fu in m.files),
       ["src/Axis/Scale.yeet", "src/Axis/Tick.yeet", "src/Plot.yeet", "src/Uses.yeet"])
    eq("the wad's slot is recorded", b.packages[1].slot, slot)
    merged = b.merged_program(lambda d: d)
    eq("the wad's imports are kept in the build (Time)", "Yeet.Foundation.Time" in [i.module for i in merged.imports], True)
    src_of = {qualify.yeet_name(d.name): os.path.relpath(d._source_file, root) for d in merged.declarations}
    eq("wad declarations are tagged with their source file", src_of["Tick"], "vendor/local/Alice.Charts/src/Axis/Tick.yeet")
    names = [d.name for d in merged.declarations]
    eq("wad declarations come before the app's",
       names.index("::Alice::Charts::Plot") < names.index("::Test::Resolver::App"), True)
    eq("each type carries its namespace (M9): the app's its root, a wad's its root + folder",
       sorted(names), ["::Alice::Charts::Axis::Scale", "::Alice::Charts::Axis::Tick", "::Alice::Charts::Plot",
                       "::Alice::Charts::Uses", "::Bob::Units::Unit", "::Test::Resolver::App", "::Test::Resolver::Helper",
                       "::Test::Resolver::Other"])
    eq("... and its C++ namespace", sorted({d._cpp_ns for d in merged.declarations}),
       ["Alice::Charts", "Alice::Charts::Axis", "Bob::Units", "Test::Resolver"])
finally:
    shutil.rmtree(root, ignore_errors=True)

# One provider per namespace. A remote
# slot used to win over a local one declaring the same root, silently; now it is the same
# conflict as two slots of one kind. (`yeet wad bake` moves a wad rather than copying it.)
resolve_error("a local and a remote slot declaring one root are a conflict, not an override",
              {"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
               "vendor/remote/Alice.Charts/yeet.json": '{ "name": "w", "namespace": "Alice.Charts" }\n',
               "vendor/remote/Alice.Charts/src/Plot.yeet": cls("Plot"),
               "vendor/local/Alice.Charts/yeet.json": '{ "name": "w", "namespace": "Alice.Charts" }\n',
               "vendor/local/Alice.Charts/src/Plot.yeet": cls("Plot")},
              ["namespace Alice.Charts is declared by two packages", "vendor/local/Alice.Charts",
               "vendor/remote/Alice.Charts", "remove one of the slots"])

root = project({"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
                "vendor/local/Whatever/yeet.json": '{ "name": "w", "namespace": "Alice.Charts" }\n',
                "vendor/local/Whatever/src/Plot.yeet": cls("Plot")})
try:
    b = resolve(root)
    eq("the slot's name is not authoritative: the root comes from the wad's yeet.json (M10)",
       [(p.kind, p.root) for p in b.packages][0], ("wad", "Alice.Charts"))
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
                "vendor/local/Alice/Charts/yeet.json": '{ "name": "w", "namespace": "Alice.Charts" }\n',
                "vendor/local/Alice/Charts/src/Plot.yeet": cls("Plot")})
try:
    b = resolve(root)
    eq("a nested legacy slot (Author/Package) is read the same way", [(p.kind, p.root) for p in b.packages][0],
       ("wad", "Alice.Charts"))
finally:
    shutil.rmtree(root, ignore_errors=True)

resolve_error("a wad slot without a yeet.json is an error naming the slot",
              {"main.yeet": "import Carol.Util: X;\n" + MAIN, "src/Helper.yeet": HELPER},
              ["import Carol.Util - not found under vendor/remote or vendor/local", "yeet wad load"])

root = project({"main.yeet": "import Alice.Charts.Nope: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
                **wad("Alice.Charts", {"src/Plot.yeet": cls("Plot"), "src/Axis/Tick.yeet": cls("Tick")})})
try:
    resolve(root)
    R.fail("an import of a namespace the wad doesn't have is an error naming its namespaces", "resolved")
except ResolveError as e:
    R.record("an import of a namespace the wad doesn't have is an error naming its namespaces",
             "wad Alice.Charts declares no such namespace" in e.message and "Alice.Charts.Axis" in (e.hint or ""),
             f"{e.message} | {e.hint}")
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Natives.Tally: Tally;\n" + MAIN, "src/Helper.yeet": HELPER,
                "vendor/local/Alice.Natives/yeet.json": '{ "name": "n", "namespace": "Alice.Natives" }\n',
                "vendor/local/Alice.Natives/extern/manifests/t.manifest.json": '{ "path": "Alice.Natives.Tally" }\n'})
try:
    b = resolved("a wad of native modules only (no src/) is found by its yeet.json + extern/manifests (3-12a)", root)
    if b:
        eq("a wad of native modules only (no src/) is found by its yeet.json + extern/manifests (3-12a)",
           [(m.kind, m.name, len(m.files)) for m in b.modules], [("wad", "Alice.Natives", 0), ("app", "Test.Resolver", 2)])
        eq("... and its extern/ joins the build",
           [os.path.relpath(d, root) for d in b.wad_extern_dirs], ["vendor/local/Alice.Natives/extern"])
finally:
    shutil.rmtree(root, ignore_errors=True)

empty = project({"main.yeet": "import Carol.Empty: X;\n" + MAIN, "src/Helper.yeet": HELPER,
                 "vendor/local/Carol.Empty/yeet.json": '{ "name": "e", "namespace": "Carol.Empty" }\n'})
os.makedirs(os.path.join(empty, "vendor", "local", "Carol.Empty", "src"))
try:
    resolve(empty)
    R.fail("a wad with no Yeet sources and no native modules is an error naming both", "resolved without error")
except ResolveError as e:
    R.record("a wad with no Yeet sources and no native modules is an error naming both",
             "has no .yeet sources under src/" in e.message and "no native modules (extern/manifests)" in e.message, e.message)
finally:
    shutil.rmtree(empty, ignore_errors=True)

# a wad's sources are in src/, whatever its yeet.json says.
# The resolver used to honour the wad's own "src" key; the lock's content hash walks src/,
# extern/ and yeet.json, so a redirected wad compiled code the lock did not cover.
for _label, _src in (('a wad that sets "src" to another directory is refused', "lib"),
                     ('a wad whose "src" leaves its slot is refused', "../../../outside")):
    resolve_error(_label,
                  {"main.yeet": "import Dave.Redirect: Util;\n" + MAIN, "src/Helper.yeet": HELPER,
                   "vendor/local/Dave.Redirect/yeet.json":
                       '{ "name": "r", "namespace": "Dave.Redirect", "src": "%s" }\n' % _src,
                   "vendor/local/Dave.Redirect/src/Decoy.yeet": cls("Decoy"),
                   "vendor/local/Dave.Redirect/lib/Util.yeet": cls("Util")},
                  ["wad Dave.Redirect sets", "always in src/"])
root = project({"main.yeet": "import Dave.Plain: Util;\n" + MAIN, "src/Helper.yeet": HELPER,
                "vendor/local/Dave.Plain/yeet.json": '{ "name": "p", "namespace": "Dave.Plain", "src": "src" }\n',
                "vendor/local/Dave.Plain/src/Util.yeet": cls("Util")})
try:
    resolved('a wad that spells the default out ("src": "src") still resolves', root)
finally:
    shutil.rmtree(root, ignore_errors=True)

resolve_error("an unknown wad is an error at the import",
              {"main.yeet": "import Carol.Nothing: X;\n" + MAIN, "src/Helper.yeet": HELPER},
              ["import Carol.Nothing - not found", "yeet wad load"])

resolve_error("a file named as a namespace: the hint gives the import line for the type (M2)",
              {"main.yeet": "import Test.Resolver.Helper;\n" + MAIN.replace("import Test.Resolver: Helper;\n", ""),
               "src/Helper.yeet": HELPER},
              ["no such namespace in package Test.Resolver", "a namespace is a folder under src/, not a file",
               "import Test.Resolver: Helper;"])
resolve_error("... keeping the names the import listed",
              {"main.yeet": "import Test.Resolver.Helper: Other;\nimport Test.Resolver: Helper;\n" + MAIN.split("\n", 1)[1],
               "src/Helper.yeet": HELPER + cls("Other")},
              ["import Test.Resolver: Helper, Other;"])
resolve_error("... a type declared in a sub-folder: the hint names that namespace",
              {"main.yeet": "import Test.Resolver.Deep;\n" + MAIN, "src/Helper.yeet": HELPER, "src/Sub/Deep.yeet": cls("Deep")},
              ["Deep is a type declared in Test.Resolver.Sub", "import Test.Resolver.Sub: Deep;"])
resolve_error("... no such type anywhere: the rule, and the namespaces there are",
              {"main.yeet": "import Test.Resolver.Nothing: X;\n" + MAIN, "src/Helper.yeet": HELPER, "src/Sub/Deep.yeet": cls("Deep")},
              ["a namespace is the root (Test.Resolver) plus a folder path under src/", "never a file name",
               "the namespaces of this package: Test.Resolver, Test.Resolver.Sub"])

resolve_error("a wad declaring an invalid root is an error at its yeet.json (M4)",
              {"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
               "vendor/local/Alice.Charts/yeet.json": '{ "name": "w", "namespace": "Alice.charts" }\n',
               "vendor/local/Alice.Charts/src/Plot.yeet": cls("Plot")},
              ["'charts' is not a capitalised identifier"])
resolve_error("a wad whose yeet.json declares another root than its slot: the import names no namespace of it",
              {"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
               "vendor/local/Alice.Charts/yeet.json": '{ "name": "w", "namespace": "Alice.Plots" }\n',
               "vendor/local/Alice.Charts/src/Plot.yeet": cls("Plot")},
              ["wad Alice.Plots declares no such namespace"])

resolve_error("two packages declaring one namespace is an error",
              {"main.yeet": "import Alice.Charts: Plot;\nimport Bob.Util: Tool;\n" + MAIN, "src/Helper.yeet": HELPER,
               **wad("Alice.Charts", {"src/Plot.yeet": cls("Plot")}),
               "vendor/local/Bob.Util/yeet.json": '{ "name": "u", "namespace": "Alice.Charts" }\n',
               "vendor/local/Bob.Util/src/Tool.yeet": cls("Tool")},
              ["namespace Alice.Charts is declared by two packages"])

# Every segment of a namespace is a capitalised identifier (M2): the path is
# also the C++ namespace. The parser already wants each segment to start with
# a capital (a type name); the rule also keeps out underscores and non-ASCII
# letters, which only the Python lexer lets through, so those are checked on
# modpaths.bad_segments rather than through a source file.
e = resolve_error("an import path with an underscore in a segment is an error at the import",
                  {"main.yeet": "import Alice.Two_Words: Plot;\n" + MAIN, "src/Helper.yeet": HELPER},
                  ["import Alice.Two_Words - 'Two_Words' is not a capitalised identifier", "C++ namespace"])
eq("... at the import's line", (e.line if e else None), 1)
eq("modpaths.bad_segments: lowercase, hyphen, leading digit or underscore, non-ASCII, empty",
   [modpaths.bad_segments(p) for p in ("Alice.Charts2", "alice.Charts", "Alice.Two-Words", "A.9B", "A._B",
                                       "Alice.Ünits", "A..B")],
   [[], ["alice"], ["Two-Words"], ["9B"], ["_B"], ["Ünits"], [""]])
eq("modpaths.namespace_of: root + folders; the file name is not part of it",
   [modpaths.namespace_of(p, "/p/src", "Shop") for p in ("/p/src/App.yeet", "/p/src/Backend/Primary/Client.yeet", "/p/main.yeet")],
   ["Shop", "Shop.Backend.Primary", "Shop"])
eq("modpaths.root_error", [modpaths.root_error(r, k) for r, k in (("Shop", "app"), ("Yeet", "app"), ("Yeet.CLI", "app"),
                                                                    ("Charts", "wad"), ("Alice.Charts", "wad"), ("", "app"))],
   [None, "namespace 'Yeet' is reserved for the platform; a first-party app roots at a sub-namespace (Yeet.CLI, Yeet.Lexer, …)",
    None, "a wad's namespace is Author.Package (at least two segments): 'Charts' has one", None,
    'yeet.json declares no namespace (the package\'s root namespace, e.g. "Shop")'])

checked = []
root = project({"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
                **wad("Alice.Charts", {"src/Plot.yeet": "import Yeet.Foundation.Time: Date;\n" + cls("Plot")})})
try:
    resolve(root, check=lambda fu: checked.append(os.path.relpath(fu.path, root)))
    eq("every file's imports are checked, the wad's included",
       sorted(checked), sorted(["main.yeet", "src/Helper.yeet", "vendor/local/Alice.Charts/src/Plot.yeet"]))
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── the project's own native modules (step 3-10) ─────────────────────────────
R.section("the project's own native modules: its extern/ (3-10)")
OWN = {"extern/manifests/native.manifest.json": '{ "module": "Test.Resolver.Native", "path": "Test.Resolver.Native" }\n',
       "main.yeet": "import Test.Resolver.Native: Thing;\n" + MAIN, "src/Helper.yeet": HELPER}

root = project(OWN)
try:
    b = resolved("a project's extern/ joins the build's extern folders", root)
    if b:
        eq("a project's extern/ joins the build's extern folders", b.wad_extern_dirs, [os.path.join(root, "extern")])
        eq("... and an import of its native module is not looked for under vendor/ (no wad, no error)",
           [(m.kind, m.name) for m in b.modules], [("app", "Test.Resolver")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project(dict(OWN, **{"main.yeet": "import Test.Resolver.Native: Thing;\nimport Alice.Charts: Plot;\n" + MAIN},
                    **wad("Alice.Charts", {"src/Plot.yeet": cls("Plot"),
                                           "extern/manifests/c.manifest.json": '{ "path": "Alice.Charts.C" }\n'})))
try:
    b = resolved("the project's own extern/ comes first, then each wad's", root)
    if b:
        eq("the project's own extern/ comes first, then each wad's",
           [os.path.relpath(d, root) for d in b.wad_extern_dirs], ["extern", "vendor/local/Alice.Charts/extern"])
finally:
    shutil.rmtree(root, ignore_errors=True)

resolve_error("a path under the project's root that is neither a folder nor one of its native modules is an error",
              dict(OWN, **{"main.yeet": "import Test.Resolver.Nativ: Thing;\n" + MAIN}),
              ["import Test.Resolver.Nativ - no such namespace in package Test.Resolver"])

root = project({"main.yeet": "import Test.Resolver.Native: Thing;\n" + MAIN.replace("import Test.Resolver: Helper;\n\n", "").replace("[Helper value]", "1"),
                "extern/manifests/native.manifest.json": OWN["extern/manifests/native.manifest.json"]},
               yeet_json=False)
try:
    b = resolve(root)
    eq("a script (no yeet.json) has no extern/ of its own", b.wad_extern_dirs, [])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER})
try:
    eq("a project without extern/ adds none", resolve(root).wad_extern_dirs, [])
finally:
    shutil.rmtree(root, ignore_errors=True)

# A platform module project (platform/modules/<Path>/) is rooted at its native
# module's path; its Yeet files (its tests) root at `<path>.Tests` so they stay
# out of the native module's C++ namespace (M4/M16).
root = project({"extern/manifests/m.manifest.json": '{ "path": "Test.Resolver" }\n',
                "tests/XTests.yeet": cls("XTests"), "tests/Util/Fake.yeet": cls("Fake")})
try:
    b = resolve(root, entries=("tests/XTests.yeet",), testing=True)
    eq("a project rooted at its own native module's path roots its Yeet files at <path>.Tests",
       [(p.root) for p in b.packages] + sorted(b.index), ["Test.Resolver.Tests", "Test.Resolver.Tests", "Test.Resolver.Tests.Util"])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── end to end through yeetc ─────────────────────────────────────────────────
# One provider per module path: the project's own native module must not also come from a
# wad in vendor/ (the import stops at the project's own, so the wad would never be loaded
# and the registry's "provided twice" would not see it).
resolve_error("the project's own native module may not also be a vendored wad's (provided twice)",
              {"main.yeet": "import Alice.Charts.Native: N;\n" + MAIN,
               "extern/manifests/n.manifest.json": '{ "module": "Alice.Charts.Native", "path": "Alice.Charts.Native" }\n',
               **wad("Alice.Charts", {"extern/manifests/n.manifest.json":
                                      '{ "module": "Alice.Charts.Native", "path": "Alice.Charts.Native" }\n'})},
              ["module 'Alice.Charts.Native' is provided twice", "this project's native modules",
               "wad Alice.Charts at ", "vendor/local/Alice.Charts"])
resolve_error("... nor sit under a vendored wad's namespace (one package owns a namespace, M10)",
              {"main.yeet": "import Alice.Charts.Extra: N;\n" + MAIN,
               "extern/manifests/n.manifest.json": '{ "module": "Alice.Charts.Extra", "path": "Alice.Charts.Extra" }\n',
               **wad("Alice.Charts", {"src/Plot.yeet": cls("Plot")})},
              ["module Alice.Charts.Extra is under namespace Alice.Charts, which wad Alice.Charts",
               "cannot add to it"])
resolve_error("... nor be declared by a wad under another root",
              {"main.yeet": "import Test.Resolver.Native: N;\n" + MAIN,
               "extern/manifests/n.manifest.json": '{ "module": "Test.Resolver.Native", "path": "Test.Resolver.Native" }\n',
               **wad("Bob.Util", {"extern/manifests/n.manifest.json":
                                  '{ "module": "Test.Resolver.Native", "path": "Test.Resolver.Native" }\n'})},
              ["module 'Test.Resolver.Native' is provided twice", "wad Bob.Util at ", "vendor/local/Bob.Util"])

R.section("end to end (yeetc)")


def yeetc(root, *args):
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True, timeout=120)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER})
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    R.record("emit: a src/ class is usable through an import of the root namespace", rc == 0, out[-600:])
    if rc == 0:
        cpp = open(os.path.join(root, "out.cpp")).read()
        R.record("... and is emitted in the package's C++ namespace",
                 re.search(r"namespace Test::Resolver \{\n(?:.*\n)*?class Helper\b", cpp) is not None)
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
                **wad("Alice.Charts", {"src/Plot.yeet": "import Yeet.Foundation.Time: Date;\n"
                                       + cls("Plot", "    + (Date) now { return [Date now]; }\n")})})
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    R.record("emit with a wad that imports a module the app doesn't", rc == 0, out[-600:])
    if rc == 0:
        cpp = open(os.path.join(root, "out.cpp")).read()
        R.record("... the wad's module header is included (its import was kept)", '"yeet_foundation_time.h"' in cpp)
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Charts: Plot;\n" + MAIN, "src/Helper.yeet": HELPER,
                **wad("Alice.Charts", {"src/Plot.yeet": "import Yeet.Graphics.UI: Buton;\n" + cls("Plot")})})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("an import error inside a wad names the wad file (vendor/local/Alice.Charts/src/Plot.yeet)",
             rc == 1 and "vendor/local/Alice.Charts/src/Plot.yeet" in out and "Buton" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "include Nope;\n" + MAIN, "src/Helper.yeet": HELPER})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("`include` is a located error pointing at `import` and `yeet migrate`",
             rc == 1 and "removed in v0.14" in out and "yeet migrate" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER, "src/Sibling.yeet": "class Sibling {\n    - (Helper) h { return [Helper init]; }\n}\n"})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("a sibling used without an import is an error with the line to add (M1)",
             rc == 1 and "'Helper' is not imported" in out and "add: import Test.Resolver: Helper;" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
