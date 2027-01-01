"""symres.py — per-file import enforcement (Phase 1).

Sound-mode, warning-first symbol resolution for `yeet check`. For each of the
developer's own source files it collects the class/type names the file references
and warns when a name positively belongs to a stdlib module the file does not
import (directly or via a re-export). Anything it cannot positively attribute —
user/package classes, or names no manifest models — is left alone; it never
guesses. It also flags the silent-shadow footgun where a local class name
collides with a stdlib type.

Data sources (single source of truth = the bandolier manifests):
  * symbol -> module      : each manifest's `exports` list, `types` keys, and
                            `routing[].receiver_type`.
  * re-export closure     : each manifest's `build.dependencies` (lib names) mapped back
                            to modules via that manifest's `cpp.lib`.
  * lib <-> module        : `cpp.lib` <-> `module`.
A tiny SEED covers the one module that ships no manifest yet (Testing).

This module is advisory: it is wrapped in a try/except at the call site and must
never break a build. It looks at the entry file only and never lints
third-party wads under vendor/.
"""

import os
import glob
import json

try:
    # when imported as part of the package (transpiler.symres)
    from .lexer import Lexer
    from .parser import Parser
    from . import modpaths
except ImportError:
    # when imported as a top-level module: yeetc has already put platform/ on
    # sys.path and loads these as the `transpiler` package (parser.py uses
    # relative imports, so it must be reached that way — a bare `import parser`
    # would trip its own `from .lexer`).
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser
    from transpiler import modpaths


# ── Incumbents: always available, never require an import, never flagged. ──
# Verified core-resident in yeet_core.h (Math/Console/MutableString/
# Stream base/ConsoleStream + the Exception family, and — since the Text module
# was folded into Core — StringBuilder/Match/MatchResult), the primitives, and
# Payload (always emitted).
INCUMBENTS = {
    "String", "Int", "Float", "Bool", "Array", "Map", "Set",
    "Math", "Console", "MutableString", "Stream", "ConsoleStream",
    "Exception", "GuardException", "IndexOutOfBoundsException",
    "NullReferenceException", "FileNotFoundException", "ParseException",
    "FilesystemException", "HandleClosedException", "Payload",
    "StringBuilder", "Match", "MatchResult",
    "MouseEvent",   # TERM-5: the decoded SGR mouse event [cin lastMouse] returns
}

# ── Modules that ship no manifest yet -> seed their public surface here. ──
# Everything else lives in the manifests (UI/ControlBus exports were added there).
SEED = {
    "Yeet.Testing": {"YeetTest", "YeetTestRunner"},
}


def _receivers(manifest):
    r = manifest.get("routing")
    out = set()
    if isinstance(r, dict):      # single-receiver manifests (e.g. ControlBus)
        r = [r]
    for e in (r or []):
        if isinstance(e, dict) and e.get("receiver_type"):
            out.add(e["receiver_type"])
    return out


