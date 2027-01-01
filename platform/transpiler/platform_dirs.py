"""Where the platform's native modules live (platform modules design v0.1, §3.1, §4.1),
and which of them this platform build is made from (module selection design v0.1).

A platform module is a wad of native modules only, hosted by the platform at
platform/modules/<Path>/ — its yeet.json, its extern/ (manifests, native code,
generated interface) and its tests/. Present: a directory under
platform/modules/ whose extern/manifests/ holds a manifest. Everything that
scans the platform's native modules — the registry, codegen, the SDK build, the
contract tools, the fingerprint, the receiver pass — asks this module for the
list instead of knowing the locations itself.

Selected (module selection design §1, §3): every present module minus the ones
platform/modules.local.json excludes. The file is optional; with no file every
present module is selected. Two lists, clearly named (§3.3):

  present_roots()   every module directory on disk: for what describes the
                    tree's source (the version fingerprint, the committed app kit
                    and interfaces, source-level checks)
  module_roots()    present minus excluded: for everything that builds, links or
                    tests (the registry, codegen, the SDK, the gate)

The selection is validated wherever it is read (§3.4): Core and Foundation
cannot be excluded, a module cannot be excluded while a selected module's
build.dependencies or tests import it, an unknown name fails, and a file that
cannot be parsed is an error, never read as "no file". A bad selection raises
SelectionError, whose message lists every problem.

Origins name the directory a module comes from: "modules" (a platform module's
extern/ under platform/modules/). A project's or a vendored wad's extern/ is
"wad" and never comes from here; the registry's "platform" is Yeet.Testing's
(Yeet source).
"""
import difflib
import glob
import json
import os
import re

try:
    from . import modpaths
except ImportError:
    import modpaths

HERE = os.path.dirname(os.path.abspath(__file__))
PLATFORM = os.path.dirname(HERE)
MODULES = os.path.join(PLATFORM, "modules")
SELECTION_FILE_NAME = "modules.local.json"


class SelectionError(Exception):
    """The module selection cannot be used: the file is unreadable or malformed,
    or it excludes a module it may not. The message is meant for the user."""


def _has_manifests(d):
    return bool(glob.glob(os.path.join(d, "manifests", "*.manifest.json")))


def _base(platform_dir):
    return platform_dir or PLATFORM


def selection_file(platform_dir=None):
    """Where the module selection of the platform tree at `platform_dir` lives."""
    return os.path.join(_base(platform_dir), SELECTION_FILE_NAME)


def module_path(root):
    """A platform module's import path: the name of its directory
    (platform/modules/<Path>/)."""
    return os.path.basename(os.path.normpath(root))


def present_roots(platform_dir=None):
    """Every platform module directory on disk, platform/modules/<Path>/ — each a
    wad of native modules only (a yeet.json beside its extern/), sorted by path.
    Ignores the selection: for what describes the tree's source."""
    base = os.path.join(_base(platform_dir), "modules")
    return sorted(d for d in glob.glob(os.path.join(base, "*"))
                  if os.path.isdir(d) and _has_manifests(os.path.join(d, "extern")))


# ── The selection file ────────────────────────────────────────────────────────

def read_exclusions(path):
    """The module paths the selection file at `path` excludes, or None when there
    is no file. A file that exists but cannot be used raises SelectionError: it
    is never treated as "no file", so a damaged file cannot bring back modules
    the developer excluded."""
    if not os.path.exists(path):
        return None
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        raise SelectionError(f"{path}: cannot be read as JSON ({e}). Fix it, or delete it "
                             f"to select every module.")
    if not isinstance(data, dict):
        raise SelectionError(f'{path}: must be a JSON object, {{"exclude": [...]}}')
    unknown_keys = sorted(set(data) - {"exclude"})
    if unknown_keys:
        raise SelectionError(f"{path}: unknown key(s) {', '.join(unknown_keys)}; "
                             f'the file holds only "exclude"')
    excl = data.get("exclude", [])
    if not isinstance(excl, list) or not all(isinstance(x, str) for x in excl):
        raise SelectionError(f'{path}: "exclude" must be a list of module paths (strings)')
    return sorted(set(excl))


def write_exclusions(path, excluded):
    """Write the selection file: {"exclude": [...]}, sorted, one module per line."""
    excluded = sorted(set(excluded))
    body = '{\n  "exclude": [' + (
        "\n" + ",\n".join(f"    {json.dumps(p)}" for p in excluded) + "\n  ]" if excluded else "]"
    ) + "\n}\n"
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(body)
    os.replace(tmp, path)


