#!/usr/bin/env python3
"""
check_native_names.py — T2 of the native wad contract (v1.1 §3): names and
files, from the manifests and a scan of the module's own C++, and the
dependency rules (R6).

    python3 transpiler/tools/check_native_names.py            # stdlib, extern, the test wad
    python3 transpiler/tools/check_native_names.py path/to/wad --verbose
    python3 transpiler/tools/check_native_names.py --json

Rules reported:
  R0.type        an export with no same-named C++ type in the module's files
  R0.unique      an export another module a build can load exports too (the
                 stdlib's, platform/extern's, Yeet.Testing's or another checked
                 module's): each name belongs to one module (D13; imports step
                 3-11; a build stops on it)
  R0.internal    routing for a name the module doesn't export, not marked
                 `internal` (or marked `internal` but exported)
  R1.module      `module` isn't the full path
  R1.path        a path segment that isn't a capitalised identifier, a path
                 another module has in another case, a wad path outside the
                 wad's namespace or in the reserved `Yeet.`
  R1.files       a file or library name the R1 map doesn't give
  R4.types/*     a `types.*.cpp` name that isn't written in full in the
                 module's namespace, Core's or std's (by kind, see below)
  R4.templates/* the same for every C++ name in a routing or property template
  R4.files       a file nobody names, a named file that's missing, a file two
                 manifests name
  R4.interfaces  interfaces/*.yeet disagrees with the manifest
  R4.yeeti       the generated interface, interfaces/<Namespace>.yeeti, is
                 missing or doesn't match the manifests (every platform module's
                 extern directory, written by `yeet wad interface`;
                 imports step 3-13)
  R5.release     a `handle` type whose `release` isn't in the module's C ABI
  R7.lane        a ptr-form type with no `lane_kind` (Homelane, HOMELANE-design
                 §6 / D5: every native type that crosses a lane carries the
                 module author's `/// @lane handle|service|data|record`; an
                 unmarked one is a hard error, no warning period), a member
                 `lane_kind` on a type whose kind admits no override (only a
                 `handle` or `data` member can be `service`), or a `record`
                 type with a member override (a record is read-only by kind)
  R6.dependencies a `build.dependencies` entry no module provides: not the
                 platform's, not the wad's own, and not a wad the wad's
                 yeet.json lists in `wad.dependencies`
  R6.platform    a hosted module depending outside the compulsory set (Core
                 and Foundation) and — for an optional module — its own
                 package; a compulsory module depending on an optional one;
                 a platform module whose yeet.json has a `wad` section or a
                 `requires` that isn't a list of names (platform modules
                 design v0.1, §3.3, §3.4)
  R8.join        a bare `.join` of a thread in module C++:
                 every cross-lane call waits (D18), so a thread about to exit may
                 be parked on a call into the joiner's lane — join through
                 rt::yeet_join_lane_thread, or mark the line `// @join-ok: <why>`

Kinds of R4 names: bare (needs a `using namespace` to resolve, which generated
code doesn't write since imports step 3-6b; N10),
yeet-flat (in ::Yeet but no module namespace), other-module, foreign (a
namespace that is no module's), unprefixed (a function without the module's C
prefix), core-helper (a Core function another module calls: allowed once on
the allow-list), std-relative (std:: without the leading ::), relative (the
module's or Core's namespace without the leading ::).
Exit status 1 if there are findings.
"""

import contextlib
import glob
import io
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_contract as nc
import field_names   # noqa: E402  (native_contract puts transpiler/ on sys.path)
import modpaths      # noqa: E402

