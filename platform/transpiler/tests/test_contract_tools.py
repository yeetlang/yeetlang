#!/usr/bin/env python3
"""
test_contract_tools.py — the native wad contract tools that need no compiler
(contract v1.0 §3; imports step 3-3): T1 check_manifest_schema and T2
check_native_names, and the C++ name scanner T2 is built on.

Each case starts from a synthetic wad that follows the contract
(_contract_fixtures: Bob.Gizmo.Counter), changes one thing, and checks that
the tool reports that and nothing else. Since 3-11 T2 also reports an export
another module a build can load exports too (R0.unique), which stopped the
build and made T5 fail to run, and since 3-13 a missing or stale generated
interface, interfaces/<Namespace>.yeeti (R4.yeeti; wad_interface.py renders
it). Over the real tree: the published
schema describes every manifest (the only T1 finding is the missing
`contract` field, until the stdlib adopts the contract in 3-5), and T2 checks
every manifest without failing.

T3–T5 compile C++: test_contract_compile.py (Codegen-compile phase) and
test_contract_sdk.py (after the SDK install).

contract_report.py runs the tools: as a report it exits 0 whatever they find,
and with --strict, the gate build-platform and `yeet wad check` run since
3-8c, it exits 1 if they find anything or one fails to run (checked here with
T1 and T2).
"""
import contextlib
import glob
import io
import json
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
from _report import Reporter
import _contract_fixtures as fx
import native_contract as nc
import check_manifest_schema as t1
import check_native_names as t2
import check_lane_kinds as l1
import shutil as _shutil

R = Reporter("Contract tools    (3-3, 3-8c, 3-11, 3-13: T1 manifest schema, T2 names and files, the gate's exit status)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def t1_rules(m):
    return fx.rules(t1.run([(fx.wad(m)[1], "wad")], fx.Args()))


def t2_rules(m=None, **kw):
    return fx.rules(t2.run([(fx.wad(m, **kw)[1], "wad")], fx.Args()))


def only(rules, rule):
    """The details of `rule`, if it is the only rule reported."""
    return rules.get(rule) if set(rules) == {rule} else rules


# ── T1 ─────────────────────────────────────────────────────────────────────────
R.section("T1: the published schema")
schema = t1.load_schema()
R.record("the schema is at platform/schemas/manifest.schema.json",
         os.path.exists(os.path.join(nc.PLATFORM, "schemas", "manifest.schema.json")))
eq("a manifest that follows the contract passes", t1_rules(fx.manifest()), {})

m = fx.manifest()
del m["contract"]
eq("no `contract` field", list(t1_rules(m)), ["contract"])
m = fx.manifest()
m["contract"] = "2.0"
eq("an unknown major version", only(t1_rules(m), "contract"),
   ['contract "2.0": unknown major version (this toolchain knows 1.x)'])
m = fx.manifest()
m["contract"] = "1.3"
eq("a newer minor of a known major passes", t1_rules(m), {})

m = fx.manifest()
m["colour"] = "red"
eq("an unknown top-level key", only(t1_rules(m), "schema"), ["(top level): unknown key 'colour'"])
m = fx.manifest()
m["routing"][1]["selectors"][0]["retuns"] = "Int"
eq("an unknown key deep inside routing names where it is", only(t1_rules(m), "schema"),
   ["routing[1].selectors[0]: unknown key 'retuns'"])
m = fx.manifest()
m["types"]["Counter"]["form"] = "pointer"
eq("a form that doesn't exist", only(t1_rules(m), "schema"),
   ['types.Counter.form: "pointer" is not one of "ptr", "value", "ref", "handle"'])
m = fx.manifest()
m["types"]["Counter"]["form"] = "handle"
eq("a handle type without `release` (R5)", only(t1_rules(m), "schema"),
   ["types.Counter: missing required key 'release'"])
m = fx.manifest()
m["types"]["Counter"]["serialized"] = True
eq("a serialized type-entry flag validates (Step C S9)", t1_rules(m), {})
m = fx.manifest()
m["types"]["Counter"]["serialized"] = "yes"
R.record("a non-boolean `serialized` is rejected", list(t1_rules(m)) == ["schema"]
         and "serialized" in t1_rules(m)["schema"][0], t1_rules(m))
m = fx.manifest()
m["exports"].append("Counter")
eq("an export listed twice", only(t1_rules(m), "schema"), ['exports: "Counter" is listed twice'])
m = fx.manifest()
m["path"] = "Bob.gizmo.Counter"
R.record("a lowercase path segment", list(t1_rules(m)) == ["schema"] and "path:" in t1_rules(m)["schema"][0],
         t1_rules(m))
m = fx.manifest()
m["routing"] = m["routing"][0]
eq("routing may be a single block", t1_rules(m), {})
m = fx.manifest()
m["// note"] = "comment keys are allowed anywhere"
m["routing"][0]["// why"] = "x"
eq("'//' comment keys", t1_rules(m), {})
rep = t1.run([(fx.wad(raw_manifest="{ not json")[1], "wad")], fx.Args())
eq("a manifest that isn't JSON", list(fx.rules(rep)), ["json"])

try:
    import jsonschema
except ImportError:
    jsonschema = None
if jsonschema is None:
    R.fail("the schema agrees with jsonschema", "the jsonschema package isn't installed: install python3-jsonschema")  # a missing dependency fails (module selection design §6)
else:
    jsonschema.Draft202012Validator.check_schema(schema)
    V = jsonschema.Draft202012Validator(schema)
    disagree = []
    paths = ([p for d, _ in nc.builtin_dirs() for p in glob.glob(os.path.join(d, "manifests", "*.json"))]
             + glob.glob(os.path.join(nc.TEST_WAD, "extern", "manifests", "*.json")))
    for p in sorted(paths):
        with open(p) as f:
            mm = json.load(f)
        for variant in (mm, dict(mm, contract="1.0")):
            if bool(list(V.iter_errors(variant))) != bool(t1.validate(variant, schema)):
                disagree.append(os.path.basename(p))
    eq("the built-in validator agrees with jsonschema on every manifest", disagree, [])

rep = t1.run(nc.default_dirs(), fx.Args())
n_manifests = sum(len(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))) for d, _ in nc.default_dirs())
eq("over the tree: every manifest is checked", len(rep.checked), n_manifests)
eq("over the tree: the schema describes every manifest (the only finding is the missing `contract`)",
   sorted(set(fx.rules(rep))), ["contract"] if fx.rules(rep) else [])

