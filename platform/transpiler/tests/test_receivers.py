#!/usr/bin/env python3
"""
test_receivers.py — receiver-type resolution, step 2-2 (imports design D10, §0.7).

Every message send and dot access is tagged with its receiver's type and the
member it reaches — kind, declaring module, owner type, selector — or recorded
as unresolved with a reason. Nothing is reported to the user yet.

  * receivers typed from literals, locals (block-scoped, with codegen's
    redeclaration rule), constants, parameters, closure parameters, captures,
    `catch` bindings, `repeat` indexes, `match` bindings, properties (stored,
    computed, class constants), `self` / `super`, typed collections, and the
    declared results of methods, extensions and enum methods;
  * members attributed to their declaring module: own-module classes and
    extensions, a wad's classes and extensions (walking superclasses), stdlib
    built-ins (the module that exports the type), constructors, class methods;
  * unresolved sends carry a reason and never raise — this is the ANALYSIS layer's
    guarantee (it lets tooling report unresolved sends without blowing up). Codegen is
    separate: it MAY reject one narrow unresolved shape, a send to an untyped-`Array`
    element (`[[s split:":"] at:0] ...`), with a located CodeGenError
    naming the fix. So the attribution test below still records that send softly, while
    the oracle expects codegen to reject it (the Oracle swallows exactly that one error);
  * the oracle: on every build in the repo the pass and codegen's own inference
    agree on each receiver both resolve, and every extension call codegen emits
    is attributed to that extension; the driver runs the pass on every build.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import collections
import io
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
sys.path.insert(0, _HERE)
sys.path.insert(0, os.path.join(_TRANSPILER, "tools"))
from _report import Reporter
from transpiler.registry import Registry
import receiver_report as rr

YEETC = os.path.join(_TRANSPILER, "yeetc.py")
REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)
R = Reporter("Receivers             (2-2: receiver types, member attribution)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def project(files, namespace="Test.Receivers"):
    root = tempfile.mkdtemp(prefix="receivers_")
    files = dict({"yeet.json": '{ "name": "t", "namespace": "%s" }\n' % namespace}, **files)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def build_of(root, entries=("main.yeet",), testing=False):
    from transpiler import yeetc
    proj = yeetc._load_project(root)
    b, _, issues = rr.resolve(proj, [os.path.join(root, e) for e in entries], testing, REG)
    return b, issues, proj


def send_at(build, rel, marker, selector):
    """The send of `selector` on the line of `rel` that carries `// @marker`."""
    fu = next(fu for fu in build.files.values() if fu.path.endswith(rel))
    with open(fu.path) as f:
        lines = f.read().split("\n")
    line = next(i + 1 for i, text in enumerate(lines) if f"// @{marker}" in text)
    hits = [s for s in getattr(fu, "sends", []) if s.line == line and s.selector == selector]
    return hits[0] if hits else None


def shape(s):
    """(receiver, member kind, module, owner) — or (receiver, None, reason)."""
    if s is None:
        return None
    if s.member is None:
        return (s.recv, None, s.reason)
    return (s.recv, s.member.kind, s.member.module, s.member.owner)


WAD = """\
extend String+Shouting {
    - (Bool) isShout { return [self uppercased] == self; }
    - (String) shout { return [self uppercased]; }
}

class Banner {
    String text;
    - initWithText:(String)t { self.text = t; }
    - (String) render { return [self.text shout]; }              // @wad-own
}

class BigBanner : Banner {
    - initWithText:(String)t { self.text = t; }
}

extend Banner+Metrics {
    - (Int) width { return [self.text length]; }
}
"""

MAIN = """\
import Alice.Strings: Banner+Metrics, BigBanner, String+Shouting;
import Yeet.Foundation.OS: File;

enum Shape {
    circle: {
        Float radius;
    }
    point

    - (String) label { return "shape"; }
}

class Animal {
    String name;
    Array#String tags;
    const Int MAX = 3;
    computed String loud { get { return [self.name uppercased]; } }

