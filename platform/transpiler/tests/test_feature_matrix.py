#!/usr/bin/env python3
"""
test_feature_matrix.py — language features in combination, compiled AND run.

Why this suite exists
---------------------
The v0.100.273 handoff listed ~30 compiler bugs that every other layer missed.
Almost none were in a single feature; they were in a *combination* the tests
never wrote:

  * an override called through a base-typed variable        (2.31)
  * an instance method calling its own class's + method      (2.3)
  * a + factory calling a private instance method            (2.28)
  * a private method returning Array, called first           (2.29)
  * a property in `strong { }` read through a chain          (2.20, 2.6)
  * an Array property read from *another* class              (2.21)
  * a weak property compared with null / sent a message      (2.1)
  * an exception object built outside `throw`                (2.19)
  * `Type?` on a local, `return self`, keyword-named locals  (2.5, 2.23, 2.10)

The codegen unit tests mostly match strings in emitted C++ (they never reach
g++), and the Yeet-level tests exercise each feature on its own, written in the
idioms already known to work. So this suite generates the cross product
systematically: for each matrix, every (declaration site × access site × type)
case becomes a tiny class with `+ (String) run`, all cases of a matrix are built
into ONE program, and its output is compared case by case. When the program
doesn't build (or crashes), the cases are bisected so each failing combination
is reported on its own with its first diagnostic.

Programs run with glibc heap perturbation (MALLOC_PERTURB_), so a field codegen
forgets to initialise reads as garbage instead of a lucky zero.

Runs in build-platform's Codegen-compile phase (it invokes g++).

    python3 test_feature_matrix.py            # all matrices
    python3 test_feature_matrix.py names      # only matrices whose name contains 'names'
"""

import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("Feature matrix   (feature combinations, compiled and run)")
FILTERS = [a for a in sys.argv[1:] if not a.startswith("-")]

PERTURB_ENV = {"MALLOC_PERTURB_": "165", "GLIBC_TUNABLES": "glibc.malloc.perturb=165"}


# ── harness ─────────────────────────────────────────────────────────────────

class Case:
    """One combination. `decls` may declare helper types; `body` is the body of
    `+ (String) run`. `$` in either is replaced by a per-case prefix, so cases
    can't collide. `imports` maps a module path to the names the case uses."""

    def __init__(self, cid, body, expect, decls="", imports=None):
        self.cid = re.sub(r"\W", "_", cid)
        self.body = body
        self.expect = expect
        self.decls = decls
        self.imports = imports or {}

    @property
    def prefix(self):
        return "Mx" + self.cid.replace("_", "")[:40] + str(abs(hash(self.cid)) % 10000)

    def source(self):
        p = self.prefix
        cls = (f"class {p}Case {{\n"
               f"    + (String) run {{\n{self.body}\n    }}\n}}\n")
        return (self.decls + "\n" + cls).replace("$", p)


def _program(cases):
    imports = {}
    for c in cases:
        for mod, names in c.imports.items():
            imports.setdefault(mod, set()).update(names)
    lines = [f"import {m}: {', '.join(sorted(n))};" for m, n in sorted(imports.items())]
    lines.append("// yeet:allow-multiclass")
    for c in cases:
        lines.append(c.source())
    lines.append("class Main {\n    + (void) main {")
    for c in cases:
        lines.append(f'        [[Console stdout] writeLine:"{c.cid}=" ++ [{c.prefix}Case run]];')
    lines.append("    }\n}\n")
    return "\n".join(lines)


def _clean(text):
    text = re.sub(r"\x1b\[[0-9;]*m", "", text).replace("\r", "\n")
    out = [l for l in text.splitlines()
           if l.strip() and not re.search(r"[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]", l)
           and "native binary not found" not in l and "warning:" not in l and not l.startswith("note:")]
    return "\n".join(out)


def _first_error(text):
    lines = text.splitlines()
    for l in lines:
        if "✖" in l:
            return l.strip()[:300]
    for l in lines:
        if " error" in l.lower() and "╭" not in l:
            return l.strip()[:300]
    return text.strip()[-300:]