# ── the C++ name scanner ──────────────────────────────────────────────────────
R.section("the C++ names a template refers to")
for text, want in (
        ("File::exists({0})", [("File::exists", "qualified")]),
        ("::std::shared_ptr<::Yeet::Graphics::Bitmap::Bitmap>",
         [("::std::shared_ptr", "qualified"), ("::Yeet::Graphics::Bitmap::Bitmap", "qualified")]),
        ("yeet_serial_open(::std::string({0}).c_str(), {1})",
         [("yeet_serial_open", "call"), ("::std::string", "qualified")]),
        ("{recv}.size() + {recv}->count()", []),
        ('::std::string("File::exists(x)") /* Bytes */ // Date', [("::std::string", "qualified")]),
        ("static_cast<int64_t>(0x2a)", []),
        ("YeetSet<typename ::std::decay_t<decltype({0})>::value_type>::initWithArray({0})",
         [("YeetSet", "type"), ("::std::decay_t", "qualified")]),
        ("[&]{ auto _r = helper({0}); return _r; }()", [("helper", "call")]),
):
    eq(f"{text}", nc.cpp_names(nc.literal_text(text)), want)
eq("named extras ({args}, {elem_targ}, {loc}) are dropped, {recv} and positions become values",
   nc.literal_text("f{elem_targ}({recv}{args}, {0}, {loc}, {{x}})"), "f(0, 0, , {x})")

# ── T2 ─────────────────────────────────────────────────────────────────────────
R.section("T2: a module that follows the contract")
rep = t2.run([(fx.wad()[1], "wad")], fx.Args())
eq("no findings", fx.rules(rep), {})
R.record("its interface is checked", any("1 interfaces" in n for n in rep.notes), rep.notes)

R.section("T2: R0, every export a same-named C++ type")
m = fx.manifest()
m["exports"].append("Gadget")
eq("an export with no C++ type", only(t2_rules(m), "R0.type"),
   ["Gadget: no C++ type named Gadget in the module's files"])
eq("... a `using` alias counts", t2_rules(m, files={"bob_gizmo_counter.h": fx.HEADER.replace(
    "int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\nusing Gadget = Counter;")}), {})
m = fx.manifest()
m["types"]["Counter"]["cpp"] = "::Bob::Gizmo::Counter::Other"
eq("types.cpp naming another type", only(t2_rules(m), "R0.type"),
   ["Counter: types.cpp names another type (::Bob::Gizmo::Counter::Other)"])
m["types"]["Counter"]["cpp"] = "::Bob::Gizmo::Counter::CounterPtr"
eq("... a smart-pointer alias of the same type counts",
   t2_rules(m, files={"bob_gizmo_counter.h": fx.HEADER.replace(
       "int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\nusing CounterPtr = ::std::shared_ptr<Counter>;")}),
   {})
m = fx.manifest()
m["routing"].append({"receiver_type": "Hidden", "receiver_form": "static", "selectors": [
    {"selector": "ping", "call": "::Bob::Gizmo::Counter::Counter::name()"}]})
eq("routing for a name the module doesn't export", only(t2_rules(m), "R0.internal"),
   ["routing for Hidden, which the module doesn't export"])
m["routing"][-1]["internal"] = True
eq("... marked internal, it passes", t2_rules(m), {})
m["routing"][-1]["receiver_type"] = "Counter"
eq("internal routing for an export", only(t2_rules(m, interface=None), "R0.internal"),
   ["Counter is exported, but its routing is marked internal"])

R.section("T2: R0, each exported name belongs to one module (3-11)")


def with_class(name):
    """The fixture's header, with a C++ class `name` in the module's namespace."""
    return {"bob_gizmo_counter.h": fx.HEADER.replace("int64_t scaled(int64_t n);",
                                                     f"int64_t scaled(int64_t n);\nclass {name} {{}};")}


m = fx.manifest()
m["exports"].append("BackgroundTimer")
eq("an export a stdlib module exports too (a build stops on it)", only(t2_rules(m, files=with_class("BackgroundTimer")),
                                                                      "R0.unique"),
   ["BackgroundTimer is exported by Yeet.Foundation.Timer too: a build loads only one module exporting a name"])
m = fx.manifest()
m["exports"].append("YeetTest")
eq("... or one Yeet.Testing declares", only(t2_rules(m, files=with_class("YeetTest")), "R0.unique"),
   ["YeetTest is exported by Yeet.Testing too: a build loads only one module exporting a name"])
rep = t2.run([(fx.wad()[1], "wad"), (os.path.join(nc.TEST_WAD, "extern"), "wad")], fx.Args())
eq("... or another module checked with it: both are reported (the test wad's Tally exports Counter too)",
   sorted((mod, d) for r, mod, d in rep.findings if r == "R0.unique"),
   [("Alice.Native.Tally", "Counter is exported by Bob.Gizmo.Counter too: a build loads only one module "
                           "exporting a name"),
    ("Bob.Gizmo.Counter", "Counter is exported by Alice.Native.Tally too: a build loads only one module "
                          "exporting a name")])

R.section("T2: R4, the generated interface (3-13)")
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
from transpiler import wad_interface
eq("a wad without its generated interface", only(t2_rules(yeeti=False), "R4.yeeti"),
   ["interfaces/Bob.Gizmo.yeeti is missing: write it with `yeet wad interface`"])
root, ext = fx.wad(interface=None)
mpath = os.path.join(ext, "manifests", "counter.manifest.json")
m = json.load(open(mpath))
m["routing"][0]["selectors"][1]["returns"] = "Int"
with open(mpath, "w") as f:
    json.dump(m, f, indent=2)
eq("... or one the manifests have changed since", only(fx.rules(t2.run([(ext, "wad")], fx.Args())), "R4.yeeti"),
   ["interfaces/Bob.Gizmo.yeeti doesn't match the manifests: write it with `yeet wad interface`"])
