"""registry.py — the module registry (imports design D9, §12 Q11; step 1b-2).

There is no central list of modules. The registry is built on every build from
whatever is present:

  * platform modules — platform/modules/<Path>/extern/manifests/*.manifest.json
                      (and the legacy platform/extern/manifests while it holds any)
  * Yeet.Testing    — the classes declared in platform/Testing.yeet

A platform build that ships without a module (say, no USB) simply has no
manifest for it, and importing it is "not found in this platform build".

Each manifest declares its module's import path ("path": "Yeet.Graphics.UI"),
which is also the module's key throughout the toolchain (imports step 3-5);
the packages (Yeet.Foundation, Yeet.Net, …) are simply the path prefixes
present.

It answers the name questions: which module a path means, which module owns a
name, what the prelude is, which packages exist, and the order to link a set of
modules in (from each manifest's build.dependencies). A build's wads add their native
modules (with_extern_dirs, step 1b-3c).
"""

import difflib
import glob
import json
import os

try:
    from . import field_names
    from . import modpaths
    from . import platform_dirs
except ImportError:          # imported as a top-level module (yeetc.py puts transpiler/ on sys.path)
    import field_names
    import modpaths
    import platform_dirs


class Module:
    """One importable module, keyed by its import path."""

    def __init__(self, path, exports, deps=(), lib=None, origin="stdlib"):
        self.path = path            # "Yeet.Graphics.UI": the module's key (imports step 3-5)
        self.exports = set(exports)
        self.deps = list(deps)      # paths of the modules this one depends on (from build.dependencies)
        self.lib = lib              # "yeet_ui"
        self.origin = origin        # "stdlib" | "extern" | "modules" (platform/modules/<Path>/extern) | "platform" (Yeet.Testing) | "wad"

    @property
    def key(self):
        """The module's key: its path."""
        return self.path

    def __repr__(self):
        return f"Module({self.path})"