def _build_run(cases, work):
    """-> ('ok', {cid: output}) | ('build', error) | ('crash', error, partial)"""
    src = os.path.join(work, "matrix.yeet")
    binp = os.path.join(work, "matrix_bin")
    with open(src, "w") as f:
        f.write(_program(cases))
    env = dict(os.environ, YEET_NO_SDK="1")
    b = subprocess.run([sys.executable, _YEETC, "build", src, "-o", binp],
                       capture_output=True, text=True, cwd=work, env=env)
    if b.returncode != 0:
        return ("build", _first_error(_clean(b.stdout + b.stderr)))
    r = subprocess.run([binp], capture_output=True, text=True, cwd=work,
                       env=dict(env, **PERTURB_ENV), timeout=60)
    got = {}
    for l in r.stdout.splitlines():
        if "=" in l:
            k, v = l.split("=", 1)
            got[k] = v
    if r.returncode != 0:
        return ("crash", _first_error(_clean(r.stdout + r.stderr)), got)
    return ("ok", got)


def _evaluate(cases, work, results):
    """Fill results[cid] = (passed, detail), bisecting build failures/crashes."""
    res = _build_run(cases, work)
    if res[0] == "ok":
        got = res[1]
        for c in cases:
            v = got.get(c.cid)
            results[c.cid] = (v == c.expect, f"got {v!r}, want {c.expect!r}")
        return
    if len(cases) == 1:
        c = cases[0]
        kind = "doesn't build" if res[0] == "build" else "crashes"
        results[c.cid] = (False, f"{kind}: {res[1]}")
        return
    if res[0] == "crash":
        # cases that printed before the crash are done
        got = res[2]
        done = [c for c in cases if c.cid in got]
        for c in done:
            results[c.cid] = (got[c.cid] == c.expect, f"got {got[c.cid]!r}, want {c.expect!r}")
        rest = [c for c in cases if c.cid not in got]
        if rest and len(rest) < len(cases):
            _evaluate(rest, work, results)
            return
    mid = len(cases) // 2
    _evaluate(cases[:mid], work, results)
    _evaluate(cases[mid:], work, results)


def run_matrix(name, cases):
    if FILTERS and not any(f in name for f in FILTERS):
        return
    R.section(f"{name}  ({len(cases)} combinations)")
    results = {}
    with tempfile.TemporaryDirectory(prefix="yeet_matrix_") as work:
        _evaluate(cases, work, results)
    for c in cases:
        ok, detail = results.get(c.cid, (False, "no result"))
        R.record(c.cid, ok, "" if ok else detail)


# ── matrix 1: properties — declaration site × type × access site ───────────────
#
# Types: how to set a value, and a String-valued probe of an expression E.

INNER = """
class $Inner {
    Int value;
    - init { self.value = 7; }
    - (String) label { return "in" ++ [self.value toString]; }
}
"""

PROP_TYPES = {
    # name: (declared type, init statements on `o` (the owner), probe of E, expected)
    "Int":        ("Int",        "o.p = 5;",                                   "[E toString]",          "5"),
    "Bool":       ("Bool",       "o.p = true;",                                "[E toString]",          "true"),
    "String":     ("String",     'o.p = "s";',                                 "[E uppercased]",        "S"),
    "Object":     ("$Inner",     "o.p = keep;",                                "[E label]",             "in7"),
    # A nullable object property: reading it now requires a guard (the receiver
    # is `$Inner?`), so the probe nil-guards the send and coalesces — the set
    # value still reads back as "in7".
    "ObjectOpt":  ("$Inner?",    "o.p = keep;",                                "([?E label] ?? \"\")",  "in7"),
    "ObjectProp": ("$Inner",     "o.p = keep;",                                "[E.value toString]",    "7"),
    "ArrayTyped": ("Array#String", "[o.p append:\"a\"];",                      "[E at:0]",              "a"),
    "ArrayInit":  ("Array",      "[o.p append:\"a\"];",                        "[E at:0]",              "a"),
    "ArrayHas":   ("Array",      "[o.p append:\"a\"];",                        "[[E contains:\"a\"] toString]", "true"),
    "SetInit":    ("Set",        "[o.p add:\"a\"];",                           "[[E contains:\"a\"] toString]", "true"),
    "MapInit":    ("Map",        "[o.p set:\"k\" to:\"v\"];",                  "([E get:\"k\"] ?? \"\")", "v"),
}
# The owner's init for collection types (so the property is set to a typed one).
PROP_INIT = {
    "ArrayTyped": "self.p = [Array initWithType:String];",
    "ArrayInit":  "self.p = [Array initWithType:String];",
    "ArrayHas":   "self.p = [Array initWithType:String];",
    "SetInit":    "self.p = [Set initWithType:String];",
    "MapInit":    "self.p = [Map initWithKeys:String withValues:String];",
}
# Where the property is declared.
PROP_DECLS = {
    "plain":     lambda t: f"    {t} p;",
    "strong":    lambda t: f"    strong {{\n        {t} p;\n    }}",
    "weak":      lambda t: f"    weak {{\n        {t} p;\n    }}",
    "inherited": None,   # declared on $Base, accessed through $Owner : $Base
}
# How the property is reached; each returns statements ending in `return <String>;`.
PROP_ACCESS = {
    "self":      ("in a method of its class", "return [o probe];"),
    "other":     ("from another class",       "return {probe_E_o};"),
    "local":     ("through a const local",    "const v = o.p;\n        return {probe_E_v};"),
    "typedlocal":("through a typed local",    "{T} v = o.p;\n        return {probe_E_v};"),
}


