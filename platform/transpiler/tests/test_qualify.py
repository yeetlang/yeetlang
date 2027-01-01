#!/usr/bin/env python3
"""
test_qualify.py — module names for Yeet code, steps 3-6c, 3-7a and 3-7b (imports D13, L1).

Every type the app or a wad declares in Yeet source carries its module
(qualify.py): the bindings canonicalise each file so (3-7a; the resolver's
flatten does it for a build that wasn't bound, 3-6c):

  * an app's or a script's types are `::Test::Qualify::Name`, a wad's `::Alice::Charts::Name`,
    in their declarations and at every reference (annotations, element types,
    superclasses, protocols, extension targets, catch clauses, enum literals
    and patterns, type references); a file's references follow its bindings;
  * a bare name reaching codegen is always a registry type: a manifest's, or
    one of Yeet.Testing's (codegen's bare-name checks on Yeet-declared names,
    `YeetTest`, name registry types);
  * each module's code is emitted in its C++ namespace (`namespace app {`,
    `namespace Alice::Charts {`, `namespace Yeet::Testing {`), declared there
    under its Yeet name and named in full everywhere else; `int main` stays
    global; an extension's functions are declared in its module's namespace
    and called by their full name, and its frames name its own file (3-7b);
  * names Yeet code can see don't change: typeName, a Mirror's field types,
    describe, crash frames, codegen's messages and the ownership notes;
  * the Label bug (L1): a program's own type named like a stdlib type it
    doesn't import is its own;
  * the receiver pass keys types by module and name (3-7a): an alias
    canonicalises to the qualified type, two modules may declare one name, a
    module's type may shadow a prelude one, and the ownership digest keeps
    two modules' classes of one name apart.

Pure Python, no g++ (the Label bug also runs: tests/functional/own_types_test.yeet).
"""
import ast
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
from _report import Reporter
from transpiler import modpaths, qualify, yeetc
from transpiler.ast_nodes import Program
from transpiler.codegen import CppCodeGen, CodeGenError
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.registry import Registry

R = Reporter("Namespace names       (v0.14 M9; 3-6c, 3-7: Yeet-declared types and extensions carry their namespace)")
Q = "Test::Qualify"
REG = Registry.for_platform(_PLATFORM, present=True)   # the tree's source: every present module (§3.10)


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def project(files):
    root = tempfile.mkdtemp(prefix="qualify_")
    files = dict({"yeet.json": '{ "name": "t", "namespace": "Test.Qualify" }\n'}, **files)
    for rel, text in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)
    return root


def build(root, entries=("main.yeet",), testing=False):
    """(program, codegen, C++) for a build, as the driver makes them."""
    proj = yeetc._load_project(root)
    with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
        b = yeetc._resolve_build([os.path.join(root, e) for e in entries], proj, testing=testing)
        prog = b.merged_program(yeetc.topo_sort_declarations)
        cg = CppCodeGen()
        cg.load_wad_externs(getattr(prog, "_wad_extern_dirs", []))
        if testing:
            imports = [i for i in prog.imports if i.module != modpaths.TESTING]
            decls, imports = yeetc._inject_pure_test_runtime(prog.declarations, imports)
            cg.pure_test_runtime = True
            prog = Program(declarations=yeetc.topo_sort_declarations(decls), imports=imports)
        cg.imported_modules = yeetc._imported_modules(prog.imports)
        cg.yeet_source_file = os.path.join(root, entries[0])
        cpp = cg.generate(prog)
    return prog, cg, cpp


def type_names(decls):
    """{(node kind, field): {names}} over every type-name position."""
    out = {}

    def add(kind, field, v):
        if isinstance(v, str) and v:
            out.setdefault((kind, field), set()).add(v)

    def walk(node):
        if isinstance(node, (list, tuple)):
            for e in node:
                walk(e)
            return
        if not hasattr(node, "__dataclass_fields__"):
            return
        cls = type(node).__name__
        if cls == "TypeAnnotation":
            add(cls, "name", node.name)
            add(cls, "element_type", node.element_type)
        elif cls == "TypeRefExpr":
            add(cls, "name", node.name)
        elif cls == "CatchClause":
            add(cls, "exception_type", node.exception_type)
        elif cls in ("EnumLiteral", "EnumPattern"):
            add(cls, "type_name", node.type_name)
        elif cls == "ClassDecl":
            add(cls, "name", node.name)
            add(cls, "superclass", node.superclass)
            for p in node.protocols or []:
                add(cls, "protocols", p)
        elif cls in ("EnumDecl", "ProtocolDecl"):
            add(cls, "name", node.name)
        elif cls == "ExtendDecl":
            add(cls, "target", node.target)
        for f in node.__dataclass_fields__:
            walk(getattr(node, f, None))

    walk(decls)
    return out


