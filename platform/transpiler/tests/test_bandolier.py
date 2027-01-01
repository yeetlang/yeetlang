"""
test_bandolier.py — manifest registry routing/return/type/property lookups.

bandolier.ManifestRegistry is the data-driven routing core the dispatcher
consults; it had no direct unit test (only transitive coverage). This exercises
selector_key, register() (single + list routing, types, properties, returns),
the render_call form branches (value '.', pointer '->', static/free, {recv}
templates, arg reordering), the lookup misses, JSON load_file, and the
inject_* table population.
"""
import sys, os, json, tempfile
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler.bandolier import (ManifestRegistry, selector_key,
                                  inject_module_meta)

R = Reporter("Bandolier registry    (manifest routing / return / type / property lookups)")
def check(name, cond, detail=""):
    R.record(name, bool(cond), detail)
def eq(name, got, want):
    check(name, got == want, f"got {got!r}, want {want!r}")

# selector_key
eq("selector_key multi-part", selector_key("slice:length:"), "slice_length")
eq("selector_key single", selector_key("xorWith:"), "xorWith")
eq("selector_key unary", selector_key("size"), "size")

reg = ManifestRegistry()
reg.register({
    "module": "Bytes",
    "cpp": {"header": "yeet_foundation_bytes.h", "lib": "bytes"},
    "types": {"Bytes": {"cpp": "YeetBytes", "form": "value"}},
    "properties": {"Bytes": {"length": "{recv}.size()"}},
    "routing": {
        "receiver_type": "Bytes", "receiver_form": "value",
        "selectors": [
            {"selector": "at:",            "call": "at({0})",        "returns": "Int"},
            {"selector": "slice:length:",  "call": "slice({0}, {1})", "returns": "Bytes"},
        ],
    },
})
# list-form routing (one module, two receiver types) + static/free/{recv} forms
reg.register({
    "module": "ControlBus",
    "cpp": {"header": "yeet_foundation_controlbus.h", "lib": "messaging"},
    "routing": [
        {"receiver_type": "ControlBus", "receiver_form": "static",
         "selectors": [{"selector": "publish:on:", "call": "ControlBus::publish({1}, {0})"}]},
        {"receiver_type": "Hash", "receiver_form": "value",
         "selectors": [{"selector": "hexFrom:", "call": "yeet_hash_hex({recv}, {0})"}]},
        {"receiver_type": "Conn", "receiver_form": "ptr",
         "selectors": [{"selector": "send:", "call": "send({0})"}]},
        {"receiver_type": "Loop", "receiver_form": "ref",
         "selectors": [{"selector": "run", "call": "run()"}]},
        {"receiver_type": "Port", "receiver_form": "handle",
         "selectors": [{"selector": "close", "call": "close()"}]},
    ],
})

# routing presence
check("has_routing hit", reg.has_routing("Bytes"))
check("has_routing miss", not reg.has_routing("Nope"))
check("routing_entry hit", reg.routing_entry("Bytes", "at") is not None)
check("routing_entry miss", reg.routing_entry("Bytes", "nope") is None)

# render_call — value/method form
eq("render value method", reg.render_call("Bytes", "at", "b", ["3"]), "b.at(3)")
eq("render value 2-arg", reg.render_call("Bytes", "slice_length", "b", ["1", "4"]), "b.slice(1, 4)")
# pointer form -> '->'
eq("render pointer form", reg.render_call("Conn", "send", "c", ["data"]), "c->send(data)")
# ref form (a C++ reference) and handle form (a NativeHandle view) -> '.' (imports step 3-4:
# `ref` rendered '->', so no instance send to an EventLoop compiled)
eq("render ref form", reg.render_call("Loop", "run", "loop", []), "loop.run()")
eq("render handle form", reg.render_call("Port", "close", "p", []), "p.close()")
# static/free form (+ arg reordering {1},{0})
eq("render static reorder", reg.render_call("ControlBus", "publish_on", "bus", ["msg", "topic"]),
   "ControlBus::publish(topic, msg)")
# {recv} template
eq("render {recv} template", reg.render_call("Hash", "hexFrom", "h", ["x"]), "yeet_hash_hex(h, x)")
# miss
check("render_call miss -> None", reg.render_call("Bytes", "nope", "b", []) is None)

# returns / types / properties
eq("return_type hit", reg.return_type("Bytes", "at"), "Int")
check("return_type miss -> None", reg.return_type("Bytes", "nope") is None)
eq("cpp_type hit", reg.cpp_type("Bytes"), "YeetBytes")
check("cpp_type miss -> None", reg.cpp_type("Unknown") is None)
check("has_property hit", reg.has_property("Bytes"))
eq("render_property", reg.render_property("Bytes", "length", "b"), "b.size()")
check("render_property miss -> None", reg.render_property("Bytes", "nope", "b") is None)

# load_file (JSON round-trip)
with tempfile.TemporaryDirectory() as d:
    p = os.path.join(d, "x.manifest.json")
    json.dump({"module": "Time", "cpp": {"header": "yeet_foundation_time.h", "lib": "time"},
               "routing": {"receiver_type": "Clock", "receiver_form": "value",
                           "selectors": [{"selector": "now", "call": "now()"}]}}, open(p, "w"))
    r2 = ManifestRegistry(); r2.load_file(p)
    eq("load_file routes", r2.render_call("Clock", "now", "c", []), "c.now()")

# inject_module_meta: build facts keyed by the module's path (imports step 3-5)
reg.register({"module": "Yeet.Foundation.Data", "path": "Yeet.Foundation.Data",
              "cpp": {"header": "yeet_foundation_data.h", "sources": ["yeet_foundation_data.cpp"],
                      "lib": "yeet_foundation_data"},
              "build": {"dependencies": ["yeet_core", "yeet_foundation_bytes"], "system_libraries": []}})
reg.register({"module": "Yeet.Graphics.UI", "path": "Yeet.Graphics.UI",
              "cpp": {"header": "yeet_graphics_ui.h", "sources": ["yeet_graphics_ui.cpp"], "lib": "yeet_graphics_ui",
                      "variants": {"headless": {"header": "yeet_graphics_ui_headless.h",
                                                "sources": ["yeet_graphics_ui_headless.cpp"],
                                                "lib": "yeet_graphics_ui_headless", "system_libraries": ["blend2d"],
                                                "preamble": ["#define X 1"]}}},
              "build": {"dependencies": ["yeet_core"], "system_libraries": ["xcb", "blend2d"]}})
eq("the registry keys a module by its path (by `module` without one)", sorted(reg.modules),
   ["Bytes", "ControlBus", "Yeet.Foundation.Data", "Yeet.Graphics.UI"])
meta = {}
inject_module_meta(reg, meta)
eq("inject_meta: lib, sources and deps (from build.dependencies, contract 1.1), by path",
   {k: meta["Yeet.Foundation.Data"][k] for k in ("lib", "sources", "deps")},
   {"lib": "yeet_foundation_data", "sources": ["yeet_foundation_data.cpp"],
    "deps": ["yeet_core", "yeet_foundation_bytes"]})
eq("inject_meta: a variant's library, sources and system libraries (3-5b; from its system_libraries)", meta["Yeet.Graphics.UI"]["variants"],
   {"headless": {"lib": "yeet_graphics_ui_headless", "sources": ["yeet_graphics_ui_headless.cpp"],
                 "sys_libs": ["blend2d"]}})
check("inject_meta: a manifest without a path is keyed by its module", "Bytes" in meta)

sys.exit(R.finish())