    - initWithName:(String)n {
        self.name = n;
        self.tags = @[];
    }
    - (String) speak { return self.name; }
    - (Array#String) allTags { return self.tags; }
    + (Animal) named:(String)n { return [Animal initWithName:n]; }
    + (Animal) twice:(String)n { return [self named:n]; }                 // @self-static
    - (Int) visit:(Array#Animal)others {
        Int seen = 0;
        [others forEach:@(Animal)o with:<seen, self as host> do:{
            String hn = [host speak];                                     // @capture-self
            String on = [[o allTags] get:0];                              // @param-elem
        }];
        return seen;
    }
}

class Oops : Exception {
    String detail;
}

class Dog : Animal {
    - initWithName:(String)n { [super initWithName:n]; }                  // @super-init
    - (String) speak { return [[super speak] shout]; }                    // @super-speak
}

extend Animal+Greeting {
    - (String) greet { return [self speak]; }                             // @ext-self
    - (Animal) me { return self; }
}

class App {
    + (void) main {
        String s = "hi";
        Bool a = [s isShout];                                             // @wad-ext
        String t = [[s shout] trimmed];                                   // @chain
        Dog d = [Dog initWithName:"rex"];                                 // @ctor
        String g = [d greet];                                             // @own-ext-sub
        String g2 = [d greet];                                              // @dot-ext
        Int w = [[BigBanner initWithText:"x"] width];                     // @wad-ext-sub
        Array#Animal zoo = @[];
        [zoo append:d];
        String first = [[zoo get:0] speak];                               // @elem
        String tag = [[[d allTags] get:0] shout];                         // @result-elem
        Int lim = Animal.MAX;                                             // @const
        String l = [d.loud trimmed];                                      // @computed
        if (true) {
            String s = "three";
            String inner = [s toString];                                  // @redeclare
        }
        if (true) {
            String s = "x";
        }
        Bool after = [s isShout];                                         // @shadow-out
        repeat 3 as i {
            String r = [i toString];                                      // @repeat
        }
        try {
            String x = [File readAll:"/nope"];                            // @static-builtin
        } catch:(Oops)e {
            String m = [e.detail trimmed];                                // @catch
        }
        Shape sh = Shape { circle: { radius: 2.0 } };
        match sh {
            Shape.circle c : {
                Float rad = c.radius;                                     // @case-field
            }
            Shape.point : { }
        }
        String lab = [sh label];                                          // @enum-method
        const k = [Animal named:"x"];
        String kk = [k speak];                                            // @const-local
        [zoo forEach:@(Animal)z do:{
            String q = [z speak];                                         // @closure
        }];
        Array words = ["a b" split:" "];
        String w0 = [[words get:0] shout];                                // @split
        Array cpy = [zoo filter:@(Animal)y do:{ return true; }];
        String c0 = [[cpy get:0] speak];                                  // @passthrough
        String chained = [[[d me] me] speak];                             // @ext-result
        Int unknown = [[[File list:"."] get:0] length];                   // @unresolved
    }
}
"""

HELPER = """\
import Test.Receivers: Dog, Animal+Greeting;

class Helper {
    - (String) use:(Dog)d { return [d greet]; }                           // @other-file
}
"""

R.section("receiver types and members")
root = project({"main.yeet": MAIN, "src/Helper.yeet": HELPER,
                "vendor/local/Alice.Strings/yeet.json": '{ "name": "s", "namespace": "Alice.Strings" }\n',
                "vendor/local/Alice.Strings/src/Strings.yeet": WAD})
try:
    b, issues, proj = build_of(root)
    eq("the fixture resolves without issues", issues, [])
    M = "Test.Receivers"
    W = "Alice.Strings"
    # A type the app or a wad declares carries its namespace (imports v0.14 M9; step 3-7a).
    cases = [
        ("a wad's extension on String", "main.yeet", "wad-ext", "isShout", ("String", "extension", W, "String")),
        ("a chained send typed by the extension's declared result", "main.yeet", "chain", "trimmed",
         ("String", "builtin", "Yeet.Core", "String")),
        ("... and the inner extension call", "main.yeet", "chain", "shout", ("String", "extension", W, "String")),
        ("a constructor", "main.yeet", "ctor", "initWithName", ("::Test::Receivers::Dog", "constructor", M, "::Test::Receivers::Dog")),
        ("an own-module extension reached through a subclass", "main.yeet", "own-ext-sub", "greet",
         ("::Test::Receivers::Dog", "extension", M, "::Test::Receivers::Animal")),
        ("an extension in dot form", "main.yeet", "dot-ext", "greet", ("::Test::Receivers::Dog", "extension", M, "::Test::Receivers::Animal")),
        ("a wad's extension on a wad class, through its subclass", "main.yeet", "wad-ext-sub", "width",
         ("::Alice::Strings::BigBanner", "extension", W, "::Alice::Strings::Banner")),
        ("a typed array's element", "main.yeet", "elem", "speak", ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("the element of a method's declared Array#String result", "main.yeet", "result-elem", "shout",
         ("String", "extension", W, "String")),
        ("a class constant", "main.yeet", "const", "MAX", ("::Test::Receivers::Animal", "const", M, "::Test::Receivers::Animal")),
        ("a computed property as a receiver", "main.yeet", "computed", "trimmed", ("String", "builtin", "Yeet.Core", "String")),
        ("declaring a name an enclosing block declares assigns to it (codegen)", "main.yeet", "redeclare",
         "toString", ("String", "builtin", "Yeet.Core", "String")),
        ("a block's own local goes out of scope with it", "main.yeet", "shadow-out", "isShout",
         ("String", "extension", W, "String")),
        ("a repeat index is an Int", "main.yeet", "repeat", "toString", ("Int", "builtin", "Yeet.Core", "Int")),
        ("a static send to a stdlib type", "main.yeet", "static-builtin", "readAll", ("File", "builtin", "Yeet.Foundation.OS", "File")),
        ("a catch binding", "main.yeet", "catch", "trimmed", ("String", "builtin", "Yeet.Core", "String")),
        ("a match binding's field", "main.yeet", "case-field", "radius", ("::Test::Receivers::Shape", "case_field", M, "::Test::Receivers::Shape")),
        ("an enum method", "main.yeet", "enum-method", "label", ("::Test::Receivers::Shape", "enum_method", M, "::Test::Receivers::Shape")),
        ("a `const` local typed from its value", "main.yeet", "const-local", "speak", ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("an annotated closure parameter", "main.yeet", "closure", "speak", ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("split: gives String elements", "main.yeet", "split", "shout", ("String", "extension", W, "String")),
        ("a pass-through selector keeps the element type", "main.yeet", "passthrough", "speak",
         ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("an extension's declared result types the next send", "main.yeet", "ext-result", "speak",
         ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("`self` in a class method sends statically", "main.yeet", "self-static", "named",
         ("::Test::Receivers::Animal", "class_method", M, "::Test::Receivers::Animal")),
        ("a super init", "main.yeet", "super-init", "initWithName", ("::Test::Receivers::Animal", "constructor", M, "::Test::Receivers::Animal")),
        ("a super send", "main.yeet", "super-speak", "speak", ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("... whose result reaches a wad extension", "main.yeet", "super-speak", "shout",
         ("String", "extension", W, "String")),
        ("`self` captured under an alias", "main.yeet", "capture-self", "speak", ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("a closure parameter's member result", "main.yeet", "param-elem", "get", ("Array", "builtin", "Yeet.Core", "Array")),
        ("`self` in an extension is the extended type", "main.yeet", "ext-self", "speak", ("::Test::Receivers::Animal", "method", M, "::Test::Receivers::Animal")),
        ("another file of the namespace (importing the extension, M8)", "src/Helper.yeet", "other-file", "greet", ("::Test::Receivers::Dog", "extension", M, "::Test::Receivers::Animal")),
        ("the wad calling its own extension", "Alice.Strings/src/Strings.yeet", "wad-own", "shout",
         ("String", "extension", W, "String")),
    ]
    for label, rel, marker, sel, want in cases:
        eq(label, shape(send_at(b, rel, marker, sel)), want)
    u = send_at(b, "main.yeet", "unresolved", "length")
    eq("an element of an untyped array is unresolved, with a reason", shape(u), (None, None, "receiver type unknown"))
    stats = b.receivers
    R.record("stats count every send", stats.total == sum(len(fu.sends) for fu in b.files.values()) and
             stats.resolved + sum(stats.reasons.values()) == stats.total, repr(stats.__dict__))

    R.section("oracle: the fixture against codegen")
    o = rr.Oracle()
    with o.watching():
        rr.run_codegen(b, proj, [os.path.join(root, "main.yeet")], False)
    counts, notes = collections.Counter(), collections.defaultdict(list)
    o.compare(b, counts, notes)
    eq("no extension call codegen emits is missed", notes["ext missed"], [])
    eq("no receiver the two type differently", notes["disagree"], [])
    eq("no receiver codegen types and the pass doesn't", notes["pass weaker"], [])
    R.record("codegen dispatches the fixture's extensions", counts["ext calls"] >= 9, f"{dict(counts)}")
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── a closure on a stdlib send, `yeet test`, `const` shadowing, invalid code ──
R.section("a closure on a stdlib send, Yeet.Testing, `const` shadowing, invalid code")

CLOSURE = """\
import Yeet.Net.Sockets: Socket;

class App {
    - (void) watch:(Socket)sock {
        [sock onReadable:@(Bytes)d do:{
            Int n = [d count];                                            // @closure-stdlib
        }];
    }
    + (void) main { }
}
"""
root = project({"main.yeet": CLOSURE})
try:
    b, issues, _ = build_of(root)
    eq("the stdlib-closure fixture resolves", issues, [])
    eq("a closure passed to a routed stdlib send",
       shape(send_at(b, "main.yeet", "closure-stdlib", "count")), ("Bytes", "builtin", "Yeet.Core", "Bytes"))
finally:
    shutil.rmtree(root, ignore_errors=True)

TESTS = """\
class ThingTests : YeetTest {
    - (void) testIt {
        [self assert:true];                                               // @yeettest
    }
}
"""
root = project({"tests/ThingTests.yeet": TESTS})
try:
    b, issues, _ = build_of(root, entries=("tests/ThingTests.yeet",), testing=True)
    eq("test fixture resolves", issues, [])
    eq("under `yeet test`, YeetTest's members come from Yeet.Testing",
       shape(send_at(b, "tests/ThingTests.yeet", "yeettest", "assert")),
       ("::Test::Receivers::ThingTests", "method", "Yeet.Testing", "YeetTest"))
finally:
    shutil.rmtree(root, ignore_errors=True)

SHADOW = """\
class App {
    + (void) main {
        String s = "hi";
        if (true) {
            const s = 3;
            String a = [s toString];                                      // @const-in
        }
        String b = [s uppercased];                                        // @const-out
    }
}
"""
root = project({"main.yeet": SHADOW})
try:
    b, issues, _ = build_of(root)
    eq("const fixture resolves", issues, [])
    eq("a `const` declaration in a block shadows the outer local",
       shape(send_at(b, "main.yeet", "const-in", "toString")), ("Int", "builtin", "Yeet.Core", "Int"))
    # codegen's type table is flat per method, so after the block it still types `s`
    # as Int and emits `s.uppercased()`; the pass follows the block structure
    eq("... only inside its block", shape(send_at(b, "main.yeet", "const-out", "uppercased")),
       ("String", "builtin", "Yeet.Core", "String"))
finally:
    shutil.rmtree(root, ignore_errors=True)

BAD = """\
class App {
    Int count;
    - (void) go {
        [count toString];                                                 // @bare-prop
        [nothing frob];                                                   // @undeclared
        [[Mystery thing] frob];                                           // @unknown-type
    }
    + (void) main { }
}
"""
root = project({"main.yeet": BAD})
try:
    b, issues, _ = build_of(root)
    eq("invalid code still resolves (codegen reports it later)", issues, [])
    eq("a bare property name is unresolved, not an exception",
       shape(send_at(b, "main.yeet", "bare-prop", "toString")), (None, None, "receiver type unknown"))
    eq("an undeclared name is unresolved", shape(send_at(b, "main.yeet", "undeclared", "frob")),
       (None, None, "receiver type unknown"))
    # `nothing` and `Mystery` are the same case: a bare name that is no value in scope
    # and no type of the build. How it is spelt decides nothing.
    eq("a name that is neither a value nor a type is unresolved, whatever its case",
       shape(send_at(b, "main.yeet", "unknown-type", "thing")), (None, None, "receiver type unknown"))
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── the driver runs the pass ─────────────────────────────────────────────────
R.section("driver")
root = project({"main.yeet": "class App {\n    + (void) main {\n        String s = \"x\";\n"
                             "        [s trimmed];\n    }\n}\n"})
try:
    env = dict(os.environ, YEET_NO_SDK="1")
    r = subprocess.run([sys.executable, YEETC, "check", os.path.join(root, "main.yeet")],
                       capture_output=True, text=True, env=env, cwd=root)
    R.record("`yeetc check` succeeds and prints nothing about receivers", r.returncode == 0 and
             "receiver" not in (r.stdout + r.stderr).lower(), r.stdout + r.stderr)
    from transpiler import yeetc
    built = yeetc._resolve_build([os.path.join(root, "main.yeet")], yeetc._load_project(root))
    fu = next(iter(built.files.values()))
    eq("_resolve_build leaves every file's sends on it",
       [(s.recv, s.selector, s.member.kind) for s in fu.sends], [("String", "trimmed", "builtin")])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── the oracle over the repo ─────────────────────────────────────────────────
R.section("oracle: every build in the repo against codegen")
paths = [os.path.join(_REPO, p) for p in rr.DEFAULT_PATHS if os.path.exists(os.path.join(_REPO, p))]
_out = io.StringIO()
stats, counts, notes, skipped = rr.measure(paths, oracle=True, out=_out)
R.record("builds compared", counts["builds compared"] >= 100,
         f"{counts['builds compared']} compared" + ("; skipped:\n      " + "\n      ".join(skipped) if skipped else ""))
eq("no receiver the pass and codegen type differently", notes["disagree"], [])
eq("no receiver codegen types and the pass doesn't", notes["pass weaker"], [])
eq("every extension call codegen emits is attributed to it", notes["ext missed"], [])
eq("the pass attributes no extension codegen doesn't call", notes["ext pass only"], [])
# (67 before v0.14: the front-ends' files were each a build of their own through
# `include`, so one extension call counted once per includer; now each is one package.)
R.record("extension calls in the repo are covered", counts["ext calls"] >= 30,
         f"{counts['ext calls']} extension calls over {counts['builds compared']} builds"
         + ("; skipped builds:\n      " + "\n      ".join(skipped) if skipped else ""))
R.record("at least 99% of the repo's sends resolve", stats.total and stats.resolved / stats.total >= 0.99,
         f"{stats.resolved}/{stats.total}")

sys.exit(R.finish())
