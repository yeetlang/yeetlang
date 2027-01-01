"""bindings.py — per-file name bindings and alias canonicalisation (imports v0.14 §9; step 1b-3b).

For every file of a build (resolver.Build) this computes the names the file can
see and where each comes from. The table is exactly (v0.14 §9, invariant I1):

    prelude       Yeet.Core's exports (and Yeet.Testing's under `yeet test`, D9)
    file          the declarations of THIS file (M1: a sibling in the same
                  folder is not visible without an import)
    import        each name of a named import, under its alias if it has one
                  (M6) — from a namespace of the build (local or a wad's), a
                  native module, or the prelude's module

Named imports are checked here (M7):
  * two imports binding one name to different types is an error (use `as`);
  * an import binding a name this file declares is an error;
  * an alias may not reuse a name the file already sees (prelude, own file,
    another import): aliases only rename (L1), so an alias can't hide a type;
  * a name imported from a namespace of the build must be declared by that
    namespace — exactly that one, not a parent or child (no prefix expansion
    for namespaces; the registry's packages keep theirs, import_check).

Every type a file uses must be visible: a name a namespace or module declares
but the file doesn't import is an error whose hint is the import line to add,
computed from the build index (M17). Prelude shadowing (D6) is a warning
(build.warnings).

Then every type name in the file's AST is canonicalised (L5; qualify.py): an
alias becomes the type it names, and a type a package declares in Yeet source
carries its namespace (`::Shop::Backend::Primary::Client`; M9), so the receiver
pass and codegen key types by namespace and name.

`Type+Category` entries (M8, D10) bind no name: they record that the file
imports a namespace's extensions on Type (fu.ext_imports, and each of the
file's declarations carries them for codegen, step 3-7b), and the namespace
must declare that category on that type. Same-file extensions need no import;
a sibling file's do (M8: the own-module exception is gone). Once every send's
member is known (receivers.py), extension_issues() reports each send that
reaches an extension the file neither declares nor imports, and
unused_imports() each import entry the file doesn't use (D12, step 2-4).
"""

try:
    from . import modpaths, qualify
    from .import_check import ImportIssue
except ImportError:
    import modpaths
    import qualify
    from import_check import ImportIssue

_DECL_KINDS = ("ClassDecl", "EnumDecl", "ProtocolDecl")


class Binding:
    __slots__ = ("module", "name", "source", "imp")

    def __init__(self, module, name, source, imp=None):
        self.module = module      # key: a namespace of the build ("Shop.Backend"), or a native
                                  # module's path ("Yeet.Graphics.UI", "Yeet.Core")
        self.name = name          # canonical name
        self.source = source      # "prelude" | "file" | "import" | "legacy"
        self.imp = imp            # the ImportDecl, for import/legacy bindings

    def __repr__(self):
        return f"Binding({self.module}.{self.name}, {self.source})"


def declared_names(files):
    out = set()
    for fu in files:
        for d in fu.program.declarations:
            if type(d).__name__ in _DECL_KINDS and getattr(d, "name", None):
                out.add(d.name)
    return out