text = wad_interface.render(fx.wad()[1])
eq("the interface: the module's import line, and each export's properties and routed selectors, with their types",
   text[text.index("// ── Bob.Gizmo.Counter"):].split("\n")[1:],
   ["// import Bob.Gizmo.Counter: Counter;", "",
    "class Counter {   // a value: copied on assignment",
    "    Int start;",
    "    + (Int) add:(Int) to:(Int);   // @call",
    "    + (String) name;   // @call",
    "    - (Int) twice:(Int);   // @call",
    "}", ""])
SERIAL = nc.module_extern("Yeet.Hardware.Serial")
eq("... its file is named after the wad's namespace; a platform module's after its path (design v0.1 §4.3)",
   (wad_interface.file_name(fx.wad()[1]), wad_interface.file_name(SERIAL)),
   ("Bob.Gizmo.yeeti", "Yeet.Hardware.Serial.yeeti"))
eq("... a folder with no project around it gets extern.yeeti (the legacy platform/extern)",
   wad_interface.file_name(os.path.join(fx.wad()[1], "..", "nowhere", "extern")), "extern.yeeti")
eq("... and the platform's are current (every module's own interfaces/<Path>.yeeti, `yeet wad interface`'s)",
   (wad_interface.status(SERIAL), wad_interface.status(os.path.join(nc.TEST_WAD, "extern"))), ("current", "current"))

# a stub's `doc_selectors` surface built-in selectors the manifest
# doesn't carry (Map's get:/set:to:/…) and the Stream virtuals, for the interface only.
_mods = os.path.dirname(SERIAL.rstrip("/").rstrip("extern").rstrip("/"))  # platform/modules
_core = os.path.join(_mods, "Yeet.Core", "extern")
_http = os.path.join(_mods, "Yeet.Net.HTTP", "extern")
_core_yeeti = wad_interface.render(_core)
R.record("#14.6: Map's built-in get:/set:to:/entries now appear in the interface",
         all(s in _core_yeeti for s in ("- get:;", "- (void) set: to:;", "- (Array) entries;")),
         _core_yeeti[_core_yeeti.find("class Map"):][:400])
R.record("#14.6: the doc-only note is present when (and only when) a module has doc_selectors",
         "built-in` is a compiler built-in" in _core_yeeti
         and "built-in` is a compiler built-in" not in wad_interface.render(SERIAL),
         "note gating wrong")
_http_yeeti = wad_interface.render(_http)
R.record("#14.6: StreamHandler/StreamSink override virtuals appear in the interface",
         "- (void) onChunk:(String);" in _http_yeeti and "- (void) onStatus:(Int);" in _http_yeeti,
         _http_yeeti[_http_yeeti.find("class StreamSink"):][:300])

R.section("T2: R1, names from the path")
m = fx.manifest()
m["module"] = "Counter"
eq("`module` isn't the path", only(t2_rules(m), "R1.module"), ["`module` is 'Counter', want 'Bob.Gizmo.Counter'"])
m = fx.manifest()
m["path"] = m["module"] = "Carol.Gizmo.Counter"
R.record("a wad module outside the wad's namespace",
         "not under the wad's namespace Bob.Gizmo" in " ".join(t2_rules(m).get("R1.path", [])), t2_rules(m))
m = fx.manifest()
m["path"] = m["module"] = "Yeet.Gizmo.Counter"
R.record("a wad module in the reserved Yeet author",
         "the Yeet author is reserved for first-party code" in t2_rules(m).get("R1.path", []), t2_rules(m))
m = fx.manifest()
m["cpp"] = {"header": "counter.h", "sources": ["counter.cpp"], "lib": "counter"}
eq("file and library names", only(t2_rules(m, files={"counter.h": fx.HEADER, "counter.cpp": fx.SOURCE,
                                                       "bob_gizmo_counter.h": None, "bob_gizmo_counter.cpp": None}),
                                  "R1.files"),
   ["header counter.h, want bob_gizmo_counter.h",
    "sources counter.cpp, want bob_gizmo_counter.cpp or bob_gizmo_counter_<part>.cpp",
    "lib counter, want bob_gizmo_counter"])
m = fx.manifest()
m["cpp"]["headers"] = ["bob_gizmo_counter_parts.h"]
m["cpp"]["variants"] = {"lite": {"header": "bob_gizmo_counter_lite.h", "sources": ["bob_gizmo_counter_lite.cpp"],
                                 "lib": "bob_gizmo_counter_lite"}}
eq("part files and a variant's files", t2_rules(m, files={"bob_gizmo_counter_parts.h": "#pragma once\n",
                                                          "bob_gizmo_counter_lite.h": "#pragma once\n",
                                                          "bob_gizmo_counter_lite.cpp": "\n"}), {})

R.section("T2: R4, names written in full")
for label, cpp_type, rule, want in (
        ("a bare type", "Counter", "R4.types/bare", "Counter: Counter (Bob.Gizmo.Counter)"),
        ("a type in ::Yeet, outside a module", "::Yeet::Counter", "R4.types/yeet-flat", "Counter: ::Yeet::Counter"),
        ("another module's namespace", "::Yeet::Foundation::OS::Counter", "R4.types/other-module",
         "Counter: ::Yeet::Foundation::OS::Counter (Yeet.Foundation.OS)"),
        ("a namespace that is no module's", "::Bob::Elsewhere::Counter", "R4.types/foreign",
         "Counter: ::Bob::Elsewhere::Counter"),
        ("the module's namespace without the leading ::", "Bob::Gizmo::Counter::Counter", "R4.types/relative",
         "Counter: Bob::Gizmo::Counter::Counter (Bob.Gizmo.Counter)")):
    m = fx.manifest()
    m["types"]["Counter"]["cpp"] = cpp_type
    eq(label, only(t2_rules(m), rule), [want])
for label, call, rule, want in (
        ("a bare name in a template", "Counter::add({0}, {1})", "R4.templates/bare",
         "Counter add:to:: Counter::add (Bob.Gizmo.Counter)"),
        ("a function without the C prefix", "gizmo_add({0}, {1})", "R4.templates/unprefixed",
         "Counter add:to:: gizmo_add"),
        ("std:: without the leading ::", "::Bob::Gizmo::Counter::Counter::add(std::max({0}, {1}), {1})",
         "R4.templates/std-relative", "Counter add:to:: std::max"),
        ("a Core helper another module calls", "yeet_array_contains({0}, {1})", "R4.templates/core-helper",
         "Counter add:to:: yeet_array_contains")):
    m = fx.manifest()
    m["routing"][0]["selectors"][0]["call"] = call
    eq(label, only(t2_rules(m), rule), [want])
