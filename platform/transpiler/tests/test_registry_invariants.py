#!/usr/bin/env python3
"""
test_registry_invariants.py — platform-module manifest invariants (phase 0).

The hard-error import model (imports design §6, D5/D9) needs every platform name
to have exactly one owner, and the codegen contract (R0) needs every Yeet name
to map to a same-named C++ type. Phase 0 made these true; this suite keeps them
true:

  L4 / L6  every export is owned by exactly one manifest; `types` ⊆ `exports`
  D11      a manifest routes methods only for types it exports
           (String / MutableString / StringBuilder → Core, Style → UI,
            FileStream / NetworkStream → Stream)
  2b       the Text module is gone (no manifest or sources)
  Q11      no central module list: no registry.json anywhere (presence-based)
  D9       the Core manifest's exports are the prelude (Appendix A.1, 30 names;
           Bytes joined it in step 3-8a)
  §5       every manifest declares its import path Yeet.<Package>.<Module> in an
           agreed package; Yeet.Foundation holds the agreed modules and depends
           only on Core and itself
  R0       every export is defined as a same-named C++ type by its own module's
           sources, except the primitives; Payload is Core's and Serializable
           Data's, and codegen no longer emits them (step 3-6)
  N9/R4    every platform-module source file is named by exactly one manifest
           (`cpp`: header, headers, sources, and each variant's), and every file
           a manifest names exists (imports step 3-2)
  R1/N7    every manifest's `module` is its path, the module's key (step 3-5a)
  R1       every file and library a manifest names is named by the R1 map from
           its path (yeet_graphics_ui.h, libyeet_graphics_ui.a; step 3-5b), and
           no file belongs to no module (the umbrella header is gone)

Since P6 there is no stdlib/: Core and the Foundation modules are platform
modules under platform/modules/<Path>/ like every other (design v0.1 §3.1). The
ownership / routing / R0 invariants hold over every module, so they key off ALL;
the few checks that are specifically about the compulsory core (Core's prelude,
Bytes folded in, Foundation self-contained) key off COMPULSORY.

Pure Python, no g++: the transpiler layer of run_all_tests.py.
"""
import glob
import json
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_PLATFORM = os.path.dirname(os.path.dirname(_HERE))
sys.path.insert(0, _HERE)
from _report import Reporter

TRANSPILER = os.path.join(_PLATFORM, "transpiler")
MODULES = os.path.join(_PLATFORM, "modules")
sys.path.insert(0, TRANSPILER)
import platform_dirs
import modpaths

R = Reporter("Registry invariants   (ownership / routing / prelude / R0)")


def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")


def routing_entries(m):
    r = m.get("routing") or []
    return [r] if isinstance(r, dict) else r


# Every native module the platform hosts, keyed by its path's last segment
# ("Core", "OS", "UI"). EXTERN_DIRS[k] is the module's extern directory, which
# module_source() reads.
ALL, EXTERN_DIRS = {}, {}
for _d, _origin in platform_dirs.present_extern_dirs(_PLATFORM):
    for _p in sorted(glob.glob(os.path.join(_d, "manifests", "*.manifest.json"))):
        with open(_p) as _f:
            _m = json.load(_f)
        _k = _m["path"].rsplit(".", 1)[-1]
        ALL[_k] = _m
        EXTERN_DIRS[_k] = _d

# The compulsory set — Core and every Foundation module (modpaths.is_compulsory):
# the modules that used to live in stdlib/. The ownership / routing / R0
# invariants hold over every module (they key off ALL); the checks that are
# specifically about the compulsory core key off COMPULSORY.
COMPULSORY = {k: m for k, m in ALL.items() if modpaths.is_compulsory(m.get("path") or "")}

CORE = "Core"


def exports(mod):
    return set(ALL[mod].get("exports") or [])


def receivers(mod):
    return {e.get("receiver_type") for e in routing_entries(ALL[mod])
            if e.get("receiver_type")}


# ── ownership (L4 / L6) ──────────────────────────────────────────────────────
R.section("ownership (L4 / L6)")

owners = {}
for mod in ALL:
    for name in exports(mod):
        owners.setdefault(name, []).append(mod)