# ── names ────────────────────────────────────────────────────────────────────
R.section("names: namespaces, qualified and Yeet names")

eq("every namespace's C++ namespace is its dotted path (M9): an app's root, a script's stem, a wad's path",
   [qualify.namespace("app", "Shop.Backend.Primary"), qualify.namespace("script", "Main"), qualify.namespace("wad", "Alice.Charts")],
   ["Shop::Backend::Primary", "Main", "Alice::Charts"])
eq("the glue's namespace is app, and only the glue's", qualify.APP, "app")
eq("qualified, yeet_name, namespace_of, dotted",
   (qualify.qualified("Shop", "Label"), qualify.yeet_name("::Alice::Charts::Chart"), qualify.yeet_name("Label"),
    qualify.namespace_of("::Alice::Charts::Chart"), qualify.namespace_of("Label"), qualify.dotted("Shop::Backend")),
   ("::Shop::Label", "Chart", "Label", "Alice::Charts", None, "Shop.Backend"))
for ns in ("Main", "Alice::Charts", "Yeet::Graphics::UI"):
    qualify.register(ns)
eq("yeet_text drops the namespace qualifiers it knows from a message (a nested type keeps its outer name)",
   qualify.yeet_text("'::Main::Label' (::Alice::Charts::Chart, ::Yeet::Testing::YeetTest, Array#::Main::Dog, "
                     "::Main::Shape::Tag, ::Yeet::Graphics::UI::Label, ::Test::Qualify::TestMain, std::string)"),
   "'Label' (Chart, YeetTest, Array#Dog, Shape::Tag, Label, TestMain, std::string)")
eq("... and an unknown one whole", qualify.yeet_text("::Bob::Units::Unit"), "Unit")

# ── a build: an app and a wad ────────────────────────────────────────────────
R.section("flatten: every type the app or a wad declares carries its module")