# ── What depends on what ──────────────────────────────────────────────────────

_IMPORT = re.compile(r"^\s*import\s+([A-Z][A-Za-z0-9]*(?:\.[A-Z][A-Za-z0-9]*)*)", re.M)


def module_graph(platform_dir=None):
    """{module path: {"build": {paths}, "tests": {paths}}} for every present
    module: the modules its manifests' build.dependencies name, and the modules
    its tests/ import. Both make it depend on them for the selection's rules."""
    roots = present_roots(platform_dir)
    paths = [module_path(r) for r in roots]
    lib2path, build_deps = {}, {}
    for root in roots:
        p = module_path(root)
        build_deps[p] = set()
        for mp in glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json")):
            try:
                with open(mp, encoding="utf-8") as f:
                    man = json.load(f)
            except (OSError, ValueError):
                continue
            lib = (man.get("cpp") or {}).get("lib")
            if lib:
                lib2path[lib] = p
            build_deps[p] |= set((man.get("build") or {}).get("dependencies") or [])
    by_len = sorted(paths, key=len, reverse=True)

    def owner(name):
        for q in by_len:
            if name == q or name.startswith(q + "."):
                return q
        return None

    graph = {}
    for root in roots:
        p = module_path(root)
        build = {lib2path[d] for d in build_deps[p] if d in lib2path} - {p}
        tests = set()
        for tf in glob.glob(os.path.join(root, "tests", "**", "*.yeet"), recursive=True):
            try:
                with open(tf, encoding="utf-8") as f:
                    src = f.read()
            except OSError:
                continue
            for name in _IMPORT.findall(src):
                q = owner(name)
                if q and q != p:
                    tests.add(q)
        graph[p] = {"build": build, "tests": tests}
    return graph


def selection_problems(excluded, platform_dir=None, graph=None):
    """Why excluding `excluded` is not allowed (§3.4), as messages; [] when it is."""
    present = [module_path(r) for r in present_roots(platform_dir)]
    problems, refused = [], set()
    for name in sorted(set(excluded)):
        if name not in present:
            refused.add(name)
            near = difflib.get_close_matches(name, present, n=1)
            problems.append(f"{name}: no such module in platform/modules/"
                            + (f" (did you mean {near[0]}?)" if near else ""))
        elif modpaths.is_compulsory(name):
            refused.add(name)
            problems.append(f"{name}: Core and Foundation modules cannot be excluded")
    graph = graph if graph is not None else module_graph(platform_dir)
    out = set(excluded)
    # A name already refused (unknown, compulsory) needs no "still needed by" lines too.
    asked = out - refused
    for p in present:
        if p in out:
            continue
        for kind, what in (("build", "depends on"), ("tests", "has tests that import")):
            for dep in sorted(graph.get(p, {}).get(kind, set()) & asked):
                problems.append(f"{dep}: cannot be excluded while {p} is selected "
                                f"({p} {what} it); exclude {p} too")
    return problems


# ── The selection, cached on the file ─────────────────────────────────────────

_CACHE = {}


def selection(platform_dir=None):
    """{"present": [roots], "selected": [roots], "excluded": [paths], "source":
    the selection file or None}. Validated; raises SelectionError."""
    path = selection_file(platform_dir)
    try:
        st = os.stat(path)
        stamp = (st.st_mtime_ns, st.st_size)
    except OSError:
        stamp = None
    roots = present_roots(platform_dir)
    key = (os.path.realpath(path), stamp, tuple(roots))
    hit = _CACHE.get(key)
    if hit is not None:
        if isinstance(hit, SelectionError):
            raise hit
        return hit
    try:
        excluded = read_exclusions(path)
        if excluded:
            problems = selection_problems(excluded, platform_dir)
            if problems:
                raise SelectionError(f"{path}: the module selection is not valid "
                                     f"(module selection design §3.4):\n"
                                     + "\n".join(f"  ✗ {m}" for m in problems))
    except SelectionError as e:
        _CACHE[key] = e
        raise
    excl = set(excluded or [])
    result = {
        "present": roots,
        "selected": [r for r in roots if module_path(r) not in excl],
        "excluded": sorted(excl),
        "source": path if excluded is not None else None,
    }
    _CACHE[key] = result
    return result


def excluded_imports(source, platform_dir=None):
    """The excluded modules a program's source imports, sorted: what makes it
    impossible in this platform build. [] when nothing is excluded, so with no
    selection file no program is ever left out (module selection design §3.8)."""
    excl = set(selection(platform_dir)["excluded"])
    if not excl:
        return []
    by_len = sorted(excl, key=len, reverse=True)
    found = set()
    for name in _IMPORT.findall(source or ""):
        for q in by_len:
            if name == q or name.startswith(q + "."):
                found.add(q)
                break
    return sorted(found)


