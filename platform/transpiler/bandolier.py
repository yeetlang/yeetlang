"""
bandolier.py — the module manifest loader.

Loads the module manifests (the stdlib's, platform/extern's, each wad's native
modules') and builds the routing, return-type, type and property registries the
dispatcher consults. CppCodeGen keeps one (self._bandolier) and reads every
module-specific fact from it: headers, variants, dependencies (imports design
L2), and fills its SDK build table (_MODULE_META) from it.
"""

import json
import os

try:
    from . import modpaths
except ImportError:          # imported as a top-level module
    import modpaths


def selector_key(selector: str) -> str:
    """'slice:length:' -> 'slice_length'; 'xorWith:' -> 'xorWith'.

    Matches the transpiler's full_selector form: '_'.join(selector_parts).
    """
    return "_".join(p for p in selector.split(":") if p)


def _split_nullable(ret):
    """A manifest `returns` string -> (base_type, is_nullable). `"DataTree?"` ->
    ("DataTree", True); `"String"` -> ("String", False). Non-strings pass through
    with is_nullable False. (null_safety design A.)"""
    if isinstance(ret, str) and ret.endswith("?"):
        return ret[:-1], True
    return ret, False


class RouteArity(Exception):
    """A routed selector was sent with a number of arguments its template cannot take.
    `[b setTooltip]` and `[b setTooltip:"x"]` share a routing key (the selector's parts);
    the template of the one-argument form was then formatted with no argument and the
    transpiler died with a Python IndexError. codegen turns this into
    "'Button' has no method 'setTooltip'"."""
    def __init__(self, recv_type, sel_key, takes, given):
        super().__init__(f"{recv_type} {sel_key}: takes {takes}, given {given}")
        self.recv_type, self.sel_key, self.takes, self.given = recv_type, sel_key, takes, given


_POSITIONAL = __import__("re").compile(r"\{(\d+)[^}]*\}")