WAD = "vendor/local/Alice.Charts/src/"
WADJ = {"vendor/local/Alice.Charts/yeet.json": '{ "name": "w", "namespace": "Alice.Charts" }\n'}
CHART = """enum Kind {
    bar
    line
}

class Chart {
    Kind kind;
    - init {
        self.kind = Kind.bar;
    }
}
"""
MAIN = """import Alice.Charts: Chart as Plot, Kind;
import Yeet.Foundation.Reflect: Reflectable;
import Yeet.Foundation.Time: Date;

protocol Named {
    - (String) name
}

enum Mood {
    happy
    sad
}

class Label <Named, Reflectable> {
    String text;
    - (String) name {
        return self.text;
    }
}

class Box <Reflectable> {
    Label inner = [Label init];     // a default: Box has no initialiser to give it a value
}

class Fancy : Label {
    Array#Label kids;
}

class Pet : YTObject {
    String nick;
}

class Oops : Exception {
    - initWithWhy:(String)w {
        self.message = w;
    }
}

extend Label+Sizing {
    - (Int) size {
        return [self.text length];
    }
}

class App {
    + (Int) main {
        const COLS = 3;
        Plot p = [Plot init];
        Kind k = Kind.bar;
        Label l = [Label init];
        Mood m = Mood.happy;
        Int now = [Date monotonicMicros];
        match m {
            Mood.happy : l.text = "x";
            Mood.sad   : l.text = "y";
        }
        try {
            throw [Oops initWithWhy:"bad"];
        } catch:(Oops)e {
            l.text = e.message;
        }
        return COLS + [l size];
    }
}
"""
root = project({"main.yeet": MAIN, WAD + "Chart.yeet": CHART, **WADJ})
try:
    prog, cg, cpp = build(root)
    names = type_names(prog.declarations)
    eq("the app's declarations are its root's, the wad's its path's",
       sorted(n for k in (("ClassDecl", "name"), ("EnumDecl", "name"), ("ProtocolDecl", "name"))
              for n in names.get(k, ())),
       ["::Alice::Charts::Chart", "::Alice::Charts::Kind", "::Test::Qualify::App", "::Test::Qualify::Box", "::Test::Qualify::Fancy",
        "::Test::Qualify::Label", "::Test::Qualify::Mood", "::Test::Qualify::Named", "::Test::Qualify::Oops", "::Test::Qualify::Pet"])
    eq("... tagged with their C++ namespace",
       sorted({(qualify.yeet_name(d.name), d._cpp_ns) for d in prog.declarations
               if hasattr(d, "_cpp_ns") and type(d).__name__ != "ExtendDecl"}),
       [("App", Q), ("Box", Q), ("Chart", "Alice::Charts"), ("Fancy", Q), ("Kind", "Alice::Charts"),
        ("Label", Q), ("Mood", Q), ("Named", Q), ("Oops", Q), ("Pet", Q)])
    eq("... and so is each extend block (3-7b)",
       [(d.target, d._cpp_ns) for d in prog.declarations if type(d).__name__ == "ExtendDecl"],
       [("::Test::Qualify::Label", Q)])
    eq("annotations: the app's own, an aliased wad import (Plot is the wad's Chart), registry types bare",
       sorted(names[("TypeAnnotation", "name")] - {"Int", "String", "Array", "void"}),
       ["::Alice::Charts::Chart", "::Alice::Charts::Kind", "::Test::Qualify::Label", "::Test::Qualify::Mood"])
    eq("element types", names[("TypeAnnotation", "element_type")], {"::Test::Qualify::Label"})
    eq("superclasses: the program's own carry their module, Core's stay bare",
       names[("ClassDecl", "superclass")], {"::Test::Qualify::Label", "Exception", "YTObject"})
    eq("protocols", names[("ClassDecl", "protocols")], {"::Test::Qualify::Named", "Reflectable"})
    eq("extension targets", names[("ExtendDecl", "target")], {"::Test::Qualify::Label"})
    eq("catch clauses", names[("CatchClause", "exception_type")], {"::Test::Qualify::Oops"})
    eq("enum patterns", names[("EnumPattern", "type_name")], {"::Test::Qualify::Mood"})
    eq("type references; a capitalised local constant is a value, so it is not one of them",
       names[("TypeRefExpr", "name")],
       {"::Alice::Charts::Chart", "::Alice::Charts::Kind", "::Test::Qualify::Label", "::Test::Qualify::Mood", "::Test::Qualify::Oops",
        "Date"})
    bare = sorted({n for k, ns in names.items() for n in ns if not qualify.is_qualified(n)}
                  - {"Int", "String", "Array", "void", "COLS"})
    eq("a bare name reaching codegen is a registry type", [n for n in bare if n not in REG.owner], [])

    R.section("codegen: each module's code in its namespace")
    R.record("the app's types are declared in its root's namespace, under their Yeet names",
             re.search(r"namespace Test::Qualify \{\n(?:.*\n)*?class Label\b", cpp) is not None)
    R.record("the wad's in namespace Alice::Charts",
             re.search(r"namespace Alice::Charts \{\n(?:.*\n)*?class Chart\b", cpp) is not None
             and "enum class Kind {" in cpp)
    R.record("every namespace opened is closed",
             len(re.findall(r"^namespace [\w:]+ \{$", cpp, re.M)) == len(re.findall(r"^\} // namespace [\w:]+$", cpp, re.M)))
    R.record("int main is global, after the last namespace",
             cpp.rfind("} // namespace") < cpp.find("int main(int argc"))
    R.record("references name a type in full",
             all(s in cpp for s in ("::Alice::Charts::Chart::init()", "::std::shared_ptr<::Test::Qualify::Label> l",
                                    "::Test::Qualify::Mood m = ::Test::Qualify::Mood::happy", "catch (::Test::Qualify::Oops& e)",
                                    "class Fancy : public ::Test::Qualify::Label", "::std::vector<::std::shared_ptr<::Test::Qualify::Label>> kids",
                                    "return static_cast<int>(::Test::Qualify::App_class->main());")))
    R.record("metaclasses are declared in the class's namespace",
             re.search(r"namespace Test::Qualify \{\n(?:class \w+_meta;\n)*class Label_meta;", cpp) is not None
             and "static Label_meta Label_class_storage;" in cpp)
    R.record("an extension is declared and defined in its module's namespace, named by the Yeet name (3-7b)",
             "namespace Test::Qualify {\n::Yeet::Core::Value __ext_Label_size(::std::shared_ptr<::Test::Qualify::Label> __self);\n} // namespace Test::Qualify"
             in cpp and re.search(r"namespace Test::Qualify \{\n// yeetfile:.*\n"
                                  r"::Yeet::Core::Value __ext_Label_size\(::std::shared_ptr<::Test::Qualify::Label> __self\) \{", cpp))
    _call = [l for l in cpp.splitlines() if "__ext_Label_size(l)" in l]
    R.record("... and called by its full name", len(_call) == 1 and "::Test::Qualify::__ext_Label_size(l)" in _call[0]
             and _call[0].strip().startswith("return "), _call)
    R.record("no using namespace", "using namespace" not in cpp)

    R.section("names Yeet code can see keep the Yeet name")
    R.record("typeName", '_typeName() const override { return "Label"; }' in cpp)
    R.record("a Mirror's field type", '_r.name="inner"; _r.type="Label";' in cpp)
    R.record("describe", '_yt_ss << "Pet(";' in cpp)
    R.record("crash frames", '_YeetFrameGuard _yeet_frame("Label::name"' in cpp
             and '_YeetFrameGuard _yeet_frame("extend Label::size"' in cpp)
    literals = re.findall(r'"(?:[^"\\]|\\.)*"', cpp)
    eq("no string literal names a namespace", [s for s in literals if "Qualify::" in s or "Charts::" in s], [])
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"src/Shout.yeet": "extend String+Shouting {\n    - (String) shout {\n        return self ++ \"!\";\n    }\n}\n",
                "main.yeet": "import Test.Qualify: String+Shouting;\n\nclass App {\n    + (void) main {\n        String s = [\"a\" shout];\n    }\n}\n"})