TOOL = "T2 check_native_names"
TITLE = "R0 types, R1 names, R4 qualified names and files, R5 release functions, R6 dependencies, R7 lane kinds, R8 joins"
KINDS = {
    "bare": "bare: needs a `using namespace` to resolve (N10)",
    "yeet-flat": "in ::Yeet, not in a module namespace (before R1)",
    "other-module": "another module's name (R4: own, Core or std only)",
    "foreign": "in a namespace that is no module's",
    "unprefixed": "a bare function: neither the module's C prefix nor written in full (R1, R4)",
    "core-helper": "a Core helper another module calls (allowed once on the allow-list)",
    "std-relative": "std:: without the leading ::",
    "relative": "the module's or Core's namespace without the leading ::",
}
RULES = {
    "R0.type": "an export with no same-named C++ type in the module's files",
    "R0.unique": "an export another module a build can load exports too",
    "R0.internal": "routing for a name the module doesn't export, not marked internal",
    "R1.module": "`module` isn't the full path",
    "R1.path": "the path's segments (capitalised, unique, the wad's namespace)",
    "R1.files": "a file or library name the R1 map doesn't give",
}
RULES.update({f"R4.types/{k}": "types.cpp: " + v for k, v in KINDS.items()})
RULES.update({f"R4.templates/{k}": "templates: " + v for k, v in KINDS.items()})
RULES.update({
    "R4.files": "a file no manifest names, a named file that's missing, or one named twice",
    "R4.interfaces": "interfaces/*.yeet disagrees with the manifest",
    "R4.yeeti": "the generated interface is missing or doesn't match the manifests",
    "R5.release": "a handle type's release function isn't in the module's C ABI",
    "R2.spi": "a published provider-interface struct (named <c_prefix>…_vN) must carry the module's C prefix and lead with `uint32_t abi_version; uint32_t struct_size;` (contract §R2.spi)",
    "R7.lane": "a ptr-form type with no `lane_kind` (`/// @lane` on the class), or a member override its kind admits no room for",
    "R8.join": "a bare `.join()` of a thread in module C++: a lane thread may be parked on a call into the joiner's lane (Homelane D18) — join through rt::yeet_join_lane_thread, or mark the line `// @join-ok: <why>`",
    "R6.dependencies": "a build.dependencies entry no module provides (the platform's, the wad's own, a listed wad's)",
    "R6.platform": "a hosted module's dependencies: Core, Foundation and (optional modules) its own package only; "
                   "no `wad` section on a platform module",
})


# ── R0 ────────────────────────────────────────────────────────────────────────

def defines(src, name):
    """Whether C++ text defines a type called `name` (a class, struct or enum
    definition, a `using` alias or a typedef)."""
    n = re.escape(name)
    return re.search(
        rf"\b(?:class|struct|enum(?:\s+class)?)\s+{n}\b(?!\s*;)"
        rf"|\busing\s+{n}\s*="
        rf"|\btypedef\b[^;]*\b{n}\s*;", src) is not None


def aliases(src, alias, name):
    """Whether `alias` is defined as a type built on `name` (R0: a `using`
    alias to a smart pointer of the same type counts as the same name:
    BitmapPtr = shared_ptr<Bitmap>)."""
    a, n = re.escape(alias), re.escape(name)
    return re.search(rf"\busing\s+{a}\s*=[^;]*\b{n}\b|\btypedef\b[^;]*\b{n}\b[^;]*\b{a}\s*;", src) is not None


def type_leaf_names(cpp):
    """The last segment of every non-std name a C++ type spells."""
    out = []
    for name, kind in nc.cpp_names(cpp):
        if kind == "call":
            continue
        q = name.lstrip(":")
        if q.startswith("std::"):
            continue
        out.append(q.rsplit("::", 1)[-1])
    return out


def check_r0(rep, mod, primary_headers, index):
    src = mod.own_source_text(primary_headers)
    for name in mod.exports:
        if mod.is_core and name in nc.BUILTIN_TYPES:
            continue
        t = mod.types.get(name) or {}
        spelled = t.get("cpp")
        leaves = type_leaf_names(spelled) if isinstance(spelled, str) else []
        if not defines(src, name):
            extra = f"; types.cpp is {spelled}" if spelled else ""
            rep.add("R0.type", mod.name, f"{name}: no C++ type named {name} in the module's files{extra}")
        elif spelled and name not in leaves and not any(aliases(src, leaf, name) for leaf in leaves):
            rep.add("R0.type", mod.name, f"{name}: types.cpp names another type ({spelled})")
    exports = set(mod.exports)
    receivers = {}
    for b in mod.routing_blocks():
        rt = b.get("receiver_type")
        if rt:
            receivers.setdefault(rt, []).append(("routing", bool(b.get("internal"))))
    for rt in mod.properties:
        receivers.setdefault(rt, []).append(("properties", False))
    for rt, uses in sorted(receivers.items()):
        internal = any(i for _, i in uses)
        where = " and ".join(sorted({w for w, _ in uses}))
        if rt in exports and internal:
            rep.add("R0.internal", mod.name, f"{rt} is exported, but its routing is marked internal")
        elif rt not in exports and not internal:
            owner = index.owner.get(rt)
            also = f" ({rt} is exported by {owner.name})" if owner and owner is not mod else ""
            rep.add("R0.internal", mod.name, f"{where} for {rt}, which the module doesn't export{also}")