dups = {n: sorted(ms) for n, ms in owners.items() if len(ms) > 1}
eq("no name is exported by more than one manifest", dups, {})

no_exports = sorted(m for m in COMPULSORY if not exports(m))
eq("every manifest has a non-empty exports list", no_exports, [])

types_not_exported = {m: sorted(set((COMPULSORY[m].get("types") or {})) - exports(m))
                      for m in COMPULSORY}
types_not_exported = {m: v for m, v in types_not_exported.items() if v}
eq("every `types` key is also exported by the same manifest", types_not_exported, {})

eq("Stream exports exactly its four stream classes", exports("Stream"),
   {"FileStream", "NetworkStream", "BufferStream", "NullStream"})

# ── routing lives with the owner (D11) ───────────────────────────────────────
R.section("routing lives with the owning module (D11)")

foreign = {m: sorted(receivers(m) - exports(m)) for m in ALL}
foreign = {m: v for m, v in foreign.items() if v}
eq("no manifest routes a receiver type it does not export", foreign, {})

for name, owner in (("String", CORE), ("MutableString", CORE), ("StringBuilder", CORE),
                    ("Style", "UI"), ("FileStream", "Stream"), ("NetworkStream", "Stream")):
    routed_by = sorted(m for m in ALL if name in receivers(m))
    eq(f"{name} is routed only by {owner}", routed_by, [owner])

# ── Text is gone (2b) ────────────────────────────────────────────────────────
R.section("the Text module is removed (2b)")

eq("no Text manifest", [m for m in ALL if m.lower() == "text"], [])
_text_srcs = []
for _d in set(EXTERN_DIRS.values()):
    _text_srcs += [os.path.basename(p) for p in glob.glob(os.path.join(_d, "yeet_stdlib_text*"))
                   + glob.glob(os.path.join(_d, "yeet_*_text*"))]
eq("no Text sources (yeet_stdlib_text*, before R1 names)", sorted(_text_srcs), [])

# ── ControlBus and Sockets renames (1c-1, §11, Q10) ─────────────────────────
R.section("Messaging is ControlBus, Net is Sockets (1c-1)")

eq("no Messaging or Net module", sorted(m for m in ALL if m in ("Messaging", "Net")), [])
# The four 1c-1 renamed names, plus the Broker surface (BROKER-design.md §7: the Broker lives
# in the ControlBus module, reusing its dispatch machinery): Broker + BrokerFault,
# BrokerOverflow, and the three cells BrokerCounter / BrokerFlag / BrokerStatus (as
# narrowed by §9.10). Keep this list in step with the module's actual exports.
eq("ControlBus exports the renamed names plus the Broker surface", sorted(exports("ControlBus")),
   ["Broker", "BrokerCounter", "BrokerFault", "BrokerFlag", "BrokerOverflow", "BrokerStatus", "ControlBus",
    "ControlBusPacket", "PacketHandler", "Subscription"])
_renamed_srcs = []
for _d in set(EXTERN_DIRS.values()):
    _renamed_srcs += [os.path.basename(p) for p in glob.glob(os.path.join(_d, "yeet_*"))
                      if "messaging" in p or p.endswith(("_net.h", "_net.cpp"))]
eq("ControlBus and Sockets sources are named after their modules", sorted(_renamed_srcs), [])
_cb = open(os.path.join(EXTERN_DIRS["ControlBus"], ALL["ControlBus"]["cpp"]["header"])).read()
R.record("PacketHandler's C++ method is handlePacket(ControlBusPacket)",
         "virtual void handlePacket(ControlBusPacket packet) = 0;" in _cb and "handleMessage" not in _cb)

# ── no central module list (§12 Q11) ─────────────────────────────────────────
R.section("no central module list (§12 Q11)")
_registries = [p for r in platform_dirs.present_roots(_PLATFORM)
               for p in glob.glob(os.path.join(r, "extern", "registry.json"))] \
    + glob.glob(os.path.join(MODULES, "registry.json")) \
    + glob.glob(os.path.join(_PLATFORM, "registry.json"))
R.record("no registry.json anywhere (a module exists when its manifest does)",
         _registries == [], f"found {_registries}")