m = fx.manifest()
m["routing"][0]["selectors"][0]["call"] = "bob_gizmo_counter_add({0}, {1})"
eq("a C function with the module's prefix passes", t2_rules(m), {})
m = fx.manifest()
m["properties"]["Counter"]["start"]["call"] = "Counter::startOf({recv})"
eq("property templates are checked too", only(t2_rules(m), "R4.templates/bare"),
   ["Counter.start: Counter::startOf (Bob.Gizmo.Counter)"])

R.section("T2: R4, every file named")
eq("a file no manifest names", only(t2_rules(files={"bob_gizmo_counter_extra.h": "#pragma once\n"}), "R4.files"),
   ["bob_gizmo_counter_extra.h is named by no manifest"])
eq("a named file that's missing", only(t2_rules(files={"bob_gizmo_counter.cpp": None}), "R4.files"),
   ["sources bob_gizmo_counter.cpp doesn't exist"])

R.section("T2: R4, interfaces/*.yeet against the manifest")
eq("a declared selector that isn't routed",
   only(t2_rules(interface=fx.INTERFACE.replace("}", "    -(Int) half:(Int)n\n}")), "R4.interfaces"),
   ["interfaces/Counter.yeet: -half: on Counter isn't routed"])
eq("a routed selector the interface doesn't declare",
   only(t2_rules(interface=fx.INTERFACE.replace("    +(String) name\n", "")), "R4.interfaces"),
   ["interfaces/Counter.yeet: Counter routes +name, which the interface doesn't declare"])
eq("a protocol for a name the manifest doesn't export",
   only(t2_rules(interface=fx.INTERFACE + "protocol Widget {\n    -(Int) size\n}\n"), "R4.interfaces"),
   ["interfaces/Counter.yeet declares Widget, which no manifest here exports"])

R.section("T2: R5, a handle's release function")
m = fx.manifest()
m["exports"].append("Port")
m["types"]["Port"] = {"cpp": "::Bob::Gizmo::Counter::Port", "form": "handle", "release": "bob_gizmo_counter_close"}
m["abi"]["bob_gizmo_counter_close"] = {"ret": "void", "params": ["ptr"]}
port = fx.HEADER.replace("int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\nclass Port {};")
rep = t2.run([(fx.wad(m, files={"bob_gizmo_counter.h": port})[1], "wad")], fx.Args())
eq("a handle whose release is in the C ABI passes", fx.rules(rep), {})
R.record("... and the R5 note goes away", not any("handle" in n for n in rep.notes), rep.notes)
del m["abi"]["bob_gizmo_counter_close"]
eq("a release function that isn't in the `abi`", only(t2_rules(m, files={"bob_gizmo_counter.h": port}), "R5.release"),
   ["Port: release bob_gizmo_counter_close isn't in the module's `abi`"])

R.section("T2: R7, every ptr-form type carries a lane_kind (Homelane, HOMELANE-design §6 / D5)")
m = fx.manifest()
m["exports"].append("Port")
m["types"]["Port"] = {"cpp": "::std::shared_ptr<::Bob::Gizmo::Counter::Port>", "form": "ptr"}
port = fx.HEADER.replace("int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\nclass Port {};")
eq("a ptr-form type with no lane_kind is a hard finding (no warning period)",
   only(t2_rules(m, files={"bob_gizmo_counter.h": port}), "R7.lane"),
   ["Port: a ptr-form type with no lane_kind — write `/// @lane handle|service|data|record` above `class Port` "
    "in the module header (HOMELANE-design §6; D5: hard error)"])
m["types"]["Port"]["lane_kind"] = "handle"
rep = t2.run([(fx.wad(m, files={"bob_gizmo_counter.h": port})[1], "wad")], fx.Args())
eq("... marked, it passes", fx.rules(rep), {})
R.record("... and the R7 note counts it", any("1 ptr-form type checked" in n for n in rep.notes), rep.notes)
m["types"]["Port"]["lane_kind"] = "actor"
eq("a lane_kind outside the four is a finding (T1 rejects it too)",
   only(t2_rules(m, files={"bob_gizmo_counter.h": port}), "R7.lane"),
   ["Port: lane_kind 'actor' is not one of handle, service, data, record"])
eq("... T1: the schema's enum", only(t1_rules(m), "schema"),
   ['types.Port.lane_kind: "actor" is not one of "handle", "service", "data", "record"'])
m["types"]["Port"]["lane_kind"] = "handle"
m["types"]["Counter"]["lane_kind"] = "record"
eq("a value-form type with a lane_kind is a finding",
   only(t2_rules(m, files={"bob_gizmo_counter.h": port}), "R7.lane"),
   ["Counter: a value-form type carries lane_kind 'record'; a value is copied across lanes and has no lane kind"])
del m["types"]["Counter"]["lane_kind"]
m["routing"].append({"receiver_type": "Port", "receiver_form": "ptr", "selectors": [
    {"selector": "flush", "call": "flush()", "returns": "void", "lane_kind": "service"}]})
port2 = port.replace("class Port {};", "class Port { public: void flush() {} };")
iface2 = fx.INTERFACE + "protocol Port {\n    -(void) flush\n}\n"
eq("a `service` member override on a handle type passes",
   t2_rules(m, files={"bob_gizmo_counter.h": port2}, interface=iface2), {})
m["types"]["Port"]["lane_kind"] = "record"
eq("... but on a record type it is a finding (a record is read-only by kind)",
   only(t2_rules(m, files={"bob_gizmo_counter.h": port2}, interface=iface2), "R7.lane"),
   ["Port -flush: a `service` member override on a type whose kind is 'record' — only a handle or data member can be overridden"])
m["types"]["Port"]["lane_kind"] = "handle"
m["routing"][-1]["selectors"][0]["lane_kind"] = "handle"
eq("a member override other than `service` is a finding",
   only(t2_rules(m, files={"bob_gizmo_counter.h": port2}, interface=iface2), "R7.lane"),
   ["Port -flush: member lane_kind 'handle'; the only member override is `service` (§6.1)"])

