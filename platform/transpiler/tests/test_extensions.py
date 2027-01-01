#!/usr/bin/env python3
"""
test_extensions.py — extension imports, steps 2-3 and 3-7b (imports design D10, L8b).

Every extension belongs to a named category — `extend String+Truncation { … }`
— and a method module M adds to another module's type is visible in a file only
if the file is in M or imports that category from M:

    import Alice.Strings: String+Truncation;

  * the parser requires a category: a bare `extend String` and a bare `String+`
    import are both errors (no alias; listed once; distinct from `Type`);
  * `Type+Category` from a stdlib, extern or Core path is an import error (none
    of them declares extensions, D11); from a wad, the wad must declare that
    category on that type;
  * `Type+Category` binds no name: the type itself is still imported (or not) as usual;
  * a send that reaches another module's extension without the right category
    import is an error at the send, with the line to add as the hint — through
    subclasses, in dot form, from tests, from a wad using another wad's
    extension; a wad reaching its app's extension is an error of its own (D8);
    own-module extensions and unresolved sends are never reported;
  * `yeet migrate` adds the `Type+Category` entries a file needs, keeps the ones
    an unresolved send may use, and is idempotent;
  * two wads may add one selector to one type (3-7b): a send reaches the one its
    file imports, and codegen calls that one; two imported ones clash, and with
    none imported the error names both; `yeet migrate` keeps the file's choice.

Pure Python plus `yeetc.py check` / `emit` / `migrate` subprocesses, no g++.
"""
import contextlib
import io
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
sys.path.insert(0, os.path.join(_TRANSPILER, "tools"))
from _report import Reporter
from transpiler.lexer import Lexer
from transpiler.parser import Parser, ParseError
from transpiler.registry import Registry
from transpiler.import_check import check
from transpiler import migrate, yeetc as yeetc_mod
from transpiler.codegen import CppCodeGen
import receiver_report as rr

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)
R = Reporter("Extension imports     (2-3, 3-7b: `Type+Category`, D10 extension visibility and clashes)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def parse(src):
    return Parser(Lexer(src).tokenize()).parse()


def project(files):
    root = tempfile.mkdtemp(prefix="extensions_")
    files = dict({"yeet.json": '{ "name": "t", "namespace": "Test.Ext" }\n'}, **files)
    # every wad slot under vendor/ declares its root in its own yeet.json (M10)
    for rel in list(files):
        m = re.match(r"(vendor/(?:local|remote)/([A-Za-z0-9.]+)/)", rel)
        if m and m.group(1) + "yeet.json" not in files:
            files[m.group(1) + "yeet.json"] = '{ "name": "w", "namespace": "%s" }\n' % m.group(2)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def issues_of(root, entries=("main.yeet",), testing=False):
    """The problems the driver would print for this build (imports, bindings, D10)."""
    proj = yeetc_mod._load_project(root)
    _, _, issues = rr.resolve(proj, [os.path.join(root, e) for e in entries], testing, REG)
    return issues


def described(issues):
    return [(os.path.basename(i.file or ""), i.line, i.message, i.hint) for i in issues]


def yeetc(root, *args):
    env = dict(os.environ, YEET_NO_SDK="1")
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True,
                       timeout=180, env=env)
    return r.returncode, re.sub(r"\x1b\[[0-9;]*m", "", r.stdout + r.stderr)


MAIN_CLASS = "class App {\n    + (void) main { }\n}\n"

WAD = "vendor/local/Alice.Strings/src/Strings.yeet"
STRINGS = """\
extend String+Shouting {
    - (Bool) isShout { return [self uppercased] == self; }
    - (String) shout { return [self uppercased]; }
    - (String) wrap:(String)c { return c ++ self ++ c; }
}

class Banner {
    String text;
    - initWithText:(String)t { self.text = t; }
    - (String) render { return [self.text shout]; }
}

class BigBanner : Banner {
    - initWithText:(String)t { self.text = t; }
}

extend Banner+Metrics {
    - (Int) width { return [self.text length]; }
}
"""

