"""resolver.py — the build model (imports design v0.14, M1–M4, M10, M13–M17).

One pass finds every file of a build, parses each exactly once, and assigns it
to a **namespace**. Three units (v0.14 §3):

  file       the unit of visibility (M1): a file sees the prelude, what it
             declares itself, and what it imports — nothing else, not even a
             sibling in its own folder. bindings.py builds that table.
  namespace  the unit of naming (M2): every folder under a package's src/ (and
             tests/, under `yeet test`) is one; a file's namespace is the
             package's root plus the folder path, as dotted segments. The file
             name is not part of it. Modelled as one ModuleUnit per namespace.
  package    the unit of distribution (M3): one yeet.json, one src/, one
             tests/. Its root namespace is declared there (M4); where it sits
             on disk is never consulted. Modelled as a PackageUnit.

Kinds of package:

  app     (has yeet.json)  the entry file(s) and every .yeet under src/
                           (recursive); under `yeet test` every .yeet under
                           tests/ too (M15). Native modules in its own extern/
                           join the build (step 3-10)
  script  (no yeet.json)   one file; its root is the capitalised stem of its
                           name, or `Main` (M14). A multi-file program is a
                           package — there is no `include` any more (M5)
  wad     (vendored)       a package another one depends on: every .yeet under
                           its src/, its root from its own yeet.json. Found by
                           scanning the app's vendor/{remote,local}/ slots,
                           which are flat and tool-placed (M10): a slot's name
                           is not authoritative, its yeet.json is. Loaded once
                           however many files import it; its own imports are
                           resolved against the same vendor/ (dependencies are
                           flat; a wad's own vendor/ is ignored). Native
                           modules in its extern/ join the build (L13)

The build flattens to one Program for the existing codegen: wads' declarations
first, then the app's, then a whole-program dependency sort. Every type carries
its namespace from here on (`::Shop::Backend::Primary::Client`; M9; qualify.py).
Import cycles between files and namespaces of a package are fine (M13): an
import is a visibility statement, not a load order.
"""

import glob
import json
import os

try:
    from .ast_nodes import Program
    from . import modpaths, platform_dirs, qualify
except ImportError:
    from ast_nodes import Program
    import modpaths
    import platform_dirs
    import qualify


class ResolveError(Exception):
    """A located build error: file, line, col, message, optional hint."""

    def __init__(self, path, line, col, message, hint=None):
        super().__init__(message)
        self.path, self.line, self.col, self.message, self.hint = path, line, col, message, hint


class FileUnit:
    def __init__(self, path, program, module):
        self.path = path              # absolute path as discovered (used in messages)
        self.real = os.path.realpath(path)
        self.program = program
        self.module = module          # the ModuleUnit (namespace) the file belongs to

    @property
    def namespace(self):
        return self.module.name

    @property
    def package(self):
        return self.module.package

    def __repr__(self):
        return f"FileUnit({self.path})"


class ModuleUnit:
    """One namespace of the build (M2): its files, and the package it is part of."""

    def __init__(self, kind, name, package=None):
        self.kind = kind              # "app" | "script" | "wad" (the package's kind)
        self.name = name              # the namespace: "Shop.Backend.Primary"
        self.package = package        # PackageUnit
        self.files = []               # FileUnits, in discovery order

    def __repr__(self):
        return f"ModuleUnit({self.kind} {self.name}, {len(self.files)} files)"


class PackageUnit:
    """One package of the build (M3): a project (app), a script, or a wad."""

    def __init__(self, kind, root, directory, project=None, slot=None):
        self.kind = kind              # "app" | "script" | "wad"
        self.root = root              # declared root namespace (M4); a script's default root
        self.dir = directory          # project root (yeet.json's folder; a script's folder)
        self.project = project or {}  # the yeet.json dict
        self.slot = slot              # a wad's vendor slot (vendor/remote/Alice.Charts), else None
        self.src = None               # src/ when present
        self.tests = None             # tests/ when loaded (`yeet test`)
        self.namespaces = {}          # namespace -> ModuleUnit
        self.extern = None            # extern/ when it holds native modules

    def __repr__(self):
        return f"PackageUnit({self.kind} {self.root})"