R.section("L1: a `/// @lane` kind is honest about its C++ (Homelane D7)")
def l1_rules(m, header):
    return fx.rules(l1.run([(fx.wad(m, files={"bob_gizmo_counter.h": header})[1], "wad")], fx.Args()))
if _shutil.which("clang++") is None:
    R.record("L1 needs clang++ (skipped here, enforced where clang is present)", True)
else:
    _L1_BASE = fx.HEADER.replace("int64_t scaled(int64_t n);", "int64_t scaled(int64_t n);\n{CLASS}")
    def l1_manifest(kind, members, props=None, form="ptr"):
        m = fx.manifest()
        m["exports"].append("Port")
        m["types"]["Port"] = {"cpp": "::std::shared_ptr<::Bob::Gizmo::Counter::Port>", "form": form, "lane_kind": kind}
        m["routing"].append({"receiver_type": "Port", "receiver_form": form, "selectors": members})
        if props:
            m["properties"]["Port"] = props
        return m
    # service: a member with no lock, no atomic, no post, touching mutable state -> finding
    svc = l1_manifest("service", [{"selector": "bump", "call": "bump()", "returns": "void"}])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int64_t n = 0; void bump() { ++n; } };")
    eq("a `service` member that locks nothing and touches mutable state is a finding", only(l1_rules(svc, hdr), "L1.service"),
       ["Port::bump: a `service` member that neither locks, is atomic, posts, nor reads only immutable state (D7)"])
    hdr = _L1_BASE.replace("{CLASS}", "#include <mutex>\nclass Port { public: int64_t n = 0; ::std::mutex m; void bump() { ::std::lock_guard<::std::mutex> g(m); ++n; } };")
    eq("... under a lock it passes", l1_rules(svc, hdr), {})
    hdr = _L1_BASE.replace("{CLASS}", "#include <atomic>\nclass Port { public: ::std::atomic<int64_t> n{0}; void bump() { n.fetch_add(1); } };")
    eq("... atomic passes", l1_rules(svc, hdr), {})
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int64_t n = 0; void bump() { helper(); } private: void helper() { ++n; } };")
    eq("... a delegate that locks nothing either is still a finding (one level followed)", list(l1_rules(svc, hdr)), ["L1.service"])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int64_t n = 0;\n    // @lane-ok: n is written once at construction by the factory, never after\n    void bump() { ++n; } };")
    rep = l1.run([(fx.wad(svc, files={"bob_gizmo_counter.h": hdr})[1], "wad")], fx.Args())
    eq("... the reviewed-comment escape hatch exempts it", fx.rules(rep), {})
    R.record("... and the hatch's reason is recorded in the notes", any("@lane-ok Bob.Gizmo.Counter Port::bump: n is written once" in n for n in rep.notes), rep.notes)
    # a const member reading only immutable state passes without a lock
    svc2 = l1_manifest("service", [{"selector": "name", "call": "name()", "returns": "String"}])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: explicit Port(::std::string n) : _n(n) {} ::std::string name() const { return _n; } private: ::std::string _n; };")
    eq("a const `service` member reading state set only at construction passes", l1_rules(svc2, hdr), {})
    # record: a non-const public member -> finding
    rec = l1_manifest("record", [{"selector": "value", "call": "value()", "returns": "Int"}, {"selector": "bump", "call": "bump()", "returns": "void"}])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int64_t n = 0; int64_t value() const { return n; } void bump() { ++n; } };")
    eq("a `record` with a non-const public member is a finding", only(l1_rules(rec, hdr), "L1.record"),
       ["Port::bump: a non-const public member on a `record` (immutable by kind)"])
    rec2 = l1_manifest("record", [{"selector": "value", "call": "value()", "returns": "Int", "lane_kind": "service"}])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int64_t n = 0; int64_t value() const { return n; } };")
    eq("a `record` with a `service` override is a finding (nothing to override)", only(l1_rules(rec2, hdr), "L1.record"),
       ["Port: a `service` override on value — a record is read-only by kind and has nothing to override"])
    # handle: owns an fd / a native context, or not
    hnd = l1_manifest("handle", [{"selector": "read", "call": "read()", "returns": "Int"}])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int64_t n = 0; int64_t read() { return n; } };")
    eq("a `handle` that owns no descriptor or native context is a finding", list(l1_rules(hnd, hdr)), ["L1.handle"])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int _fd = -1; int64_t read() { return _fd; } };")
    eq("... an fd field makes it a handle", l1_rules(hnd, hdr), {})
    hdr = _L1_BASE.replace("{CLASS}", "struct ssl_st; class Port { public: ::ssl_st* _ssl = nullptr; int64_t read() { return 0; } };")
    eq("... so does a raw pointer to a native context", l1_rules(hnd, hdr), {})
    # a service override on a handle member that posts passes; one that does nothing is a finding
    hnd2 = l1_manifest("handle", [{"selector": "read", "call": "read()", "returns": "Int"},
                                  {"selector": "poke", "call": "poke()", "returns": "void", "lane_kind": "service"}])
    hdr = _L1_BASE.replace("{CLASS}", "class Port { public: int _fd = -1; int64_t k = 0; int64_t read() { return _fd; } void poke() { ++k; } };")
    eq("a `service` override on a handle member that neither locks, is atomic nor posts is a finding",
       only(l1_rules(hnd2, hdr), "L1.service"),
       ["Port::poke: a `service` override that neither locks, is atomic, nor posts to the home lane (D11) — the override says "
        "the C++ makes this member safe from any lane; the rule cannot see how"])
    hdr = _L1_BASE.replace("{CLASS}", "#include <functional>\nstruct Loop { void postToLoop(::std::function<void()>) {} };\n"
                           "class Port { public: int _fd = -1; int64_t k = 0; Loop* _loop = nullptr; int64_t read() { return _fd; } "
                           "void poke() { if (_loop) { _loop->postToLoop([this]{ ++k; }); return; } ++k; } };")
    eq("... one that posts to its home loop passes (D11)", l1_rules(hnd2, hdr), {})

R.section("T1: contract 1.1 spells the build section's field names out (design v0.1 step P3b)")
m = fx.manifest()
m["build"] = {"deps": ["yeet_core"], "sys_libs": [], "sys_headers": []}
m["contract"] = "1.0"
got = t1_rules(m)
eq("a 1.0 manifest: the version and each old name, with the new one, and nothing under `schema`", sorted(got),
   ["contract"])