def testing_names():
    """The names Yeet.Testing declares (platform/Testing.yeet), which every
    build's registry holds beside the manifests' (imports design D9)."""
    path = os.path.join(nc.PLATFORM, "Testing.yeet")
    if not os.path.exists(path):
        return set()
    if nc.PLATFORM not in sys.path:
        sys.path.insert(0, nc.PLATFORM)
    from transpiler.registry import _declared_classes
    with contextlib.redirect_stderr(io.StringIO()):          # the lexer announces itself
        return set(_declared_classes(path))


def check_unique(rep, mods, context, testing):
    """R0.unique: each name a manifest exports belongs to one module among
    those a build can load (D13): the stdlib's, platform/extern's, Yeet.Testing's
    and the ones checked. A build stops on a second one (the registry's "is
    exported by both"), so the tools report it here as a finding."""
    owners = {}
    for m in context:
        for n in m.exports:
            if isinstance(n, str):
                owners.setdefault(n, set()).add(m.name)
    for n in testing:
        owners.setdefault(n, set()).add("Yeet.Testing")
    for mod in mods:
        for n in mod.exports:
            if not isinstance(n, str):
                continue
            others = sorted(owners.get(n, set()) - {mod.name})
            if others:
                rep.add("R0.unique", mod.name, f"{n} is exported by {' and '.join(others)} too: a build loads "
                                               f"only one module exporting a name")


# ── R1 ────────────────────────────────────────────────────────────────────────

def check_r1(rep, mod, all_paths):
    path = mod.path
    if mod.key != path:
        rep.add("R1.module", mod.name, f"`module` is {mod.key!r}, want {path!r}")
    if not isinstance(path, str) or not path:
        rep.add("R1.path", mod.name, "no `path`")
        return
    bad = [s for s in path.split(".") if not nc.SEGMENT.fullmatch(s)]
    if bad:
        rep.add("R1.path", mod.name, f"segment{'s' if len(bad) > 1 else ''} {', '.join(repr(s) for s in bad)} "
                                     "not a capitalised identifier ([A-Z][A-Za-z0-9]*)")
    if len(path.split(".")) < 2:
        rep.add("R1.path", mod.name, "a path has at least two segments (Author.Package)")
    clash = sorted(p for p in all_paths if p != path and p.lower() == path.lower())
    if clash:
        rep.add("R1.path", mod.name, f"differs from {', '.join(clash)} only in case (their file names would be the same)")
    if mod.origin == "wad":
        root = nc.wad_root(mod.dir)
        ns = None
        if root:
            import json
            try:
                with open(os.path.join(root, "yeet.json")) as f:
                    ns = json.load(f).get("namespace")
            except (OSError, ValueError):
                ns = None
        if path.split(".")[0] == "Yeet":
            rep.add("R1.path", mod.name, "the Yeet author is reserved for first-party code")
        if ns and not path.startswith(ns + "."):
            rep.add("R1.path", mod.name, f"not under the wad's namespace {ns}")
    elif mod.origin == "modules":
        # A platform module (platform/modules/<Path>/, design v0.1 §3.2): first-party
        # only, one module per project, and its path *is* the project's namespace
        # (R1 reads "under the namespace" as "the namespace itself" there).
        root = nc.wad_root(mod.dir)
        ns = None
        if root:
            import json
            try:
                with open(os.path.join(root, "yeet.json")) as f:
                    ns = json.load(f).get("namespace")
            except (OSError, ValueError):
                ns = None
        if path.split(".")[0] != "Yeet":
            rep.add("R1.path", mod.name, "platform/modules hosts first-party (Yeet.*) modules only")
        if ns and path != ns:
            rep.add("R1.path", mod.name, f"a platform module's path is its project's namespace ({ns})")
        if root and os.path.basename(root) != path:
            rep.add("R1.path", mod.name, f"a platform module's directory is named after its path (got {os.path.basename(root)})")
    for role, f, want in mod.r1_file_issues():
        rep.add("R1.files", mod.name, f"{role} {f}, want {want}")