class Resolver:
    """symbol -> {module} map plus the module re-export closure."""

    def __init__(self, manifest_dir=None):
        """`manifest_dir`: one manifests/ directory, a list of them, or None for
        every directory the platform hosts (platform_dirs: the stdlib's and each
        platform module's — a module that moved to platform/modules/ is still
        owned; design v0.1 step P4)."""
        self.sym2mod = {}     # "Window" -> {"Yeet.Graphics.UI"}  (modules by path, imports step 3-5)
        self.lib2mod = {}     # "yeet_theme" -> "Yeet.Graphics.Theme"
        self.deps = {}        # "Yeet.Graphics.UI" -> ["yeet_core", "yeet_theme", ...]

        if manifest_dir is None:
            try:
                from . import platform_dirs
            except ImportError:
                import platform_dirs
            dirs = [os.path.join(d, "manifests") for d, _ in platform_dirs.platform_extern_dirs()]
        elif isinstance(manifest_dir, (list, tuple)):
            dirs = list(manifest_dir)
        else:
            dirs = [manifest_dir]
        paths = [p for d in dirs for p in sorted(glob.glob(os.path.join(d, "*.manifest.json")))]
        for path in paths:
            try:
                m = json.load(open(path))
            except (OSError, ValueError):
                continue
            mod = modpaths.manifest_key(m) or os.path.basename(path).split(".")[0]
            lib = (m.get("cpp") or {}).get("lib")
            if lib:
                self.lib2mod[lib] = mod
            self.deps[mod] = list((m.get("build") or {}).get("dependencies") or [])
            if mod == modpaths.CORE:
                continue  # core classes are incumbents; never imported
            names = set(m.get("exports") or []) \
                | set((m.get("types") or {}).keys()) \
                | _receivers(m)
            for sym in names:
                self.sym2mod.setdefault(sym, set()).add(mod)

        for mod, syms in SEED.items():
            self.deps.setdefault(mod, [])
            for sym in syms:
                self.sym2mod.setdefault(sym, set()).add(mod)

    def closure(self, module, seen=None):
        """A module plus everything it transitively re-exports (via build.dependencies)."""
        if seen is None:
            seen = set()
        if module in seen:
            return seen
        seen.add(module)
        for lib in self.deps.get(module, []):
            dep = self.lib2mod.get(lib)
            if dep and dep != modpaths.CORE:
                self.closure(dep, seen)
        return seen

    def provided_by(self, imports):
        out = set()
        for m in imports:
            out |= self.closure(m)
        return {x.lower() for x in out}

    def all_symbols(self):
        return set(self.sym2mod.keys())

    def classify(self, name, imports, declared):
        """-> ('incumbent'|'user'|'ok'|'missing'|'unknown', [modules])."""
        if name in INCUMBENTS:
            return ("incumbent", None)
        if name in declared:
            return ("user", None)
        mods = self.sym2mod.get(name)
        if not mods:
            return ("unknown", None)          # sound: not attributable -> never flag
        have = self.provided_by(imports)
        if any(m.lower() in have for m in mods):
            return ("ok", sorted(mods))
        return ("missing", sorted(mods))       # the one error case


# ── AST collection ──────────────────────────────────────────────────────────

def _is_node(x):
    return hasattr(x, "__dataclass_fields__")

def _add_name(name, line, out):
    # Any name in a type position is a type reference, however it is spelt
    # (`void` is the absence of one).
    if isinstance(name, str) and name and name != "void":
        out.setdefault(name, line)

def _add_ann(ann, out):
    """A TypeAnnotation contributes both its base name and its element type
    (so `Array#HexController` yields HexController)."""
    if ann is None or isinstance(ann, str):
        if isinstance(ann, str):
            _add_name(ann, 0, out)
        return
    _add_name(getattr(ann, "name", None), getattr(ann, "line", 0), out)
    _add_name(getattr(ann, "element_type", None), getattr(ann, "line", 0), out)


# Fields that bind a local name (variables, constants, parameters, closure and
# catch bindings, captures, repeat indexes, enum-pattern bindings, properties).
_BINDING_FIELDS = {
    "VarDecl": ("name",), "MethodParam": ("name",), "PropertyDecl": ("name",),
    "ClosureExpr": ("param_name",), "CaptureItem": ("name", "alias"),
    "CatchClause": ("binding",), "RepeatStatement": ("index_name",),
    "EnumPattern": ("binding",),
}


def collect_bound_names(nodes):
    """Every name the given declarations bind as a local value."""
    bound = set()

    def walk(node):
        if isinstance(node, (list, tuple)):
            for e in node:
                walk(e)
            return
        if not _is_node(node):
            return
        for fld in _BINDING_FIELDS.get(type(node).__name__, ()):
            v = getattr(node, fld, None)
            if isinstance(v, str) and v:
                bound.add(v)
        for fld in node.__dataclass_fields__:
            walk(getattr(node, fld, None))

    walk(nodes)
    return bound