R.record("... the version points at `yeet migrate`",
         any(d.startswith('contract "1.0": this toolchain reads contract 1.1') and "yeet migrate" in d
             for d in got.get("contract", [])), got)
eq("... and each old field is named with its new name",
   [d.split(" (")[0] for d in got.get("contract", []) if d.startswith("`")],
   ["`build.deps` is now `build.dependencies`", "`build.sys_libs` is now `build.system_libraries`",
    "`build.sys_headers` is now `build.system_headers`"])
m = fx.manifest()
m["build"]["native_dependency"] = {"name": "foo", "cmake_var": "FOO", "lib_name": "foo", "env": "FOO_DIR"}
got = t1_rules(m)
eq("the native dependency's sub-keys too", sorted(d.split(" (")[0] for d in got.get("contract", [])),
   ["`build.native_dependency.cmake_var` is now `build.native_dependency.cmake_variable`",
    "`build.native_dependency.env` is now `build.native_dependency.environment_variable`",
    "`build.native_dependency.lib_name` is now `build.native_dependency.library_name`"])
m = fx.manifest()
m["cpp"]["variants"] = {"headless": {"header": "bob_gizmo_counter_headless.h", "sources": [],
                                     "lib": "bob_gizmo_counter_headless", "sys_libs": ["x"]}}
got = t1_rules(m)
eq("a variant's sys_libs is system_libraries",
   [d.split(" (")[0] for d in got.get("contract", [])],
   ["`cpp.variants.headless.sys_libs` is now `cpp.variants.headless.system_libraries`"])

R.section("T2: R6, dependencies (contract 1.1; design v0.1 §3.3)")
m = fx.manifest()
m["build"]["dependencies"] = ["yeet_core", "yeet_graphics_bitmap"]
eq("a wad's module may depend on the platform's modules", t2_rules(m), {})
m["build"]["dependencies"] = ["yeet_core", "nope_lib"]
eq("a dependency nobody provides", only(t2_rules(m), "R6.dependencies"),
   ["`nope_lib`: no module provides it (the platform's, this wad's, or a wad in yeet.json wad.dependencies)"])
m["build"]["dependencies"] = ["yeet_core", "alice_charts_plot"]
root, ext = fx.wad(m)
eq("another wad's module, not declared", only(fx.rules(t2.run([(ext, "wad")], fx.Args())), "R6.dependencies"),
   ["`alice_charts_plot`: no module provides it (the platform's, this wad's, or a wad in yeet.json wad.dependencies)"])
with open(os.path.join(root, "yeet.json"), "w") as f:
    json.dump({"name": "gizmo", "namespace": "Bob.Gizmo", "version": "0.1.0",
               "wad": {"dependencies": {"Alice.Charts": {"source": "git+https://x/charts.git", "ref": "v1"}}}}, f)
eq("... declared in yeet.json wad.dependencies, it passes (fetched, not loaded here)",
   fx.rules(t2.run([(ext, "wad")], fx.Args())), {})


def platform_module(path, deps, project_extra=None):
    """A platform module under a temporary platform/modules/<path>/ (origin
    "modules"), with Bob.Gizmo.Counter's files renamed to the path's."""
    import tempfile, shutil
    base = tempfile.mkdtemp(prefix="contract_platform_")
    fx._CREATED.append(base)
    root = os.path.join(base, "modules", path)
    ext = os.path.join(root, "extern")
    os.makedirs(os.path.join(ext, "manifests"))
    lib = "_".join(s.lower() for s in path.split("."))
    ns = "::".join(path.split("."))
    m = fx.manifest()
    m["module"] = m["path"] = path
    m["cpp"] = {"header": lib + ".h", "sources": [lib + ".cpp"], "lib": lib}
    m["build"]["dependencies"] = deps
    m["types"] = {"Counter": {"cpp": f"::{ns}::Counter", "form": "value"}}
    m["abi"] = {lib + "_add": {"ret": "i64", "params": ["i64", "i64"]}}
    m["routing"] = json.loads(json.dumps(m["routing"]).replace("::Bob::Gizmo::Counter", "::" + ns))
    with open(os.path.join(ext, "manifests", "counter.manifest.json"), "w") as f:
        json.dump(m, f, indent=2)
    rename = lambda t: t.replace("bob_gizmo_counter", lib).replace("namespace Bob {\nnamespace Gizmo {\nnamespace Counter {",
                                                                   "\n".join(f"namespace {s} {{" for s in path.split("."))) \
        .replace("}  // namespace Counter\n}  // namespace Gizmo\n}  // namespace Bob", "\n".join("}" for _ in path.split(".")))
    with open(os.path.join(ext, lib + ".h"), "w") as f:
        f.write(rename(fx.HEADER))
    with open(os.path.join(ext, lib + ".cpp"), "w") as f:
        f.write(rename(fx.SOURCE))
    project = {"name": lib.replace("_", "-"), "namespace": path, "version": "0.1.0"}
    project.update(project_extra or {})
    with open(os.path.join(root, "yeet.json"), "w") as f:
        json.dump(project, f)
    from transpiler import wad_interface
    wad_interface.write(ext)
    return ext


def t2_platform(path, deps, project_extra=None):
    return fx.rules(t2.run([(platform_module(path, deps, project_extra), "modules")], fx.Args()))


eq("an optional platform module may depend on Core, Foundation and its own package",
   t2_platform("Yeet.Graphics.Fake", ["yeet_core", "yeet_foundation_geometry", "yeet_graphics_bitmap"]), {})
eq("... not on another package", only(t2_platform("Yeet.Graphics.Fake", ["yeet_core", "yeet_net_sockets"]), "R6.platform"),
   ["depends on Yeet.Net.Sockets (Yeet.Net): an optional module depends on Core, Foundation and its own package "
    "(Yeet.Graphics) only (design §3.3)"])
eq("a compulsory module (Foundation) depends on Core and Foundation only",
   only(t2_platform("Yeet.Foundation.Fake", ["yeet_core", "yeet_graphics_bitmap"]), "R6.platform"),
   ["depends on Yeet.Graphics.Bitmap, an optional module: Core and Foundation depend on Core and Foundation only "
    "(design §3.3)"])