def bind_build(build, reg, testing=False):
    """Compute fu.bindings / fu.aliases / fu.ext_imports for every file and
    canonicalise its type names (qualify.qualify_bound). Returns a list of
    ImportIssue (empty when everything is consistent; nothing is rewritten
    otherwise)."""
    issues = []
    ns_decls = {ns: declared_names(m.files) for ns, m in build.index.items()}
    ns_ext = {ns: extended_types(m.files) for ns, m in build.index.items()}
    ns_cats = {ns: extended_categories(m.files) for ns, m in build.index.items()}
    prelude = {n: Binding(modpaths.CORE, n, "prelude") for n in reg.prelude}
    if testing and reg.testing is not None:
        prelude.update({n: Binding(modpaths.TESTING, n, "prelude") for n in reg.testing.exports})

    for mod in build.modules:
        for fu in mod.files:
            own = declared_names([fu])
            b = dict(prelude)
            for n in own:
                b[n] = Binding(mod.name, n, "file")
            aliases = {}
            named = {}                       # local name -> Binding from a named import
            ext_imports = {}                 # (namespace, Type, category) -> ImportDecl, from `Type+Category`
            failed = set()                   # names an import tried and failed to bind (reported once)
            for imp in fu.program.imports:
                key = imp.module
                path = imp.path or key
                local = path in build.index
                if local:
                    exports = ns_decls[path]
                    key = path
                elif path == modpaths.CORE:
                    exports = reg.prelude
                else:
                    m = reg.by_path.get(key)
                    exports = m.exports if m else set()
                if not imp.names:            # `import Yeet.Core;` (old forms are rejected by import_check)
                    for n in exports:
                        b.setdefault(n, Binding(key, n, "legacy", imp))
                    continue
                for nm in imp.names:
                    if nm.extensions:        # `Type+Category`: binds no name (M8)
                        if local:
                            issue = _extension_entry(imp, nm, path, ns_ext, ns_cats, ext_imports)
                            if issue is not None:
                                issues.append(issue)
                        continue             # not a build namespace: import_check reported it
                    if local and nm.name not in exports:
                        owners = [ns for ns, names in ns_decls.items() if nm.name in names]
                        hint = (f"add: import {owners[0]}: {nm.name};" if len(owners) == 1 else
                                f"it is declared in {', '.join(sorted(owners))}" if owners else
                                f"{path} declares: {', '.join(sorted(exports)) or '(nothing)'}")
                        issues.append(ImportIssue(imp, f"'{nm.name}' is not declared in {path}", hint=hint, name=nm))
                        failed.add(nm.alias or nm.name)
                        continue
                    alias = nm.alias or nm.name
                    new = Binding(key, nm.name, "import", imp)
                    prev = named.get(alias)
                    if prev is not None:
                        if (prev.module, prev.name) != (new.module, new.name):
                            issues.append(ImportIssue(
                                imp, f"'{alias}' is imported twice: as {prev.module}.{prev.name} "
                                     f"and as {new.module}.{new.name}",
                                hint=f"rename one with `as`, e.g. {nm.name} as {prev.module.rsplit('.', 1)[-1]}{nm.name}",
                                name=nm))
                        continue
                    if alias in own:
                        issues.append(ImportIssue(
                            imp, f"'{alias}' is declared in this file and also imported from {path}",
                            hint=f"rename the import with `as`, e.g. {nm.name} as Imported{nm.name}", name=nm))
                        continue
                    if nm.alias:
                        clash = b.get(alias)
                        if clash is not None and clash.source in ("prelude", "import", "legacy") \
                                and (clash.module, clash.name) != (new.module, new.name):
                            where = ("the prelude (Yeet.Core)" if clash.source == "prelude"
                                     else f"{clash.module}")
                            issues.append(ImportIssue(
                                imp, f"alias '{alias}' would hide '{alias}' from {where}",
                                hint="aliases only rename; pick a name this file doesn't already see",
                                name=nm))
                            continue
                        aliases[alias] = nm.name
                    named[alias] = new
                    b[alias] = new
            # (v0.13 also refused an alias whose canonical name another import binds
            # plainly — `Date as Clock` beside another namespace's `Date`. Under M7
            # that is the normal way to juxtapose two same-named types: the file
            # sees Clock and Date, each one type, so there is nothing to refuse.)
            fu.bindings = b
            fu.aliases = aliases
            fu.ext_imports = ext_imports
            issues.extend(_unimported(fu, b, reg, ns_decls, failed))
    build.warnings = _warnings(build, reg)
    if not issues:
        qualify.qualify_bound(build)
        # Each declaration carries its file's `Type+` entries: codegen picks
        # among several namespaces' extensions by them for a send the receiver
        # pass didn't type (D10, step 3-7b).
        for mod in build.modules:
            for fu in mod.files:
                for d in fu.program.declarations:
                    d._ext_imports = frozenset(fu.ext_imports)
    return issues


class _Loc:
    """Where an issue points when there's no import declaration to blame."""
    def __init__(self, path, line, col=1):
        self._source_file, self.line, self.col = path, line or 1, col or 1


def import_hint(name, reg, ns_decls):
    """The import line that makes `name` visible, from the build index (M17):
    the namespace(s) of the build or the registry module that declares it.
    None when nothing does (left to codegen)."""
    owner = reg.owner.get(name) if reg is not None else None
    if owner is not None:
        return f"add: import {reg.display_path(owner)}: {name};"
    owners = sorted(ns for ns, names in ns_decls.items() if name in names)
    if not owners:
        return None
    if len(owners) == 1:
        return f"add: import {owners[0]}: {name};"
    return "it is declared in " + ", ".join(owners) + " — import it from one of them, e.g. " \
           f"import {owners[0]}: {name};"


def _unimported(fu, bindings, reg, ns_decls, skip=()):
    """I1: every type a file uses must be visible — prelude, this file, or
    imported. Names no namespace or module declares are left to codegen."""
    try:
        from .symres import collect_used_types
    except ImportError:
        from symres import collect_used_types
    out = []
    used = collect_used_types(fu.program.declarations)
    fu.used_types = set(used)                # before canonicalisation: aliases as written (D12)
    for name, line in sorted(used.items(), key=lambda kv: (kv[1], kv[0])):
        if name in bindings or name in skip:
            continue
        hint = import_hint(name, reg, ns_decls)
        if hint is None:
            continue
        out.append(ImportIssue(_Loc(fu.path, line), f"'{name}' is not imported", hint=hint))
    return out