def collect_type_refs(nodes):
    """Walk declarations and return {referenced_type_name: first_line}.

    A TypeRefExpr is a bare name that is no value in scope where it stands
    (resolve_names.py): `COLS` after `const COLS = 78;` is an IdentifierExpr
    and never comes here, whatever its spelling. Type annotations always are
    type references."""
    out = {}

    def walk(node):
        if node is None:
            return
        if isinstance(node, (list, tuple)):
            for e in node:
                walk(e)
            return
        if not _is_node(node):
            return
        cls = type(node).__name__
        line = getattr(node, "line", 0)
        if cls == "TypeRefExpr":
            _add_name(getattr(node, "name", None), line, out)
        if cls == "TypeAnnotation":
            _add_ann(node, out)
        # reference-bearing fields on any node
        _add_ann(getattr(node, "type_annotation", None), out)
        _add_ann(getattr(node, "return_type", None), out)
        for fld in ("exception_type", "superclass", "target"):
            v = getattr(node, fld, None)
            if isinstance(v, str):
                _add_name(v, line, out)
            elif _is_node(v):
                _add_ann(v, out)
        for p in (getattr(node, "protocols", None) or []):
            if isinstance(p, str):
                _add_name(p, line, out)
            elif _is_node(p):
                _add_name(getattr(p, "name", None), line, out)
        # recurse into children
        for fld in node.__dataclass_fields__:
            walk(getattr(node, fld, None))

    walk(nodes)
    return out


def collect_used_types(nodes):
    """{type name: first line} for every type a file uses: collect_type_refs
    plus enum literal / pattern type names. This is what a file must be able
    to see (imports design D5)."""
    refs = dict(collect_type_refs(nodes))

    def walk(node):
        if isinstance(node, (list, tuple)):
            for e in node:
                walk(e)
            return
        if not _is_node(node):
            return
        if type(node).__name__ in ("EnumLiteral", "EnumPattern"):
            n = getattr(node, "type_name", "")
            if n:
                refs.setdefault(n, getattr(node, "line", 0))
        for f in node.__dataclass_fields__:
            walk(getattr(node, f, None))
    walk(nodes)
    return refs


def collect_declared_names(decls):
    """Names of every class/enum/protocol declared (across the whole program)."""
    names = set()
    for d in (decls or []):
        cls = type(d).__name__
        if cls in ("ClassDecl", "EnumDecl", "ProtocolDecl") and getattr(d, "name", None):
            names.add(d.name)
    return names


# ── developer-file discovery (the entry file; NOT wads) ─────────────────────

def _project_root(entry_file):
    d = os.path.dirname(os.path.abspath(entry_file))
    cur = d
    while True:
        if os.path.exists(os.path.join(cur, "yeet.json")):
            return cur
        parent = os.path.dirname(cur)
        if parent == cur:
            return d
        cur = parent


def _parse(path):
    with open(path) as f:
        return Parser(Lexer(f.read()).tokenize()).parse()


def discover_dev_files(entry_file):
    """Return [(abspath, program)] for the entry file. Since imports v0.14
    there is no `include`: a program's other files are the package's src/
    tree, which the compiler's resolver (not this advisory pass) walks."""
    path = os.path.normpath(os.path.abspath(entry_file))
    if not os.path.exists(path):
        return []
    try:
        return [(path, _parse(path))]
    except Exception:
        return []  # a file that won't parse is the compiler's problem, not ours


# ── package (wad) resolution: class name -> owning package namespace ─────────

def _wad_slots(root):
    """wad root namespace -> slot dir, from the yeet.json of every slot under
    vendor/{remote,local}/ (flat dotted slots, imports v0.14 M10; the root
    comes from the wad's yeet.json, never from the slot's name)."""
    out = {}
    for kind in ("local", "remote"):
        base = os.path.join(root, "vendor", kind)
        if not os.path.isdir(base):
            continue
        for d in sorted(glob.glob(os.path.join(base, "*"))) + sorted(glob.glob(os.path.join(base, "*", "*"))):
            p = os.path.join(d, "yeet.json")
            if not os.path.isdir(d) or not os.path.exists(p):
                continue
            try:
                ns = (json.load(open(p)) or {}).get("namespace")
            except (OSError, ValueError):
                continue
            if isinstance(ns, str) and ns:
                out[ns] = d
    return out