# ── parsing ──────────────────────────────────────────────────────────────────
R.section("parsing `Type+Category`")
p = parse("import Alice.Strings: Banner, String+Shouting, String;\n" + MAIN_CLASS)
eq("`Type+Category` parses as an extensions entry carrying the category, next to the type itself",
   [(n.name, n.alias, n.extensions, n.category) for n in p.imports[0].names],
   [("Banner", None, False, None), ("String", None, True, "Shouting"), ("String", None, False, None)])
eq("entries print as written", [n.text for n in p.imports[0].names], ["Banner", "String+Shouting", "String"])

pe = parse("extend String+Truncation {\n    - (String) ellipsize:(Int)n { return self; }\n}\n")
eq("`extend Type+Category` records the category",
   [(d.target, d.category) for d in pe.declarations if type(d).__name__ == "ExtendDecl"],
   [("String", "Truncation")])

for label, src, needle in [
        ("a bare `extend Type` must name a category", "extend String {\n}\n", "must name a category"),
        ("a bare `extend Type <Proto>` must name a category too", "extend String <P> {\n}\n", "must name a category"),
        ("`extend Type+` with no name is an error", "extend String+ {\n}\n", "needs a category name"),
        ("a category must be a name", "extend String+5 {\n}\n", "needs a category name"),
        ("a bare `Type+` import must name a category", "import Alice.Strings: String+;\n", "must name a category"),
        ("`Type+Category` takes no alias", "import Alice.Strings: String+Shouting as S;\n", "takes no alias"),
        ("`Type+Category` listed twice is an error",
         "import Alice.Strings: String+Shouting, String+Shouting;\n", "'String+Shouting' is listed twice"),
]:
    try:
        parse(src + MAIN_CLASS)
        R.fail(label, "no parse error")
    except ParseError as e:
        R.record(label, needle in str(e), str(e))

eq("`Type+` and `Type+Category` are distinct entries (not 'listed twice')",
   len(parse("import Alice.Strings: String+Shouting, String+Casing;\n" + MAIN_CLASS).imports[0].names), 2)

# ── import check ─────────────────────────────────────────────────────────────
R.section("`Type+Category` from modules that declare no extensions")
for label, line, where in [
        ("a stdlib module", "import Yeet.Foundation.OS: File, String+Fancy;", "Yeet.Foundation.OS"),
        ("a package-level import", "import Yeet.Foundation: String+Fancy;", "Yeet.Foundation"),
        ("the prelude", "import Yeet.Core: String+Fancy;", "Yeet.Core"),
]:
    prog = parse(line + "\n" + MAIN_CLASS)
    _, found = check(prog.imports, REG)
    eq(f"`Type+Category` from {label} is an error",
       [(i.message, i.hint) for i in found],
       [(f"'String+Fancy': {where} declares no extensions",
         "only Yeet source adds methods to other modules' types; remove this entry")])
prog = parse("import Yeet.Foundation.OS: File, String+Fancy;\n" + MAIN_CLASS)
eq("`yeet migrate`'s legacy check accepts it (migrate rewrites it)", check(prog.imports, REG, legacy=True)[1], [])

NATIVE = "vendor/local/Alice.Native/"
TALLY = {"module": "Tally", "path": "Alice.Native.Tally", "version": "0.1.0", "exports": ["Tally"],
         "cpp": {"header": "alice_native_tally.h", "sources": [], "lib": "alice_native_tally"},
         "build": {"dependencies": ["yeet_core"], "system_libraries": [], "system_headers": []}, "routing": []}
root = project({"main.yeet": "import Alice.Native: Summer;\nimport Alice.Native.Tally: Tally+Counting;\n" + MAIN_CLASS,
                NATIVE + "src/Summer.yeet": "class Summer {\n}\n",
                NATIVE + "extern/manifests/tally.manifest.json": json.dumps(TALLY)})
try:
    eq("`Type+Category` from a native module a wad ships is an error",
       [i.message for i in issues_of(root)], ["'Tally+Counting': Alice.Native.Tally declares no extensions"])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── bindings ─────────────────────────────────────────────────────────────────