class ManifestRegistry:
    """Holds everything loaded manifests contribute, keyed for fast lookup."""

    def __init__(self):
        self.routing = {}   # recv_type -> { selector_key -> {'call', 'form'} }
        self.static_routing = {}  # recv_type -> { selector_key -> entry } (class-side; see load)
        self.doc_only_routes = {}  # recv_type -> { selector_key -> call } (doc_only groups)
        self.returns = {}   # recv_type -> { selector_key -> ret_type_name (BASE, no `?`) }
        # null_safety A: a nullable native return is spelled `T?` in the manifest.
        # The base type (`T`) is stored in `returns` so every existing _infer_type
        # comparison is unchanged; the `?` is recorded here so the send / param
        # nullability checks can see it.
        self.returns_nullable = {}  # recv_type -> { selector_key -> bool }
        self.types = {}     # yeet_type -> {'cpp', 'form'}
        self.serialized = set()  # (Step C, S9) serialized registry type names (module-level list,
                                 # for modules whose types table is suppressed — e.g. UI widgets)
        self.modules = {}   # module path ("Yeet.Graphics.UI") -> full manifest dict
        self.properties = {}  # recv_type -> { prop -> template }
        # manifest.enums: yeet enum name -> {'cpp', 'cases': [name,...],
        # 'values': {name: int}, 'descriptions': {name: str}}. Each is also a `types` entry of form
        # "enum" (a value: `.`, spelt by its C++ name), so map_type / receiver_form need no list.
        self.enums = {}
        # manifest.members: module key -> { C++ class -> {'methods', 'bases'} },
        # and the module each Yeet type name was registered by. See cpp_method_names().
        self.members = {}
        self.exported_names = set()
        self.type_module = {}

    # ---- loading -----------------------------------------------------------

    def load_file(self, path: str):
        with open(path) as f:
            self.register(json.load(f))

    def load_dir(self, directory: str):
        for fn in sorted(os.listdir(directory)):
            if fn.endswith(".manifest.json"):
                self.load_file(os.path.join(directory, fn))

    def register(self, m: dict):
        self.modules[modpaths.manifest_key(m)] = m

        for tname, t in m.get("types", {}).items():
            self.types[tname] = t
            self.type_module[tname] = modpaths.manifest_key(m)
        if m.get("members"):
            self.members[modpaths.manifest_key(m)] = m["members"]
        # every name a manifest exports is a type name a program may write (: the
        # unknown-type check; a protocol like Equatable or a static class like Math has no
        # entry under `types`)
        self.exported_names.update(n for n in (m.get("exports") or ()) if isinstance(n, str))

        for tname in m.get("serialized", []):   # (Step C, S9) module-level serialized list
            self.serialized.add(tname)

        for ename, e in (m.get("enums") or {}).items():   # (enum registry)
            cases = [c["name"] for c in e.get("cases", [])]
            self.enums[ename] = {"cpp": e["cpp"], "cases": cases,
                                 "values": {c["name"]: c.get("value") for c in e.get("cases", [])},
                                 "descriptions": {c["name"]: c.get("description", "") for c in e.get("cases", [])},
                                 "module": modpaths.manifest_key(m)}
            self.types.setdefault(ename, {"cpp": e["cpp"], "form": "enum"})

        for tname, pmap in m.get("properties", {}).items():
            self.properties.setdefault(tname, {}).update(pmap)

        # `routing` may be a single block (dict) or several (list) — a module can
        # route more than one receiver type (e.g. Crypto routes Hash + Base64).
        routing = m.get("routing", {})
        for r in (routing if isinstance(routing, list) else [routing]):
            recv_type = r.get("receiver_type")
            if not recv_type:
                continue
            # A doc_only group is in the manifest solely to render in the .yeeti
            # (developer tooling); codegen implements the receiver itself (a
            # hardcoded prelude builtin like Payload, whose [Payload file:] does a
            # compile-time asset check). Keeping it out of the routing registry
            # means codegen's own handling — not a manifest route — stays
            # authoritative, so that check is never bypassed.
            if r.get("doc_only"):
                # Still recorded by name, so codegen can check a name against what the
                # manifest publishes.
                self.doc_only_routes.setdefault(recv_type, {}).update(
                    {selector_key(s["selector"]): s["call"] for s in r.get("selectors", [])})
                continue
            form = r.get("receiver_form", "value")
            sels, rets, rets_nul = {}, {}, {}
            for s in r.get("selectors", []):
                key = selector_key(s["selector"])
                sels[key] = {"call": s["call"], "form": form}
                if s.get("param_types"):                    # Onevalue phase 6: the declared seam
                    sels[key]["param_types"] = list(s["param_types"])
                if s.get("closure_args"):
                    sels[key]["closure_args"] = s["closure_args"]
                if s.get("type_args"):
                    sels[key]["type_args"] = s["type_args"]
                if s.get("as_string"):
                    sels[key]["as_string"] = s["as_string"]
                if s.get("as_double"):
                    sels[key]["as_double"] = s["as_double"]
                if s.get("spread_arg") is not None:
                    sels[key]["spread_arg"] = s["spread_arg"]
                if s.get("lane_kind"):                      # (Homelane §6.1) member-level `service` override
                    sels[key]["lane_kind"] = s["lane_kind"]
                if s.get("blocking"):                       # `/// @blocking` member
                    sels[key]["blocking"] = True
                if s.get("element_type"):                   # L2: an Array query keeps its element type
                    sels[key]["element_type"] = s["element_type"]
                if s.get("query"):                          # L2: a side-effect-free no-argument read
                    sels[key]["query"] = True
                if s.get("returns"):
                    base, nullable = _split_nullable(s["returns"])  # null_safety A
                    rets[key] = base
                    rets_nul[key] = nullable
                    sels[key]["_ret"] = (base, nullable)      # for a class-side twin (static_routing)
            # A class-side selector and an instance one can share a key: Duration's
            # `[Duration seconds:90]` builds one, `[d seconds]` reads its seconds part (L2 made
            # that getter a send). The class-side entry of such a pair also goes into
            # static_routing, which a send to the type itself consults first.
            _have = self.routing.setdefault(recv_type, {})
            if form == "static":
                self.static_routing.setdefault(recv_type, {}).update(sels)
                _twin = {k for k in sels if k in _have}
                sels = {k: v for k, v in sels.items() if k not in _twin}
                rets = {k: v for k, v in rets.items() if k not in _twin}
                rets_nul = {k: v for k, v in rets_nul.items() if k not in _twin}
            else:
                for k in list(sels):
                    if k in _have and _have[k].get("form") == "static":
                        self.static_routing.setdefault(recv_type, {})[k] = _have[k]
            _have.update(sels)
            self.returns.setdefault(recv_type, {}).update(rets)
            self.returns_nullable.setdefault(recv_type, {}).update(rets_nul)

    # ---- (N-3) what C++ methods a native type has ----------------------------

    # Bases that contribute nothing a Yeet program can call.
    _N3_INERT_BASES = frozenset({"enable_shared_from_this", "exception", "runtime_error", "integral_constant"})

    def _n3_find_class(self, cls: str, prefer_module=None):
        """(module key, entry) for C++ class `cls` (unqualified), or None."""
        if prefer_module and cls in self.members.get(prefer_module, {}):
            return prefer_module, self.members[prefer_module][cls]
        hits = [(mk, tbl[cls]) for mk, tbl in self.members.items() if cls in tbl]
        return hits[0] if len(hits) == 1 else None      # ambiguous across modules: unknown

    def _n3_class_of(self, yeet_type: str):
        """(module key, entry) of the C++ class behind native type `yeet_type`, or None."""
        if not yeet_type:
            return None
        t = self.types.get(yeet_type) or {}
        cpp = t.get("cpp") or ""
        if "<" in cpp and cpp.endswith(">"):            # ::std::shared_ptr<::Ns::Cls>
            cpp = cpp[cpp.index("<") + 1:-1]
        cls = (cpp.split("::")[-1] if cpp else yeet_type.split("::")[-1]).rstrip("&* ")
        return self._n3_find_class(cls, self.type_module.get(yeet_type))

    def native_is_subtype(self, sub: str, base: str):
        """Whether native type `sub` derives from native type `base` (or is it): True,
        False, or None when it cannot be known — a type with no member table, or a base
        class along the way that no manifest records. (: `VerticalList` returned as
        `UIElement` was refused as "unrelated types"; the base table has known better
        since N-3.)"""
        want, start = self._n3_class_of(base), self._n3_class_of(sub)
        if want is None or start is None:
            return None
        complete, seen, work = True, set(), [start]
        while work:
            mk, entry = work.pop()
            if entry is want[1]:
                return True
            if id(entry) in seen:
                continue
            seen.add(id(entry))
            for b in entry.get("bases", ()):
                if b in self._N3_INERT_BASES:
                    continue
                nxt = self._n3_find_class(b.split("::")[-1], mk)
                if nxt is None:
                    complete = False
                else:
                    work.append(nxt)
        return False if complete else None

    def cpp_method_names(self, yeet_type: str):
        """The public C++ methods of native type `yeet_type`, its bases included — as
        (methods, complete), where `methods` maps a name to the argument counts it takes
        ([fewest, most] per overload; most = -1 for no limit). `complete` is False when some base could not be found, so
        absence from `names` proves nothing. None when the type has no member table at
        all (a manifest written before the table existed, or a type no manifest owns)."""
        if not yeet_type:
            return None
        t = self.types.get(yeet_type) or {}
        cpp = t.get("cpp") or ""
        if "<" in cpp and cpp.endswith(">"):            # ::std::shared_ptr<::Ns::Cls>
            cpp = cpp[cpp.index("<") + 1:-1]
        cls = (cpp.split("::")[-1] if cpp else yeet_type.split("::")[-1]).rstrip("&* ")
        found = self._n3_find_class(cls, self.type_module.get(yeet_type))
        if found is None:
            return None
        names, complete, seen = {}, True, set()
        work = [found]
        while work:
            mk, entry = work.pop()
            if id(entry) in seen:
                continue
            seen.add(id(entry))
            for _n, _ranges in (entry.get("methods") or {}).items():
                names.setdefault(_n, [])
                names[_n] += [r for r in _ranges if r not in names[_n]]
            for b in entry.get("bases", ()):
                if b in self._N3_INERT_BASES:
                    continue
                nxt = self._n3_find_class(b.split("::")[-1], mk)
                if nxt is None:
                    complete = False
                else:
                    work.append(nxt)
        return names, complete

    # ---- lookups the dispatcher hook uses ----------------------------------

    def has_routing(self, recv_type: str) -> bool:
        return recv_type in self.routing

    def routing_entry(self, recv_type: str, sel_key: str, static: bool = False):
        """Raw routing entry dict (call/form/closure_args) for a selector, or None. `static`:
        the send is to the type itself ([Duration seconds:90]), so its class-side entry wins."""
        if static:
            e = self.static_routing.get(recv_type, {}).get(sel_key)
            if e is not None:
                return e
        return self.routing.get(recv_type, {}).get(sel_key)

    def render_call(self, recv_type: str, sel_key: str, recv: str, args: list, extra: dict = None,
                    static: bool = False):
        """Return the C++ expression for a routed selector, or None on miss.

        `args` are already-generated C++ argument strings (what gen_expr yields).
        `extra` supplies additional named placeholders the routing layer computes
        from call-site state — e.g. `loc` (source location) and `elem_targ` (an
        explicit element-type template arg like `<CoAnimal>` for property-array
        any_cast). Unused named placeholders are harmless: str.format ignores
        keyword args a template does not reference.
        """
        entry = (self.static_routing.get(recv_type, {}).get(sel_key) if static else None) \
            or self.routing.get(recv_type, {}).get(sel_key)
        if entry is None:
            return None
        call = entry["call"]
        subs = dict(extra or {})
        # (N-3) the template names the arguments it places ({0}, {1}, …): fewer given than
        # the highest it names is not this method. A template that places none, and does
        # not take the tail ({args}), was given arguments it would silently drop.
        _idx = [int(i) for i in _POSITIONAL.findall(call)]
        _takes = (max(_idx) + 1) if _idx else 0
        if len(args) < _takes:
            raise RouteArity(recv_type, sel_key, _takes, len(args))
        if args and not _idx and "{" not in call.replace("{recv}", "") \
                and not (entry.get("closure_args") or entry.get("spread_arg") is not None or entry.get("type_args")):
            raise RouteArity(recv_type, sel_key, 0, len(args))
        # General convenience field: {args} expands to the positional args as a
        # comma-prefixed tail ("" when there are none) — e.g. `helper({recv}{args})`
        # collapses an arity overload (`[x toHex]` vs `[x toHex:pad]`) onto a single
        # template + a defaulted C++ param, with no per-arity entries. Callers can
        # override it via `extra`.
        subs.setdefault("args", ((", " + ", ".join(args)) if args else ""))
        # Full-expression template: the `call` is a complete C++ expression —
        # free-function ("yeet_string_matches({recv}, {0})"), wrapped, or a
        # static-class call ("ControlBus::publish({0}, {1})"). Triggered when the
        # template places {recv} itself, or the form is 'static'/'free'.
        if "{recv}" in call or entry.get("form") in ("static", "free"):
            # A template that places {recv} more than once would evaluate the receiver
            # expression that many times. For a plain lvalue (a variable, `self`, a
            # member chain) that is harmless, but for a temporary — a chained call like
            # `[[arr sorted] first]` or `[[Bytes fromX:…] …]` — it re-runs the call,
            # which at best double-evaluates side effects and at worst mixes iterators
            # from two distinct temporaries (the Bytes.toString crash). When the receiver
            # is non-trivial (contains a call) and the template uses it 2+ times, bind it
            # once: the forwarding-ref parameter keeps the temporary alive for the whole
            # expression, so a reference the template returns into it (e.g. Array.first →
            # front()) stays valid exactly as long as it did under a single evaluation.
            if call.count("{recv}") >= 2 and "(" in recv:
                inner = call.format(*args, recv="__yr", **subs)
                return f"([&](auto&& __yr) -> decltype(auto) {{ return {inner}; }}({recv}))"
            return call.format(*args, recv=recv, **subs)
        # Method form: receiver + . or -> + the call. `value`, `ref` (a C++
        # reference) and `handle` (a NativeHandle-derived view, contract R5)
        # receivers are objects (.); `ptr` receivers are shared_ptrs (->).
        op = "." if entry["form"] in ("value", "ref", "handle") else "->"
        return f"{recv}{op}{call.format(*args, **subs)}"

    def return_type(self, recv_type: str, sel_key: str, static: bool = False):
        """Base return type name for a routed selector (for _infer_type), or None.
        The `?` of a nullable `T?` return is stripped here (see return_is_nullable).
        `static`: a send to the type itself, whose class-side twin's return wins."""
        if static:
            e = self.static_routing.get(recv_type, {}).get(sel_key)
            if e is not None and "_ret" in e:
                return e["_ret"][0]
        return self.returns.get(recv_type, {}).get(sel_key)

    def return_is_nullable(self, recv_type: str, sel_key: str, static: bool = False) -> bool:
        """True when a routed selector's manifest return is `T?` (null_safety A)."""
        if static:
            e = self.static_routing.get(recv_type, {}).get(sel_key)
            if e is not None and "_ret" in e:
                return bool(e["_ret"][1])
        return bool(self.returns_nullable.get(recv_type, {}).get(sel_key))

    def is_serialized(self, yeet_type: str) -> bool:
        """True if the registry type is marked serialized in its manifest `types`
        entry (Step C, S9). A serialized registry type is home-laned, so the
        cross-lane read / non-void send rules apply to it (consumed by codegen's
        _is_serialized_type)."""
        if yeet_type in self.serialized:
            return True
        t = self.types.get(yeet_type)
        return bool(isinstance(t, dict) and t.get("serialized"))

    # ---- lane kinds ----
    def lane_kind(self, yeet_type: str):
        """The native type's lane kind — "handle", "service", "data" or "record" — from its manifest
        `types` entry (`/// @lane` on the class, harvested by gen_manifest.py), or None for a type with
        no entry or no kind (a value type; a user class, which the crossing set governs instead)."""
        t = self.types.get((yeet_type or "").rstrip("?"))
        return t.get("lane_kind") if isinstance(t, dict) else None

    def copyable(self, yeet_type: str):
        """(Homelane D21) the native type's deep-copy method name, from `/// @copyable <method>` on the
        class (harvested by gen_manifest.py into its `types` entry), or None when the type declares no
        value copy. A `copy` capture of such a type lowers to a call of this method."""
        t = self.types.get((yeet_type or "").rstrip("?"))
        return t.get("copyable") if isinstance(t, dict) else None

    def member_lane_kind(self, recv_type: str, sel_key: str):
        """A routed instance member's own kind when it overrides its type's (§6.1: `/// @lane service`
        on a member of a handle/data class — safe from any lane), else None (the type's kind governs)."""
        e = self.routing.get(recv_type, {}).get(sel_key)
        return e.get("lane_kind") if isinstance(e, dict) else None

    def property_lane_kind(self, recv_type: str, prop: str):
        """The same override for a property read (`recv.prop`), else None."""
        e = self.properties.get(recv_type, {}).get(prop)
        return e.get("lane_kind") if isinstance(e, dict) else None

    def is_service_member(self, recv_type: str, sel_key: str = None, prop: str = None) -> bool:
        """True when a send / property read on a native receiver is safe from any lane: the type is a
        `service`, or the member carries the `service` override. False for a plain member of a handle
        (H11: home-checked) or data type, and for a type with no kind."""
        if self.lane_kind(recv_type) == "service":
            return True
        if sel_key is not None and self.member_lane_kind(recv_type, sel_key) == "service":
            return True
        if prop is not None and self.property_lane_kind(recv_type, prop) == "service":
            return True
        return False

    # ---- enums (enum registry) ----
    def is_enum(self, yeet_type: str) -> bool:
        return yeet_type in self.enums

    def enum_cases(self, yeet_type: str):
        e = self.enums.get(yeet_type)
        return list(e["cases"]) if e else None

    def enum_case_cpp(self, yeet_type: str, case: str):
        """The C++ spelling of `Type.Case`, or None when the enum or the case is unknown."""
        e = self.enums.get(yeet_type)
        if not e or case not in e["cases"]:
            return None
        return f"{e['cpp']}::{case}"

    def cpp_type(self, yeet_type: str):
        """C++ type string for a manifest-declared Yeet type (for map_type)."""
        t = self.types.get(yeet_type)
        return t["cpp"] if t else None

    # ---- property-access lookups (for the dot-access consult) ----
    # A property entry is either a bare template string (back-compat) or the
    # object form {'call': ..., 'returns': ..., 'element_type': ...}. The call
    # template is always present; `returns`/`element_type` exist only on the
    # object form and feed _infer_type — `returns` is the property's result
    # type, and `element_type` is the manifest spelling of a property typed
    # `Array#Elem` (the static element-type fact a `get:` on the property reads).
    def _is_exception_type(self, recv_type: str) -> bool:
        """A manifest exception type: every one derives from Core's Exception, so it
        carries Exception's properties (`message`) besides its own."""
        return (isinstance(recv_type, str) and recv_type != "Exception"
                and recv_type.endswith("Exception")
                and (recv_type in self.types or recv_type in self.routing))

    def native_surface(self, yeet_type: str):
        """The property names a program class deriving from native `yeet_type` may name
        on `self`: the published properties of `yeet_type` and every native base the
        member table records. None when the ancestry cannot be known (C1, :
        `self._horizontal` in a UIControl subclass reached the C++ field raw)."""
        if self.native_is_subtype(yeet_type, yeet_type) is not True:
            return None
        names = set()
        for t in set(self.types) | set(self.routing) | set(self.properties):
            if t in self.properties and self.native_is_subtype(yeet_type, t):
                names |= set(self.property_names(t))
        return names

    def has_property(self, recv_type: str) -> bool:
        return recv_type in self.properties or (
            self._is_exception_type(recv_type) and "Exception" in self.properties)

    def property_names(self, recv_type: str) -> list:
        """Every property a dot read may name on `recv_type`, inherited ones included."""
        names = set(self.properties.get(recv_type) or {})
        if self._is_exception_type(recv_type):
            names |= set(self.properties.get("Exception") or {})
        return sorted(names)

    def _property_entry(self, recv_type: str, prop: str):
        entry = self.properties.get(recv_type, {}).get(prop)
        if entry is None and self._is_exception_type(recv_type):
            entry = self.properties.get("Exception", {}).get(prop)
        return entry

    def render_property(self, recv_type: str, prop: str, recv: str):
        """C++ for a manifest-routed property access, or None on miss."""
        entry = self._property_entry(recv_type, prop)
        if entry is None:
            return None
        tmpl = entry["call"] if isinstance(entry, dict) else entry
        return tmpl.format(recv=recv)

    def property_return_type(self, recv_type: str, prop: str):
        """Declared base return type for a routed property (object form), or None.
        A nullable `T?` property return has its `?` stripped here (null_safety A)."""
        entry = self._property_entry(recv_type, prop)
        if not isinstance(entry, dict):
            return None
        return _split_nullable(entry.get("returns"))[0]

    def property_return_is_nullable(self, recv_type: str, prop: str) -> bool:
        """True when a routed property's manifest return is `T?` (null_safety A)."""
        entry = self._property_entry(recv_type, prop)
        if not isinstance(entry, dict):
            return False
        return _split_nullable(entry.get("returns"))[1]

    def property_element_type(self, recv_type: str, prop: str):
        """Declared element type for a routed collection-property, or None."""
        entry = self._property_entry(recv_type, prop)
        return entry.get("element_type") if isinstance(entry, dict) else None

    def is_query(self, recv_type: str, sel_key: str) -> bool:
        """True for a no-argument selector the manifest marks a query (L2): a read with no side
        effect, evaluated like a field."""
        entry = self.routing.get(recv_type, {}).get(sel_key)
        return bool(entry and entry.get("query"))

    def route_element_type(self, recv_type: str, sel_key: str):
        """Declared element type of an Array-returning selector ([r headers] → String), or None
."""
        entry = self.routing_entry(recv_type, sel_key)
        return entry.get("element_type") if isinstance(entry, dict) else None


