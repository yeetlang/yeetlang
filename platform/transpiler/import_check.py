"""import_check.py — validate import declarations against the registry and the
build index (imports v0.14 M6; step 1b-2).

For each `import` in a file:

  * the path must name a **namespace of the build** (the package's own, by its
    folder under src/, or a wad's — the resolver's index, M2/M17), a **native
    module** of this platform build (its manifest path, `Yeet.Graphics.UI`), or
    `Yeet.Testing` / `Yeet.Core`. Anything else under `Yeet.` is an error, and
    so is a module's old bare name (`UI`), the form step 1d removed. A valid
    import's `module` is set to its key (the namespace, or the module's path).
  * every listed name must be exported by that module. When it isn't, the error
    names the module that does export it, or says it's in the prelude. Names
    imported from a namespace of the build are checked by bindings.py, which
    knows what each namespace declares.
  * the package-level form (`import Yeet.Foundation: File, Date;`, any package
    present in the registry) is expanded into one import per owning module
    (D4). There is no such expansion for namespaces: a type is imported from
    exactly the namespace that declares it (M6, as decided for v0.14).
  * an import with no list is an error (M6: no wildcard).

`Type+Category` entries (M8) only make sense for a namespace built from Yeet
source. The stdlib, extern modules and Yeet.Core declare no extensions (D11),
so `Type+` from any of them is an error here; namespaces' entries are checked
by bindings.py.
"""

try:
    from .ast_nodes import ImportDecl, ImportName
    from . import modpaths
except ImportError:
    from ast_nodes import ImportDecl, ImportName
    import modpaths

# Modules that were removed. `yeet migrate` drops their imports; since step 1d
# the compiler reports them. Bytes joined Core (and so the prelude) in step
# 3-8a: its module path, and its old bare key, name nothing to import.
RETIRED = {"Text": "Text was folded into Core (step 2b); the import does nothing",
           "Yeet.Foundation.Bytes": "Bytes was folded into Core (step 3-8a); Bytes is in the prelude",
           "Bytes": "Bytes was folded into Core (step 3-8a); Bytes is in the prelude"}

# Modules and names renamed in step 1c. Using an old one is an error whose hint
# points at `yeet migrate`, which rewrites a project's sources.
RENAMED_MODULES = {
    "Messaging": "Yeet.Foundation.ControlBus",
    "Yeet.Foundation.Messaging": "Yeet.Foundation.ControlBus",
    "Net": "Yeet.Net.Sockets",
}
RENAMED_NAMES = {
    "MessageBus": "ControlBus",
    "MessageBusMessage": "ControlBusPacket",
    "MessageHandler": "PacketHandler",
    "Responder": "Subscription",
}
MIGRATE_HINT = "run `yeet migrate` in the project to update its sources"


class ImportIssue:
    def __init__(self, imp, message, hint=None, name=None):
        self.file = getattr(imp, "_source_file", None)
        self.line = (name.line if name is not None else imp.line) or 1
        self.col = (name.col if name is not None else imp.col) or 1
        self.message = message
        self.hint = hint

    def __repr__(self):
        return f"{self.file}:{self.line}:{self.col}: {self.message}"


def _fix(reg, mod, name):
    return f"add: import {reg.display_path(mod)}: {name};"


def _check_name(reg, imp, mod, n, issues):
    """Is `n` exported by `mod`? Records an issue if not; returns True if it is."""
    if n.name in mod.exports:
        return True
    if n.name in RENAMED_NAMES and RENAMED_NAMES[n.name] in mod.exports:
        issues.append(ImportIssue(imp, f"'{n.name}' was renamed to {RENAMED_NAMES[n.name]}",
                                  hint=MIGRATE_HINT, name=n))
        return False
    owner = reg.owner.get(n.name)
    where = reg.display_path(mod)
    if owner is reg.core:
        issues.append(ImportIssue(imp, f"'{n.name}' is not in {where}; it's in the prelude (Yeet.Core)",
                                  hint="prelude names need no import — remove it from this list", name=n))
    elif owner is not None:
        issues.append(ImportIssue(imp, f"'{n.name}' is not in {where}; it's in {reg.display_path(owner)}",
                                  hint=_fix(reg, owner, n.name), name=n))
    else:
        sugg = reg.suggest_names(n.name)
        issues.append(ImportIssue(imp, f"'{n.name}' is not in {where}",
                                  hint=(f"did you mean {', '.join(repr(s) for s in sugg)}?" if sugg else None),
                                  name=n))
    return False


def _old_form_issue(reg, imp, path):
    """`import UI;` (no names) was removed in step 1d."""
    if path in RETIRED:
        return ImportIssue(imp, f"'import {path};' does nothing: {RETIRED[path].split(';')[0]}",
                           hint="remove the line (or run `yeet migrate`)")
    mod = reg.module_for(path)
    full = (reg.display_path(mod) if mod is not None else path)
    return ImportIssue(imp, f"'import {path};' must list the names this file uses",
                       hint=f"write: import {full}: <names>;   ({MIGRATE_HINT})")


def _no_extensions(imp, path, issues):
    """`Type+` from a module that isn't a wad: none of them declares extensions."""
    for n in imp.names:
        if n.extensions:
            issues.append(ImportIssue(
                imp, f"'{n.text}': {path} declares no extensions",
                hint="only Yeet source adds methods to other modules' types; remove this entry", name=n))


def _types(imp):
    """The plain type names of an import list (its `Type+` entries aside)."""
    return [n for n in imp.names if not n.extensions]