# ── R4: qualified names ───────────────────────────────────────────────────────

_NOT_A_TYPE = {"return", "else", "throw", "new", "delete", "case", "goto", "sizeof", "typename", "operator",
               "co_return", "co_yield", "co_await", "and", "or", "not"}


def core_functions(core, primary_headers):
    """Names of the functions Core's files declare or define (candidates for
    the core helper allow-list): a lowercase name followed by '(' after a type,
    not after a keyword such as `return`."""
    if core is None:
        return set()
    text = core.own_source_text(primary_headers)
    return {name for before, name in re.findall(r"(\w+)[\s\*&>]+([a-z_]\w*)\s*\(", text)
            if before not in _NOT_A_TYPE}


def check_names(rep, rule, mod, where, text, index, core_funcs):
    seen = set()
    for name, kind in nc.cpp_names(nc.literal_text(text)):
        cat, note = nc.classify_name(name, kind, mod, index)
        if cat in nc.ALLOWED:
            continue
        if cat == "unprefixed" and kind == "call" and not mod.is_core and name in core_funcs:
            cat = "core-helper"
        if (cat, name) in seen:
            continue
        seen.add((cat, name))
        owner = f" ({note})" if note else ""
        rep.add(f"{rule}/{cat}", mod.name, f"{where}: {name}{owner}")


def check_r4_names(rep, mod, index, core_funcs):
    for tname, t in sorted(mod.types.items()):
        if isinstance(t, dict) and isinstance(t.get("cpp"), str):
            check_names(rep, "R4.types", mod, tname, t["cpp"], index, core_funcs)
    for b, s in mod.selectors():
        call = s.get("call")
        if isinstance(call, str):
            # A template that doesn't place {recv} and isn't static/free is a
            # member call: codegen writes `recv.call` or `recv->call`.
            if "{recv}" not in call and b.get("receiver_form") not in ("static", "free"):
                call = "{recv}." + call
            check_names(rep, "R4.templates", mod, f"{b.get('receiver_type')} {s.get('selector')}", call,
                        index, core_funcs)
    for rt, props in sorted(mod.properties.items()):
        for p, e in sorted(props.items()):
            tmpl = e.get("call") if isinstance(e, dict) else e
            if isinstance(tmpl, str):
                check_names(rep, "R4.templates", mod, f"{rt}.{p}", tmpl, index, core_funcs)


# ── R4: files ─────────────────────────────────────────────────────────────────

def check_files(rep, directory, mods):
    label = nc.directory_label(directory)
    named = {}
    for mod in mods:
        for role, f in mod.named_files():
            named.setdefault(f, []).append(mod)
            if not os.path.exists(mod.file_path(f)):
                rep.add("R4.files", mod.name, f"{role} {f} doesn't exist")
    for f, owners in sorted(named.items()):
        if len(owners) > 1:
            rep.add("R4.files", owners[0].name, f"{f} is named by {len(owners)} manifests "
                                                f"({', '.join(m.name for m in owners)})")
    on_disk = sorted(os.path.basename(p) for p in glob.glob(os.path.join(directory, "*"))
                     if os.path.isfile(p) and p.endswith(nc.SOURCE_EXTS))
    for f in on_disk:
        if f not in named:
            rep.add("R4.files", f"{label}/", f"{f} is named by no manifest")


# ── R4: interfaces ────────────────────────────────────────────────────────────

def _parse_yeet(path):
    sys.path.insert(0, nc.PLATFORM)
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser
    with open(path) as f:
        src = f.read()
    with contextlib.redirect_stderr(io.StringIO()):
        return Parser(Lexer(src).tokenize()).parse()