# ── closures as objects: every closure slot declares who `self` is ──
R.section("closures as objects: every closure slot declares its owner")

def _closure_slots():
    """(module, receiver, selector, slot, declaration) for every closure_args slot in every manifest.
    declaration is one of 'callback_class:<self_type>' | 'owner:Invocation' | 'owner_pending:<T>'."""
    out = []
    for mod, m in sorted(ALL.items()):
        for e in routing_entries(m):
            for sel in e.get("selectors") or []:
                for k, v in sorted((sel.get("closure_args") or {}).items()):
                    if not isinstance(v, dict):
                        out.append((mod, e.get("receiver_type"), sel.get("selector"), k, "MALFORMED")); continue
                    if v.get("callback_class"):
                        d = "callback_class:" + str(v["callback_class"].get("self_type"))
                    elif v.get("owner"):
                        d = "owner:" + v["owner"]
                    elif v.get("owner_pending"):
                        d = "owner_pending:" + v["owner_pending"]
                    else:
                        d = "NONE"
                    out.append((mod, e.get("receiver_type"), sel.get("selector"), k, d))
    return out

_slots = _closure_slots()
eq("no closure slot anywhere is ownerless or malformed (the schema's oneOf, re-checked from the registry)",
   sorted({(m, r, s) for m, r, s, _k, d in _slots if d in ("NONE", "MALFORMED")}), [])
R.record("the platform has closure slots to declare (the invariant is not vacuous)", len(_slots) >= 20, len(_slots))
# The built owners. A slot moves from owner_pending to a built owner only by a phase that
# lands its owner object — update this pin WITH that phase, never ahead of it.
#   the Invocation-owned slots.
#   the value owners — the owner IS the send's receiver (the Array a
#   HOF walks, the Broker cell `update:` runs on, the DataTree `traverse` was sent to); the
#   send site binds the receiver once and `self` in the body is that binding.
#   the reference owners — the receiver of a send that STORES the
#   closure (a widget's on*:, the Window's handlers and dialog completions, the Socket
#   handlers; `stored` or lane-marked): a weak back-reference; and the callback-class owners
#   that ARE the closure's object (Subscription for the subscribe family and onError:handler:,
#   EventHandler for initWithClosure:). Nothing is pending any more.
#   the Coordinator's two slots — an Invocation
#   written inline (`register:usingInvocation:`, a callback_class whose base IS Core's Invocation
#   and whose method is `run`: `self` is the unit the Coordinator holds and cancels) and the
#   continuation (`executeThen:`, callback_class CoordinatorContinuation: `self` is the Coordinator).
#   `executeWithTimeout:then:` — the same continuation with a deadline.
_built = sorted({(r, s, d) for _m, r, s, _k, d in _slots if not d.startswith("owner_pending")})
_widget_handlers = [
    ("Button", ["onClick:"]), ("Checkbox", ["onToggle:"]), ("Dropdown", ["onSelect:"]), ("Expander", ["onToggle:"]),
    ("MultiLineTextInput", ["onBlur:", "onChange:", "onFocus:"]), ("NumberInput", ["onBlur:", "onChange:", "onFocus:"]),
    ("RadioGroup", ["onSelect:"]), ("ScrollView", ["onScroll:"]), ("SelectList", ["onBlur:", "onFocus:", "onSelect:"]),
    ("Slider", ["onChange:"]), ("TabView", ["onTabChange:"]), ("TextInput", ["onBlur:", "onChange:", "onFocus:"]),
    ("Toggle", ["onToggle:"]),
]
# The file-dialog launch verbs left Window: the dialog is a
# FileDialogOverlay built by static constructors (owner:Invocation, like Broker
# initWithErrorHandler) and presented with [win attach:]. See _filedialog_ctors below.
_window_handlers = ["fillRect:y:width:height:color:onClick:", "onKey:", "onMenuSelect:", "onRightClick:"]
_filedialog_ctors = ["directory:", "directory:startIn:", "open:", "open:filter:", "open:filter:startIn:",
                     "open:filters:", "open:filters:startIn:", "open:startIn:",
                     "save:", "save:filename:", "save:filename:startIn:"]