def _property_cases():
    cases = []
    for decl_name, decl_fn in PROP_DECLS.items():
        for tname, (ytype, set_stmt, probe, expect) in PROP_TYPES.items():
            is_obj = tname.startswith("Object")
            if decl_name == "weak" and not is_obj:
                continue        # weak { } holds object references only
            init = PROP_INIT.get(tname, "")
            # a non-optional object property is assigned by its class's
            # initialiser (a class with none may not declare one). The case still sets it
            # from outside afterwards, which is what it probes. Optional and weak ones need
            # nothing: absent is a value they have.
            if is_obj and decl_name != "weak" and not ytype.endswith("?"):
                init = "self.p = [$Inner init];"
            owner_init = f"    - init {{ {init} }}\n" if init else ""
            self_probe = probe.replace("E", "self.p")
            if decl_name == "inherited":
                decls = (INNER + f"class $Base {{\n    {ytype} p;\n{owner_init}}}\n"
                         f"class $Owner : $Base {{\n    - (String) probe {{ return {self_probe}; }}\n}}\n")
            else:
                decls = (INNER + f"class $Owner {{\n{decl_fn(ytype)}\n{owner_init}"
                         f"    - (String) probe {{ return {self_probe}; }}\n}}\n")
            for aname, (_desc, tmpl) in PROP_ACCESS.items():
                body_access = (tmpl.replace("{probe_E_o}", probe.replace("E", "o.p"))
                                   .replace("{probe_E_v}", probe.replace("E", "v"))
                                   .replace("{T}", ytype))
                body = ("        $Owner o = [$Owner init];\n"
                        "        $Inner keep = [$Inner init];\n"
                        f"        {set_stmt}\n"
                        f"        {body_access}")
                cases.append(Case(f"{decl_name}_{tname}_{aname}", body, expect, decls))
    return cases


# ── matrix 2: methods — callee kind × call site × receiver type ───────────────
#
# Each case declares only what it uses, so a failure names its own combination
# (a shared declaration block made one bug fail every case of the matrix).

# A plain hierarchy: no protocol. (With a protocol the method is virtual through
# the protocol, which hid issue 2.31 — PROTO_HIER covers that path separately.)
HIER = """
class $Base {
    - (String) name { return "base"; }
    - (String) greet { return "hi " ++ [self name]; }
}
class $Sub : $Base {
    - (String) name { return "sub"; }
}
"""
PROTO_HIER = """
protocol $Named {
    - (String) name
}
class $Base <$Named> {
    - (String) name { return "base"; }
}
class $Sub : $Base {
    - (String) name { return "sub"; }
}
"""

