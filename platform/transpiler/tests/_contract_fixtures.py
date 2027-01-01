"""
_contract_fixtures.py — synthetic native wads for the contract tool tests
(test_contract_tools.py, test_contract_compile.py, test_contract_sdk.py;
imports step 3-3).

`wad()` writes a wad with one native module that follows the contract:
Bob.Gizmo.Counter, with R1 names (namespace ::Bob::Gizmo::Counter, C prefix
bob_gizmo_counter_, files and library bob_gizmo_counter), a `contract`, fully
qualified `types` and templates, an `abi`, and an interface that agrees with
the routing. Each test changes one thing and checks that the right tool
reports exactly that.
"""

import atexit
import copy
import json
import os
import shutil
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(os.path.dirname(_HERE), "tools")
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)

HEADER = """#pragma once
#include <cstdint>
#include <string>

extern "C" int64_t bob_gizmo_counter_add(int64_t a, int64_t b);

namespace Bob {
namespace Gizmo {
namespace Counter {

class Counter {
public:
    static int64_t add(int64_t a, int64_t b) { return bob_gizmo_counter_add(a, b); }
    static ::std::string name() { return "counter"; }
    int64_t twice(int64_t n) const { return 2 * n; }
    int64_t start = 0;
};

int64_t scaled(int64_t n);

}  // namespace Counter
}  // namespace Gizmo
}  // namespace Bob
"""

SOURCE = """#include "bob_gizmo_counter.h"

extern "C" int64_t bob_gizmo_counter_add(int64_t a, int64_t b) { return a + b; }

namespace Bob {
namespace Gizmo {
namespace Counter {

int64_t scaled(int64_t n) { return n * 10; }

}  // namespace Counter
}  // namespace Gizmo
}  // namespace Bob
"""

INTERFACE = """protocol Counter {
    +(Int)    add:(Int)a to:(Int)b
    +(String) name
    -(Int)    twice:(Int)n
}
"""

MANIFEST = {
    "module": "Bob.Gizmo.Counter",
    "path": "Bob.Gizmo.Counter",
    "version": "0.1.0",
    "contract": "1.1",
    "exports": ["Counter"],
    "cpp": {"header": "bob_gizmo_counter.h", "sources": ["bob_gizmo_counter.cpp"], "lib": "bob_gizmo_counter"},
    "build": {"dependencies": ["yeet_core"], "system_libraries": [], "system_headers": []},
    "types": {"Counter": {"cpp": "::Bob::Gizmo::Counter::Counter", "form": "value"}},
    "abi": {"bob_gizmo_counter_add": {"ret": "i64", "params": ["i64", "i64"]}},
    "routing": [
        {"receiver_type": "Counter", "receiver_form": "static", "selectors": [
            {"selector": "add:to:", "param_types": ["Int", "Int"],
             "call": "::Bob::Gizmo::Counter::Counter::add({0}, {1})", "returns": "Int"},
            {"selector": "name", "call": "::Bob::Gizmo::Counter::Counter::name()", "returns": "String"},
        ]},
        {"receiver_type": "Counter", "receiver_form": "value", "selectors": [
            {"selector": "twice:", "param_types": ["Int"], "call": "twice({0})", "returns": "Int"},
        ]},
    ],
    "properties": {"Counter": {"start": {"call": "{recv}.start", "returns": "Int"}}},
}


_CREATED = []
atexit.register(lambda: [shutil.rmtree(r, ignore_errors=True) for r in _CREATED])


def manifest():
    """A fresh copy of the conforming manifest."""
    return copy.deepcopy(MANIFEST)


def wad(m=None, files=None, interface=INTERFACE, namespace="Bob.Gizmo", raw_manifest=None, yeeti=True):
    """Write a wad: yeet.json, src/, extern/manifests/counter.manifest.json and
    the module's files (`files` overrides or adds {name: text}; a None value
    leaves the file out), and its generated interface,
    extern/interfaces/<namespace>.yeeti, current unless `yeeti` is false
    (imports step 3-13). Returns (wad root, extern dir)."""
    root = tempfile.mkdtemp(prefix="contract_wad_")
    _CREATED.append(root)
    ext = os.path.join(root, "extern")
    os.makedirs(os.path.join(ext, "manifests"))
    os.makedirs(os.path.join(root, "src"))
    # A wad's Yeet sources (a wad may hold native modules only since imports
    # step 3-12a; this one has both).
    with open(os.path.join(root, "src", "Gizmo.yeet"), "w") as f:
        f.write("class Gizmo {\n    + (Int) one {\n        return 1;\n    }\n}\n")
    with open(os.path.join(root, "yeet.json"), "w") as f:
        json.dump({"name": "gizmo", "namespace": namespace, "version": "0.1.0"}, f)
    with open(os.path.join(ext, "manifests", "counter.manifest.json"), "w") as f:
        f.write(raw_manifest if raw_manifest is not None else json.dumps(m if m is not None else MANIFEST, indent=2))
    all_files = {"bob_gizmo_counter.h": HEADER, "bob_gizmo_counter.cpp": SOURCE}
    all_files.update(files or {})
    for name, text in all_files.items():
        if text is not None:
            with open(os.path.join(ext, name), "w") as f:
                f.write(text)
    if interface is not None:
        os.makedirs(os.path.join(ext, "interfaces"))
        with open(os.path.join(ext, "interfaces", "Counter.yeet"), "w") as f:
            f.write(interface)
    if yeeti:
        sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))
        from transpiler import wad_interface
        wad_interface.write(ext)
    return root, ext


class Args:
    """Command-line options for a tool's run() (what argparse would give)."""

    def __init__(self, **kw):
        self.sdk = kw.get("sdk")
        self.compile = kw.get("compile", False)
        self.jobs = kw.get("jobs")
        self.module = kw.get("module")
        self.keep = kw.get("keep")
        self.verbose = False
        self.json = False


def rules(rep):
    """{rule: [detail, ...]} of a report."""
    out = {}
    for rule, _mod, detail in rep.findings:
        out.setdefault(rule, []).append(detail)
    return out