try:
    _, _, cpp = build(root)
    R.record("an extension's frames and compile-error marker name its own file (3-7b; they named the last class's)",
             re.search(r"// yeetfile:src/Shout\.yeet\n::Yeet::Core::Value __ext_String_shout\(::Yeet::Core::Value __self\) \{\n"
                       # frames carry a PROJECT-RELATIVE path ("src/Shout.yeet"), never an absolute one
                       r'.*_yeet_frame\("extend String::shout", "(?:[^"/]*/)*src/Shout\.yeet", 2\);', cpp) is not None
             and re.search(r'_yeet_frame\("extend String::shout", "/', cpp) is None
             # C06.1: nor does a `// yeetfile:` marker — the generated C++ is the same wherever the project is
             and "// yeetfile:/" not in cpp and root not in cpp,
             cpp[cpp.find("__ext_String_shout(const"):][:400])
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── messages, ownership ──────────────────────────────────────────────────────
R.section("messages and ownership notes name types as Yeet code does")

root = project({"main.yeet": "class Gadget {\n}\n\nclass App {\n    + (void) main {\n"
                             "        Gadget g = [Gadget new];\n    }\n}\n"})
try:
    try:
        build(root)
        R.fail("a codegen error names the program's type", "no error")
    except CodeGenError as e:
        R.record("a codegen error names the program's type", "[Gadget new] is not a valid constructor" in e.raw_message
                 and "::Test::Qualify::" not in e.raw_message, e.raw_message)
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({"main.yeet": "class Department {\n    readonly Manager lead;\n    - initWithLead:(Manager)lead { self.lead = lead; }\n}\n\nclass Manager {\n"
                             "    Department dept;\n}\n\nclass App {\n    + (void) main {\n    }\n}\n"})
try:
    _, cg, cpp = build(root)
    eq("ownership: keys carry the module (3-7a), notes give Yeet names", (cg._ownership_notes, sorted(cg._ownership)),
       (["note: auto-weakened 'Manager.dept' ('Department.lead' is readonly — inferred owner). "
         "Use 'weak { }' or 'strong { }' to override."], ["::Test::Qualify::Manager.dept"]))
    R.record("... and the weakened property is a weak_ptr", "::std::weak_ptr<::Test::Qualify::Department> dept{};" in cpp)
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── yeet test: Yeet.Testing and the generated TestMain ───────────────────────
R.section("yeet test: Yeet.Testing in ::Yeet::Testing, the generated TestMain in ::app (the glue's, M9)")

root = project({"tests/HelloTests.yeet": "class HelloTests : YeetTest {\n    - (void) testOne {\n"
                                         "        [self assert:true];\n    }\n}\n"})