class Build:
    def __init__(self):
        self.modules = []             # ModuleUnits: wads' first (dependencies before dependents), the app's last
        self.packages = []            # PackageUnits, same order
        self.index = {}               # namespace -> ModuleUnit, every namespace of the build
        self.files = {}               # realpath -> FileUnit
        self.wad_extern_dirs = []     # extern/ folders holding native modules: the project's
                                      # own (step 3-10) and each wad's (L13)
        self.warnings = []            # (path, line, message, hint), filled by bindings

    @property
    def app(self):
        """The package being built (the app or the script): the last one."""
        return self.packages[-1] if self.packages else None

    def owner_of(self, name):
        """The namespaces of the build that declare a type named `name`."""
        out = []
        for ns, mod in self.index.items():
            for fu in mod.files:
                if any(type(d).__name__ in _DECL_KINDS and getattr(d, "name", None) == name
                       for d in fu.program.declarations):
                    out.append(ns)
                    break
        return out

    def merged_program(self, topo_sort):
        """One Program for codegen: declarations in module order, then sorted by
        dependency; imports from every file (including wads), one per path.
        Every type the build declares carries its namespace from here on
        (`::Shop::Client`; M9; qualify.py)."""
        qualify.qualify_build(self)
        decls, imports, seen_mods = [], [], set()
        for mod in self.modules:
            for fu in mod.files:
                for d in fu.program.declarations:
                    if not getattr(d, "_source_file", None):
                        d._source_file = fu.path
                    decls.append(d)
                for imp in fu.program.imports:
                    key = imp.module
                    if key not in seen_mods:
                        seen_mods.add(key)
                        imports.append(imp)
        # a class, enum or protocol name must be declared once across
        # the build. topo_sort() keys declarations by name, so a repeated name (a second
        # `class A`, or an enum named like a class) was silently dropped here — the
        # survivor's members then did not match a send, surfacing as a misleading
        # "'A' has no method 'g'" at the CALL site. Reject the duplicate at its own
        # declaration instead. Names are namespace-qualified by now, so two types in
        # different packages never collide.
        _seen = {}   # qualified name -> decl
        for d in decls:
            if type(d).__name__ not in _DECL_KINDS:
                continue
            _n = getattr(d, "name", None)
            if not _n:
                continue
            _prev = _seen.get(_n)
            if _prev is not None and _prev is not d:
                _simple = _n.split("::")[-1]
                _pl = getattr(_prev, "line", 0) or 0
                _psf = getattr(_prev, "_source_file", None)
                _where = (f" (first declared at {os.path.basename(_psf)}:{_pl})"
                          if _psf and _pl else (f" (first declared at line {_pl})" if _pl else ""))
                raise ResolveError(
                    getattr(d, "_source_file", None) or self.app and self.app.dir or "<build>",
                    getattr(d, "line", 0) or 1, getattr(d, "col", 0) or 1,
                    f"'{_simple}' is declared more than once{_where}",
                    hint="each class, enum and protocol needs a distinct name; "
                         "rename or remove the duplicate declaration")
            _seen[_n] = d
        prog = Program(declarations=topo_sort(decls), imports=imports)
        prog._wad_extern_dirs = list(self.wad_extern_dirs)
        return prog


_DECL_KINDS = ("ClassDecl", "EnumDecl", "ProtocolDecl")