def _warnings(build, reg):
    """Non-fatal: types that shadow a prelude name (D6). -> [(path, line, message, hint)]."""
    out = []
    prelude = set(reg.prelude)
    for mod in build.modules:
        for fu in mod.files:
            for d in fu.program.declarations:
                if type(d).__name__ in _DECL_KINDS and getattr(d, "name", None) in prelude:
                    out.append((fu.path, getattr(d, "line", 1),
                                f"'{d.name}' shadows the prelude type {d.name} (Yeet.Core)",
                                "files that import it from this namespace use this type; rename it if that's not intended"))
    return out


# ── extensions (M8, D10, step 2-3) ──────────────────────────────────────────

def extended_types(files):
    """The types the `extend` blocks of these files name."""
    return {d.target for fu in files for d in fu.program.declarations
            if type(d).__name__ == "ExtendDecl" and getattr(d, "target", None)}


def extended_categories(files):
    """{Type: {category}} for the named `extend` blocks of these files. An
    unnamed block (no category) contributes nothing — it is reachable only by
    bare `Type+`, never by a `Type+Category` import."""
    out = {}
    for fu in files:
        for d in fu.program.declarations:
            if (type(d).__name__ == "ExtendDecl" and getattr(d, "target", None)
                    and getattr(d, "category", None)):
                out.setdefault(d.target, set()).add(d.category)
    return out


def _extension_entry(imp, nm, ns, ns_ext, ns_cats, ext_imports):
    """Record a namespace's `Type+Category` entry, keyed (namespace, Type,
    category). Returns an ImportIssue if the namespace extends no such type, or
    declares no such category on it — every extension names a category, so a
    bare `Type+` never reaches here (the parser rejects it)."""
    targets = ns_ext.get(ns, set())
    if nm.name not in targets:
        hint = (f"its extensions are on: {', '.join(sorted(targets))}" if targets
                else f"remove '{nm.text}' from this list")
        return ImportIssue(imp, f"'{nm.text}': {ns} declares no extensions on {nm.name}", hint=hint, name=nm)
    cats = ns_cats.get(ns, {}).get(nm.name, set())
    if nm.category not in cats:
        hint = (f"its categories on {nm.name} are: {', '.join(sorted(cats))}" if cats
                else f"remove '{nm.text}' from this list")
        return ImportIssue(imp, f"'{nm.text}': {ns} declares no category {nm.category} on {nm.name}",
                           hint=hint, name=nm)
    ext_imports[(ns, nm.name, nm.category)] = imp
    return None


def selector_text(node):
    """A send's selector as written: `isLong`, `longerThan:`, `slice:length:`."""
    if type(node).__name__ == "DotAccess":
        return node.property_name
    return "".join(f"{p.selector}:" if p.argument is not None else p.selector
                   for p in node.parts if p.selector)


def extension_issues(build):
    """M8/D10: every send that reaches an extension declared in another file
    needs `Type+Category` from the namespace that declares it, Type being what
    its `extend` block names; and when several namespaces add the send's
    selector to one type, the file's own file's wins, while two the file
    imports clash (step 3-7b; with none imported, the issue names every
    namespace it could import from). Sends whose receiver couldn't be typed
    (receivers.py) are never reported. One issue per file and (namespace,
    Type), at its first send; one per file, Type and selector when several
    namespaces declare it. A wad reaching the app's extension is its own error
    (D8): a wad can't depend on its consumer."""
    out = []
    pkg_of = {m.name: m.package for m in build.modules}
    for mod in build.modules:
        for fu in mod.files:
            have = getattr(fu, "ext_imports", {})
            reported = set()
            for s in sorted(getattr(fu, "sends", []), key=lambda s: (s.line, getattr(s.node, "col", 0))):
                m = s.member
                if m is None or m.kind != "extension":
                    continue
                if m.ext is not None and m.ext.file == fu.path:
                    continue                 # declared in this file (M8)
                owner = qualify.yeet_name(m.owner)   # as `Type+` names it
                where = _Loc(fu.path, s.line, getattr(s.node, "col", 1))
                sel = selector_text(s.node)
                if m.clash:
                    key = ("clash", owner, s.selector)
                    if key not in reported:
                        reported.add(key)
                        out.append(ImportIssue(where, f"'{sel}' is an extension on {owner} from "
                                                      f"{_listed(m.clash)}, and this file imports "
                                                      f"{'both' if len(m.clash) == 2 else 'all of them'}",
                                               hint=f"import {owner}'s extension from only one of them in this file"))
                    continue
                if m.choices:
                    key = ("choices", owner, s.selector)
                    if key not in reported:
                        reported.add(key)
                        cat = m.ext.category if m.ext is not None else None
                        out.append(ImportIssue(where, f"'{sel}' is an extension on {owner} from "
                                                      f"{_listed(m.choices)}, and this file imports "
                                                      f"{'neither' if len(m.choices) == 2 else 'none of them'}",
                                               hint=f"add it from one of them, e.g. "
                                                    f"import {m.choices[0]}: {owner}+{cat};"))
                    continue
                # Covered by the method's own category from this namespace;
                # else report, per (namespace, Type, category), with a precise hint.
                cat = m.ext.category if m.ext is not None else None
                if (m.module, owner, cat) in have:
                    continue
                key = (m.module, owner, cat)
                if key in reported:
                    continue
                reported.add(key)
                sender, declarer = pkg_of.get(mod.name), pkg_of.get(m.module)
                if sender is not None and declarer is not None and sender.kind == "wad" \
                        and declarer is not sender and declarer.kind != "wad":
                    # an app's (or script's) extension, reached from a wad (D8)
                    out.append(ImportIssue(where, f"'{sel}' is an extension on {owner} declared by "
                                                  f"{m.module}; a wad can't use its app's extensions",
                                           hint="move the extension into the wad, or don't call it from the wad"))
                else:
                    out.append(ImportIssue(where, f"'{sel}' is an extension on {owner} from {m.module}, "
                                                  f"which this file doesn't import",
                                           hint=f"add: import {m.module}: {owner}+{cat};"))
    return out