try:
    prog, cg, cpp = build(root, entries=("tests/HelloTests.yeet",), testing=True)
    eq("Testing's classes keep their names; the suite carries the package's root, TestMain the glue's ::app",
       sorted(d.name for d in prog.declarations if type(d).__name__ == "ClassDecl"),
       ["::Test::Qualify::HelloTests", "::app::TestMain", "TestFailure", "TestResult", "TestRng", "TestSkipped", "YeetTest", "YeetTestRunner"])
    R.record("Testing's classes are emitted in namespace Yeet::Testing",
             re.search(r"namespace Yeet::Testing \{\n(?:.*\n)*?class YeetTest\b[^;{]*\{", cpp) is not None)   # (D17: YeetTest is homed, so it carries esft)
    R.record("... and named in full from the app's code",
             "class HelloTests : public ::Yeet::Testing::YeetTest {" in cpp
             and "::std::shared_ptr<::Yeet::Testing::YeetTestRunner> runner = ::Yeet::Testing::YeetTestRunner::init();" in cpp
             and "catch (::Yeet::Testing::TestFailure& e)" in cpp)
    R.record("the generated TestMain is the entry point and reports the suite's Yeet name",
             "::app::TestMain_class->main()" in cpp and 'recordPass_test_micros("HelloTests", "testOne"' in cpp)
finally:
    shutil.rmtree(root, ignore_errors=True)

# Codegen's checks on a name declared in Yeet source test a registry type: a
# name of Yeet.Testing's (D13). The generated TestMain isn't one; codegen finds
# it by the mark the driver puts on it.
testing_names = {d.name for d in Parser(Lexer(open(os.path.join(_PLATFORM, "Testing.yeet")).read()).tokenize())
                 .parse().declarations if getattr(d, "name", None)} | {"TestMain"}
checked = set()
for fname in sorted(os.listdir(_TRANSPILER)):
    if fname.startswith("codegen") and fname.endswith(".py"):
        tree = ast.parse(open(os.path.join(_TRANSPILER, fname)).read())
        for node in ast.walk(tree):
            if isinstance(node, ast.Compare):
                for c in [node.left] + node.comparators:
                    if isinstance(c, ast.Constant) and c.value in testing_names:
                        checked.add(c.value)
eq("codegen's checks on Yeet-declared names test registry types (Yeet.Testing's)",
   sorted((n, REG.owner[n].path if n in REG.owner else None) for n in checked), [("YeetTest", "Yeet.Testing")])

# ── the bindings canonicalise (3-7a) ─────────────────────────────────────────
def bound(root, entries=("main.yeet",)):
    """The build after the Yeet-level checks (bindings, receiver pass)."""
    proj = yeetc._load_project(root)
    with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
        return yeetc._resolve_build([os.path.join(root, e) for e in entries], proj)


def sends_of(b, rel):
    """{(selector, receiver, member kind, module, owner)} of a file's sends."""
    fu = next(f for f in b.files.values() if f.path.endswith(rel))
    return {(s.selector, s.recv) + ((s.member.kind, s.member.module, s.member.owner) if s.member else (None,) * 3)
            for s in fu.sends}


R.section("the bindings canonicalise: an alias to the qualified type (3-7a)")
root = project({"main.yeet": """import Yeet.Foundation.Time: Date as Clock;

class Date {
    Int day;
    - (Int) later {
        return [self day] + 1;
    }
}

class App {
    + (void) main {
        Date d = [Date init];
        Int n = [d later];
        Int t = [Clock monotonicMicros];
    }
}
"""})
try:
    b = bound(root)
    fu = next(iter(b.files.values()))
    names = type_names(fu.program.declarations)
    eq("before the receiver pass: the alias is Time's Date, the plain name the app's",
       (names[("ClassDecl", "name")], names[("TypeRefExpr", "name")]), ({"::Test::Qualify::App", "::Test::Qualify::Date"}, {"::Test::Qualify::Date", "Date"}))
    eq("the receiver pass keys them apart",
       sorted(x for x in sends_of(b, "main.yeet") if x[0] in ("later", "monotonicMicros")),
       [("later", "::Test::Qualify::Date", "method", "Test.Qualify", "::Test::Qualify::Date"),
        ("monotonicMicros", "Date", "builtin", "Yeet.Foundation.Time", "Date")])
    _, _, cpp = build(root)
    R.record("codegen gets the same", "::Test::Qualify::Date::init()" in cpp
             and "::Yeet::Foundation::Time::Date::monotonicMicros()" in cpp)