METHOD_CASES = [
    # (id, decls, body, expect)
    ("instance_calls_own_class_method",
     "class $T {\n    + (String) cls { return \"cls\"; }\n    - (String) go { return [$T cls]; }\n}\n",
     "return [[$T init] go];", "cls"),
    ("closure_in_instance_calls_own_class_method",
     "class $T {\n    + (String) cls { return \"cls\"; }\n    - (String) go {\n"
     "        Array#String xs = [Array initWithType:String];\n        [xs append:\"x\"];\n"
     "        const ys = [xs map:@(String)s do:{ return [$T cls]; }];\n        return [ys at:0];\n    }\n}\n",
     "return [[$T init] go];", "cls"),
    ("init_calls_own_class_method",
     "class $T {\n    String v;\n    + (String) cls { return \"cls\"; }\n    - init { self.v = [$T cls]; }\n}\n",
     "return [$T init].v;", "cls"),
    ("class_method_calls_private_instance",
     "class $T {\n    String state;\n    + ($T) make {\n        $T t = [$T init];\n        [t setUp];\n        return t;\n    }\n"
     "    private {\n        - (void) setUp { self.state = \"set\"; }\n    }\n}\n",
     "return [$T make].state;", "set"),
    ("instance_calls_private_instance",
     "class $T {\n    - (String) go { return [self secret]; }\n"
     "    private {\n        - (String) secret { return \"secret\"; }\n    }\n}\n",
     "return [[$T init] go];", "secret"),
    ("array_return_called_before_its_definition",
     "class $T {\n    - (Int) size { return [[self items] count]; }\n    - (Array) items { return @[\"a\", \"b\"]; }\n}\n",
     "return [[[$T init] size] toString];", "2"),
    ("private_array_return_called_from_public",
     "class $T {\n    - (Int) size { return [[self items] count]; }\n"
     "    private {\n        - (Array) items { return @[\"a\"]; }\n    }\n}\n",
     "return [[[$T init] size] toString];", "1"),
    ("array_return_calling_array_return",
     "class $T {\n    - (Array) outer { return [self inner]; }\n    - (Array) inner { return @[\"a\"]; }\n}\n",
     "return [[[[$T init] outer] count] toString];", "1"),
    ("override_via_subclass_var", HIER, "$Sub s = [$Sub init];\n        return [s name];", "sub"),
    ("override_via_base_var", HIER, "$Base b = [$Sub init];\n        return [b name];", "sub"),
    ("override_via_self_in_inherited", HIER, "return [[$Sub init] greet];", "hi sub"),
    ("override_via_param",
     HIER + "class $Helper {\n    + (String) pass:($Base)b { return [b name]; }\n}\n",
     "return [$Helper pass:[$Sub init]];", "sub"),
    ("override_via_array", HIER,
     "Array#$Base all = [Array initWithType:$Base];\n        [all append:[$Sub init]];\n"
     "        return [[all at:0] name];", "sub"),
    ("override_via_protocol_var", PROTO_HIER, "$Named n = [$Sub init];\n        return [n name];", "sub"),
    ("protocol_send_result_chained", PROTO_HIER,
     "$Named n = [$Sub init];\n        return [[n name] uppercased];", "SUB"),
    ("extension_result_in_const",
     "class $T {\n    - (String) inst { return \"inst\"; }\n}\nextend $T+Ext {\n    - (String) ext { return \"ext\" ++ [self inst]; }\n}\n",
     "const e = [[$T init] ext];\n        return [e uppercased];", "EXTINST"),
    ("extension_on_a_subclass_instance",
     HIER + "extend $Base+Ext {\n    - (String) ext { return \"ext\" ++ [self name]; }\n}\n",
     "return [[$Sub init] ext];", "extsub"),
]


def _method_cases():
    return [Case(cid, "        " + body, expect, decls) for cid, decls, body, expect in METHOD_CASES]


# ── matrix 3: self and values ─────────────────────────────────────────────────

BUILDER = """
class $Builder {
    Int n;
    - ($Builder) add {
        self.n = self.n + 1;
        return self;
    }
}
"""
ERROR = """
class $Error : Exception {
    Int code;
    - initWithCode:(Int)c { self.code = c; self.message = "boom"; }
}
"""