class Resolver:
    """Discovers a build. `parse(path)` returns a Program (and reports/exits on
    a syntax error); `check_imports(file_unit)` validates and expands a file's
    imports in place; `note(msg)` prints a non-fatal note; `on_discovered(build)`
    runs once every file and wad is known, before any imports are checked (so
    native modules shipped in wads can join the registry first, L13).
    `native_paths` is the set of native module paths of the platform build (the
    registry's): a script's root avoids their exported names when `reserved`
    names it, and a dotted import under `Yeet.` is never looked up as a wad."""

    def __init__(self, parse, check_imports, note=None, on_discovered=None, reserved=()):
        self.parse = parse
        self.check_imports = check_imports
        self.note = note or (lambda msg: None)
        self.on_discovered = on_discovered or (lambda build: None)
        self.reserved = set(reserved)     # registry type names (a script's root avoids them, M14)
        self.build = Build()
        self._wads = {}               # realpath of a wad's dir -> PackageUnit
        self._slots = None            # wad root -> slot dir, from scanning vendor/
        self._slot_conflicts = {}     # wad root -> slots declaring it twice (an error when reached)
        self._own_native = set()      # paths of the project's own native modules (step 3-10)

    # ── public entry ────────────────────────────────────────────────────────
    def resolve(self, entries, project, testing=False):
        """entries: the entry file(s) (a program's main file, or `yeet test`'s
        test files). project: the dict from yeetc._load_project. testing: load
        the package's tests/ tree too (M15)."""
        entries = [os.path.abspath(e) for e in entries]
        has_project = bool(project.get("_project_file"))
        if has_project:
            root_dir = project.get("_project_root")
            declared = project.get("namespace") or ""
            app = PackageUnit("app", declared, root_dir, project)
            self._check_root(app, project.get("_project_file"))
        else:
            root_dir = os.path.dirname(entries[0])
            app = PackageUnit("script", modpaths.script_root(entries[0], self.reserved), root_dir, project)
            if len(entries) > 1 and not all(os.path.dirname(e) == root_dir for e in entries):
                raise ResolveError(entries[0], 1, 1,
                                   "a multi-file program is a package: these files have no yeet.json",
                                   hint="run `yeet init` in the project folder (M14)")

        # The project's own native modules: its extern/ folder, beside
        # yeet.json, joins the build as a wad's does when an app vendors the
        # wad (step 3-10). A platform module (platform/modules/<Path>/, design
        # v0.1 §4.2) is a project too, and its extern/ is already loaded as one
        # of the platform's — a build run inside it (its `yeet test`) links the
        # SDK's library instead of adding the same extern/ a second time
        # ("provided twice"). Such a project's root IS its native module's
        # path, so its Yeet files (its tests) root at `<path>.Tests` to keep
        # out of the native module's C++ namespace (M4/M16).
        own = os.path.join(root_dir, "extern") if has_project else None
        if own and os.path.isdir(os.path.join(own, "manifests")):
            own_paths = _native_paths(own)
            if app.root in own_paths:
                app.root = app.root + ".Tests"
            if not platform_dirs.is_platform_extern(own):
                self.build.wad_extern_dirs.append(own)
                self._own_native = own_paths
                self._own_extern = own
                app.extern = own

        members = []
        if has_project:
            src = os.path.join(root_dir, project.get("src") or "src")
            if os.path.isdir(src):
                app.src = src
                members += _yeet_files(src)
            if testing:
                tests = os.path.join(root_dir, project.get("tests") or "tests")
                if os.path.isdir(tests):
                    app.tests = tests
                    members += _yeet_files(tests)
        for path in members + [e for e in entries if os.path.realpath(e) not in {os.path.realpath(m) for m in members}]:
            self._add_file(app, path)

        vendor_root = root_dir if has_project else None
        self._resolve_imports(app, vendor_root)
        self._add_package(app)
        self.on_discovered(self.build)
        for mod in self.build.modules:
            for fu in mod.files:
                self.check_imports(fu)
        return self.build

    # ── packages, namespaces, files ─────────────────────────────────────────
    def _check_root(self, pkg, where):
        err = modpaths.root_error(pkg.root, pkg.kind)
        if err:
            raise ResolveError(where, 1, 1, err,
                               hint="the namespace in yeet.json is the package's root namespace (M4)")

    def _namespace_for(self, pkg, path):
        """The namespace of a file of `pkg` (M2): under src/ or tests/ by its
        folder; anywhere else (an entry at the project root, §8) the root."""
        for base in (pkg.src, pkg.tests):
            if base and _is_under(path, base):
                try:
                    return modpaths.namespace_of(path, base, pkg.root)
                except ValueError as e:
                    raise ResolveError(path, 1, 1, str(e),
                                       hint="rename the folder (every folder under src/ is a namespace, M2)")
        return pkg.root

    def _module_for(self, pkg, ns):
        mod = pkg.namespaces.get(ns)
        if mod is None:
            other = self.build.index.get(ns)
            if other is not None and other.package is not pkg:
                raise ResolveError(pkg.project.get("_project_file") or pkg.dir, 1, 1,
                                   f"namespace {ns} is declared by two packages: {other.package.root} "
                                   f"({_show(other.package.dir)}) and {pkg.root} ({_show(pkg.dir)})",
                                   hint="one package owns a namespace; rename one package's root or folder")
            mod = ModuleUnit(pkg.kind, ns, pkg)
            pkg.namespaces[ns] = mod
            self.build.index[ns] = mod
        return mod

    def _add_file(self, pkg, path):
        path = os.path.abspath(path)
        real = os.path.realpath(path)
        existing = self.build.files.get(real)
        if existing is not None:
            if existing.package is not pkg:
                raise ResolveError(path, 1, 1,
                                   f"'{_show(path)}' already belongs to package {existing.package.root}; "
                                   f"a file can be in only one package")
            return existing
        ns = self._namespace_for(pkg, path)
        module = self._module_for(pkg, ns)
        program = self.parse(path)
        fu = FileUnit(path, program, module)
        self.build.files[real] = fu
        for d in program.declarations:
            if not getattr(d, "_source_file", None):
                d._source_file = path
            d._namespace = ns
        for imp in program.imports:
            if not getattr(imp, "_source_file", None):
                imp._source_file = path
        module.files.append(fu)
        return fu

    def _add_package(self, pkg):
        """Record a fully loaded package: its namespaces join build.modules in
        name order (dependencies among them are sorted later, whole-program)."""
        self.build.packages.append(pkg)
        for ns in sorted(pkg.namespaces):
            self.build.modules.append(pkg.namespaces[ns])

    # ── wads ────────────────────────────────────────────────────────────────
    def _import_paths(self, pkg):
        out = []
        for mod in pkg.namespaces.values():
            for fu in mod.files:
                for imp in fu.program.imports:
                    out.append((imp.path or imp.module, fu, imp))
        return out

    def _resolve_imports(self, pkg, vendor_root):
        """Every dotted import of `pkg` that isn't one of its own namespaces,
        a platform module (`Yeet.*`, checked by import_check) or one of the
        project's own native modules names a wad: load it from vendor/ (once),
        then its imports the same way, before it (dependencies first)."""
        for ns, fu, imp in self._import_paths(pkg):
            bad = modpaths.bad_segments(ns)
            if bad:
                raise ResolveError(fu.path, imp.line, imp.col,
                                   f"import {ns} - '{bad[0]}' is not a capitalised identifier, and every "
                                   f"segment of a namespace is one ([A-Z][A-Za-z0-9]*)",
                                   hint="a namespace is also its C++ namespace, e.g. Alice.Charts")
            if ns in self.build.index or ns in pkg.namespaces:
                continue                 # a namespace of this build (the package's own, or a loaded wad's)
            if ns.startswith(modpaths.RESERVED_AUTHOR + ".") or "." not in ns:
                continue                 # platform modules and packages: import_check's
            if ns in self._own_native or ns in _native_paths_of(pkg):
                # one of the package's own native modules (step 3-10) — which no wad in
                # vendor/ may also provide: the import would never reach the wad, so the
                # registry's "provided twice" would not see it (one provider per module)
                if ns in self._own_native and vendor_root is not None:
                    self._refuse_own_native_shadow(ns, fu, imp, vendor_root)
                continue
            slot, root = self._find_wad(vendor_root, ns) if vendor_root is not None else (None, None)
            if slot is None and modpaths.is_under(ns, pkg.root):
                # Under the package's own root, no such folder, no wad there either —
                # and not one of the project's own native modules (step 3-10), when it has any.
                own_native = sorted(self._own_native or _native_paths_of(pkg))
                if own_native:
                    raise ResolveError(fu.path, imp.line, imp.col,
                                       f"import {ns} - no such namespace in package {pkg.root}, and not one of "
                                       f"this project's native modules",
                                       hint="this project's native modules (extern/manifests): "
                                            + ", ".join(own_native)
                                            + (f"; its namespaces: {', '.join(sorted(pkg.namespaces))}"
                                               if pkg.namespaces else ""))
                raise ResolveError(fu.path, imp.line, imp.col,
                                   f"import {ns} - no such namespace in package {pkg.root}",
                                   hint=_namespace_hint(ns, imp, pkg))
            if vendor_root is None:
                self.note(f"import {ns} - no yeet.json found, wad not resolved")
                continue
            if slot is None and self._own_native and any(ns.startswith(p.rsplit(".", 1)[0] + ".") for p in self._own_native):
                raise ResolveError(fu.path, imp.line, imp.col,
                                   f"import {ns} - not one of this project's native modules, and not "
                                   f"found under vendor/remote or vendor/local",
                                   hint="this project's native modules (extern/manifests): "
                                        + ", ".join(sorted(self._own_native)))
            if slot is None:
                raise ResolveError(fu.path, imp.line, imp.col,
                                   f"import {ns} - not found under vendor/remote or vendor/local",
                                   hint="run: yeet wad load <git-url> [ref]   (or drop the wad into vendor/local)")
            wad = self._load_wad(slot, root, vendor_root, fu, imp)
            if ns not in wad.namespaces and not any(ns == p or ns.startswith(p + ".") for p in _native_paths_of(wad)):
                raise ResolveError(fu.path, imp.line, imp.col,
                                   f"import {ns} - wad {wad.root} declares no such namespace",
                                   hint=_nearest_hint(ns, wad.namespaces) or
                                        f"its namespaces: {', '.join(sorted(wad.namespaces)) or '(none)'}")

    def _refuse_own_native_shadow(self, ns, fu, imp, vendor_root):
        """The project's own native module `ns` must have no second provider in
        vendor/: a wad whose root owns `ns` (M10: one package owns a namespace) or
        whose extern/ declares the same module path."""
        slot, root = self._find_wad(vendor_root, ns)
        own = os.path.join(getattr(self, "_own_extern", None) or "extern", "manifests")
        if slot is not None and root is not None and (ns == root or ns.startswith(root + ".")):
            provides = ns in _native_paths(os.path.join(slot, "extern"))
            raise ResolveError(fu.path, imp.line, imp.col,
                               (f"module '{ns}' is provided twice: by this project's native modules ({_show(own)}) "
                                f"and by wad {root} at {_show(slot)}") if provides else
                               (f"module {ns} is under namespace {root}, which wad {root} at {_show(slot)} owns: "
                                f"this project's native modules ({_show(own)}) cannot add to it"),
                               hint="one package owns a namespace (M10): rename this project's module "
                                    "under its own namespace, or remove the wad")
        for other, d in sorted((self._slots or {}).items()):
            if ns in _native_paths(os.path.join(d, "extern")):
                raise ResolveError(fu.path, imp.line, imp.col,
                                   f"module '{ns}' is provided twice: by this project's native modules "
                                   f"({_show(own)}) and by wad {other} at {_show(d)}",
                                   hint="a native module path has one provider in a build: remove one")

    def _find_wad(self, vendor_root, ns):
        """The vendor slot of the wad whose root is `ns` or its nearest prefix,
        with that root. Slots are scanned once per build: every folder under
        vendor/{remote,local}/ holding a yeet.json (flat, dotted slots, M10;
        a nested legacy layout is read the same way, since the root comes from
        the wad's yeet.json, never from the slot's name)."""
        if self._slots is None:
            self._slots, self._slot_conflicts = _scan_vendor(vendor_root)
        parts = ns.split(".")
        for cut in range(len(parts), 0, -1):
            root = ".".join(parts[:cut])
            if root in self._slot_conflicts:
                dirs = self._slot_conflicts[root]
                raise ResolveError(os.path.join(dirs[0], "yeet.json"), 1, 1,
                                   f"namespace {root} is declared by two packages: "
                                   + " and ".join(_show(d) for d in dirs),
                                   hint="one package owns a namespace (M10): remove one of the slots")
            if root in self._slots:
                return self._slots[root], root
        return None, None

    def _load_wad(self, slot, root, vendor_root, fu, imp):
        real = os.path.realpath(slot)
        if real in self._wads:
            return self._wads[real]
        project = _read_project(slot)
        # The root is what the wad's yeet.json declares (M4/M10); the slot's
        # name only helped find it, and may differ (then the import is checked
        # against the wad's namespaces below).
        root = project.get("namespace") or root
        wad = PackageUnit("wad", root, slot, project, slot=slot)
        err = modpaths.root_error(root, "wad")
        if err:
            raise ResolveError(os.path.join(slot, "yeet.json"), 1, 1, err,
                               hint="a wad's yeet.json declares its root namespace, Author.Package (M4)")
        self._wads[real] = wad
        # a wad's sources are in src/ — always. The wad's own
        # "src" key used to be honoured here, while the lock's content hash (the CLI's
        # Fetcher.hashTree) walks the fixed names src/, extern/ and yeet.json: a wad with
        # `"src": "lib"` and a decoy src/ compiled code no hash covered, and
        # `"src": "../../../x"` compiled files from outside the wad's slot altogether.
        _src_key = project.get("src")
        if _src_key is not None and str(_src_key).rstrip("/") not in ("src", "./src", ""):
            raise ResolveError(os.path.join(slot, "yeet.json"), 1, 1,
                               f"wad {root} sets \"src\" to {_src_key!r} — a wad's sources are always in "
                               f"src/, the directory the lock's content hash covers",
                               hint="move the wad's .yeet files under src/ and drop the \"src\" key")
        src = os.path.join(slot, "src")
        files = _yeet_files(src) if os.path.isdir(src) else []
        ext = os.path.join(slot, "extern")
        native = os.path.isdir(os.path.join(ext, "manifests"))
        if not files and not native:
            raise ResolveError(fu.path, imp.line, imp.col,
                               f"import {imp.path or imp.module} - wad {root} at {_show(slot)} has no .yeet "
                               f"sources under src/, and no native modules (extern/manifests)")
        if files:
            wad.src = src
        if native:
            wad.extern = ext
            self.build.wad_extern_dirs.append(ext)
        for p in files:
            self._add_file(wad, p)
        if not wad.namespaces:
            # a wad of native modules only (step 3-12a): its root is still a
            # namespace of the build, with no files
            self._module_for(wad, root)
        self._resolve_imports(wad, vendor_root)     # the wad's own wads, before it (flat, M10)
        self._add_package(wad)
        return wad