finally:
    shutil.rmtree(root, ignore_errors=True)

R.section("two namespaces declare one name; a namespace's type shadows a prelude one (3-7a)")
root = project({
    WAD + "Chart.yeet": "class Chart {\n    - (Int) size {\n        return 21;\n    }\n}\n",
    WAD + "Plotter.yeet": ("import Alice.Charts: Chart;\n\nclass Plotter {\n    + (Int) make {\n        Chart c = [Chart init];\n"
                           "        Int s = [c size];\n        return [Math floor:2.5];\n    }\n}\n"),
    "src/Chart.yeet": "class Chart {\n    - (String) size {\n        return \"big\";\n    }\n}\n",
    "src/Math.yeet": "class Math {\n    + (Int) twice:(Int)n {\n        return n * 2;\n    }\n}\n",
    **WADJ,
    "main.yeet": ("import Alice.Charts: Plotter;\nimport Test.Qualify: Chart, Math;\n\nclass App {\n    + (void) main {\n"
                  "        Chart c = [Chart init];\n        String s = [c size];\n        Int n = [Plotter make];\n"
                  "        Int m = [Math twice:n];\n    }\n}\n"),
})
try:
    b = bound(root)
    eq("the app's sends reach the app's Chart and Math",
       sorted(x for x in sends_of(b, "main.yeet") if x[0] in ("size", "twice")),
       [("size", "::Test::Qualify::Chart", "method", "Test.Qualify", "::Test::Qualify::Chart"),
        ("twice", "::Test::Qualify::Math", "class_method", "Test.Qualify", "::Test::Qualify::Math")])
    eq("the wad's reach the wad's Chart and Core's Math",
       sorted(x for x in sends_of(b, "Plotter.yeet") if x[0] in ("size", "floor")),
       [("floor", "Math", "builtin", "Yeet.Core", "Math"),
        ("size", "::Alice::Charts::Chart", "method", "Alice.Charts", "::Alice::Charts::Chart")])
    R.record("D6's warning stays", any("'Math' shadows the prelude type Math" in w[2] for w in b.warnings))
finally:
    shutil.rmtree(root, ignore_errors=True)

root = project({
    WAD + "Node.yeet": "class Node {\n    Node? parent;\n}\n",
    WAD + "Tree.yeet": "class Tree {\n    + (Int) count {\n        return 1;\n    }\n}\n",
    "src/Node.yeet": "class Node {\n    Node? next;\n    String label;\n}\n",
    **WADJ,
    "main.yeet": ("import Alice.Charts: Tree;\nimport Test.Qualify: Node;\n\nclass App {\n    + (void) main {\n"
                  "        Node n = [Node init];\n        Int c = [Tree count];\n    }\n}\n"),
})
try:
    prog, cg, _ = build(root)
    props, _ = cg._collect_ownership_inputs(prog)
    eq("the ownership digest keeps two modules' Node apart",
       {k: [p[:2] for p in v] for k, v in props.items() if k.endswith("Node")},
       {"::Alice::Charts::Node": [("parent", "::Alice::Charts::Node")],
        "::Test::Qualify::Node": [("next", "::Test::Qualify::Node"), ("label", "String")]})
finally:
    shutil.rmtree(root, ignore_errors=True)

# ── the Label bug (L1) ───────────────────────────────────────────────────────
R.section("the Label bug: a program's own type named like a stdlib type it doesn't import")

root = project({"main.yeet": "class Label {\n    String text;\n    - initWithText:(String)t {\n"
                             "        self.text = t;\n    }\n    + (Label) make {\n"
                             "        return [Label initWithText:\"made\"];\n    }\n}\n\n"
                             "class App {\n    + (void) main {\n        Label l = [Label make];\n"
                             "        Label m = [Label initWithText:\"x\"];\n    }\n}\n"})
try:
    _, _, cpp = build(root)
    R.record("is the program's: its class method and initialiser are its own",
             "::std::shared_ptr<::Test::Qualify::Label> l = ::Test::Qualify::Label_class->make();" in cpp
             and "::std::shared_ptr<::Test::Qualify::Label> m = ::Test::Qualify::Label::initWithText(\"x\");" in cpp)
    R.record("... and UI's Label isn't involved", "Yeet::Graphics::UI" not in cpp)
finally:
    shutil.rmtree(root, ignore_errors=True)

sys.exit(R.finish())
