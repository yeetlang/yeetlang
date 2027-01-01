#!/usr/bin/env python3
"""
test_contract_compile.py — the native wad contract tools that compile C++
(contract v1.0 §3; imports step 3-3): T3 check_header_isolation, T4
check_symbols (objects compiled from a wad's sources) and T5 gen_native_smoke
(compile only). T5's link mode, against an installed SDK, is tested by
test_contract_sdk.py after build-platform installs it.

Each case starts from the synthetic wad that follows the contract
(_contract_fixtures: Bob.Gizmo.Counter), changes one thing, and checks the
tool reports that and nothing else. The native test wad
(tests/native_wad) must pass T3 and T5 as it is. A wad no build can load (an
export another module exports too) is T5.module, not a tool that fails to run
(3-11).

It runs g++, so it belongs to build-platform's Codegen-compile phase.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
os.environ.setdefault("YEET_NO_SDK", "1")
from _report import Reporter
import _contract_fixtures as fx
import native_contract as nc
import check_header_isolation as t3
import check_symbols as t4
import gen_native_smoke as t5

R = Reporter("Contract tools    (3-3, 3-11: T3 headers alone, T4 symbols, T5 smoke programs)")
H = fx.HEADER
ANCHOR = "int64_t scaled(int64_t n);"


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def header(extra):
    return H.replace(ANCHOR, ANCHOR + "\n" + extra)


def run(tool, m=None, **kw):
    rep = tool.run([(fx.wad(m, **kw)[1], "wad")], fx.Args())
    return fx.rules(rep), rep


def only(rules, rule):
    return rules.get(rule) if set(rules) == {rule} else rules


# ── T3 ─────────────────────────────────────────────────────────────────────────
R.section("T3: each header compiles alone, prefixed macros, value types")
eq("a module that follows the contract", run(t3)[0], {})
got = run(t3, files={"bob_gizmo_counter.h": header("inline int64_t broken() { return undeclared_name; }")})[0]
R.record("a header that doesn't compile on its own",
         list(got) == ["R3.isolation"] and "undeclared_name" in got["R3.isolation"][0], got)
eq("a macro without the module's prefix",
   only(run(t3, files={"bob_gizmo_counter.h": header("#define COUNTER_MAX 10")})[0], "R3.macros"),
   ["COUNTER_MAX (bob_gizmo_counter.h), want the prefix BOB_GIZMO_COUNTER_"])
eq("a prefixed macro passes", run(t3, files={"bob_gizmo_counter.h": header("#define BOB_GIZMO_COUNTER_MAX 10")})[0], {})
eq("a macro the header #undefs passes",
   run(t3, files={"bob_gizmo_counter.h": header("#define TMP_X 1\nconstexpr int kx = TMP_X;\n#undef TMP_X")})[0], {})
m = fx.manifest()
m["exports"].append("Raw")
m["types"]["Raw"] = {"cpp": "::Bob::Gizmo::Counter::Raw", "form": "value"}
eq("a value-form type that is a pointer (R5)",
   only(run(t3, m, files={"bob_gizmo_counter.h": header("using Raw = void*;")}, interface=None)[0], "R5.value"),
   ["Raw (::Bob::Gizmo::Counter::Raw) is a pointer"])
m = fx.manifest()
m["cpp"]["headers"] = ["bob_gizmo_counter_parts.h"]
got = run(t3, m, files={"bob_gizmo_counter_parts.h": "#pragma once\ninline Counter twin() { return Counter(); }\n"})[0]
R.record("a part header is compiled alone too",
         list(got) == ["R3.isolation"] and "bob_gizmo_counter_parts.h" in got["R3.isolation"][0], got)
lite = "#pragma once\n#ifndef BOB_GIZMO_COUNTER_LITE_ON\n#error needs the preamble\n#endif\n"
m = fx.manifest()
m["cpp"]["variants"] = {"lite": {"header": "bob_gizmo_counter_lite.h", "sources": [], "lib": "bob_gizmo_counter_lite",
                                 "preamble": ["#define BOB_GIZMO_COUNTER_LITE_ON 1"]}}
eq("a variant's header is compiled after its preamble", run(t3, m, files={"bob_gizmo_counter_lite.h": lite})[0], {})
del m["cpp"]["variants"]["lite"]["preamble"]
got = run(t3, m, files={"bob_gizmo_counter_lite.h": lite})[0]
R.record("... and fails without it", list(got) == ["R3.isolation"] and "needs the preamble" in got["R3.isolation"][0],
         got)

# ── T4 ─────────────────────────────────────────────────────────────────────────
R.section("T4: exported symbols (a wad's sources, compiled)")
got, rep = run(t4)
eq("a module that follows the contract", got, {})
R.record("... its C function and its namespaced C++ function are counted, inline functions aren't",
         any("2 strong symbols" in n and "2 in their module's namespace" in n for n in rep.notes), rep.notes)
for label, extra, rule, want in (
        ("a C function without the module's prefix", 'extern "C" int64_t gizmo_add(int64_t a) { return a; }',
         "R2.c-prefix", "sources: 1 symbol (e.g. gizmo_add)"),
        ("C++ in ::Yeet", "namespace Yeet { int64_t gizmo_helper(int64_t a) { return a; } }",
         "R1.symbols/yeet-flat", "sources: 1 symbol (e.g. Yeet::gizmo_helper)"),
        ("C++ outside any namespace", "int64_t gizmo_global(int64_t a) { return a; }",
         "R1.symbols/global", "sources: 1 symbol (e.g. gizmo_global)"),
        ("C++ in a namespace that is no module's", "namespace Elsewhere { int64_t f(int64_t a) { return a; } }",
         "R1.symbols/foreign", "sources: 1 symbol (e.g. Elsewhere::f)")):
    eq(label, only(run(t4, files={"bob_gizmo_counter.cpp": fx.SOURCE + extra + "\n"})[0], rule), [want])
got, rep = run(t4, files={"bob_gizmo_counter.cpp": fx.SOURCE + "int broken() { return nope; }\n"})
R.record("sources that don't compile are skipped, with the reason",
         got == {} and any("doesn't compile" in r for _, r in rep.skipped), rep.skipped)

# ── T5 ─────────────────────────────────────────────────────────────────────────
R.section("T5: a smoke program per module (compile only)")
got, rep = run(t5)
eq("a module that follows the contract", got, {})
eq("... every routed selector and property is sent and compiles",
   {k: v for k, v in rep.data["coverage"]["Bob.Gizmo.Counter"].items() if k in ("sent", "built")},
   {"sent": 4, "built": 4})

m = fx.manifest()
sels = m["routing"][0]["selectors"]
sels.append({"selector": "broken:", "param_types": ["Int"], "call": "::Bob::Gizmo::Counter::Counter::nope({0})"})
sels.append({"selector": "loose:", "call": "::Bob::Gizmo::Counter::Counter::add({0}, 1)"})
sels.append({"selector": "each:", "param_types": ["Int"], "call": "::Bob::Gizmo::Counter::Counter::add({0}, 1)",
             "closure_args": {"0": {"param_type": "Int"}}})
got, rep = run(t5, m, interface=None)
R.record("a template that doesn't compile is reported against its selector",
         list(got) == ["T5.compile"] and len(got["T5.compile"]) == 1
         and got["T5.compile"][0].startswith("+[Counter broken:]: ") and "nope" in got["T5.compile"][0], got)
cov = rep.data["coverage"]["Bob.Gizmo.Counter"]
eq("... the rest still compile", (cov["sent"], cov["built"]), (5, 4))
eq("... untyped parameters and closures aren't exercised, and are counted",
   cov["not_exercised"], {"parameters without param_types": 1, "closure arguments": 1})

# Onevalue phase 6 (the inbound seam): a declared `returns` is BOUND — `R v = [send];` —
# so a return the native's C++ result cannot become is a T5.compile finding. (An Int
# result declared as a String is NOT caught: every primitive is the one Value in Yeet,
# so the binding compiles; the generator reads a YEET_API method's return off the C++,
# and only a hand-written sugar route can lie about a primitive.)
m = fx.manifest()
m["routing"][0]["selectors"].append({"selector": "lies:", "param_types": ["Int"], "returns": "Counter",
                                     "call": "::Bob::Gizmo::Counter::Counter::add({0}, 1)"})
got = run(t5, m, interface=None)[0]
R.record("a declared return the C++ result cannot become is reported against its selector (phase 6)",
         list(got) == ["T5.compile"] and len(got["T5.compile"]) == 1
         and got["T5.compile"][0].startswith("+[Counter lies:]: "), got)
m = fx.manifest()
m["routing"][0]["selectors"].append({"selector": "truth:", "param_types": ["Int"], "returns": "Int",
                                     "call": "::Bob::Gizmo::Counter::Counter::add({0}, 1)"})
got = run(t5, m, interface=None)[0]
eq("... and a true one binds and compiles", got, {})

# a hand-declared param type the C++ accepts only by implicit
# arithmetic conversion compiles, so T5.compile never saw it. The conversion pass does:
# `Float` declared over add(int64_t, …) emits yeet_arg_float → double → int64_t, a
# -Wfloat-conversion at the call site inside the smoke method → T5.param_types.
m = fx.manifest()
m["routing"][0]["selectors"].append({"selector": "narrow:", "param_types": ["Float"], "returns": "Int",
                                     "call": "::Bob::Gizmo::Counter::Counter::add({0}, 1)"})
got, rep = run(t5, m, interface=None)
R.record("a declared Float over an int64_t parameter is a T5.param_types finding (§9)",
         list(got) == ["T5.param_types"] and len(got["T5.param_types"]) == 1
         and got["T5.param_types"][0].startswith("+[Counter narrow:]: ")
         and "int64_t" in got["T5.param_types"][0] and "double" in got["T5.param_types"][0], got)
eq("... and the route stays in the program (it compiles; the manifest is what is wrong)",
   {k: v for k, v in rep.data["coverage"]["Bob.Gizmo.Counter"].items() if k in ("sent", "built")},
   {"sent": 5, "built": 5})
# the allowlist excuses a named route, as a note, and nothing else
_saved_allow = t5._param_types_allowlist
try:
    t5._param_types_allowlist = lambda: {"Bob.Gizmo.Counter: +[Counter narrow:]"}
    got, rep = run(t5, m, interface=None)
    eq("... an allowlisted route is not a finding", got, {})
    R.record("... and is reported as a note", any("allowlisted" in n and "narrow:" in n for n in rep.notes), rep.notes)
finally:
    t5._param_types_allowlist = _saved_allow
m = fx.manifest()
m["routing"][0]["selectors"].append({"selector": "wide:", "param_types": ["Int"], "returns": "Int",
                                     "call": "::Bob::Gizmo::Counter::Counter::add({0}, 1)"})
eq("a declared Int over an int64_t parameter is exact and clean", run(t5, m, interface=None)[0], {})

m = fx.manifest()
m["routing"][0]["selectors"].append({"selector": "bad:", "param_types": ["Int"], "call": "f({3})"})
got = run(t5, m, interface=None)[0]
R.record("a template codegen can't fill (a missing argument) is a codegen failure of that selector",
         list(got) == ["T5.codegen"] and got["T5.codegen"][0].startswith("+[Counter bad:]"), got)

m = fx.manifest()
m["properties"]["Counter"]["start"]["call"] = "this->start"
got = run(t5, m)[0]
R.record("a property template that ignores its receiver doesn't compile",
         list(got) == ["T5.compile"] and got["T5.compile"][0].startswith("Counter.start: "), got)

# Codegen passes the parameters of its own value types (String, Array, Map,
# Set) as const references, so a mutating selector can't be sent to one; a
# manifest's value type is passed by value. T5 retries such a send on a local
# copy (3-8b). The failure is classified by its message, checked here directly;
# Core's -[Set removeAll], below, is the real case.
mods = nc.load_modules([(fx.wad()[1], "wad")])[0]
prelude = set(t5._driver()._platform_registry().prelude)
job = t5.Job(mods[0], None, fx.wad()[0], lambda n: "Bob.Gizmo.Counter" if n == "Counter" else None, prelude)
const_msg = "passing 'const X' as 'this' argument discards qualifiers [-fpermissive]"
it = next(i for i in job.items if i.desc == "-[Counter twice:]")
job.fail(it.method, "T5.compile", const_msg)
eq("a const-qualifier failure of a send to a value receiver is retried on a local copy (3-8b)",
   (job.failed, it.header, it.body),
   ([], f"{it.method}:(Counter)r a1:(Int)a1", "Counter c = r; Int v = [c twice:a1];"))
job.fail(it.method, "T5.compile", const_msg)
eq("... and is T5.const if the copy fails the same way",
   [(i.desc, rule, msg) for i, rule, msg in job.failed],
   [("-[Counter twice:]", "T5.const", const_msg + " (sent to a local copy)")])
it = next(i for i in job.items if i.desc == "+[Counter add:to:]")
job.fail(it.method, "T5.compile", const_msg)
eq("... a class method's is T5.compile (there is no receiver to copy)", job.failed[-1][1], "T5.compile")
core = next(m for m in nc.load_modules(nc.builtin_dirs())[0] if m.path == "Yeet.Core")
copy_header, copy_body = next(i.copy for i in t5.plan(core, lambda n: True)[0] if i.desc == "-[Set removeAll]")
eq("... a Set receiver's copy has an element type (an untyped Set, of std::any, can't be copied)",
   (copy_header.split(":", 1)[1], copy_body), ("(Set#Int)r", "Set#Int c = r; [c removeAll];"))

m = fx.manifest()
m["exports"].append("Pair")
got = run(t5, m, interface=None,
          files={"bob_gizmo_counter.h": header("template<typename A> class Pair { public: A first; };")})[0]
R.record("an export that can't be a parameter type (a class template)",
         list(got) == ["T5.types"] and got["T5.types"][0].startswith("Pair as a parameter type: "), got)

m = fx.manifest()
m["exports"].append("BackgroundTimer")
label = "a wad whose export another module exports too: no build can load it, so its program isn't built " \
        "(3-11; T5 failed to run)"
try:
    got = run(t5, m, files={"bob_gizmo_counter.h": header("class BackgroundTimer {};")})[0]
except Exception as e:                                   # what T5 did before 3-11
    R.fail(label, f"T5 raised {type(e).__name__}: {e}")
else:
    eq(label, got, {"T5.module": ["no build can load the module: 'BackgroundTimer' is exported by both "
                                  "Yeet.Foundation.Timer and Bob.Gizmo.Counter (a name a manifest exports "
                                  "belongs to one module)"]})

R.section("the native test wad and Serial pass T3 and T5 (they follow the contract since 3-4)")
wad = [(os.path.join(nc.TEST_WAD, "extern"), "wad")]
ext = [(nc.module_extern("Yeet.Hardware.Serial"), "modules")]   # platform/modules/Yeet.Hardware.Serial (design v0.1 P2)
eq("T3", fx.rules(t3.run(wad + ext, fx.Args())), {})
rep = t5.run(wad + ext, fx.Args())
eq("T5", fx.rules(rep), {})
eq("... every selector of Tally and Counter is sent and compiles",
   {k: v for k, v in rep.data["coverage"]["Alice.Native.Tally"].items() if k in ("sent", "built")},
   {"sent": 8, "built": 8})
eq("... and every one of SerialPort's",
   {k: v for k, v in rep.data["coverage"]["Yeet.Hardware.Serial"].items() if k in ("sent", "built")},
   {"sent": 5, "built": 5})
R.record("... R5's behaviour is checked against an SDK (test_contract_sdk.py); here it's noted, not run",
         any("Counter: not checked (the check runs a program" in n for n in rep.notes)
         and any("SerialPort: not checked (no class method opens it without arguments)" in n for n in rep.notes),
         rep.notes)

R.section("the routing T5 found broken in 3-3 compiles (fixed in 3-4)")
# EventLoop's instance sends (form `ref` rendered `->` on a C++ reference),
# Theme's ComponentStyle setters (form `ptr` on a value type) and UI's UIElement
# and UIControl properties (templates that ignored their receiver).
rep = t5.run(nc.builtin_dirs(), fx.Args(module=["Yeet.Foundation.EventLoop", "Yeet.Graphics.Theme",
                                                "Yeet.Graphics.UI"]))
eq("T5 over EventLoop, Theme and UI (and UI's headless variant) finds nothing", fx.rules(rep), {})

R.section("Core's last T5 findings, resolved in 3-8b")
# The value-param read-only-view diagnostic (value_param_mutation) now rejects a
# mutating send to a value-type parameter at the yeetc stage, so T5 drives it onto
# a local copy there instead of at the C++ stage. This also catches the untyped
# Array mutators (-[Array removeAll]/removeLast/removeAt:) that used to slip through
# as uninstantiated-template bodies g++ never const-checked — so they now join
# -[Set removeAll] in the copy set. Everything still builds; nothing is a finding.
rep = t5.run(nc.builtin_dirs(), fx.Args(module=["Yeet.Core"]))
# Onevalue phase 6: appendAll: joined when its param_types were declared (every Core
# route declares them now), so T5 sees it as the value-param mutator it is.
_core_on_copy = ["-[Array removeAll]", "-[Array removeLast]", "-[Array removeAt:]", "-[Array appendAll:]", "-[Set removeAll]"]
eq("T5 over Core finds nothing: Entry is a parameter type, and the value-param mutators copy", fx.rules(rep), {})
eq("... the value-type-parameter mutators are each sent to a local copy (const-reference parameters)",
   rep.data["coverage"]["Yeet.Core"]["on_copy"], _core_on_copy)
R.record("... and the report says so",
         any("sent to a local copy" in n and all(f"Yeet.Core: {d}" in n for d in _core_on_copy)
             for n in rep.notes), rep.notes)

sys.exit(R.finish())