# ── helpers ─────────────────────────────────────────────────────────────────

def _yeet_files(base):
    return sorted(glob.glob(os.path.join(base, "**", "*.yeet"), recursive=True))


def _is_under(path, base):
    return os.path.realpath(path).startswith(os.path.realpath(base) + os.sep)


def _show(path):
    try:
        rel = os.path.relpath(path)
        return rel if not rel.startswith("..") else path
    except ValueError:
        return path


def _read_project(slot):
    p = os.path.join(slot, "yeet.json")
    try:
        with open(p) as f:
            data = json.load(f)
    except OSError:
        raise ResolveError(p, 1, 1, f"wad at {_show(slot)} has no yeet.json",
                           hint="a wad declares its root namespace in yeet.json (\"namespace\": \"Alice.Charts\"); "
                                "the vendor slot's name is not authoritative (M10)")
    except ValueError as e:
        raise ResolveError(p, 1, 1, f"cannot parse {_show(p)}: {e}")
    data["_project_root"] = slot
    data["_project_file"] = p
    return data


def _scan_vendor(vendor_root):
    """-> (wad root -> slot dir, root -> conflicting slots) for every yeet.json under vendor/{remote,local}/
    (one level: the flat dotted slots; two levels: a legacy Author/Package
    nesting, read the same way). Two slots declaring one root — of one kind, or
    a local and a remote one — are a conflict, an error when that root is
    reached (one package owns a namespace, M10; `yeet wad bake` moves a wad
    rather than copying it, and refuses when vendor/local already holds it).
    A slot is also reachable by its own name
    (`vendor/local/Alice.Charts/` as Alice.Charts) when no wad declares that
    root — so a wad whose yeet.json declares an invalid or different root is
    found and reported at its yeet.json, not as "not found"."""
    out, by_name, conflicts = {}, {}, {}
    lane_of = {}                               # root -> the slot that declared it first, any kind
    for kind in ("local", "remote"):
        base = os.path.join(vendor_root, "vendor", kind)
        if not os.path.isdir(base):
            continue
        cands = sorted(glob.glob(os.path.join(base, "*"))) + sorted(glob.glob(os.path.join(base, "*", "*")))
        declared = {}                          # root -> slots of this kind declaring it
        for d in cands:
            if not os.path.isdir(d):
                continue
            p = os.path.join(d, "yeet.json")
            if not os.path.exists(p):
                continue
            by_name[".".join(os.path.relpath(d, base).split(os.sep))] = d
            try:
                with open(p) as f:
                    root = (json.load(f) or {}).get("namespace")
            except (OSError, ValueError):
                continue
            if isinstance(root, str) and root:
                declared.setdefault(root, []).append(d)
        for root, dirs in declared.items():
            if root in lane_of:
                dirs = [lane_of[root]] + dirs   # a local and a remote slot, one root: one provider only
            if len(dirs) > 1:
                conflicts[root] = dirs         # two slots declaring one root: an error when reached
            lane_of.setdefault(root, dirs[0])
            out[root] = dirs[0]
    for name, d in by_name.items():
        out.setdefault(name, d)
    return out, conflicts