def _selector(method):
    parts = list(method.selector_parts or [])
    if not method.params:
        return parts[0] if parts else ""
    return "".join(p + ":" for p in parts)


def check_interfaces(rep, directory, mods):
    files = sorted(glob.glob(os.path.join(directory, "interfaces", "*.yeet")))
    exported = {}
    for mod in mods:
        for n in mod.exports:
            exported[n] = mod
    for path in files:
        rel = os.path.relpath(path, directory)
        try:
            prog = _parse_yeet(path)
        except Exception as e:                           # a parse error is a finding, not a crash
            rep.add("R4.interfaces", f"{nc.directory_label(directory)}/", f"{rel} doesn't parse: {e}")
            continue
        for d in prog.declarations:
            kind = type(d).__name__
            if kind not in ("ProtocolDecl", "ClassDecl", "EnumDecl"):
                continue
            mod = exported.get(d.name)
            if mod is None:
                rep.add("R4.interfaces", f"{nc.directory_label(directory)}/",
                        f"{rel} declares {d.name}, which no manifest here exports")
                continue
            methods = getattr(d, "methods", None) or [m for m in getattr(d, "members", [])
                                                      if type(m).__name__ == "MethodDecl"]
            declared = {(bool(m.is_class_method), _selector(m)) for m in methods}
            routed = set()
            for b, s in mod.selectors():
                if b.get("receiver_type") == d.name:
                    routed.add((b.get("receiver_form") == "static", s.get("selector")))
            for is_cls, sel in sorted(declared - routed):
                rep.add("R4.interfaces", mod.name, f"{rel}: {'+' if is_cls else '-'}{sel} on {d.name} isn't routed")
            for is_cls, sel in sorted(routed - declared):
                rep.add("R4.interfaces", mod.name, f"{rel}: {d.name} routes {'+' if is_cls else '-'}{sel}, "
                                                   "which the interface doesn't declare")
    return len(files)


# ── R4: the generated interface ───────────────────────────────────────────────

def check_yeeti(rep, directory, mods):
    """R4.yeeti: an extern directory with native modules carries its generated
    interface, current (imports step 3-13). Since P6 every platform module —
    Core and Foundation included — carries its own interfaces/<Namespace>.yeeti,
    written by `yeet wad interface`; there is no stdlib.yeeti any more. Returns 1
    if checked."""
    if not mods:
        return 0
    if nc.PLATFORM not in sys.path:
        sys.path.insert(0, nc.PLATFORM)
    from transpiler import wad_interface
    st = wad_interface.status(directory)
    if st != "current":
        label = nc.directory_label(directory)
        name = "interfaces/" + wad_interface.file_name(directory)
        how = ("`python3 transpiler/wad_interface.py extern`" if label == "extern"
               else f"`yeet wad interface platform/modules/{label.split(' ', 1)[1]}`" if label.startswith("platform ")
               else "`yeet wad interface`")
        what = "is missing" if st == "missing" else "doesn't match the manifests"
        rep.add("R4.yeeti", f"{label}/", f"{name} {what}: write it with {how}")
    return 1


# ── R5 ────────────────────────────────────────────────────────────────────────