# ---- injection into the transpiler's tables --------------------------------

def inject_module_meta(reg: ManifestRegistry, module_meta: dict):
    """Populate codegen.py's _MODULE_META (module path -> build facts) from the
    manifests. The SDK CMakeLists is generated from it by emit_platform_cmake,
    and the app's by emit_app_cmake.
    """
    for key, m in reg.modules.items():
        cpp = m.get("cpp", {})
        build = m.get("build", {})
        module_meta[key] = dict(
            lib=cpp.get("lib"),
            sources=list(cpp.get("sources", [])),
            # the manifest spells these out (build.system_libraries,
            # build.dependencies, build.system_headers; contract 1.1); the
            # table keeps its short keys. system_libraries is validated through
            # modpaths.resolved_system_libraries.
            sys_libs=modpaths.resolved_system_libraries(build),
            deps=build.get("dependencies", []),
            sys_headers=build.get("system_headers", []),
            # each variant's own library (UI's headless backend), and the
            # system libraries it links instead of the module's, if it says
            variants={name: _variant_meta(v) for name, v in (cpp.get("variants") or {}).items()},
        )


def _variant_meta(v: dict) -> dict:
    """A variant's build facts for _MODULE_META: its library and sources as the
    manifest names them, and `sys_libs` from its `system_libraries` if it has
    any of its own."""
    out = {k: v[k] for k in ("lib", "sources") if k in v}
    if "system_libraries" in v:
        out["sys_libs"] = v["system_libraries"]
    return out