eq("a platform module has no `wad` section",
   only(t2_platform("Yeet.Graphics.Fake", ["yeet_core"],
                    {"wad": {"dependencies": {"Alice.Charts": {"source": "git+x", "ref": ""}}}}), "R6.platform"),
   ["a platform module has no wad dependencies (installed = present): remove the `wad` section from its yeet.json"])
eq("... and `requires` is a list of names", only(t2_platform("Yeet.Graphics.Fake", ["yeet_core"], {"requires": "dbus"}),
                                                   "R6.platform"),
   ['`requires` is a list of environment names ("dbus-session"; design §3.4)'])
eq("... such as dbus-session", t2_platform("Yeet.Graphics.Fake", ["yeet_core"], {"requires": ["dbus-session"]}), {})

R.section("T2: R8, a thread join goes through rt::yeet_join_lane_thread (Homelane bundle 4b, D18)")
m = fx.manifest()
joiner = fx.HEADER.replace("int64_t scaled(int64_t n);",
                           "int64_t scaled(int64_t n);\n"
                           "struct Pump { std::thread t; void stop() { t.join(); } };")
got = only(t2_rules(m, files={"bob_gizmo_counter.h": joiner}), "R8.join")
R.record("a bare `t.join()` in module C++ is a finding naming the line and the helper",
         isinstance(got, list) and len(got) == 1 and "a bare join of a thread" in got[0]
         and "yeet_join_lane_thread" in got[0] and "@join-ok" in got[0], got)
joiner_ok = joiner.replace("void stop() { t.join(); }",
                           "void stop() { ::Yeet::Core::rt::yeet_join_lane_thread(t, [] { return true; }); }")
eq("... through the helper it passes", t2_rules(m, files={"bob_gizmo_counter.h": joiner_ok}), {})
joiner_marked = joiner.replace("void stop() { t.join(); }",
                               "void stop() { t.join(); }   // @join-ok: not a lane thread; a one-shot file scanner")
eq("... and so does a line marked `@join-ok:` with its reason", t2_rules(m, files={"bob_gizmo_counter.h": joiner_marked}), {})
rep = t2.run([(fx.wad(m, files={"bob_gizmo_counter.h": joiner_marked})[1], "wad")], fx.Args())
R.record("... the R8 note counts the join it saw", any("1 bare thread join seen" in n for n in rep.notes), rep.notes)

R.section("T2: R2.spi, a published provider interface (contract §R2.spi)")
m = fx.manifest()
good = fx.HEADER + ("\ntypedef struct bob_gizmo_counter_codec_v1 {\n"
                    "    uint32_t abi_version;\n    uint32_t struct_size;\n"
                    "    int32_t (*probe)(const uint8_t* d, int64_t n);\n"
                    "} bob_gizmo_counter_codec_v1;\n")
eq("a well-formed provider interface passes", t2_rules(m, files={"bob_gizmo_counter.h": good}), {})
bad_fields = good.replace("uint32_t abi_version;", "uint32_t version;")   # wrong first field
got = only(t2_rules(m, files={"bob_gizmo_counter.h": bad_fields}), "R2.spi")
R.record("the first two fields must be abi_version then struct_size",
         isinstance(got, list) and len(got) == 1 and "first two fields" in got[0], got)
bad_prefix = fx.HEADER + ("\nstruct other_codec_v1 {\n    uint32_t abi_version;\n    uint32_t struct_size;\n};\n")
got = only(t2_rules(m, files={"bob_gizmo_counter.h": bad_prefix}), "R2.spi")
R.record("a _vN struct whose name lacks the module C prefix is a finding",
         isinstance(got, list) and len(got) == 1 and "C prefix" in got[0], got)
rep = t2.run([(fx.wad(m, files={"bob_gizmo_counter.h": good})[1], "wad")], fx.Args())
R.record("... the R2.spi note counts the interface it saw",
         any("1 provider interface checked" in n for n in rep.notes), rep.notes)

R.section("T2: over the tree")
rep = t2.run(nc.default_dirs(), fx.Args())
eq("every manifest is checked", len(rep.checked), n_manifests)
known = set(t2.RULES)
eq("every finding is under a known rule", sorted({r for r, _, _ in rep.findings} - known), [])
eq("every hosted module's dependencies are Core's, Foundation's or its own package's (R6.platform, §3.3)",
   fx.rules(rep).get("R6.platform"), None)

R.section("contract_report.py: a report, or with --strict the gate (3-8c)")
import contract_report as cr


def report(*argv):
    """(exit status, what it printed) of contract_report.py over T1 and T2."""
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
        rc = cr.main(["--only", "T1,T2"] + list(argv))
    return rc, out.getvalue()


clean = fx.wad()[0]
rc, out = report(clean)
R.record("a report says it is one, and exits 0", rc == 0 and "report only (--strict makes it the gate)" in out, out)
rc, out = report("--strict", clean)
R.record("the gate: a module that follows the contract passes",
         rc == 0 and "the gate: any finding fails it" in out and "✓ the native wad contract gate passes" in out, out)
m = fx.manifest()
del m["contract"]
bad = fx.wad(m)[0]
eq("a finding: a report still exits 0", report(bad)[0], 0)
rc, out = report("--strict", bad)
R.record("... the gate exits 1 and says why", rc == 1 and "✗ the native wad contract gate fails: 1 finding" in out,
         out)
real = cr.t2.run


def broken(dirs, args):
    raise RuntimeError("boom")


cr.t2.run = broken
try:
    rc, out = report(clean)
    R.record("a tool that fails to run is reported; a report still exits 0",
             rc == 0 and "the tool failed: RuntimeError: boom" in out, out)
    rc, out = report("--strict", clean)
    R.record("... the gate exits 1: a gate that can't run doesn't pass",
             rc == 1 and "✗ the native wad contract gate fails: 1 tool failed to run" in out, out)
finally:
    cr.t2.run = real