def _project_file(mod):
    """The yeet.json dict of the wad or platform module `mod` belongs to, or {}."""
    root = nc.wad_root(mod.dir)
    if not root:
        return {}
    import json
    try:
        with open(os.path.join(root, "yeet.json")) as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def check_r6(rep, mod, by_lib):
    """R6: every build.dependencies entry resolves (R6.dependencies), and a
    hosted module's dependencies stay inside the compulsory set and its own
    package (R6.platform; platform modules design v0.1 §3.3)."""
    deps = mod.build.get("dependencies") or []
    hosted = mod.origin != "wad"
    project = _project_file(mod) if mod.origin in ("wad", "modules") else {}
    listed = sorted(field_names.project_wads(project))
    own_root = nc.wad_root(mod.dir)
    for lib in deps:
        provider = by_lib.get(lib)
        if provider is None:
            if not hosted and any(lib.startswith(ns.lower().replace(".", "_") + "_") for ns in listed):
                continue  # another wad's module, declared in wad.dependencies (fetched, not loaded here)
            rep.add("R6.dependencies", mod.name, f"`{lib}`: no module provides it"
                    + ("" if hosted else " (the platform's, this wad's, or a wad in yeet.json wad.dependencies)"))
            continue
        if hosted:
            if provider.origin == "wad":
                rep.add("R6.platform", mod.name, f"depends on {provider.path}, a wad's module: a hosted module depends "
                                                 "on hosted modules only")
            elif modpaths.is_compulsory(provider.path):
                continue
            elif modpaths.is_compulsory(mod.path):
                rep.add("R6.platform", mod.name, f"depends on {provider.path}, an optional module: Core and Foundation "
                                                 "depend on Core and Foundation only (design §3.3)")
            elif modpaths.package_of(provider.path) != modpaths.package_of(mod.path):
                rep.add("R6.platform", mod.name, f"depends on {provider.path} ({modpaths.package_of(provider.path)}): an "
                                                 "optional module depends on Core, Foundation and its own package "
                                                 f"({modpaths.package_of(mod.path)}) only (design §3.3)")
        else:
            if provider.origin != "wad" or nc.wad_root(provider.dir) == own_root:
                continue  # the platform's, or this wad's own
            ns = modpaths.package_of(provider.path)
            if ns not in listed:
                rep.add("R6.dependencies", mod.name, f"`{lib}` is {provider.path}'s, of wad {ns}, which yeet.json's "
                                                     "wad.dependencies doesn't list")
    if mod.origin == "modules":
        if "wad" in project or "dependencies" in project:
            rep.add("R6.platform", mod.name, "a platform module has no wad dependencies (installed = present): "
                                             "remove the `wad` section from its yeet.json")
        req = project.get("requires")
        if req is not None and not (isinstance(req, list) and all(isinstance(r, str) for r in req)):
            rep.add("R6.platform", mod.name, '`requires` is a list of environment names ("dbus-session"; design §3.4)')


def check_r5(rep, mod):
    n = 0
    for tname, t in sorted(mod.types.items()):
        if not isinstance(t, dict) or t.get("form") != "handle":
            continue
        n += 1
        rel = t.get("release")
        if not rel:
            rep.add("R5.release", mod.name, f"{tname}: a handle type with no `release`")
        elif rel not in mod.abi:
            rep.add("R5.release", mod.name, f"{tname}: release {rel} isn't in the module's `abi`")
        elif not rel.startswith(mod.c_prefix):
            rep.add("R5.release", mod.name, f"{tname}: release {rel} lacks the C prefix {mod.c_prefix}")
    return n


# ── R8: joins ────────────────────────────────────────────
_JOIN_RE = re.compile(r"\b(\w+(?:->|\.)(?:\w+(?:->|\.))*)join\(\)")

# ── R2.spi: provider interfaces (contract §R2.spi) ────────────────────────────

def _strip_c_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)   # block comments
    text = re.sub(r"//[^\n]*", "", text)                  # line comments
    return text

# A provider-interface struct: `struct <name>_vN { ... }` or `typedef struct <name>_vN { ... }`.
_SPI_TAGGED = re.compile(r"\bstruct\s+([A-Za-z_]\w*_v\d+)\s*\{(.*?)\}", re.S)
# `typedef struct { ... } <name>_vN;` (no tag before the brace)
_SPI_ANON = re.compile(r"\btypedef\s+struct\s*\{(.*?)\}\s*([A-Za-z_]\w*_v\d+)\s*;", re.S)