def _native_paths(extern_dir):
    """The import paths of the native modules an extern/ folder holds (its
    manifests' `path`s). A manifest that can't be read is left to the
    registry, which reports it."""
    out = set()
    for p in sorted(glob.glob(os.path.join(extern_dir, "manifests", "*.manifest.json"))):
        try:
            with open(p) as f:
                key = modpaths.manifest_key(json.load(f))
        except (OSError, ValueError, AttributeError):
            continue
        if isinstance(key, str) and key:
            out.add(key)
    return out


def _native_paths_of(pkg):
    return _native_paths(pkg.extern) if pkg.extern else set()


def _namespace_hint(ns, imp, pkg):
    """What to write instead of `import <ns>: …;` when <ns> is under the
    package's root but no folder makes it a namespace (M2). The usual slip is
    naming a FILE as the namespace (`import ArtGen.ShapeParams;` for
    src/ShapeParams.yeet): when the last segment is a type some namespace of
    the package declares, the hint is the exact import line for it; otherwise
    it explains the rule and lists the namespaces there are."""
    listed = [n.text for n in imp.names] if imp.names else []
    parent, _, leaf = ns.rpartition(".")
    declared = {}                                    # type name -> [namespaces declaring it]
    for mod_ns, mod in pkg.namespaces.items():
        for f in mod.files:
            for d in f.program.declarations:
                if type(d).__name__ in _DECL_KINDS and getattr(d, "name", None):
                    declared.setdefault(d.name, []).append(mod_ns)
    owners = declared.get(leaf, [])
    if owners:
        where = parent if parent in owners else owners[0]
        names = ", ".join([leaf] + [n for n in listed if n != leaf])
        return (f"a namespace is a folder under src/, not a file — {leaf} is a type declared in {where}; "
                f"import it by name:  import {where}: {names};")
    folders = ", ".join(sorted(pkg.namespaces)) or pkg.root
    close = _nearest_hint(ns, pkg.namespaces)
    return (f"a namespace is the root ({pkg.root}) plus a folder path under src/ (src/Style/ is {pkg.root}.Style), "
            f"never a file name; a file's types are imported by name:  import <namespace>: <Type>, …;   "
            f"the namespaces of this package: {folders}" + (f"; {close}" if close else ""))


def _nearest_hint(ns, namespaces):
    import difflib
    close = difflib.get_close_matches(ns, list(namespaces), n=3, cutoff=0.6)
    return f"did you mean {', '.join(repr(c) for c in close)}?" if close else None


def _uniq(items):
    return list(dict.fromkeys(items))