SELF_CASES = [
    # (id, decls, body, expect)
    ("return_self_chain", BUILDER,
     "$Builder b = [$Builder init];\n        [[[b add] add] add];\n        return [b.n toString];", "3"),
    ("return_self_subclass", BUILDER +
     "class $Sub : $Builder {\n    - ($Sub) twice {\n        [self add];\n        [self add];\n        return self;\n    }\n}\n",
     "$Sub s = [$Sub init];\n        [[s twice] add];\n        return [s.n toString];", "3"),
    ("assign_self_to_other_objects_property",
     "class $Holder {\n    $Node? child;\n}\n"
     "class $Node {\n    - (void) attach:($Holder)h { h.child = self; }\n}\n",
     "$Node n = [$Node init];\n        $Holder h = [$Holder init];\n        [n attach:h];\n"
     "        if (h.child == null) { return \"null\"; }\n        return \"set\";", "set"),
    ("unset_scalar_properties_are_zero",
     "class $P {\n    Int i;\n    Float f;\n    Bool b;\n    String s;\n}\n",
     "$P p = [$P init];\n        return [p.i toString] ++ [p.f toString] ++ [p.b toString] ++ \"[\" ++ p.s ++ \"]\";",
     "00.0false[]"),
    ("exception_stored_in_a_local", ERROR,
     "$Error e = [$Error initWithCode:4];\n        return [e.code toString] ++ e.message;", "4boom"),
    ("exception_returned_and_passed", ERROR +
     "class $Fx {\n    + ($Error) make { return [$Error initWithCode:9]; }\n"
     "    + (String) describe:($Error)e { return [e.code toString] ++ e.message; }\n}\n",
     "return [$Fx describe:[$Fx make]];", "9boom"),
    ("exception_thrown_from_a_local", ERROR,
     "$Error e = [$Error initWithCode:5];\n        Int got = 0;\n"
     "        try {\n            throw e;\n        } catch:($Error)x {\n            got = x.code;\n        }\n"
     "        return [got toString];", "5"),
    ("exception_class_without_init", "class $Plain : Exception {\n}\n",
     "Int got = 0;\n        try {\n            throw [$Plain init];\n"
     "        } catch:($Plain)x {\n            got = 1;\n        }\n        return [got toString];", "1"),
]


def _self_cases():
    return [Case(cid, "        " + body, expect, decls) for cid, decls, body, expect in SELF_CASES]


# ── matrix 4: nullable — type × position × operation ──────────────────────────

NULLABLE_TYPES = {
    "Int":    ("Int",     "3",               "[(x ?? 0) toString]",       "3"),
    "Float":  ("Float",   "1.5",             "[(x ?? 0.0) toString]",     "1.5"),
    "Bool":   ("Bool",    "true",            "[(x ?? false) toString]",   "true"),
    "String": ("String",  '"s"',             '(x ?? "none")',             "s"),
    "Object": ("$Thing",  "[$Thing init]",   '[(x ?? [$Thing init]) tag]', "thing"),
}
NULLABLE_DECLS = "class $Thing {\n    - (String) tag { return \"thing\"; }\n}\n"


def _nullable_cases():
    out = []
    for tname, (ty, val, use, expect) in NULLABLE_TYPES.items():
        null_expect = {"Int": "0", "Float": "0.0", "Bool": "false", "String": "none", "Object": "thing"}[tname]
        bodies = {
            "local_null":      (f"{ty}? x = null;\n        return {use};", null_expect),
            "local_value":     (f"{ty}? x = {val};\n        return {use};", expect),
            "local_reassign":  (f"{ty}? x = {val};\n        x = null;\n        return {use};", null_expect),
            "local_then_set":  (f"{ty}? x = null;\n        x = {val};\n        return {use};", expect),
            "const_local":     (f"const {ty}? x = null;\n        return {use};", null_expect),
            "property":        (f"$Box b = [$Box init];\n        b.v = {val};\n        const x = b.v;\n"
                                f"        return {use};", expect),
            "property_unset":  (f"$Box b = [$Box init];\n        const x = b.v;\n        return {use};",
                                null_expect),
            "return_value":    (f"const x = [$Box give:true];\n        return {use};", expect),
            "return_null":     (f"const x = [$Box give:false];\n        return {use};", null_expect),
        }
        decls = (NULLABLE_DECLS + f"class $Box {{\n    {ty}? v;\n"
                 f"    + ({ty}?) give:(Bool)yes {{\n        if (yes) {{ return {val}; }}\n        return null;\n    }}\n}}\n")
        for pos, (body, exp) in bodies.items():
            out.append(Case(f"{tname}_{pos}", "        " + body, exp, decls))
    return out


# ── matrix 5: names — identifier spelled like a C++ keyword × position ──────────

CXX_NAMES = ["short", "long", "char", "double", "float", "int", "auto", "default", "delete",
             "new", "register", "signed", "unsigned", "union", "struct", "switch", "case",
             "template", "typename", "namespace", "volatile", "operator", "static", "extern",
             "explicit", "friend", "goto", "sizeof", "this", "typedef", "virtual", "errno"]
YEET_KEYWORD_SELECTORS = ["in", "extend", "if", "else", "match", "guard", "try", "catch",
                          "throw", "return", "break", "continue", "repeat", "until", "as",
                          "include", "import", "const", "private", "weak", "strong", "self",
                          "super", "true", "false", "null", "class", "enum", "protocol"]