def _resolve_wad_src(root, ns, slots=None):
    """Mirror the compiler's wad resolution: the slot whose declared root is
    `ns` or its nearest prefix. Returns the wad's src dir or None."""
    slots = _wad_slots(root) if slots is None else slots
    parts = ns.split(".")
    for cut in range(len(parts), 0, -1):
        cand = slots.get(".".join(parts[:cut]))
        if cand and os.path.isdir(os.path.join(cand, "src")):
            return os.path.join(cand, "src")
    return None


def build_package_map(root, dev_files):
    """class/enum/protocol name -> {package namespace} for every wad imported
    anywhere in the project. Reads each wad's src/ only — tests/ and other dirs
    are not part of a wad's public surface, matching what the compiler injects."""
    namespaces = set()
    for _, prog in dev_files:
        for imp in (getattr(prog, "imports", []) or []):
            if "." in imp.module:
                namespaces.add(imp.module)
    cls2pkg = {}
    slots = _wad_slots(root)
    for ns in namespaces:
        base = _resolve_wad_src(root, ns, slots)
        if not base:
            continue
        for wf in glob.glob(os.path.join(base, "**", "*.yeet"), recursive=True):
            try:
                prog = _parse(wf)
            except Exception:
                continue
            for name in collect_declared_names(prog.declarations):
                cls2pkg.setdefault(name, set()).add(ns)
    return cls2pkg


# ── the pass ────────────────────────────────────────────────────────────────

def enforce(entry_file, merged_declarations, manifest_dir):
    """Return a list of (kind, body) findings — kind is 'import' (a missing
    stdlib/package import, promotable to an error under strict mode) or
    'collision' (a local class shadowing a stdlib type; always advisory). Body
    carries no severity marker so callers format it as a warning or an error.
    Never raises for ordinary input; callers still wrap it defensively.

    Sound: only positively-attributable *type references* are flagged. Extension
    methods reached via dot-access are deliberately not attributed here — that
    needs resolved receiver types (Phase 2) to stay false-positive-free.
    """
    resolver = Resolver(manifest_dir)
    declared = collect_declared_names(merged_declarations)
    root = _project_root(entry_file)
    dev = discover_dev_files(entry_file)
    pkg_map = build_package_map(root, dev)
    findings = []

    for path, prog in dev:
        imports = {imp.module for imp in (getattr(prog, "imports", []) or [])}
        rel = os.path.relpath(path, root)
        for name, line in sorted(collect_type_refs(prog.declarations).items()):
            kind, mods = resolver.classify(name, imports, declared)
            if kind == "missing":
                if len(mods) == 1:
                    findings.append(("import",
                        f"{rel}:{line}: '{name}' comes from module {mods[0]} "
                        f"but this file does not import it "
                        f"\u2014 add `import {mods[0]}: {name};`"))
                else:
                    findings.append(("import",
                        f"{rel}:{line}: '{name}' comes from modules "
                        f"{', '.join(mods)} but this file does not import it "
                        f"\u2014 import it from one of {', '.join(mods)}"))
            elif kind == "user" and name in pkg_map:
                provs = pkg_map[name]
                if not (provs & imports):
                    ps = sorted(provs)
                    if len(ps) == 1:
                        findings.append(("import",
                            f"{rel}:{line}: '{name}' comes from package {ps[0]} "
                            f"but this file does not import it "
                            f"\u2014 add `import {ps[0]}: {name};`"))
                    else:
                        findings.append(("import",
                            f"{rel}:{line}: '{name}' comes from packages "
                            f"{', '.join(ps)} but this file does not import it "
                            f"\u2014 import one of {', '.join(ps)}"))

    for name in sorted(resolver.all_symbols() & declared):
        mod = sorted(resolver.sym2mod[name])[0]
        findings.append(("collision",
            f"collision: local class '{name}' shadows the {mod} stdlib type "
            f"of the same name \u2014 rename one to avoid ambiguity"))

    return findings