eq("the built owners: every closure slot on the platform (62), by its declaration",
   _built,
   sorted(
   [("Array", "all:", "owner:Array"), ("Array", "any:", "owner:Array"), ("Array", "filter:", "owner:Array"),
    ("Array", "find:", "owner:Array"), ("Array", "forEach:", "owner:Array"), ("Array", "map:", "owner:Array"),
    ("Array", "sortedBy:", "owner:Array"),
    ("Broker", "initWithErrorHandler:", "owner:Invocation"),
    ("Broker", "onError:handler:", "callback_class:Subscription"),
    ("Broker", "subscribe:closureHandler:", "callback_class:Subscription"),
    ("BrokerCounter", "update:", "owner:BrokerCounter"),
    ("BrokerStatus", "update:", "owner:BrokerStatus"),
    ("ControlBus", "subscribe:", "callback_class:Subscription"),
    ("ControlBus", "subscribe:closureHandler:", "callback_class:Subscription"),
    ("ControlBus", "subscribeAsync:", "callback_class:Subscription"),
    ("Coordinator", "executeThen:", "callback_class:Coordinator"),
    ("Coordinator", "executeWithTimeout:then:", "callback_class:Coordinator"),
    ("Coordinator", "register:usingInvocation:", "callback_class:Invocation"),
    ("DataTree", "traverse", "owner:DataTree"),
    ("EventHandler", "initWithClosure:", "callback_class:EventHandler"),
    ("OS", "after:do:", "owner:Invocation"),
    ("Socket", "onClose:", "owner:Socket"), ("Socket", "onConnection:", "owner:Socket"),
    ("Socket", "onReadable:", "owner:Socket"), ("Socket", "onWritable:", "owner:Socket")]
   + [(w, sel, "owner:" + w) for w, sels in _widget_handlers for sel in sels]
   + [("Window", sel, "owner:Window") for sel in _window_handlers]
   + [("FileDialogOverlay", sel, "owner:Invocation") for sel in _filedialog_ctors]))
# A receiver owner is the receiver, by construction: a non-Invocation `owner` must name the slot's
# receiver type, on an instance (non-static) selector — the send site has a receiver to bind.
_recv_owned = [(m, r, s, d) for m, r, s, _k, d in _slots
               if d.startswith("owner:") and d != "owner:Invocation"]
eq("every non-Invocation owner names the slot's own receiver type (the receiver owner IS the receiver)",
   sorted({(r, s) for _m, r, s, d in _recv_owned if d != "owner:" + str(r)}), [])
_static_recv = set()
_stored_on_value = set()
_inframe_receiver_owners = set()
for _mod, _m in sorted(ALL.items()):
    for _e in routing_entries(_m):
        for _sel in _e.get("selectors") or []:
            for _k, _v in (_sel.get("closure_args") or {}).items():
                if not (isinstance(_v, dict) and _v.get("owner") and _v["owner"] != "Invocation"):
                    continue
                if _e.get("receiver_form") == "static":
                    _static_recv.add((_e.get("receiver_type"), _sel.get("selector")))
                _stored = bool(_v.get("stored")) or bool(_v.get("lane"))
                if _stored and _e.get("receiver_form") != "ptr":
                    _stored_on_value.add((_e.get("receiver_type"), _sel.get("selector")))
                if not _stored:
                    _inframe_receiver_owners.add(_e.get("receiver_type"))
eq("no static selector declares a receiver owner (a static send has no receiver to bind)", sorted(_static_recv), [])
eq("a stored (weak-owner) slot sits on a ptr-form receiver (a weak back-reference needs a shared owner)",
   sorted(_stored_on_value), [])
eq("the in-frame receiver owners are exactly the value owners of I-Phase 2 (everything else is stored)",
   sorted(_inframe_receiver_owners), ["Array", "BrokerCounter", "BrokerStatus", "DataTree"])
# The cells' closure selector is the FOLDED form (`update:` — the `do:` part folds into the
# closure, as `initWithErrorHandler:` / `traverse`): shipped it as `update:do:`, a
# key no send ever produced, so the slot was never routed and its owner declaration was moot.
eq("the cell closure selectors are keyed in the folded form the parser produces",
   sorted({s for _m, r, s, _k, d in _slots if r in ("BrokerCounter", "BrokerStatus")}), ["update:"])