def check_r2_spi(rep, mod):
    """R2.spi (contract §R2.spi): a module may publish a provider interface — a C struct whose name
    carries the module's C prefix and ends in `_vN`, whose first two fields are `uint32_t abi_version`
    and `uint32_t struct_size`. Any struct named `…_vN` in the module's headers is held to that shape.
    Returns the number of provider interfaces seen (the minimal check of §8: the suffix, the prefix,
    and the two leading fields; the field-type rule is left to review, as the design leaves it)."""
    n = 0
    seen = set()
    for hf in mod.own_headers():
        path = mod.file_path(hf)
        if not os.path.exists(path):
            continue
        with open(path, encoding="utf-8", errors="replace") as fh:
            text = _strip_c_comments(fh.read())
        for name, body in ([(m.group(1), m.group(2)) for m in _SPI_TAGGED.finditer(text)] +
                           [(m.group(2), m.group(1)) for m in _SPI_ANON.finditer(text)]):
            if name in seen:            # the tagged typedef matches once; don't double-count
                continue
            seen.add(name)
            n += 1
            if not name.startswith(mod.c_prefix):
                rep.add("R2.spi", mod.name, f"{name}: a provider interface's name must carry the module's "
                                            f"C prefix ({mod.c_prefix})")
            fields = [" ".join(f.split()) for f in body.split(";") if f.strip()]
            f0 = fields[0] if len(fields) > 0 else ""
            f1 = fields[1] if len(fields) > 1 else ""
            if f0 != "uint32_t abi_version" or f1 != "uint32_t struct_size":
                rep.add("R2.spi", mod.name, f"{name}: a provider interface's first two fields must be "
                                            f"`uint32_t abi_version; uint32_t struct_size;` (got `{f0}; {f1}`)")
    return n


def check_r8(rep, mod, primary_headers):
    """R8.join: since every cross-lane call waits (D18), a thread
    that is about to exit may be parked on a call INTO the lane of the thread joining it — a bare
    `t.join` then deadlocks. Every join of a thread in module C++ goes through
    rt::yeet_join_lane_thread (which serves the joiner's lane until the thread has left its loop),
    or says why it need not: `// @join-ok: <reason>` on the same line. Returns the joins seen."""
    text = mod.own_source_text(primary_headers)
    n = 0
    for i, line in enumerate(text.split("\n"), 1):
        code = line.split("//", 1)[0]
        if "join()" not in code or not _JOIN_RE.search(code):
            continue
        n += 1
        if "yeet_join_lane_thread" in code or "@join-ok:" in line:
            continue
        rep.add("R8.join", mod.name, f"line {i}: `{code.strip()}` — a bare join of a thread; a lane thread may be "
                                      f"parked on a call into this thread's lane (D18). Use "
                                      f"::Yeet::Core::rt::yeet_join_lane_thread(t, left), or mark the line "
                                      f"`// @join-ok: <why>`")
    return n


# ── R7: lane kinds (Homelane) ─────────────────────────────────────────────────

_LANE_KINDS = ("handle", "service", "data", "record")


def check_r7(rep, mod):
    """R7.lane (HOMELANE-design §6, D5): no type ships unclassified. Every `types` entry of form
    `ptr` carries a `lane_kind` — the one assertion about the C++ the compiler cannot make itself
    (a `handle` NativeHandle form may carry one too; a value/ref never does). A member-level
    `lane_kind` (§6.1) is `service` on a member of a `handle` or `data` type only: a `service`
    type's members are all service already, and a `record` has nothing to override. Returns the
    number of ptr-form types seen."""
    n = 0
    kinds = {}
    for tname, t in sorted(mod.types.items()):
        if not isinstance(t, dict):
            continue
        form, lk = t.get("form"), t.get("lane_kind")
        if lk is not None:
            kinds[tname] = lk
        if form == "ptr":
            n += 1
            if lk is None:
                rep.add("R7.lane", mod.name, f"{tname}: a ptr-form type with no lane_kind — write "
                                              f"`/// @lane handle|service|data|record` above `class {tname}` "
                                              f"in the module header (HOMELANE-design §6; D5: hard error)")
            elif lk not in _LANE_KINDS:
                rep.add("R7.lane", mod.name, f"{tname}: lane_kind {lk!r} is not one of {', '.join(_LANE_KINDS)}")
        elif form in ("value", "ref") and lk is not None:
            rep.add("R7.lane", mod.name, f"{tname}: a {form}-form type carries lane_kind {lk!r}; a value is copied "
                                          f"across lanes and has no lane kind")
    for b, s in mod.selectors():
        mlk = s.get("lane_kind")
        if mlk is None:
            continue
        rt = b.get("receiver_type")
        if b.get("receiver_form") == "static":
            rep.add("R7.lane", mod.name, f"{rt} +{s.get('selector')}: a static selector carries a member lane_kind")
            continue
        if mlk != "service":
            rep.add("R7.lane", mod.name, f"{rt} -{s.get('selector')}: member lane_kind {mlk!r}; the only member "
                                          f"override is `service` (§6.1)")
        elif kinds.get(rt) not in ("handle", "data"):
            rep.add("R7.lane", mod.name, f"{rt} -{s.get('selector')}: a `service` member override on a type whose "
                                          f"kind is {kinds.get(rt)!r} — only a handle or data member can be overridden")
    for rt, props in sorted(mod.properties.items()):
        for p, e in sorted(props.items()):
            mlk = e.get("lane_kind") if isinstance(e, dict) else None
            if mlk is None:
                continue
            if mlk != "service":
                rep.add("R7.lane", mod.name, f"{rt}.{p}: property lane_kind {mlk!r}; the only member override is `service` (§6.1)")
            elif kinds.get(rt) not in ("handle", "data"):
                rep.add("R7.lane", mod.name, f"{rt}.{p}: a `service` override on a type whose kind is {kinds.get(rt)!r} — "
                                              f"only a handle or data member can be overridden")
    return n