R.section("`Type+Category` from a wad")
root = project({"main.yeet": "import Alice.Strings: String+Shouting;\n" + MAIN_CLASS, WAD: STRINGS})
try:
    eq("a category the wad declares: no issues", issues_of(root), [])
    proj = yeetc_mod._load_project(root)
    b, _, _ = rr.resolve(proj, [os.path.join(root, "main.yeet")], False, REG)
    fu = next(f for f in b.files.values() if f.path.endswith("main.yeet"))
    eq("... recorded as the file's extension import (3-tuple, keyed by category)",
       sorted(fu.ext_imports), [("Alice.Strings", "String", "Shouting")])
    eq("... and binding no name (String is still the prelude's)", fu.bindings["String"].source, "prelude")
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Strings: String+Nope;\n" + MAIN_CLASS, WAD: STRINGS})
try:
    eq("an unknown category is an error that lists the real ones",
       [(i.message, i.hint) for i in issues_of(root)],
       [("'String+Nope': Alice.Strings declares no category Nope on String",
         "its categories on String are: Shouting")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Strings: BigBanner+Metrics;\n" + MAIN_CLASS, WAD: STRINGS})
try:
    eq("a type the wad doesn't extend is an error that lists what it does extend",
       [(i.message, i.hint) for i in issues_of(root)],
       [("'BigBanner+Metrics': Alice.Strings declares no extensions on BigBanner",
         "its extensions are on: Banner, String")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Alice.Strings: Banner+Metrics;\nclass App {\n    + (void) main {\n"
                             "        Banner b = [Banner initWithText:\"x\"];\n    }\n}\n", WAD: STRINGS})
try:
    eq("`Banner+Metrics` doesn't import the type Banner (D5 still applies)",
       [(i.message, i.hint) for i in issues_of(root)],
       [("'Banner' is not imported", "add: import Alice.Strings: Banner;")])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── D10 ──────────────────────────────────────────────────────────────────────
R.section("D10/M8: a send that reaches an extension declared in another file")
USES = """\
import Alice.Strings: BigBanner;

class App {
    + (void) main {
        String s = "hi";
        String a = [s shout];
        Bool b = [s isShout];
        String c = [s wrap:"*"];
        BigBanner big = [BigBanner initWithText:"x"];
        Int w = [big width];
    }
}
"""
root = project({"main.yeet": USES, WAD: STRINGS})
try:
    eq("one error per extended type and category, at its first send, with the line to add",
       described(issues_of(root)),
       [("main.yeet", 6, "'shout' is an extension on String from Alice.Strings, which this file doesn't import",
         "add: import Alice.Strings: String+Shouting;"),
        ("main.yeet", 10, "'width' is an extension on Banner from Alice.Strings, which this file doesn't import",
         "add: import Alice.Strings: Banner+Metrics;")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": USES.replace("import Alice.Strings: BigBanner;",
                                          "import Alice.Strings: Banner+Metrics, BigBanner, String+Shouting;"), WAD: STRINGS})
try:
    eq("with the categories the sends reach it builds", issues_of(root), [])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": USES.replace("        String a = [s shout];\n", "")
                                 .replace("        String c = [s wrap:\"*\"];\n", "")
                                 .replace("import Alice.Strings: BigBanner;",
                                          "import Alice.Strings: Banner+Metrics, BigBanner;"),
                WAD: STRINGS})
try:
    eq("an extension in dot form needs it too",
       [(i.line, i.message.split(",")[0]) for i in issues_of(root)],
       [(6, "'isShout' is an extension on String from Alice.Strings")])
finally:
    shutil.rmtree(root, ignore_errors=True)

OWN = """\
class App {
    + (void) main {
        String s = "hi";
        Int n = [s twice];
        Array#String xs = @[];
        Bool q = [[xs first] isLoud];
        Array ys = @[];
        String u = [[ys get:0] shout];
    }
}
"""
EXT_FILE = "extend String+Doubling {\n    - (Int) twice { return 2; }\n    - (Bool) isLoud { return true; }\n}\n"
root = project({"main.yeet": OWN, "src/Ext.yeet": EXT_FILE, WAD: STRINGS})
try:
    eq("a sibling file's extension needs an import from the own namespace (M8: the own-module exception is gone)",
       described(issues_of(root)),
       [("main.yeet", 4, "'twice' is an extension on String from Test.Ext, which this file doesn't import",
         "add: import Test.Ext: String+Doubling;")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Test.Ext: String+Doubling;\n" + OWN, "src/Ext.yeet": EXT_FILE, WAD: STRINGS})
try:
    eq("... with it, no issue; and an unresolved send is never an error", issues_of(root), [])
    proj = yeetc_mod._load_project(root)
    b, _, _ = rr.resolve(proj, [os.path.join(root, "main.yeet")], False, REG)
    fu = next(f for f in b.files.values() if f.path.endswith("main.yeet"))
    u = [s for s in fu.sends if s.selector == "shout"]
    eq("... (the `shout` send there is unresolved, not attributed)", [(s.member, s.reason) for s in u],
       [(None, "receiver type unknown")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": EXT_FILE + OWN, WAD: STRINGS})
try:
    eq("an extension declared in the same file needs no import",
       issues_of(root), [])
    proj = yeetc_mod._load_project(root)
    b, _, _ = rr.resolve(proj, [os.path.join(root, "main.yeet")], False, REG)
    fu = next(f for f in b.files.values() if f.path.endswith("main.yeet"))
    u = [s for s in fu.sends if s.selector == "shout"]
    eq("... (the `shout` send there is unresolved, not attributed)", [(s.member, s.reason) for s in u],
       [(None, "receiver type unknown")])
finally:
    shutil.rmtree(root, ignore_errors=True)

TESTS = """\
class ShoutTests : YeetTest {
    - (void) testShout {
        [self assert:(["a" shout] == "A")];
    }
}
"""
root = project({"tests/ShoutTests.yeet": TESTS, WAD: STRINGS,
                "src/Sign.yeet": "import Alice.Strings: Banner;\nclass Sign {\n    Banner b;\n}\n"})
try:
    eq("`yeet test` builds check it too (the wad is loaded by a src/ file)",
       [(i.line, i.hint) for i in issues_of(root, entries=("tests/ShoutTests.yeet",), testing=True)],
       [(3, "add: import Alice.Strings: String+Shouting;")])
finally:
    shutil.rmtree(root, ignore_errors=True)

TOOLS = "vendor/local/Bob.Tools/src/Tools.yeet"
root = project({"main.yeet": "import Alice.Strings: Banner;\nimport Bob.Tools: Tool;\n" + MAIN_CLASS, WAD: STRINGS,
                TOOLS: "class Tool {\n    - (String) go:(String)s { return [s shout]; }\n}\n"})
try:
    eq("a wad using another wad's extension needs the import in its own file",
       described(issues_of(root)),
       [("Tools.yeet", 2, "'shout' is an extension on String from Alice.Strings, which this file doesn't import",
         "add: import Alice.Strings: String+Shouting;")])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "import Bob.Tools: Tool;\n" + MAIN_CLASS,
                "src/Ext.yeet": "extend String+Doubling {\n    - (Int) twice { return 2; }\n}\n",
                TOOLS: "class Tool {\n    - (Int) go:(String)s { return [s twice]; }\n}\n"})
try:
    eq("a wad reaching its app's extension is an error (D8)",
       [(i.message, i.hint) for i in issues_of(root)],
       [("'twice' is an extension on String declared by Test.Ext; a wad can't use its app's extensions",
         "move the extension into the wad, or don't call it from the wad")])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── the driver ───────────────────────────────────────────────────────────────
R.section("the driver")
root = project({"main.yeet": USES, WAD: STRINGS})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("`check` fails with the error box and the hint", rc == 1 and "import error" in out and
             "'shout' is an extension on String from Alice.Strings" in out and
             "add: import Alice.Strings: String+Shouting;" in out, out[-1500:])
    with open(os.path.join(root, "main.yeet"), "w") as f:
        f.write(USES.replace("import Alice.Strings: BigBanner;",
                             "import Alice.Strings: Banner+Metrics, BigBanner, String+Shouting;"))
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    cpp = open(os.path.join(root, "out.cpp")).read() if rc == 0 else ""
    R.record("with the imports it emits the extension calls", rc == 0 and "__ext_String_shout(" in cpp and
             "__ext_Banner_width(" in cpp, out[-1500:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── yeet migrate ─────────────────────────────────────────────────────────────
R.section("`yeet migrate` adds the entries")
root = project({"main.yeet": USES, WAD: STRINGS})
try:
    rc, out = yeetc(root, "migrate")
    text = open(os.path.join(root, "main.yeet")).read()
    eq("it merges the `Type+Category` entries into the file's import from the wad",
       text.split("\n")[0], "import Alice.Strings: Banner+Metrics, BigBanner, String+Shouting;")
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("... and the program then checks", rc == 0, out[-800:])
    rc, out = yeetc(root, "migrate", "--check")
    R.record("a second run changes nothing", rc == 0 and "0 would change" in out, out)
finally:
    shutil.rmtree(root, ignore_errors=True)

KEEP = """\
import Alice.Strings: Banner+Metrics, String+Shouting;

class App {
    + (void) main {
        Array ys = @[];
        String u = [[ys get:0] shout];
    }
}
"""
root = project({"main.yeet": KEEP, WAD: STRINGS})
try:
    yeetc(root, "migrate")
    eq("an entry only an unresolved send may use is kept; one nothing uses is dropped",
       open(os.path.join(root, "main.yeet")).read().split("\n")[0], "import Alice.Strings: String+Shouting;")
finally:
    shutil.rmtree(root, ignore_errors=True)

eq("single-file migration (test fixtures) keeps `Type+Category` entries as written",
   migrate.migrate_source("import Alice.Strings: String+Shouting;\n" + MAIN_CLASS).split("\n")[0],
   "import Alice.Strings: String+Shouting;")

# ── two wads, one selector (3-7b) ────────────────────────────────────────────
R.section("two wads add shout to String (3-7b: D10's clash rule)")
BOB = "vendor/local/Bob.Strings/src/Strings.yeet"
BOB_STRINGS = "extend String+Loud {\n    - (String) shout { return self ++ \"!\"; }\n}\n\nclass Horn {\n}\n"
BOTH = """\
import Alice.Strings: Banner{alice};
import Bob.Strings: Horn{bob};

class App {{
    + (void) main {{
        Banner b = [Banner initWithText:"x"];
        Horn h = [Horn init];
        String a = ["hi" shout];
    }}
}}
"""


def both(alice="", bob=""):
    return project({"main.yeet": BOTH.format(alice=alice, bob=bob), WAD: STRINGS, BOB: BOB_STRINGS})


def unmark(node):
    """Drop the receiver pass's marks (`_yeet_extension`) from an AST."""
    if isinstance(node, (list, tuple)):
        for e in node:
            unmark(e)
    elif hasattr(node, "__dataclass_fields__"):
        node.__dict__.pop("_yeet_extension", None)
        for f in node.__dataclass_fields__:
            unmark(getattr(node, f, None))


root = both(bob=", String+Loud")
try:
    eq("a send reaches the one its file imports", described(issues_of(root)), [])
    proj = yeetc_mod._load_project(root)
    b, _, _ = rr.resolve(proj, [os.path.join(root, "main.yeet")], False, REG)
    fu = next(f for f in b.files.values() if f.path.endswith("main.yeet"))
    eq("... attributed to Bob's", [(s.member.module, s.member.clash, s.member.choices)
                                   for s in fu.sends if s.selector == "shout"], [("Bob.Strings", None, None)])
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    cpp = open(os.path.join(root, "out.cpp")).read() if rc == 0 else ""
    R.record("... and codegen calls Bob's, while Alice's Banner calls its own",
             '::Yeet::Core::Value a = ::Bob::Strings::__ext_String_shout(::std::string("hi"));' in cpp
             and "return ::Alice::Strings::__ext_String_shout(" in cpp, out[-1500:])
    # A send the receiver pass didn't type: codegen applies the rule itself,
    # from the module and `Type+Category` entries of the declaration it is emitting.
    for f in b.files.values():
        unmark(f.program.declarations)
    prog = b.merged_program(yeetc_mod.topo_sort_declarations)
    cg = CppCodeGen()
    with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        cpp = cg.generate(prog)
    R.record("... and codegen's own rule, for a send the pass didn't type, picks the same",
             '::Yeet::Core::Value a = ::Bob::Strings::__ext_String_shout(::std::string("hi"));' in cpp
             and "return ::Alice::Strings::__ext_String_shout(" in cpp)
    yeetc(root, "migrate")
    eq("`yeet migrate` keeps the file's choice", open(os.path.join(root, "main.yeet")).read().split("\n")[:2],
       ["import Alice.Strings: Banner;", "import Bob.Strings: Horn, String+Loud;"])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = both(alice=", String+Shouting", bob=", String+Loud")
try:
    eq("two imported ones clash at the call site",
       described(issues_of(root)),
       [("main.yeet", 8, "'shout' is an extension on String from Alice.Strings and Bob.Strings, "
                         "and this file imports both", "import String's extension from only one of them in this file")])
    yeetc(root, "migrate")
    eq("... and `yeet migrate` leaves both for the file to choose",
       open(os.path.join(root, "main.yeet")).read().split("\n")[:2],
       ["import Alice.Strings: Banner, String+Shouting;", "import Bob.Strings: Horn, String+Loud;"])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = both()
try:
    eq("with none imported, the error names both",
       described(issues_of(root)),
       [("main.yeet", 8, "'shout' is an extension on String from Alice.Strings and Bob.Strings, "
                         "and this file imports neither", "add it from one of them, e.g. "
                                                          "import Alice.Strings: String+Shouting;")])
    yeetc(root, "migrate")
    eq("... and `yeet migrate` doesn't choose", open(os.path.join(root, "main.yeet")).read().split("\n")[:2],
       ["import Alice.Strings: Banner;", "import Bob.Strings: Horn;"])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── rule 5: a selector is unique per module+Type across categories ───────────
R.section("rule 5: selector unique per module+Type across categories")
DUP = """\
extend String+A {
    - (Int) foo { return 1; }
}

extend String+B {
    - (Int) foo { return 2; }
}
"""
root = project({"main.yeet": "import Alice.Dup: String+A;\n" + MAIN_CLASS,
                "vendor/local/Alice.Dup/src/Dup.yeet": DUP})
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    R.record("the same selector in two categories is still 'defined more than once in this module'",
             rc != 0 and "defined more than once" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── closures inside an extension method (regression) ─────────────────────────
# A closure's with:<...> list must be able to capture the enclosing extension
# method's parameters, exactly as in a class method. (Extension emission set up
# the scope and param types but not `_method_param_names`, so the capture check
# couldn't see them — a compile error on any `extend` method with such a closure.)
R.section("a closure in an extension method captures the method's parameters")
CLOS = """\
extend String+Fitting {
    - (Int) fit:(Int)maxLength {
        Int total = 0;
        Array#String xs = @[];
        [xs forEach:@(String)w with:<total, maxLength> do:{
            if (total < maxLength) {
                total = total + 1;
            }
        }];
        return total;
    }
}

class App {
    + (void) main {
        Int n = ["hi" fit:3];
    }
}
"""
root = project({"main.yeet": CLOS})
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    R.record("a with:<...> list may capture the extension method's parameter",
             rc == 0 and "isn't a local or parameter" not in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": CLOS.replace("with:<total, maxLength>", "with:<total>")})
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    R.record("... and the capture rule still fires for a parameter read but not captured",
             rc != 0 and "doesn't capture" in out and "maxLength" in out, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)


# ── `self` read as a value after being passed to a call ──
R.section("`self` in a String extension survives a callee that reads 8+ small strings")
# Platform handoff  ("self corrupted as rvalue after cross-wad send"):
# `[Grid cols:self]; return self;` returned one garbage character for names of
# ~6+ characters. The receiver was `const ::std::string& __self`, bound through
# Value::operator const std::string& — for an inline (<= 14 byte) string that is
# a reference into the lane's str() scratch ring, which rotates every kStrScratch
# (8) small-string reads; a per-character callee rotated it past `self`. The
# cross-wad send was incidental (same-wad reproduces); heap-length (> 14 byte)
# strings never went through the ring. The receiver is a Value now. This case
# pins all four cells: {inline, heap-length} x {same-wad, cross-wad}, direct vs
# capture-first, with a callee that makes one str() read per character.
SELF_RVALUE_WAD = "vendor/local/Term.Grid/src/Grid.yeet"
SELF_RVALUE_GRID = """\
class Grid {
    + (Array#String) cols:(String)s {
        Array#String out = @[];
        repeat [s length] as i { [out append:[s charAt:i]]; }
        return out;
    }
}
"""
SELF_RVALUE_EXT = """\
import Term.Grid: Grid;
extend String+Tx {
    - (String) afterGrid { Array#String c = [Grid cols:self]; return self; }
    - (String) afterGridCopy { String s = self; Array#String c = [Grid cols:s]; return s; }
    - (String) afterLocal { Array#String c = [Local cols:self]; return self; }
    - (String) afterGridConcat { Array#String c = [Grid cols:self]; return "<" ++ self ++ ">"; }
    - (Int) lengthAfterGrid { Array#String c = [Grid cols:self]; return [self length]; }
}
class Local {
    + (Array#String) cols:(String)s {
        Array#String out = @[];
        repeat [s length] as i { [out append:[s charAt:i]]; }
        return out;
    }
}
"""
SELF_RVALUE_MAIN = """\
import Test.Ext: String+Tx;
class App {
    + (String) disp:(String)nm { return ("> " ++ nm ++ "/"); }
    + (void) main {
        ConsoleStream out = [Console stdout];
        String inl = [App disp:"_targets"];
        String heap = [App disp:"_targets_are_long_enough"];
        [out writeLine:[inl afterGrid]];
        [out writeLine:[inl afterGridCopy]];
        [out writeLine:[inl afterLocal]];
        [out writeLine:[inl afterGridConcat]];
        [out writeLine:[[inl lengthAfterGrid] toString]];
        [out writeLine:[heap afterGrid]];
        [out writeLine:[heap afterGridCopy]];
        [out writeLine:[heap afterLocal]];
        [out writeLine:[heap afterGridConcat]];
        [out writeLine:[[heap lengthAfterGrid] toString]];
    }
}
"""
root = project({"main.yeet": SELF_RVALUE_MAIN, "src/String+Tx.yeet": SELF_RVALUE_EXT,
                SELF_RVALUE_WAD: SELF_RVALUE_GRID})
try:
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
    cpp = open(os.path.join(root, "out.cpp")).read() if rc == 0 else ""
    R.record("a String extension's receiver is the Value itself, not `const ::std::string&`",
             rc == 0 and "__ext_String_afterGrid(::Yeet::Core::Value __self)" in cpp
             and "const ::std::string& __self" not in cpp, out[-1200:])
    rc, out = yeetc(root, "build", "main.yeet")
    binary = os.path.join(root, "main")
    R.record("the self-as-rvalue program builds", rc == 0 and os.path.exists(binary), out[-1500:])
    if os.path.exists(binary):
        run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
        got = run.stdout.splitlines()
        inl, heap = "> _targets/", "> _targets_are_long_enough/"
        want = [inl, inl, inl, "<" + inl + ">", "11", heap, heap, heap, "<" + heap + ">", "27"]
        R.record("`self` reads back intact after a cross-wad per-character callee (inline string)",
                 got[:1] == want[:1], f"stdout={run.stdout!r} stderr={run.stderr[-300:]!r}")
        R.record("... identically to the capture-first form", got[1:2] == want[1:2], repr(got))
        R.record("... and after a same-wad callee (the wad boundary was incidental)", got[2:3] == want[2:3], repr(got))
        R.record("... as a concatenation operand and as a `.length` read", got[3:5] == want[3:5], repr(got))
        R.record("a heap-length receiver (> 14 bytes) is unchanged in every form", got[5:] == want[5:], repr(got))
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
