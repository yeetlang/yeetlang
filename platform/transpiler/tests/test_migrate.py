#!/usr/bin/env python3
"""
test_migrate.py — `yeet migrate`, steps 1c-1 (renames, §11, Q10), 1c-2 (named imports),
3-8a (Bytes joined Core: its imports go) and 3-10 (a project's own native modules).

  * renames MessageBus/MessageBusMessage/MessageHandler/Responder to their
    ControlBus names, in code and comments but never inside string literals;
  * `import Messaging;` / `import Net;` become `import ControlBus;` / `import Sockets;`;
  * `handleMessage:(String)t payload:(String)p` becomes `handlePacket:(ControlBusPacket)packet`
    with `String t = packet.key;` etc. inserted only for the names the body uses;
  * a project's own type of an old name is left alone;
  * it is idempotent, `--check` changes nothing and exits 1, vendor/ is skipped,
    and so is extern/interfaces/ (declarations for readers, which no build
    compiles: a wad's import of its own native module stays);
  * a migrated program emits exactly the C++ of the same program written by hand
    against the new names.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import os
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
from transpiler import migrate

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
R = Reporter("Migrate               (1c, 3-8a, 3-10: `yeet migrate` renames, handlePacket, named imports)")


def eq(name, got, want):
    R.record(name, got == want, f"got:\n{got}\nwant:\n{want}")


def mig(src, declared=frozenset()):
    return migrate.rename_pass(src, declared)[0]


# ── names ────────────────────────────────────────────────────────────────────
R.section("names, imports, strings and comments")

eq("type names in code are renamed",
   mig("Responder r = [MessageBus subscribe:@(MessageBusMessage)m do:{ }];\nclass H <MessageHandler> { }\n"),
   "Subscription r = [ControlBus subscribe:@(ControlBusPacket)m do:{ }];\nclass H <PacketHandler> { }\n")
eq("old-form imports are renamed", mig("import Messaging;\nimport Net;\nimport UI;\n"),
   "import ControlBus;\nimport Sockets;\nimport UI;\n")
eq("qualified Messaging path is renamed", mig("import Yeet.Foundation.Messaging: MessageBus;\n"),
   "import Yeet.Foundation.ControlBus: ControlBus;\n")
eq("`Net` and `Messaging` outside an import line are not touched",
   mig("String Net = \"a\";\nInt Messaging = 1;\n"), "String Net = \"a\";\nInt Messaging = 1;\n")
# TERM-2: the Console terminal statics moved onto the streams.
eq("Console terminal statics move to the stream ([Console stdout].width, [[Console stdin] enableRawMode])",
   mig("Int w = [Console terminalWidth];\nInt h = [ Console terminalHeight ];\nBool r = [Console enableRawMode];\n[Console disableRawMode];\n"),
   "Int w = [Console stdout].width;\nInt h = [Console stdout].height;\nBool r = [[Console stdin] enableRawMode];\n[[Console stdin] disableRawMode];\n")
eq("... not in strings or comments", mig('String s = "[Console terminalWidth]"; // [Console enableRawMode]\n'),
   'String s = "[Console terminalWidth]"; // [Console enableRawMode]\n')
eq("string literals are left alone", mig('[out writeLine:"MessageBus fired"];\n'),
   '[out writeLine:"MessageBus fired"];\n')
eq("escaped quotes don't end a string early", mig('String s = "a \\" MessageBus";\n'),
   'String s = "a \\" MessageBus";\n')
eq("interpolated strings: text kept, code inside {} renamed",
   mig('String s = $"MessageBus {[MessageBus logCount]}";\n'),
   'String s = $"MessageBus {[ControlBus logCount]}";\n')
eq("line and block comments are renamed",
   mig("// the MessageBus key\n/* a Responder */ Int x = 1;\n"),
   "// the ControlBus key\n/* a Subscription */ Int x = 1;\n")
eq("`//` inside a string is not a comment",
   mig('String u = "http://MessageBus";\n'), 'String u = "http://MessageBus";\n')
eq("longer names win (MessageBusMessage is not MessageBus + Message)",
   mig("MessageBusMessage m;\n"), "ControlBusPacket m;\n")
eq("a name the project declares itself is left alone",
   mig("class Responder { }\nResponder r = [Responder init];\nMessageBus x;\n", {"Responder"}),
   "class Responder { }\nResponder r = [Responder init];\nControlBus x;\n")
eq("declared_names finds classes, protocols, enums (not inside strings)",
   migrate.declared_names(["class A { }\nprotocol B { }\nenum C { x }\nString s = \"class D\";\n"]),
   {"A", "B", "C"})

# ── handleMessage:payload: → handlePacket: ────────────────────────────────────
R.section("handleMessage:payload: → handlePacket:")

eq("both parameters used: both inserted, body unchanged",
   mig("    - (void) handleMessage:(String)topic payload:(String)payload {\n"
       "        [log append:(topic ++ payload)];\n    }\n"),
   "    - (void) handlePacket:(ControlBusPacket)packet {\n"
   "        String topic = packet.key;\n        String payload = packet.payload;\n"
   "        [log append:(topic ++ payload)];\n    }\n")
eq("only the parameter the body uses is inserted",
   mig("- (void) handleMessage:(String)t payload:(String)p {\n    [x add:p];\n}\n"),
   "- (void) handlePacket:(ControlBusPacket)packet {\n    String p = packet.payload;\n    [x add:p];\n}\n")
eq("empty body: nothing inserted",
   mig("- (void) handleMessage:(String)topic payload:(String)payload { }\n"),
   "- (void) handlePacket:(ControlBusPacket)packet { }\n")
eq("one-line body: inserted on the same line",
   mig("- (void) handleMessage:(String)a payload:(String)b { [x add:b]; }\n"),
   "- (void) handlePacket:(ControlBusPacket)packet { String b = packet.payload; [x add:b]; }\n")
eq("a name in a string or comment doesn't count as a use",
   mig("- (void) handleMessage:(String)a payload:(String)b {\n    // a\n    [x add:\"a\"];\n}\n"),
   "- (void) handlePacket:(ControlBusPacket)packet {\n    // a\n    [x add:\"a\"];\n}\n")
eq("a body that already uses `packet` gets another parameter name",
   mig("- (void) handleMessage:(String)a payload:(String)b {\n    Int packet = 1;\n    [x add:b];\n}\n"),
   "- (void) handlePacket:(ControlBusPacket)packet_ {\n    String b = packet_.payload;\n"
   "    Int packet = 1;\n    [x add:b];\n}\n")
eq("nested braces: the whole body is searched",
   mig("- (void) handleMessage:(String)t payload:(String)p {\n    if (true) {\n        [x add:t];\n    }\n}\n"),
   "- (void) handlePacket:(ControlBusPacket)packet {\n    String t = packet.key;\n"
   "    if (true) {\n        [x add:t];\n    }\n}\n")
_, notes = migrate.rename_pass("[h handleMessage:\"a\" payload:\"b\"];\n")
R.record("other uses of handleMessage: are reported, not rewritten",
         any("handleMessage: left as is" in n for n in notes), str(notes))

src = ("import Messaging;\nclass H <MessageHandler> {\n    - (void) handleMessage:(String)t payload:(String)p {\n"
       "        [MessageBus publish:t payload:p];\n    }\n}\n")
once = mig(src)
eq("idempotent: a second run changes nothing", mig(once), once)

# ── the command ──────────────────────────────────────────────────────────────
R.section("yeetc migrate")


def project(files):
    root = tempfile.mkdtemp(prefix="migrate_")
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def yeetc(root, *args):
    r = subprocess.run([sys.executable, YEETC, *args], cwd=root, capture_output=True, text=True, timeout=120)
    return r.returncode, r.stdout + r.stderr


OLD = ('import Messaging;\n'
       '// Records every packet.\n'
       'class Rec <MessageHandler> {\n'
       '    MutableString sink;\n'
       '    - initWithSink:(MutableString)s { self.sink = s; }\n'
       '    - (void) handleMessage:(String)topic payload:(String)payload {\n'
       '        [self.sink append:(topic ++ "=" ++ payload)];\n'
       '    }\n'
       '}\n'
       'class App {\n'
       '    + (void) main {\n'
       '        MutableString m = [MutableString init];\n'
       '        Rec r = [Rec initWithSink:m];\n'
       '        [MessageBus subscribe:"t" handler:r];\n'
       '        Responder s = [MessageBus subscribe:@(MessageBusMessage)msg with:<m> do:{ [m append:msg.key]; }];\n'
       '        [MessageBus publish:"t" payload:"x"];\n'
       '    }\n'
       '}\n')
NEW = ('import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, PacketHandler, Subscription;\n'
       '// Records every packet.\n'
       'class Rec <PacketHandler> {\n'
       '    MutableString sink;\n'
       '    - initWithSink:(MutableString)s { self.sink = s; }\n'
       '    - (void) handlePacket:(ControlBusPacket)packet {\n'
       '        String topic = packet.key;\n'
       '        String payload = packet.payload;\n'
       '        [self.sink append:(topic ++ "=" ++ payload)];\n'
       '    }\n'
       '}\n'
       'class App {\n'
       '    + (void) main {\n'
       '        MutableString m = [MutableString init];\n'
       '        Rec r = [Rec initWithSink:m];\n'
       '        [ControlBus subscribe:"t" handler:r];\n'
       '        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<m> do:{ [m append:msg.key]; }];\n'
       '        [ControlBus publish:"t" payload:"x"];\n'
       '    }\n'
       '}\n')
VENDORED = "import Messaging;\nclass W { }\n"

root = project({"yeet.json": '{ "name": "m", "namespace": "Test.Migrate" }\n', "main.yeet": OLD,
                "vendor/local/Alice/W/src/W.yeet": VENDORED})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("before: `check` fails on the old module with a migrate hint",
             rc == 1 and "renamed to ControlBus" in out and "yeet migrate" in out, out[-600:])
    rc, out = yeetc(root, "migrate", "--check")
    R.record("--check exits 1 when files would change", rc == 1 and "would update" in out, out)
    R.record("... and changes nothing", open(os.path.join(root, "main.yeet")).read() == OLD)
    rc, out = yeetc(root, "migrate")
    R.record("migrate (no PATH) updates the project", rc == 0 and "updated main.yeet" in out, out)
    eq("the migrated file is the hand-written new-name program", open(os.path.join(root, "main.yeet")).read(), NEW)
    rc, out = yeetc(root, "migrate", "--check")
    R.record("--check after migrating: exit 0, nothing to do", rc == 0 and "0 would change" in out, out)
    rc, out = yeetc(root, "emit", "main.yeet", "-o", "a.cpp")
    R.record("the migrated program transpiles", rc == 0, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"yeet.json": '{ "name": "m", "namespace": "Test.Migrate" }\n', "main.yeet": OLD,
                "vendor/local/Alice/W/src/W.yeet": VENDORED})
try:
    yeetc(root, "migrate")
    eq("vendor/ (third-party wads) is never rewritten",
       open(os.path.join(root, "vendor/local/Alice/W/src/W.yeet")).read(), VENDORED)
finally:
    shutil.rmtree(root, ignore_errors=True)

outs = []
for text in (migrate.migrate_source(OLD), NEW):
    root = project({"main.yeet": text})
    try:
        rc, out = yeetc(root, "emit", "main.yeet", "-o", "out.cpp")
        outs.append(open(os.path.join(root, "out.cpp")).read().replace(root, "<ROOT>") if rc == 0 else None)
    finally:
        shutil.rmtree(root, ignore_errors=True)
R.record("migrated and hand-written programs emit identical C++", outs[0] is not None and outs[0] == outs[1])


# ── 1c-2: named imports ──────────────────────────────────────────────────────
R.section("1c-2: imports become named, per file")

from transpiler.registry import Registry  # noqa: E402
REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)
parse = migrate._parser()


def needed(src, own=frozenset(), wads=None):
    return migrate.needed_imports(parse(src), REG, set(own), wads or {})


eq("each used name under its module's path; prelude names need nothing",
   needed("import UI;\nimport OS;\nimport Text;\nclass A {\n    + (void) main {\n"
          "        Window w = [Window initWithTitle:\"t\" width:1 height:1];\n"
          "        String p = [Path join:\"a\" with:\"b\"];\n        StringBuilder sb = [StringBuilder init];\n"
          "        Date d = [Date now];\n    }\n}\n"),
   {"Yeet.Graphics.UI": [("Window", None)], "Yeet.Foundation.OS": [("Path", None)],
    "Yeet.Foundation.Time": [("Date", None)]})
eq("a module imported but never named is dropped (value-only use)",
   needed("import Bitmap;\nimport Bytes;\nclass A {\n    + (void) f:(Bitmap)b {\n        const x = [b toBytes];\n    }\n}\n"),
   {"Yeet.Graphics.Bitmap": [("Bitmap", None)]})
eq("the project's own types are not imported, even when a module exports the name",
   needed("import Timer;\nclass A {\n    Timer t;\n}\n", own={"Timer", "A"}), {})
eq("Yeet.Testing names need no import (prelude under `yeet test`)",
   needed("import Testing;\nclass ATests : YeetTest {\n}\n"), {})
eq("closure parameter types, catch types and superclasses count",
   needed("class A : UIElement {\n    - (void) f {\n        try { } catch:(NetworkException)e { Bool caught = true; }\n"
          "        [ControlBus subscribe:@(ControlBusPacket)m do:{ }];\n    }\n}\n"),
   {"Yeet.Graphics.UI": [("UIElement", None)], "Yeet.Net.HTTP": [("NetworkException", None)],
    "Yeet.Foundation.ControlBus": [("ControlBus", None), ("ControlBusPacket", None)]})
eq("an alias is kept",
   needed("import Yeet.Graphics.UI: Button as B;\nclass A {\n    B b;\n}\n"),
   {"Yeet.Graphics.UI": [("Button", "B")]})
eq("names from a wad are imported from the wad's namespace",
   needed("import Alice.Charts;\nclass A {\n    Plot p;\n}\n", wads={"Plot": ["Alice.Charts"]}),
   {"Alice.Charts": [("Plot", None)]})
eq("render: sorted by path, names sorted, `as` kept",
   migrate.render_imports({"Yeet.Graphics.UI": [("Button", "B"), ("Window", None)],
                           "Yeet.Foundation.OS": [("File", None)]}),
   ["import Yeet.Foundation.OS: File;", "import Yeet.Graphics.UI: Button as B, Window;"])
long = migrate.render_imports({"Yeet.Graphics.UI": [(f"Name{i:02d}", None) for i in range(20)]})
R.record("render: a list longer than 120 columns wraps with a 4-space continuation",
         len(long) > 1 and all(len(x) <= 120 for x in long) and long[1].startswith("    ")
         and long[-1].endswith(";"), str(long))
R.record("render: wrapped imports parse back to the same names",
         [n.name for n in parse("\n".join(long) + "\nclass A {\n}\n").imports[0].names]
         == [f"Name{i:02d}" for i in range(20)])

eq("rewrite: imports replaced in place, every include dropped (M5)",
   migrate.rewrite_imports("// head\nimport UI;\nimport Text;\n\ninclude src/A;\ninclude lib/B;\n\nclass X {\n}\n",
                           ["import Yeet.Graphics.UI: Window;"]),
   "// head\nimport Yeet.Graphics.UI: Window;\n\nclass X {\n}\n")
eq("rewrite: a file left with no imports loses the import lines and the blank after them",
   migrate.rewrite_imports("// head\n\nimport Text;\n\nclass X {\n}\n", []),
   "// head\n\nclass X {\n}\n")
eq("rewrite: a file with no imports gets the block before its first code line",
   migrate.rewrite_imports("// head\n\nclass X {\n}\n", ["import Yeet.Foundation.OS: File;"]),
   "// head\n\nimport Yeet.Foundation.OS: File;\n\nclass X {\n}\n")
eq("rewrite: a trailing comment on an import line is kept",
   migrate.rewrite_imports("import OS; // files\nclass X {\n}\n", ["import Yeet.Foundation.OS: File;"]),
   "files\nimport Yeet.Foundation.OS: File;\nclass X {\n}\n".replace("files", "// files"))
eq("rewrite: `import` inside a string or comment is not a statement",
   migrate.rewrite_imports('// import UI;\nimport OS;\nclass X {\n    String s = "import UI;";\n}\n',
                           ["import Yeet.Foundation.OS: File;"]),
   '// import UI;\nimport Yeet.Foundation.OS: File;\nclass X {\n    String s = "import UI;";\n}\n')
eq("strip_includes: the statements are blanked (line numbers kept) and their paths returned",
   migrate.strip_includes("import OS;\ninclude src/A;\nclass X {\n}\ninclude B;\n"),
   ("import OS;\n\nclass X {\n}\n\n", ["src/A", "B"]))

YJ = '{ "name": "p", "namespace": "Test.Mig" }\n'
root = project({
    "yeet.json": YJ,
    "main.yeet": ("// app\nimport OS;\nimport Data;\nimport Text;\n\ninclude src/Store;\n\n"
                  "class App {\n    + (void) main {\n        Store s = [Store init];\n        [Deep go];\n"
                  "        [[Console stdout] writeLine:[File readAll:\"x\"]];\n    }\n}\n"),
    "src/Store.yeet": "import Data;\nclass Store {\n    DataTree t;\n    Sibling? s;\n}\n",
    "src/Sibling.yeet": "class Sibling {\n}\n",
    "src/Util/Deep.yeet": "class Deep {\n    + (void) go { }\n}\n",
    "tests/StoreTests.yeet": "import Testing;\nimport Data;\nclass StoreTests : YeetTest {\n"
                             "    - (void) testX {\n        Store s = [Store init];\n    }\n}\n",
    "vendor/local/Alice.W/yeet.json": '{ "name": "w", "namespace": "Alice.W" }\n',
    "vendor/local/Alice.W/src/W.yeet": "import OS;\nclass W { }\n",
})
try:
    rc, out = yeetc(root, "migrate")
    R.record("project: migrate succeeds", rc == 0, out)
    eq("project: the entry file gets named imports; the include goes; a folder namespace is imported by its path",
       open(os.path.join(root, "main.yeet")).read(),
       "// app\nimport Test.Mig: Store;\nimport Test.Mig.Util: Deep;\nimport Yeet.Foundation.OS: File;\n\n"
       "class App {\n    + (void) main {\n        Store s = [Store init];\n        [Deep go];\n"
       "        [[Console stdout] writeLine:[File readAll:\"x\"]];\n    }\n}\n")
    eq("project: a src/ file imports its sibling in the same namespace (M1)",
       open(os.path.join(root, "src/Store.yeet")).read(),
       "import Test.Mig: Sibling;\nimport Yeet.Foundation.Data: DataTree;\nclass Store {\n    DataTree t;\n    Sibling? s;\n}\n")
    eq("project: a test file imports what it exercises (Testing is prelude)",
       open(os.path.join(root, "tests/StoreTests.yeet")).read(),
       "import Test.Mig: Store;\nclass StoreTests : YeetTest {\n    - (void) testX {\n        Store s = [Store init];\n    }\n}\n")
    eq("project: vendor/ untouched", open(os.path.join(root, "vendor/local/Alice.W/src/W.yeet")).read(),
       "import OS;\nclass W { }\n")
    rc, out = yeetc(root, "migrate", "--check")
    R.record("project: idempotent (--check finds nothing after migrating)", rc == 0 and "0 would change" in out, out)
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("project: the migrated program checks clean", rc == 0, out[-600:])
    rc, out = yeetc(root, "test")
    R.record("project: the migrated tests build (`yeet test` resolves)", "StoreTests" in out and "error" not in out.lower()
             or rc == 0, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"yeet.json": YJ,
                "main.yeet": "include extra/Helper;\nclass App {\n    + (void) main {\n        [Helper go];\n    }\n}\n",
                "extra/Helper.yeet": "class Helper {\n    + (void) go { }\n}\n"})
try:
    rc, out = yeetc(root, "migrate")
    eq("an included file outside src/ is no longer part of the build: the include goes",
       open(os.path.join(root, "main.yeet")).read(),
       "class App {\n    + (void) main {\n        [Helper go];\n    }\n}\n")
    R.record("... and migrate says to move it under src/ (§11.2, the author's call)",
             "'Helper' is used but no namespace of the build declares it" in out and "under src/" in out, out)
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"yeet.json": YJ,
                "main.yeet": "import Alice.Charts;\nclass App {\n    + (void) main {\n        Int n = [Plot points];\n    }\n}\n",
                "vendor/local/Alice.Charts/yeet.json": '{ "name": "charts", "namespace": "Alice.Charts" }\n',
                "vendor/local/Alice.Charts/src/Plot.yeet": "class Plot {\n    + (Int) points { return 3; }\n}\n"})
try:
    yeetc(root, "migrate")
    eq("wad: the old form becomes a named import of what the file uses",
       open(os.path.join(root, "main.yeet")).read(),
       "import Alice.Charts: Plot;\nclass App {\n    + (void) main {\n        Int n = [Plot points];\n    }\n}\n")
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("wad: the migrated program checks clean", rc == 0, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"a.yeet": "import UI;\ninclude Models/M;\nclass App {\n    + (void) main {\n        M m = [M init];\n"
                          "        Label l = [Label initWithText:\"x\"];\n    }\n}\n",
                "Models/M.yeet": "import OS;\nclass M {\n    + (void) f { [OS sleepMs:1]; }\n}\n",
                "bad.yeet": "class {{ns}} {\n}\n"})
try:
    rc, out = yeetc(root, "migrate", root)
    eq("scripts (no yeet.json): the include goes, imports are named",
       open(os.path.join(root, "a.yeet")).read(),
       "import Yeet.Graphics.UI: Label;\nclass App {\n    + (void) main {\n        M m = [M init];\n"
       "        Label l = [Label initWithText:\"x\"];\n    }\n}\n")
    R.record("scripts: a type the script got through the include is reported (a multi-file program is a package, M14)",
             "'M' is used but no namespace of the build declares it" in out, out)
    eq("scripts: the formerly included file is migrated as a script of its own",
       open(os.path.join(root, "Models/M.yeet")).read(),
       "import Yeet.Foundation.OS: OS;\nclass M {\n    + (void) f { [OS sleepMs:1]; }\n}\n")
    R.record("a file that doesn't parse is reported and left alone",
             "bad.yeet: imports left as is: does not parse" in out
             and open(os.path.join(root, "bad.yeet")).read() == "class {{ns}} {\n}\n", out)
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"yeet.json": YJ, "main.yeet": "class App {\n    + (void) main { }\n}\n",
                "tests/LogTests.yeet": "import Logging;\nclass LogTests : YeetTest {\n    Logger l;\n}\n",
                "excluded/Old.yeet": "class Logger {\n}\n"})
try:
    yeetc(root, "migrate")
    eq("builds follow the toolchain: a class in a file outside the test build doesn't hide a stdlib name",
       open(os.path.join(root, "tests/LogTests.yeet")).read(),
       "import Yeet.Foundation.Logging: Logger;\nclass LogTests : YeetTest {\n    Logger l;\n}\n")
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── 3-8a: Bytes joined Core, so its imports go ─────────────────────────────
R.section("3-8a: Bytes is in the prelude; `yeet migrate` drops its imports")
root = project({"yeet.json": YJ, "main.yeet": (
    "import Yeet.Foundation.Bytes: Bytes;\nimport Yeet.Foundation: Bytes, File;\n\n"
    "class App {\n    + (void) main {\n        Bytes b = [Bytes empty];\n"
    "        Bool e = [File exists:\"/\"];\n    }\n}\n")})
try:
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("before: `check` fails on the old module, pointing at migrate",
             rc == 1 and "module 'Yeet.Foundation.Bytes' is gone" in out and "yeet migrate" in out, out[-600:])
    yeetc(root, "migrate")
    eq("the module's import goes, and Bytes leaves the package import",
       open(os.path.join(root, "main.yeet")).read(),
       "import Yeet.Foundation.OS: File;\n\nclass App {\n    + (void) main {\n        Bytes b = [Bytes empty];\n"
       "        Bool e = [File exists:\"/\"];\n    }\n}\n")
    rc, out = yeetc(root, "check", "main.yeet")
    R.record("... and the program then checks", rc == 0, out[-600:])
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("3-10: a project's own native modules; extern/interfaces/ is not a source")
GIZMO = ("import Bob.Gizmo.Counter: Counter;\n\nclass Gizmo {\n    + (Int) five {\n"
         "        return [Counter add:2 to:3];\n    }\n}\n")
MANIFEST = ('{ "module": "Bob.Gizmo.Counter", "path": "Bob.Gizmo.Counter", "version": "0.1.0", "contract": "1.1",\n'
            '  "exports": ["Counter"],\n'
            '  "cpp": { "header": "bob_gizmo_counter.h", "sources": [], "lib": "bob_gizmo_counter" },\n'
            '  "build": { "dependencies": ["yeet_core"] },\n'
            '  "types": { "Counter": { "cpp": "::Bob::Gizmo::Counter::Counter", "form": "value" } },\n'
            '  "routing": [ { "receiver_type": "Counter", "receiver_form": "static", "selectors": [\n'
            '    { "selector": "add:to:", "param_types": ["Int", "Int"],\n'
            '      "call": "::Bob::Gizmo::Counter::Counter::add({0}, {1})", "returns": "Int" } ] } ] }\n')
root = project({"yeet.json": '{ "name": "gizmo", "namespace": "Bob.Gizmo", "version": "0.1.0" }\n',
                "src/Gizmo.yeet": GIZMO,
                "extern/manifests/counter.manifest.json": MANIFEST,
                "extern/interfaces/Counter.yeet": "protocol Counter {\n    +(Int) add:(Int)a to:(Int)b\n}\n"})
try:
    rc, out = yeetc(root, "migrate", "--check")
    R.record("a wad whose code imports its own native module needs nothing (it was skipped: the import "
             "wasn't found)", rc == 0 and "0 would change" in out and "skipped" not in out, out[-600:])
    R.record("... and its extern/interfaces/ isn't scanned (the protocol Counter there would make the import "
             "look redundant; the three scanned are the source, yeet.json and the manifest — the fields pass, P3b)",
             "Counter.yeet" not in out and "4 file(s) scanned" not in out
             and "3 file(s) scanned" in out, out[-600:])
    yeetc(root, "migrate")
    eq("... so the import stays", open(os.path.join(root, "src", "Gizmo.yeet")).read(), GIZMO)
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("P3b: the fields pass — yeet.json wad.dependencies, the manifests' contract 1.1 names")
OLD_MANIFEST = MANIFEST.replace('"contract": "1.1"', '"contract": "1.0"') \
                       .replace('"build": { "dependencies": ["yeet_core"] }',
                                '"build": { "deps": ["yeet_core"], "sys_libs": [], "sys_headers": [] }')
OLD_PROJECT = ('{\n  "name": "gizmo",\n  "namespace": "Bob.Gizmo",\n  "version": "0.1.0",\n'
               '  "dependencies": { "Alice.Charts": { "source": "git+https://x/charts.git", "ref": "v1" } }\n}\n')
root = project({"yeet.json": OLD_PROJECT, "src/Gizmo.yeet": GIZMO,
                "extern/manifests/counter.manifest.json": OLD_MANIFEST})
try:
    rc, out = yeetc(root, "check", "src/Gizmo.yeet")
    R.record("before: the build refuses the old spellings", rc == 1 and "yeet migrate" in out, out[-400:])
    rc, out = yeetc(root, "migrate", "--check")
    R.record("--check names both files and what moves, exits 1, and skips the imports pass",
             rc == 1 and "would update yeet.json: dependencies → wad.dependencies" in out
             and "would update extern/manifests/counter.manifest.json: build.deps → build.dependencies; "
                 "build.sys_libs → build.system_libraries; build.sys_headers → build.system_headers; "
                 "contract 1.0 → 1.1" in out
             and "imports pass is skipped" in out and "2 would change" in out, out[-900:])
    eq("... and changed nothing", open(os.path.join(root, "yeet.json")).read(), OLD_PROJECT)
    rc, out = yeetc(root, "migrate")
    R.record("migrate rewrites both, then runs the imports pass", rc == 0 and "updated yeet.json" in out
             and "updated extern/manifests/counter.manifest.json" in out and "2 changed" in out, out[-900:])
    eq("the project file: wad.dependencies, two-space indent",
       open(os.path.join(root, "yeet.json")).read(),
       '{\n  "name": "gizmo",\n  "namespace": "Bob.Gizmo",\n  "version": "0.1.0",\n  "wad": {\n'
       '    "dependencies": {\n      "Alice.Charts": {\n        "source": "git+https://x/charts.git",\n'
       '        "ref": "v1"\n      }\n    }\n  }\n}\n')
    eq("the manifest: the new names in the old formatting, contract 1.1",
       open(os.path.join(root, "extern", "manifests", "counter.manifest.json")).read(),
       MANIFEST.replace('"build": { "dependencies": ["yeet_core"] }',
                        '"build": { "dependencies": ["yeet_core"], "system_libraries": [], "system_headers": [] }'))
    rc, out = yeetc(root, "check", "src/Gizmo.yeet")
    R.record("after: the build accepts the project", rc == 0, out[-400:])
    rc, out = yeetc(root, "migrate", "--check")
    R.record("... and a second --check has nothing to do", rc == 0 and "0 would change" in out, out[-400:])
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