_pending = sorted({(r, d.split(":", 1)[1]) for _m, r, s, _k, d in _slots if d.startswith("owner_pending")})
eq("no closure slot is pending any more (I-Phase 3 closed the set)", _pending, [])
R.record("Invocation is a Core export with its surface routed (label / setLabel: / isCancelled / run)",
         "Invocation" in exports(CORE)
         and {"label", "setLabel", "isCancelled", "run"} <= {
             (sel.get("selector") or "").rstrip(":") for e in routing_entries(ALL[CORE])
             if e.get("receiver_type") == "Invocation" for sel in (e.get("selectors") or [])},
         sorted(sel.get("selector") for e in routing_entries(ALL[CORE]) if e.get("receiver_type") == "Invocation"
                for sel in (e.get("selectors") or [])))
# the result types are Core VALUES with the designed surface (COORDINATOR-design §3).
_core_props = ALL[CORE].get("properties") or {}
eq("InvocationResult is a Core value with label/index/ok/dropped/value/error",
   (ALL[CORE]["types"].get("InvocationResult", {}).get("form"),
    sorted((_core_props.get("InvocationResult") or {}).keys())),
   ("value", ["dropped", "error", "index", "label", "ok", "value"]))
# (L2, : the counts and flags are no-argument QUERIES — sent, `[rs failed]` — not
# properties; `results` keeps its element type on the selector.)
_irs_sels = {sel.get("selector"): sel for e in routing_entries(ALL[CORE]) if e.get("receiver_type") == "InvocationResultSet"
             for sel in (e.get("selectors") or [])}
eq("InvocationResultSet is a Core value: the counts and flags as queries, results typed Array#InvocationResult",
   (ALL[CORE]["types"].get("InvocationResultSet", {}).get("form"),
    sorted(k for k, v in _irs_sels.items() if v.get("query")),
    (_irs_sels.get("results") or {}).get("element_type")),
   ("value", ["cancelled", "complete", "count", "dropped", "failed", "labels", "results", "succeeded", "timedOut"], "InvocationResult"))
eq("InvocationResultSet's strict lookups are routed",
   sorted(k for k in _irs_sels if k.endswith(":")),
   ["okAt:", "okNamed:", "resultAt:", "resultNamed:", "valueAt:", "valueNamed:"])
eq("the Coordinator module exports exactly one name, and the unit/result types stay Core's",
   sorted(exports(next(k for k, m in ALL.items() if (m.get("path") or "") == "Yeet.Foundation.Coordinator"))),
   ["Coordinator"])

# ── the prelude (D9, Appendix A.1) ───────────────────────────────────────────
R.section("prelude = Core exports (D9, Appendix A.1)")

PRELUDE = {
    "Array", "Bool", "Bytes", "Console", "ConsoleInputStream", "ConsoleStream", "Entry",
    "Equatable", "Exception", "FileNotFoundException", "FilesystemException",
    "Float", "GuardException", "HandleClosedException", "IndexOutOfBoundsException", "Int", "Map", "Match",
    "MatchResult", "Math", "MutableString", "NullReferenceException",
    "ParseException", "Payload", "Set", "Stream", "String", "StringBuilder",
    "TypeRef", "YTObject",
    # TERM-5: the decoded SGR mouse event returned by [cin lastMouse]. A Core value
    # type, so it joins the prelude next to MatchResult (handoff name-checked it as free).
    "MouseEvent",
    # closures-as-objects : the general owner of a closure
    "Invocation",
    # COORDINATOR-design : what a Coordinator's join delivers — one
    # result per unit and the aggregate. Core value types next to Invocation (fork 7.9).
    "InvocationResult", "InvocationResultSet",
}
core = exports(CORE)
eq("Core exports no names beyond the prelude", sorted(core - PRELUDE), [])
eq("Core exports every prelude name", sorted(PRELUDE - core), [])
for gone in ("Assert", "Regex", "YeetArgs", "AppWindow", "Text"):
    R.record(f"{gone} is not exported by any manifest", gone not in owners,
             f"owned by {owners.get(gone)}")