class Registry:
    def __init__(self):
        self.core = None                 # the prelude module (Yeet.Core)
        self.by_path = {}                # "Yeet.Graphics.UI" -> Module (every module, Core included)
        self.owner = {}                  # "Window" -> Module (every module, incl. core)
        self.legacy = {}                 # "UI" -> Module: the old bare name of a first-party module
                                         # (the removed import forms' messages, `yeet migrate`)
        self.excluded = set()            # module paths present on disk but excluded from this
                                         # platform build (module selection design §3.7)

    # ── construction ────────────────────────────────────────────────────────
    @classmethod
    def for_platform(cls, platform_dir, present=False):
        """Build from a platform tree: the manifests of every native module the
        platform hosts (platform_dirs.platform_extern_dirs: the legacy roots
        stdlib/ and extern/ while they hold manifests, then each platform
        module's extern/ under platform/modules/, origin "modules") plus
        Testing.yeet. No module list: a module is present when its manifest is,
        and selected unless platform/modules.local.json excludes it (module
        selection design §1); `excluded` remembers which, so importing one says so.

        present=True: every present module, the selection ignored and nothing
        excluded — the registry of the tree's source, for tools and tests that
        read the source rather than build it (`yeet migrate`, the registry's own
        invariants; module selection design §3.10)."""
        reg = cls()
        if present:
            dirs = platform_dirs.present_extern_dirs(platform_dir)
        else:
            reg.excluded = set(platform_dirs.selection(platform_dir)["excluded"])
            dirs = platform_dirs.platform_extern_dirs(platform_dir)
        for d, origin in dirs:
            reg._load_manifests(sorted(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))), origin)
        reg._resolve_deps()
        testing = os.path.join(platform_dir, "Testing.yeet")
        if os.path.exists(testing):
            reg._add(Module(modpaths.TESTING, _declared_classes(testing), origin="platform"))
        return reg

    def with_extern_dirs(self, dirs, origin="wad"):
        """A copy of this registry plus the native modules in `dirs` (each an
        extern/ folder: manifests/*.manifest.json). Raises ValueError when a
        module or exported name is provided twice."""
        if not dirs:
            return self
        reg = Registry()
        reg.core = self.core
        reg.by_path = dict(self.by_path)
        reg.owner = dict(self.owner)
        reg.legacy = dict(self.legacy)
        for d in dirs:
            reg._load_manifests(sorted(glob.glob(os.path.join(d, "manifests", "*.manifest.json"))), origin)
        reg._resolve_deps()
        return reg

    def _load_manifests(self, paths, origin):
        self._pending_deps = getattr(self, "_pending_deps", {})
        for p in paths:
            with open(p) as f:
                m = json.load(f)
            # A manifest with contract 1.0's field names (build.deps, sys_libs,
            # …) is refused here, where every build loads it, with a pointer
            # to each new name (field_names; design v0.1 step P3b).
            legacy = field_names.manifest_pointer(m, p)
            if legacy:
                raise ValueError(legacy)
            path = modpaths.manifest_key(m)
            mod = Module(path, m.get("exports") or [], lib=(m.get("cpp") or {}).get("lib"), origin=origin)
            mod.manifest = p
            self._pending_deps[path] = list((m.get("build") or {}).get("dependencies") or [])
            self._add(mod)
            if path == modpaths.CORE:
                self.core = mod

    def _resolve_deps(self):
        lib2path = {m.lib: k for k, m in self.by_path.items() if m.lib}
        for path, libs in self._pending_deps.items():
            self.by_path[path].deps = [lib2path[l] for l in libs if l in lib2path and lib2path[l] != path]
        self._pending_deps = {}

    def _add(self, mod):
        if mod.path in self.by_path:
            first = self.by_path[mod.path]
            where = lambda m: f"{m.origin}: {getattr(m, 'manifest', None) or '?'}"  # noqa: E731
            hint = ""
            legacy = next((m for m in (first, mod) if m.origin in ("stdlib", "extern")), None)
            if legacy is not None and {first.origin, mod.origin} & {"modules"}:
                # A module moved into platform/modules/ (design v0.1) leaves no manifest
                # behind; a package can't carry the deletion, so say which file to remove.
                hint = (f" — a platform module lives in platform/modules/{mod.path}/ only: "
                        f"remove the legacy copy ({getattr(legacy, 'manifest', '?')}, and its files)")
            raise ValueError(f"module '{mod.path}' is provided twice ({where(first)}; {where(mod)}){hint}")
        self.by_path[mod.path] = mod
        # A first-party module still answers to its old bare name, the path's
        # last segment ("UI"), so the removed import forms (`import UI;`,
        # `import UI: Window;`) get their error messages and `yeet migrate`
        # can rewrite them. Core never had one that could be imported.
        if mod.path.startswith(modpaths.RESERVED_AUTHOR + ".") and mod.path != modpaths.CORE:
            self.legacy.setdefault(mod.path.rsplit(".", 1)[-1], mod)
        for n in mod.exports:
            if n in self.owner:
                # Each name a manifest exports belongs to one module (imports design
                # D13; contract R0, checked by T2's R0.unique since step 3-11).
                raise ValueError(f"'{n}' is exported by both {self.owner[n].path} and {mod.path} "
                                 f"(a name a manifest exports belongs to one module)")
            self.owner[n] = mod

    # ── queries ─────────────────────────────────────────────────────────────
    @property
    def testing(self):
        """Yeet.Testing (Testing.yeet's classes), or None in a tree without it."""
        return self.by_path.get(modpaths.TESTING)

    @property
    def packages(self):
        """Package paths present in this build ("Yeet.Foundation", "Yeet.Net", …)."""
        return {modpaths.package_of(m.path) for m in self.by_path.values()
                if m is not self.core and m.origin in ("stdlib", "extern", "modules")}

    def is_package(self, path):
        return path in self.packages

    @property
    def prelude(self):
        return self.core.exports if self.core else set()

    def module_for(self, path):
        """The module an import path names ("Yeet.Graphics.UI"), or, for the
        removed bare form, its old name ("UI"). None if not in this platform
        build. A caller tells the two apart by comparing `path` with the
        module's path."""
        if path in self.by_path:
            return self.by_path[path]
        return self.legacy.get(path)

    def display_path(self, mod):
        return mod.path

    def suggest_paths(self, path, n=3):
        cands = list(self.by_path)
        leaf = path.rsplit(".", 1)[-1]
        out = difflib.get_close_matches(path, cands, n=n, cutoff=0.6)
        for c in difflib.get_close_matches(leaf, [c.rsplit(".", 1)[-1] for c in cands], n=n, cutoff=0.6):
            full = next(x for x in cands if x.rsplit(".", 1)[-1] == c)
            if full not in out:
                out.append(full)
        return out[:n]

    def suggest_names(self, name, n=3):
        return difflib.get_close_matches(name, list(self.owner), n=n, cutoff=0.7)

    def link_order(self, paths):
        """Dependency-closed link order for a set of modules (paths): every
        module before the modules it depends on (what a single-pass static
        linker needs)."""
        seen, order = set(), []

        def visit(k):
            if k in seen or k not in self.by_path:
                return
            seen.add(k)
            for d in self.by_path[k].deps:
                visit(d)
            order.append(k)          # post-order: dependencies first

        for k in sorted(paths):
            visit(k)
        return list(reversed(order))  # dependents first


def _declared_classes(path):
    """Class/enum/protocol names declared in a .yeet file (for Yeet.Testing)."""
    try:
        from .lexer import Lexer
        from .parser import Parser
    except ImportError:
        from transpiler.lexer import Lexer
        from transpiler.parser import Parser
    with open(path) as f:
        prog = Parser(Lexer(f.read()).tokenize()).parse()
    return {d.name for d in prog.declarations
            if type(d).__name__ in ("ClassDecl", "EnumDecl", "ProtocolDecl") and getattr(d, "name", None)}