# ── unused imports (D12, step 2-4) ──────────────────────────────────────────

_ANY_CAT = object()                          # a reach whose category can't be pinned: matches any entry


def _extensions_used(fu, world):
    """{(namespace, Type): {categories reached}} for every extension a file's
    sends reach, plus every one an unresolved send may reach (a selector it
    declares, D12). Type is the Yeet name, as a `Type+Category` entry writes it.
    A reached category is the method's own; `_ANY_CAT` marks a reach whose
    category can't be pinned — a clash (D10) or an unresolved send — and so
    counts for any import entry. Imported extensions that clash at a send are
    all used by it."""
    used = {}
    unresolved = set()
    for s in getattr(fu, "sends", []):
        if s.member is not None:
            if s.member.kind == "extension":
                owner = qualify.yeet_name(s.member.owner)
                if s.member.clash:
                    for mod in s.member.clash:
                        used.setdefault((mod, owner), set()).add(_ANY_CAT)
                else:
                    cat = s.member.ext.category if s.member.ext is not None else None
                    used.setdefault((s.member.module, owner), set()).add(cat)
        else:
            unresolved.add(s.selector)
    if world is not None:
        for sel in unresolved:
            for m, t in world.ext_selectors.get(sel, set()):
                used.setdefault((m, qualify.yeet_name(t)), set()).add(_ANY_CAT)
    return used


def _listed(names):
    return names[0] if len(names) == 1 else ", ".join(names[:-1]) + " and " + names[-1]


def unused_imports(build):
    """D12: the import entries each file doesn't use -> [ImportIssue], one per
    import statement, naming its unused entries; the hint is the statement
    without them, or to remove it. An entry is used when its name (or alias)
    appears in a type position of the file — the collector, before aliases
    are rewritten — or, for `Type+Category`, when a send reaches that
    namespace's extensions on Type or an unresolved send names one of their
    selectors."""
    world = getattr(build, "world", None)
    out = []
    for mod in build.modules:
        for fu in mod.files:
            used = getattr(fu, "used_types", None)
            if used is None:
                continue
            ext_used = _extensions_used(fu, world)
            statements = {}                  # a package-level import is expanded per module, same position
            for imp in fu.program.imports:
                statements.setdefault((imp.line, imp.col), []).append(imp)
            for _pos, imps in sorted(statements.items()):
                entries = sorted(((nm, imp) for imp in imps for nm in imp.names),
                                 key=lambda e: (e[0].line, e[0].col))
                unused = [(nm, imp) for nm, imp in entries if not _entry_used(nm, imp, used, ext_used, build.index)]
                if not unused:
                    continue
                gone = {id(nm) for nm, _ in unused}
                kept = [nm.text for nm, _ in entries if id(nm) not in gone]
                path = getattr(imps[0], "_from_package", None) or imps[0].path or imps[0].module
                names = [f"'{nm.text}'" for nm, _ in unused]
                verb = "is" if len(names) == 1 else "are"
                hint = f"write: import {path}: {', '.join(kept)};" if kept else "remove this import"
                out.append(ImportIssue(unused[0][1], f"{_listed(names)} {verb} imported but not used",
                                       hint=hint, name=unused[0][0]))
    return out


def _entry_used(nm, imp, used, ext_used, index):
    if nm.extensions:
        ns = imp.path or imp.module
        if ns not in index:
            return True
        cats = ext_used.get((ns, nm.name))
        return bool(cats) and (nm.category in cats or _ANY_CAT in cats)
    return (nm.alias or nm.name) in used