_bytes_srcs = []
for _d in set(EXTERN_DIRS.values()):
    _bytes_srcs += [os.path.basename(p) for p in glob.glob(os.path.join(_d, "yeet_foundation_bytes*"))]
eq("Bytes is Core's (step 3-8a): no Bytes module, its files gone",
   (owners.get("Bytes"), sorted(k for k, m in ALL.items() if m.get("path") == "Yeet.Foundation.Bytes"),
    sorted(_bytes_srcs)),
   ([CORE], [], []))

# ── package boundary (§5): paths, packages, Foundation self-contained ────────
R.section("package boundary: manifest paths, packages, Foundation self-contained")

PACKAGES = {"Yeet.Foundation", "Yeet.Net", "Yeet.Database", "Yeet.Graphics",
            "Yeet.Hardware", "Yeet.Media", "Yeet.System"}
missing_path = sorted(k for k, m in ALL.items() if not m.get("path"))
eq("every manifest declares its import path", missing_path, [])
eq("core's path is Yeet.Core", ALL[CORE].get("path"), "Yeet.Core")
bad_shape = sorted(f"{k}: {m.get('path')}" for k, m in ALL.items()
                   if k != CORE and (len((m.get("path") or "").split(".")) != 3
                                     or (m.get("path") or "").rsplit(".", 1)[0] not in PACKAGES))
eq("every other path is Yeet.<Package>.<Module> in an agreed package", bad_shape, [])
paths = [m.get("path") for m in ALL.values()]
eq("paths are unique", sorted(p for p in set(paths) if paths.count(p) > 1), [])
eq("every manifest's `module` is its path, the module's key (R1; imports step 3-5)",
   sorted(f"{m.get('module')} (path {m.get('path')})" for m in ALL.values() if m.get("module") != m.get("path")), [])

# The agreed Foundation boundary. Changing it changes import paths everywhere,
# so it is pinned here: edit this list only together with the design doc (§5).
FOUNDATION = {"OS", "ControlBus", "Data", "Crypto", "Time", "Timer", "Stream",
              "Logging", "Reflect", "EventLoop", "Geometry",
              "Coordinator",
              "Store",
              "Observe",
              "TLS"}   # Observe added (observability phase 1: structured events and metrics with their own atomic cells; depends on Core only, and Logging depends on it for `emit:level:` — the OTLP push over HTTP is the OPTIONAL Yeet.Net.OTLP, so Foundation stays self-contained); Bytes joined Core in 3-8a; Thread retired (closures-as-objects Phase 2: the concurrency model is ControlBus, never a thread); Coordinator added; Store added; TLS added (: the client TLS transport, extracted from Net.Sockets so modules in other packages — Database.MySQL — can reuse it without crossing a package boundary, R6.platform §3.3)
eq("Yeet.Foundation holds exactly the agreed modules",
   {k for k, m in ALL.items() if (m.get("path") or "").startswith("Yeet.Foundation.")}, FOUNDATION)

lib2mod = {(m.get("cpp") or {}).get("lib"): k for k, m in ALL.items()}
leaks = {}
for k in FOUNDATION:
    for lib in (ALL[k].get("build") or {}).get("dependencies") or []:
        dep = lib2mod.get(lib)
        if dep is not None and dep != CORE and dep not in FOUNDATION:
            leaks.setdefault(k, []).append(f"{dep} ({ALL[dep].get('path')})")
eq("Foundation depends only on Core and Foundation", leaks, {})
eq("UnixSocket is in OS (local IPC), not networking",
   ("UnixSocket" in exports("OS"), "UnixSocket" in exports("Sockets")), (True, False))

# ── R0: same-named C++ type, defined by the module's own sources ─────────────
R.section("R0: every export has a same-named C++ type in its module's sources")

# Names with no C++ class of their own, and why. Each must still be an export,
# so this list cannot silently outlive the names it excuses.
PRIMITIVES = {"Array", "Bool", "Float", "Int", "Map", "Set", "String"}   # std:: types
for name in sorted(PRIMITIVES):
    R.record(f"exempt name {name} is still an export", name in owners)