def run(dirs, args=None):
    rep = nc.Report(TOOL, TITLE, RULES)
    mods, errors = nc.load_modules(dirs)
    for d, fname, msg in errors:
        rep.skip(f"{nc.directory_label(d)}/{fname}", f"not valid JSON ({msg})")
    # Names resolve against everything a program could see: the platform's
    # modules as well as the ones checked (a wad's templates may name Core's).
    seen = {os.path.realpath(m.manifest_path) for m in mods}
    context = mods + [m for m in nc.platform_modules() if os.path.realpath(m.manifest_path) not in seen]
    index = nc.NameIndex(context)
    core = nc.core_module(context)
    core_funcs = core_functions(core, {m.cpp.get("header") for m in context if m.cpp.get("header")})
    all_paths = [m.path for m in context if isinstance(m.path, str)]
    by_lib = {m.cpp.get("lib"): m for m in context if m.cpp.get("lib")}
    check_unique(rep, mods, context, testing_names())
    handles = 0
    ptr_types = 0
    n_interfaces = 0
    n_yeeti = 0
    n_joins = 0
    n_spi = 0
    for d, _origin in dirs:
        here = [m for m in mods if m.dir == d]
        primary = {m.cpp.get("header") for m in here if m.cpp.get("header")}
        for mod in here:
            rep.checked.append(mod.name)
            check_r0(rep, mod, primary, index)
            check_r1(rep, mod, all_paths)
            check_r4_names(rep, mod, index, core_funcs)
            handles += check_r5(rep, mod)
            ptr_types += check_r7(rep, mod)
            n_joins += check_r8(rep, mod, primary)
            n_spi += check_r2_spi(rep, mod)
            check_r6(rep, mod, by_lib)
        check_files(rep, d, here)
        n_interfaces += check_interfaces(rep, d, here)
        n_yeeti += check_yeeti(rep, d, here)
    if core in mods:
        rep.note("R0 exempts Core's built-in types (" + ", ".join(sorted(nc.BUILTIN_TYPES)) + ")")
    rep.note(f"{n_interfaces} interfaces/*.yeet file{'s' if n_interfaces != 1 else ''} checked")
    rep.note(f"{n_yeeti} generated interface{'s' if n_yeeti != 1 else ''} (.yeeti) checked")
    if not handles:
        rep.note("no `handle` types yet (R5: Serial's is the first, imports step 3-4)")
    rep.note(f"{ptr_types} ptr-form type{'s' if ptr_types != 1 else ''} checked for a lane_kind (R7, Homelane)")
    rep.note(f"{n_joins} bare thread join{"s" if n_joins != 1 else ""} seen (R8: each through rt::yeet_join_lane_thread or marked @join-ok)")
    rep.note(f"{n_spi} provider interface{'s' if n_spi != 1 else ''} checked (R2.spi)")
    return rep


if __name__ == "__main__":
    sys.exit(nc.main_for(run, __doc__.split("\n\n")[0]))