def _names_cases():
    out = []
    for n in CXX_NAMES:
        decls = (f"class $K {{\n    Int {n};\n"
                 f"    - (Int) twice:(Int){n} {{ return {n} * 2; }}\n"
                 f"    - (Int) {n} {{ return 11; }}\n"
                 f"    - (Int) pad:(Int)a {n}:(Int)b {{ return a + b; }}\n}}\n")
        body = (f"        Int {n} = 2;\n"
                f"        $K k = [$K init];\n"
                f"        k.{n} = 3;\n"
                f"        Array#Int xs = [Array initWithType:Int];\n"
                f"        [xs append:4];\n"
                f"        const ys = [xs map:@(Int){n} do:{{ return {n} + 1; }}];\n"
                f"        return [({n} + k.{n} + [k twice:1] + [k {n}] + [k pad:1 {n}:1] + [ys at:0]) toString];")
        out.append(Case(f"cxx_{n}", body, str(2 + 3 + 2 + 11 + 2 + 5), decls))
    for kw in YEET_KEYWORD_SELECTORS:
        decls = f"class $S {{\n    - (Int) find:(Int)a {kw}:(Int)b {{ return a * 10 + b; }}\n}}\n"
        body = f"        return [[[$S init] find:1 {kw}:2] toString];"
        out.append(Case(f"selector_{kw}", body, "12", decls))
    return out


# ── matrix 6: collections and literals ────────────────────────────────────────

ARRAY_PROP = "class $L {\n    Array names;\n    - init { self.names = [Array initWithType:String]; }\n}\n"
COLL_CASES = [
    # (id, decls, body, expect)
    ("literal_appended_to_property_read_from_outside", ARRAY_PROP,
     "$L l = [$L init];\n        [l.names append:\"a\"];\n        String s = [l.names at:0];\n        return s;", "a"),
    ("literal_appended_inside_read_inside",
     "class $L {\n    Array names;\n    - init { self.names = [Array initWithType:String]; }\n"
     "    - (void) fill { [self.names append:\"a\"]; }\n    - (String) first { String s = [self.names at:0]; return s; }\n}\n",
     "$L l = [$L init];\n        [l fill];\n        return [l first];", "a"),
    ("contains_literal_on_local", "",
     "Array xs = [Array initWithType:String];\n        [xs append:\"a\"];\n        return [[xs contains:\"a\"] toString];", "true"),
    ("indexOf_literal_on_local", "",
     "Array xs = [Array initWithType:String];\n        [xs append:\"a\"];\n        return [[xs indexOf:\"a\"] toString];", "0"),
    ("contains_literal_on_property", ARRAY_PROP,
     "$L l = [$L init];\n        [l.names append:\"a\"];\n        return [[l.names contains:\"a\"] toString];", "true"),
    ("array_property_reassigned_from_method",
     "class $L {\n    Array names;\n    - init { self.names = [Array initWithType:String]; }\n"
     "    + (Array) build {\n        Array a = [Array initWithType:String];\n        [a append:\"b\"];\n        return a;\n    }\n"
     "    - (void) reassign { self.names = [$L build]; }\n}\n",
     "$L l = [$L init];\n        [l reassign];\n        return [l.names at:0];", "b"),
    ("typed_array_property_set_by_initWithType",
     "class $L {\n    Array#String names;\n    - init { self.names = [Array initWithType:String]; }\n}\n",
     "$L l = [$L init];\n        [l.names append:\"a\"];\n        return [l.names at:0];", "a"),
    ("set_property_set_by_initWithType",
     "class $L {\n    Set words;\n    - init { self.words = [Set initWithType:String]; }\n}\n",
     "$L l = [$L init];\n        [l.words add:\"w\"];\n        return [[l.words contains:\"w\"] toString];", "true"),
    ("map_property_set_by_initWithKeys",
     "class $L {\n    Map codes;\n    - init { self.codes = [Map initWithKeys:String withValues:String]; }\n}\n",
     "$L l = [$L init];\n        [l.codes set:\"k\" to:\"v\"];\n        return [l.codes get:\"k\"] ?? \"\";", "v"),
    ("empty_literal_to_typed_parameter",
     "class $L {\n    + (Int) count:(Array#String)xs { return [xs count]; }\n}\n",
     "return [[$L count:@[]] toString];", "0"),
    ("empty_literal_to_typed_property",
     "class $L {\n    Array#String typed;\n    - init { self.typed = @[]; }\n}\n",
     "$L l = [$L init];\n        return [[l.typed count] toString];", "0"),
    ("empty_literal_to_stdlib_parameter", "",
     "Args a = [Args parse:@[]];\n        return [[a count] toString];", "0"),
    ("empty_literal_in_a_const", "",
     "const e = @[];\n        return [[e count] toString];", "0"),
    ("empty_literal_appended_with_appendAll", "",
     "Array#String xs = [Array initWithType:String];\n        [xs appendAll:@[]];\n        return [[xs count] toString];", "0"),
    ("nullcoal_on_same_object_type", "",
     "const t = [JSON tryParse:\"x\"] ?? [JSON parse:\"{\\\"a\\\":1}\"];\n"
     "        return [([?[t at:\"a\"] intValue] ?? 0) toString];", "1"),
    ("nullcoal_on_same_program_class", "class $T {\n    - (String) tag { return \"t\"; }\n}\n",
     "$T? none = null;\n        return [(none ?? [$T init]) tag];", "t"),
]