# Payload and Serializable were emitted into each program by codegen; since
# imports step 3-6 Core declares Payload and Data declares Serializable, and
# generated code defines only Payload's data.
eq("Payload is Core's, Serializable Data's", (owners.get("Payload"), owners.get("Serializable")),
   (["Core"], ["Data"]))
for path, needle in ((os.path.join(TRANSPILER, "codegen_modules.py"), 'class Payload'),
                     (os.path.join(TRANSPILER, "codegen.py"), 'struct Serializable')):
    with open(path) as f:
        R.record(f"codegen doesn't emit `{needle}` ({os.path.basename(path)})", needle not in f.read())

_INCLUDE = re.compile(r'#include\s+"([^"]+)"')
PRIMARY_HEADERS = {(ALL[m].get("cpp") or {}).get("header") for m in ALL}


def named_files(cpp):
    """Every file a manifest's `cpp` block names: header, headers, sources, and
    each variant's header and sources."""
    out = [cpp.get("header")] + list(cpp.get("headers") or []) + list(cpp.get("sources") or [])
    for v in (cpp.get("variants") or {}).values():
        out += [v.get("header")] + list(v.get("sources") or [])
    return [f for f in out if f]


def module_source(mod):
    """Text of a module's own C++: the files its manifest names, plus the local
    headers they include that are not another module's primary header. Every
    module is read from its own extern directory under platform/modules/."""
    cpp = ALL[mod].get("cpp") or {}
    where = EXTERN_DIRS[mod]
    own = named_files(cpp)
    todo = [f for f in own if f]
    seen, text = set(), []
    while todo:
        f = todo.pop()
        path = os.path.join(where, f)
        if f in seen or not os.path.exists(path):
            continue
        seen.add(f)
        with open(path, errors="ignore") as fh:
            body = fh.read()
        text.append(body)
        for inc in _INCLUDE.findall(body):
            if inc.startswith("yeet_") and (inc not in PRIMARY_HEADERS or inc in own):
                todo.append(inc)
    return "\n".join(text)


def defines(src, name):
    return re.search(
        rf'\b(?:class|struct|enum(?:\s+class)?)\s+{name}\b(?!\s*;)'   # definition, not forward decl
        rf'|\busing\s+{name}\s*='
        rf'|\btypedef\b[^;]*\b{name}\s*;', src) is not None


undefined = []
for mod in sorted(COMPULSORY):
    src = module_source(mod)
    for name in sorted(exports(mod) - PRIMITIVES):
        if not defines(src, name):
            undefined.append(f"{mod}.{name}")
eq("every other export is defined by its own module's C++", undefined, [])

R.section("N9/R4: every source file is named by exactly one manifest")
for d, label in platform_dirs.present_extern_dirs(_PLATFORM):
    if label == "modules":
        label = os.path.basename(os.path.dirname(d))
    named = {}
    for p in sorted(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))):
        with open(p) as f:
            m = json.load(f)
        for fn in named_files(m.get("cpp") or {}):
            named.setdefault(fn, []).append(m["module"])
    # Every C++ file at the directory's top level, whatever its name (contract
    # N8: files are found through the manifests, not by a name prefix).
    on_disk = {os.path.basename(p) for p in glob.glob(os.path.join(d, "*.h")) + glob.glob(os.path.join(d, "*.cpp"))}
    eq(f"{label}: every source file is named by a manifest", sorted(on_disk - set(named)), [])
    eq(f"{label}: no file is named by two manifests", sorted(f for f, ms in named.items() if len(ms) > 1), [])
    eq(f"{label}: every file a manifest names exists", sorted(set(named) - on_disk), [])

R.section("R1: file and library names from the path (step 3-5b)")


def r1_base(path):
    return "_".join(seg.lower() for seg in path.split("."))