R.section("K1 app-kit drift: a committed kit is byte-for-byte a fresh generation")
# The kit regenerates deterministically from the committed manifests, so a kit committed
# with its sources must pass K1 (no drift), and any real content change (an edited api
# page) must be reported. The kit quotes NO platform version — it would otherwise go stale
# on every `release`/`bump` without forcing a regenerate — so drift() is an exact compare.
# Both checks run against a copy of the real kit, so nothing in the tree is touched.
import shutil as _sh, tempfile as _tf
import gen_app_kit as _gak
_REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
_kit = os.path.join(_REPO, "app_kit")
if os.path.isdir(_kit) and os.path.isdir(os.path.join(_REPO, "platform", "modules")):
    _tmp = _tf.mkdtemp(prefix="appkit_k1_")
    try:
        _copy = os.path.join(_tmp, "app_kit")
        _sh.copytree(_kit, _copy)
        _base = _gak.drift(_REPO, _copy)
        R.record("a committed kit regenerates with no drift (baseline for the case below)", _base == [], _base)
        _readme = os.path.join(_copy, "README.md")
        _txt = open(_readme, encoding="utf-8").read()
        R.record("... the kit quotes no platform version (nothing to go stale on a bump)",
                 "Platform `" not in _txt, _txt[:400])
        open(_readme, "w", encoding="utf-8").write(_txt.replace("# Yeet app kit", "# Yeet app kit (edited)", 1))
        _d = _gak.drift(_REPO, _copy)
        R.record("... but an edited page is still reported as changed", _d == [("changed", "README.md")], _d)
    finally:
        _sh.rmtree(_tmp, ignore_errors=True)
else:
    R.record("K1 drift cases skipped: no app_kit/ beside platform/modules", True)

R.section("N1 nullability docs: a return's description agrees with its derived nullability (null-safety A)")
import check_nullability_docs as n1
# the claim vocabulary: a nil word used as a RESULT counts; as a value it does not; negated it does not
for _d, _want in [("The row, or nil when there is no match.", True), ("Returns null on failure.", True),
                  ("nil if the socket is closed.", True), ("The next line, or nil at end of file.", True),
                  ("Nil until the first frame arrives.", True), ("The value; otherwise nil.", True),
                  ("True when this node is null.", False), ("Sets a null leaf at a dotted path.", False),
                  ("The null (zero-address) Pointer constant.", False), ("An empty Mirror for a nil object.", False),
                  ("The parent-directory part (\".\" when there is none).", False),
                  ("The string parsed as an integer, or None when it is not valid.", False),   # Python, not Yeet
                  ("Open a table; throws on failure, so the result is never nil.", False),
                  ("Throws MySQLException on any failure and never returns null.", False),
                  ("The parsed row; never yields nil.", False),
                  ("The head row (property; non-null).", False), ("", False), (None, False)]:
    eq(f"claims_nil({_d!r}) is {_want}", n1.claims_nil(_d), _want)


def _n1(routing=None, properties=None):
    """Findings of N1's per-module check over a synthetic manifest."""
    _m = {"module": "Bob.Gizmo", "path": "Bob.Gizmo", "routing": routing or [], "properties": properties or {}}
    _rep = nc.Report(n1.TOOL, n1.TITLE, n1.RULES)
    n1.check_module(nc.NativeModule("/nowhere", "/nowhere/manifests/x.manifest.json", _m, "wad"), _rep)
    return [(r, d.rsplit(": ", 1)[0]) for r, _mod, d in _rep.findings]      # drop the quoted description


_sels = lambda *ss: [{"receiver_type": "Counter", "receiver_form": "ptr",
                      "selectors": [{"selector": sel, "call": "{recv}->f()", "returns": ret, "description": d}
                                    for sel, ret, d in ss]}]
eq("a T? return that says when it is nil, and a T return that does not claim nil: clean",
   _n1(_sels(("find:", "Row?", "The matching row, or nil when none matches."),
             ("first", "Row", "The first row; throws when the table is empty."),
             ("count", "Int", "How many rows there are."), ("reset", "void", "Returns nil-safety to the pool."))), [])
eq("undeclared: a T? return whose description never mentions nil",
   _n1(_sels(("find:", "Row?", "The matching row."))), [("undeclared", "Counter find: -> Row?")])
eq("undeclared: a T? return with no description at all",
   _n1(_sels(("find:", "Row?", None))), [("undeclared", "Counter find: -> Row?")])
eq("undeclared: a negated claim is not a claim (\"never nil\" on a T? is a contradiction in prose, reported as undeclared)",
   _n1(_sels(("find:", "Row?", "The matching row; never nil."))), [("undeclared", "Counter find: -> Row?")])
eq("contradicts: a non-optional return whose description promises a nil result",
   _n1(_sels(("open:", "Table", "The table, or nil on failure."))), [("contradicts", "Counter open: -> Table")])
eq("... a value-type return too (a String that says it returns null)",
   _n1(_sels(("name", "String", "Returns null when unnamed."))), [("contradicts", "Counter name -> String")])
eq("a non-optional return may talk about null as a value (isNull, a null leaf) and may say \"never nil\"",
   _n1(_sels(("isNull", "Bool", "True when this node is null."), ("head", "Row", "The head row; never nil."))), [])
eq("properties are checked like selectors (both rules)",
   _n1(properties={"Counter": {"tail": {"call": "{recv}->get_tail()", "returns": "Row?", "description": "The tail row."},
                               "head": {"call": "{recv}->get_head()", "returns": "Row", "description": "The head, or nil."}}}),
   [("undeclared", "Counter.tail (property) -> Row?"), ("contradicts", "Counter.head (property) -> Row")])
eq("a selector without a `returns` (void send) is not checked", _n1(_sels(("go", None, "Or nil, whatever."))), [])

_rep = n1.run(nc.default_dirs(), fx.Args())
eq("over the tree: every hosted manifest is checked and the tree is clean", (len(_rep.checked) == n_manifests, _rep.findings),
   (True, []))
R.record("... and it counts the derived `T?` returns it saw", any("`T?`" in n for n in _rep.notes), _rep.notes)
_rep = n1.run([(fx.wad()[1], "wad")], fx.Args())
eq("a third-party wad check is a no-op (platform runs only, like K1)", (_rep.checked, _rep.findings, len(_rep.skipped)),
   ([], [], 1))
_cr_tags = [t for t, _ in cr.TOOLS]
R.record("N1 is in contract_report's tool list right after K1", _cr_tags.index("N1") == _cr_tags.index("K1") + 1, cr.TOOLS)

sys.exit(R.finish())