def _collection_cases():
    out = []
    for cid, decls, body, expect in COLL_CASES:
        imports = {}
        if "JSON" in body:
            imports["Yeet.Foundation.Data"] = {"JSON"}
        if "Args" in body:
            imports["Yeet.Foundation.OS"] = {"Args"}
        out.append(Case(cid, "        " + body, expect, decls, imports))
    return out


# ── matrix 7: ownership — the inferred weak/strong decision, at run time ─────────

OWN_CASES = [
    # (id, decls, body, expect): each reads the property back, the part the
    # existing ownership tests never did.
    ("not_weakened_without_back_reference",
     "class $R {\n    Array parts;\n    - init { self.parts = [Array initWithType:String]; }\n"
     "    - (String) hi { return \"hi\"; }\n}\n"
     "class $H {\n    $R? r;\n}\n",
     "$H h = [$H init];\n        h.r = [$R init];\n        $R? r = h.r;\n        if (r == null) { return \"lost\"; }\n"
     "        return [r hi];", "hi"),
    ("inferred_back_reference_reads",
     "class $Kennel {\n    Array#$Dog dogs;\n    String name;\n"
     "    - init { self.dogs = [Array initWithType:$Dog]; self.name = \"K\"; }\n"
     "    - (void) add:($Dog)d { [self.dogs append:d]; d.home = self; }\n}\n"
     "class $Dog {\n    $Kennel? home;\n}\n",
     "$Kennel k = [$Kennel init];\n        $Dog d = [$Dog init];\n        [k add:d];\n"
     "        $Kennel? home = d.home;\n        if (home == null) { return \"null\"; }\n        return home.name;", "K"),
    ("inferred_back_reference_cleared",
     "class $Kennel {\n    Array#$Dog dogs;\n    - init { self.dogs = [Array initWithType:$Dog]; }\n}\n"
     "class $Dog {\n    $Kennel? home;\n}\n",
     "$Kennel k = [$Kennel init];\n        $Dog d = [$Dog init];\n        [k.dogs append:d];\n"
     "        d.home = k;\n        d.home = null;\n        if (d.home == null) { return \"null\"; }\n"
     "        return \"set\";", "null"),
    ("explicit_weak_reads",
     "class $Node {\n    String v;\n    weak {\n        $Node? parent;\n    }\n}\n",
     "$Node a = [$Node init];\n        a.v = \"root\";\n        $Node b = [$Node init];\n"
     "        b.parent = a;\n        return b.parent.?v ?? \"\";", "root"),
    ("explicit_weak_message",
     "class $Node {\n    weak {\n        $Node? parent;\n    }\n    - (String) tag { return \"t\"; }\n}\n",
     "$Node a = [$Node init];\n        $Node b = [$Node init];\n        b.parent = a;\n"
     "        return [?b.parent tag] ?? \"\";", "t"),
]


def _ownership_cases():
    return [Case(cid, "        " + body, expect, decls) for cid, decls, body, expect in OWN_CASES]


def main():
    run_matrix("properties", _property_cases())
    run_matrix("methods", _method_cases())
    run_matrix("self-and-values", _self_cases())
    run_matrix("nullable", _nullable_cases())
    run_matrix("names", _names_cases())
    run_matrix("collections", _collection_cases())
    run_matrix("ownership", _ownership_cases())
    return R.finish()


if __name__ == "__main__":
    sys.exit(main())