bad_names = []
for mod, m in sorted(ALL.items()):
    base = r1_base(m["path"])
    cpp = m.get("cpp") or {}
    parts = [("", cpp)] + [("_" + v, part) for v, part in sorted((cpp.get("variants") or {}).items())]
    for suffix, part in parts:
        if part.get("lib") and part["lib"] != base + suffix:
            bad_names.append(f"{mod}: lib {part['lib']}, want {base + suffix}")
        if part.get("header") and part["header"] != base + suffix + ".h":
            bad_names.append(f"{mod}: header {part['header']}, want {base + suffix}.h")
        for f in list(part.get("headers") or []) + list(part.get("sources") or []):
            stem = os.path.splitext(f)[0]
            if stem != base + suffix and not stem.startswith(base + "_"):
                bad_names.append(f"{mod}: {f}, want {base + suffix}.* or {base}_<part>.*")
eq("every file and library a platform module's manifest names follows R1", bad_names, [])
eq("Core's files and library are yeet_core", (ALL[CORE]["cpp"]["header"], ALL[CORE]["cpp"]["lib"]),
   ("yeet_core.h", "yeet_core"))
libs = {(m.get("cpp") or {}).get("lib") for m in ALL.values()} | \
    {v.get("lib") for m in ALL.values() for v in ((m.get("cpp") or {}).get("variants") or {}).values()}
eq("every build.dependencies entry is a library a manifest names",
   sorted({f"{k}: {d}" for k, m in ALL.items() for d in (m.get("build") or {}).get("dependencies") or [] if d not in libs}), [])
_umbrellas = [p for r in platform_dirs.present_roots(_PLATFORM)
              for p in glob.glob(os.path.join(r, "extern", "yeet_stdlib.h"))]
eq("the umbrella header is gone (it belonged to no module)", _umbrellas, [])

for cls, base in (("UIElement", "UIStyleable"), ("MySQL", None)):
    ui = module_source("UI") if cls == "UIElement" else module_source(cls)
    if base:
        R.record(f"C++ {cls} derives from {base}",
                 re.search(rf'\bclass\s+{cls}\b[^{{;]*:\s*[^{{;]*\b{base}\b', ui) is not None)
    else:
        R.record(f"C++ facade class {cls} is defined", defines(ui, cls))

# ── Enum registry: a module enum is manifest.enums.<Name>, exported, with no routing group,
# spelt Name.Case with the C++ enumerator names; no manifest keeps the retired spellings (static Int case
# selectors, or a sugar group whose receiver is an enum).
_enum_mods = {m: (man.get("enums") or {}) for m, man in ALL.items() if man.get("enums")}
eq("the module enums are registered (Logging, ControlBus, Crypto, OS, UI)",
   sorted((m, n) for m, es in _enum_mods.items() for n in es),
   [("ControlBus", "BrokerOverflow"), ("Crypto", "HashAlgorithm"), ("Logging", "LogLevel"),
    ("OS", "Stdio"), ("UI", "UIEventType")])
for m, es in sorted(_enum_mods.items()):
    for n, e in sorted(es.items()):
        R.record(f"{m}.{n}: exported, C++-spelt, cases named and valued, and routed by NO selector group",
                 n in exports(m) and isinstance(e.get("cpp"), str) and e["cpp"].endswith("::" + n)
                 and all(isinstance(c.get("name"), str) and isinstance(c.get("value"), int) for c in e.get("cases") or [])
                 and len(e.get("cases") or []) >= 2
                 and not any(r.get("receiver_type") == n for r in routing_entries(ALL[m])),
                 e)
eq("no manifest routes a selector whose receiver is a registered enum (the retired Int-constant / doc_only spellings)",
   sorted((m, r.get("receiver_type")) for m, man in ALL.items() for r in routing_entries(man)
          if r.get("receiver_type") in {n for es in _enum_mods.values() for n in es}), [])
eq("LogLevel is typed end to end: Logger setLevel: takes it, [logger level] returns it",
   (next((sel.get("param_types") for e in routing_entries(ALL["Logging"]) if e.get("receiver_type") == "Logger"
          for sel in (e.get("selectors") or []) if sel.get("selector") == "setLevel:"), None),
    next((sel.get("returns") for e in routing_entries(ALL["Logging"]) if e.get("receiver_type") == "Logger"
          for sel in (e.get("selectors") or []) if sel.get("selector") == "level"), None)),
   (["LogLevel"], "LogLevel"))

sys.exit(R.finish())