_EXPORTS_CACHE = {}


def excluded_exports(platform_dir=None):
    """{exported name: module path} for every excluded module (its manifests'
    `exports`): what a block of documentation or a test can use without writing
    the import, which the compiler would otherwise have suggested."""
    sel = selection(platform_dir)
    key = (tuple(sel["present"]), tuple(sel["excluded"]))
    if key in _EXPORTS_CACHE:
        return _EXPORTS_CACHE[key]
    out = _EXPORTS_CACHE[key] = {}
    for root in sel["present"]:
        p = module_path(root)
        if p not in sel["excluded"]:
            continue
        for mp in glob.glob(os.path.join(root, "extern", "manifests", "*.manifest.json")):
            try:
                with open(mp, encoding="utf-8") as f:
                    for name in json.load(f).get("exports") or []:
                        if isinstance(name, str):
                            out.setdefault(name, p)
            except (OSError, ValueError):
                continue
    return out


_DECLARES = re.compile(r"\b(?:class|protocol|enum|struct|extend)\s+([A-Z][A-Za-z0-9_]*)")


def uses_excluded(source, platform_dir=None):
    """The excluded modules a test program needs, sorted: ones it imports (the
    full path, or the short pre-v0.14 form such as `import UI;`), and ones whose
    exported names it uses without declaring them itself (a snippet the compiler
    would have asked to import). [] with no selection file, so nothing is ever
    left out of a full build (module selection design §3.8)."""
    excl = set(selection(platform_dir)["excluded"])
    if not excl:
        return []
    found = set(excluded_imports(source, platform_dir))
    short = {q.rsplit(".", 1)[-1]: q for q in excl}
    for name in _IMPORT.findall(source or ""):
        if name in short:
            found.add(short[name])
    exports = excluded_exports(platform_dir)
    if exports:
        declared = set(_DECLARES.findall(source or ""))
        for word in set(re.findall(r"\b[A-Z][A-Za-z0-9_]*\b", source or "")) - declared:
            if word in exports:
                found.add(exports[word])
    return sorted(found)


def excluded_note(modules):
    """The one line a runner prints for a program it leaves out."""
    return f"imports {', '.join(modules)}, excluded from this platform build (platform/modules.local.json)"


def module_roots(platform_dir=None):
    """The selected platform module directories (present minus excluded), sorted
    by path: what builds, links and tests. Raises SelectionError for a selection
    that cannot be used."""
    return selection(platform_dir)["selected"]


def module_root(path, platform_dir=None):
    """The directory of the present platform module whose path is `path`, or None.
    Present, not selected: it addresses a module by name."""
    d = os.path.join(_base(platform_dir), "modules", path)
    return d if _has_manifests(os.path.join(d, "extern")) else None


def platform_extern_dirs(platform_dir=None):
    """[(extern directory, origin)] for every selected native module: each
    selected platform module's extern/ (origin "modules"). This is the one list;
    the registry, codegen, the SDK build, the contract tools all take it from
    here."""
    return [(os.path.join(root, "extern"), "modules") for root in module_roots(platform_dir)]


def present_extern_dirs(platform_dir=None):
    """[(extern directory, origin)] for every PRESENT module, excluded ones too:
    for tools and tests of the tree's source (migration, documentation, the
    registry's own invariants), never for anything that builds (§3.10)."""
    return [(os.path.join(root, "extern"), "modules") for root in present_roots(platform_dir)]


def is_platform_extern(path):
    """Is `path` one of the platform's extern directories? A project whose extern/
    is one is a platform module: its native code is hosted, so a build run inside
    it must not add that extern/ a second time as the project's own (design
    §4.2). Present, not selected: an excluded module's extern/ is still the
    platform's, never a project's own."""
    real = os.path.realpath(path)
    return any(os.path.realpath(os.path.join(r, "extern")) == real for r in present_roots())


def include_flags(platform_dir=None):
    """-I for every selected platform extern directory: what a header of one
    module needs to include another's by its R1 name when they live in different
    directories."""
    return ["-I" + d for d, _ in platform_extern_dirs(platform_dir)]


def fingerprint_dirs(platform_dir=None):
    """The directories whose content is the platform's (for the version
    fingerprint): each present module's whole directory. Present, not selected:
    excluding a module must not change the fingerprint, or every toggle would
    bump platform/version.txt (module selection design §3.3)."""
    return present_roots(platform_dir)