def check(imports, reg, legacy=False, index=None):
    """-> (imports with package-level forms expanded, [ImportIssue]).
    `index`: the namespaces of the build (resolver.Build.index), or None when
    the caller has no build (then an unknown dotted path is passed through as
    a wad's, for the resolver to report). legacy=True accepts the removed forms
    (`import UI;`, bare module keys) — used only by `yeet migrate`, which
    rewrites them."""
    out, issues = [], []
    for imp in imports:
        path = imp.path or imp.module
        # A namespace of the build: the package's own, or a loaded wad's (M2).
        # What it declares is checked by bindings.py.
        if index is not None and path in index:
            if not imp.names and not legacy:
                issues.append(ImportIssue(imp, f"'import {path};' must list the names this file uses",
                                          hint=f"write: import {path}: <names>;   (there is no wildcard import, M6)"))
                continue
            imp.module = path
            out.append(imp)
            continue
        is_wad_path = "." in path and not path.startswith(modpaths.RESERVED_AUTHOR + ".") \
            and path not in reg.by_path
        if not is_wad_path and not legacy:
            _no_extensions(imp, path, issues)

        if not legacy and not imp.names and path != modpaths.CORE and not reg.is_package(path) \
                and path not in RENAMED_MODULES:
            dotted = "." in path and not path.startswith(modpaths.RESERVED_AUTHOR + ".")
            if path in RETIRED or dotted or reg.module_for(path) is not None:
                issues.append(_old_form_issue(reg, imp, path))
                continue

        # Package-level: import Yeet.Foundation: File, Date;
        if reg.is_package(path):
            if not imp.names:
                issues.append(ImportIssue(imp, f"'import {path};' needs a list of names",
                                          hint=f"list the types, e.g. import {path}: {sorted(n for n, m in reg.owner.items() if m.path and modpaths.package_of(m.path) == path)[0]};"))
                continue
            groups = {}
            for n in _types(imp):
                owner = reg.owner.get(n.name)
                if owner is None or owner is reg.core or modpaths.package_of(owner.path or "") != path:
                    if owner is reg.core:
                        if not legacy:           # `yeet migrate` drops it (Bytes joined Core in 3-8a)
                            issues.append(ImportIssue(imp, f"'{n.name}' is in the prelude (Yeet.Core), not {path}",
                                                      hint="prelude names need no import", name=n))
                    elif owner is not None:
                        issues.append(ImportIssue(imp, f"'{n.name}' is not in {path}; it's in {reg.display_path(owner)}",
                                                  hint=_fix(reg, owner, n.name), name=n))
                    else:
                        sugg = reg.suggest_names(n.name)
                        issues.append(ImportIssue(imp, f"'{n.name}' is not in {path}",
                                                  hint=(f"did you mean {', '.join(repr(s) for s in sugg)}?" if sugg else None),
                                                  name=n))
                    continue
                groups.setdefault(owner.path, (owner, []))[1].append(n)
            for _path, (owner, names) in groups.items():
                new = ImportDecl(module=owner.path, path=owner.path, names=list(names),
                                 line=imp.line, col=imp.col)
                new._source_file = getattr(imp, "_source_file", None)
                new._from_package = path
                out.append(new)
            continue

        # Retired modules: accepted as a no-op by `yeet migrate` (legacy), which
        # drops the import; otherwise an error (the old form above, or a list).
        if path in RETIRED:
            if legacy or not imp.names:
                out.append(imp)
            else:
                issues.append(ImportIssue(imp, f"module '{path}' is gone: {RETIRED[path].split(';')[0]}",
                                          hint=f"{RETIRED[path].split('; ')[1]}: remove the import "
                                               f"(or run `yeet migrate`)"))
            continue

        # Third-party wads: resolved (and later checked) by wad resolution —
        # unless the path is a native module a wad ships (its manifest path).
        if is_wad_path:
            out.append(imp)
            continue

        # The prelude: names must be prelude names.
        if path == modpaths.CORE:
            if reg.core is not None:
                for n in _types(imp):
                    _check_name(reg, imp, reg.core, n, issues)
            imp.module = modpaths.CORE
            out.append(imp)
            continue

        if path in RENAMED_MODULES and reg.module_for(path) is None:
            new = RENAMED_MODULES[path]
            issues.append(ImportIssue(
                imp, f"module '{path}' was renamed to {new.rsplit('.', 1)[-1]} ({new})", hint=MIGRATE_HINT))
            continue

        mod = reg.module_for(path)
        if mod is not None and not legacy and path != mod.path:
            # the module's old bare name (`import UI: Window;`), removed in step 1d
            issues.append(ImportIssue(imp, f"'{path}' is not an import path",
                                      hint=f"write: import {mod.path}: …;"))
            continue
        if mod is None and path in getattr(reg, "excluded", ()):
            # Present on disk, excluded by the selection (module selection design §3.7): say
            # that, not "not found" with a near name.
            issues.append(ImportIssue(
                imp, f"module '{path}' is excluded from this platform build",
                hint=(f"platform/modules.local.json excludes it; `yeet-platform modules --include {path}` "
                      f"selects it again, then `yeet-platform test all` and `install`")))
            continue
        if mod is None:
            sugg = reg.suggest_paths(path)
            issues.append(ImportIssue(
                imp, f"module '{path}' not found in this platform build",
                hint=(f"did you mean {', '.join(repr(s) for s in sugg)}?" if sugg else
                      "modules come from the manifests in platform/modules/<Path>/extern "
                      "(a module is present when its directory is)")))
            continue
        for n in _types(imp):
            _check_name(reg, imp, mod, n, issues)
        imp.module = mod.path
        out.append(imp)
    return out, issues
