"""qualify.py — Yeet-declared types carry their namespace (imports v0.14 M9; D13, steps 3-6c, 3-7a).

Every type that a package declares in Yeet source takes its namespace's C++
namespace, in its declaration and at every reference to it:

    app      ::Shop::Backend::Primary::Client   (its root + folder path, M2/M9)
    script   ::Main::Dog                     (the file's default root, M14)
    wad      ::Alice::Charts::Chart          (the wad's root + folder, contract R1)

The generated glue — `main()` and the test harness's TestMain — is the only
code in `::app` (GLUE); user declarations never go there. So a bare name is
always a registry type: one a manifest declares, or one of Yeet.Testing's
(whose classes keep their names and are emitted in ::Yeet::Testing). Codegen's
checks on bare names (`== "Label"`) then can't take the program's own Label
for UI's (L1).

The bindings canonicalise each file this way (imports design §7 step 5,
qualify_bound, step 3-7a): every type-name position becomes the type the
file's bindings say it names, so an alias canonicalises to the qualified type,
two namespaces may declare the same name (the two-backends case), and a namespace's own
type may shadow a prelude one. The receiver pass, the flatten and codegen then
key types by namespace and name. A build that wasn't bound is qualified at the
flatten from its namespaces' declarations (qualify_build, step 3-6c), and a
program codegen gets on its own as a script's (qualify_program).

Names Yeet code can see don't change: yeet_name() and yeet_text() give back
the Yeet name, for `typeName`, crash frames and messages.
"""

import re

try:
    from . import modpaths as _modpaths
except ImportError:
    import modpaths as _modpaths

APP = _modpaths.GLUE         # the generated glue's C++ namespace (`main`, TestMain; M9)
TESTING = "Yeet::Testing"    # Yeet.Testing's classes (D13)

_DECL_KINDS = ("ClassDecl", "EnumDecl", "ProtocolDecl")

# Every namespace a build or program has qualified types in, as C++ (`Shop::Backend`).
# yeet_text() strips a qualifier it knows about; the regex alone can't tell a
# namespace from a nested type name (`::Main::Shape::Tag`).
_known = set()


def namespace(kind, name):
    """The C++ namespace, without its leading `::`, of a namespace of the build:
    its dotted path with `::` (Shop.Backend.Primary -> Shop::Backend::Primary), for an
    app, a script and a wad alike (M9). `kind` is kept for callers' sake."""
    return name.replace(".", "::")


def qualified(ns, name):
    """`Shop::Backend`, `Client` -> `::Shop::Backend::Client`."""
    return f"::{ns}::{name}"


def is_qualified(name):
    return isinstance(name, str) and name.startswith("::")


def yeet_name(name):
    """A type's Yeet name: `::Shop::Client` -> `Client`; a bare name as it is."""
    return name.rsplit("::", 1)[1] if is_qualified(name) else name


def namespace_of(name):
    """`::Alice::Charts::Chart` -> `Alice::Charts`; None for a bare name."""
    return name[2:].rsplit("::", 1)[0] if is_qualified(name) else None


def dotted(ns):
    """`Shop::Backend` -> `Shop.Backend` (a namespace's import path)."""
    return ns.replace("::", ".")


def register(ns):
    """Make yeet_text() recognise `ns` (C++ form) as a namespace."""
    if ns:
        _known.add(ns)


# A namespace qualifier before a type name: one or more capitalised segments
# (`::Main::`, `::Shop::Backend::`, `::Yeet::Graphics::UI::`) or the glue's `::app::`.
# The segments are namespace names, which are capitalised by rule (modpaths); the
# type name after them is any name — a class may be `thing` (: the
# lookahead used to demand a capital, so a lower-case type kept its `::Main::`
# in every message).
_QUALIFIER = re.compile(r"::((?:app|[A-Z][A-Za-z0-9]*)(?:::[A-Z][A-Za-z0-9]*)*)::(?=[A-Za-z_])")


def _strip(m):
    q = m.group(1)
    if q in _known or q == APP or q == TESTING:
        return ""
    # Not a namespace we were told about: the longest known prefix, else the
    # whole qualifier (a wad's path, say, in a test that never registered it).
    segs = q.split("::")
    for cut in range(len(segs) - 1, 0, -1):
        pre = "::".join(segs[:cut])
        if pre in _known:
            return "::".join(segs[cut:]) + "::"
    return ""


def yeet_text(text):
    """`text` with every namespace qualifier dropped, so the types it names read
    as Yeet code writes them (`::Shop::Label` -> `Label`)."""
    return _QUALIFIER.sub(_strip, text) if isinstance(text, str) else text


def qualify_bound(build):
    """Canonicalise every file of a bound build (bindings.bind_build): each
    type-name position, as written, becomes what the file's bindings say it
    names. A type a package of the build declares in Yeet source is written
    with its namespace (`::Shop::Client`); anything else, a registry type,
    by its canonical name (an alias of UI's Label is `Label`). Each class,
    enum and protocol is tagged with its namespace (`_cpp_ns`)."""
    for mod in build.modules:
        ns = namespace(mod.kind, mod.name)
        register(ns)
        for fu in mod.files:
            bindings = getattr(fu, "bindings", None)
            if bindings is None:
                continue
            names = {}
            for local, b in bindings.items():
                spelt = _spelling(b, build.index)
                if spelt != local:
                    names[local] = spelt
            rename(fu.program.declarations, names)
            tag(fu.program.declarations, ns)


def _spelling(b, index):
    """How a binding's type is written from here on: with its namespace if a
    package of the build declares it in Yeet source, else canonical."""
    if b.source in ("file", "import", "legacy") and b.module in index:
        return qualified(namespace(None, b.module), b.name)
    return b.name


def _declared(mod):
    """The names a namespace declares in Yeet source (classes, enums, protocols)."""
    return {d.name for fu in mod.files for d in fu.program.declarations
            if type(d).__name__ in _DECL_KINDS and getattr(d, "name", None)}


def qualify_build(build):
    """Give every type each namespace of `build` declares its namespace, in
    every file of the build: the declarations and each file's references, as
    the file's bindings resolve them (its own namespace's types, and those it
    imports). For a build the bindings didn't canonicalise (qualify_bound);
    each class, enum and protocol is tagged with its namespace (`_cpp_ns`).
    Running it again, or after qualify_bound, changes nothing."""
    declared = {}                    # namespace -> {name: qualified name}
    for mod in build.modules:
        ns = namespace(mod.kind, mod.name)
        register(ns)
        own = declared.setdefault(mod.name, {})
        for fu in mod.files:
            for d in fu.program.declarations:
                n = getattr(d, "name", None)
                if type(d).__name__ in _DECL_KINDS and n and not is_qualified(n):
                    own[n] = qualified(ns, n)
    for mod in build.modules:
        for fu in mod.files:
            names = dict(declared[mod.name])
            for b in (getattr(fu, "bindings", None) or {}).values():
                if b.source == "import" and b.module in declared and b.name in declared[b.module]:
                    names.setdefault(b.name, declared[b.module][b.name])
            for imp in fu.program.imports:
                # an unbound build: a named import from another namespace of the build
                src = imp.path or imp.module
                if src in declared:
                    for nm in imp.names:
                        if not nm.extensions and nm.name in declared[src]:
                            names.setdefault(nm.alias or nm.name, declared[src][nm.name])
            rename(fu.program.declarations, names)
            tag(fu.program.declarations, namespace(mod.kind, mod.name))


def qualify_program(program, ns=_modpaths.SCRIPT_ROOT):
    """Qualify a program that didn't come through the resolver's flatten (a
    file parsed on its own, as tests and tools hand codegen): each type it
    declares is the script's (`::Main::X`), except those already tagged
    (Yeet.Testing's)."""
    ns = namespace(None, ns)
    register(ns)
    names = {}
    for d in program.declarations:
        n = getattr(d, "name", None)
        if type(d).__name__ in _DECL_KINDS and n and not is_qualified(n) \
                and getattr(d, "_cpp_ns", None) is None:
            names[n] = qualified(ns, n)
    mine = [d for d in program.declarations if getattr(d, "_cpp_ns", None) is None]
    rename(mine, names)
    tag(mine, ns)


def tag(decls, ns):
    """Record the C++ namespace of each class, enum, protocol and `extend`
    block in `decls` that doesn't have one (an extension's functions are
    declared in its namespace, step 3-7b)."""
    register(ns)
    for d in decls:
        if type(d).__name__ in _DECL_KINDS + ("ExtendDecl",) and getattr(d, "_cpp_ns", None) is None:
            d._cpp_ns = ns


def rename(decls, names):
    """Rewrite every type-name position in `decls` through `names` (a bare
    name -> its qualified one): the declarations' own names, annotations
    (element types included), superclasses, protocols, extension targets,
    catch clauses, enum literals and patterns, and type references. A name
    the member binds as a value (`const COLS = 3;`) is an IdentifierExpr where
    it is used as one (resolve_names.py) and is never renamed, whatever a type
    of the same spelling is called."""
    if not names:
        return

    def fix(v):
        return names.get(v, v) if isinstance(v, str) else v

    def walk(node):
        if isinstance(node, (list, tuple)):
            for e in node:
                walk(e)
            return
        if not hasattr(node, "__dataclass_fields__"):
            return
        cls = type(node).__name__
        if cls == "TypeAnnotation":
            node.name = fix(node.name)
            node.element_type = fix(node.element_type)
        elif cls == "TypeRefExpr":
            node.name = fix(node.name)
        elif cls == "CatchClause":
            node.exception_type = fix(node.exception_type)
        elif cls in ("EnumLiteral", "EnumPattern"):
            node.type_name = fix(node.type_name)
        elif cls == "ClassDecl":
            node.name = fix(node.name)
            node.superclass = fix(node.superclass)
            node.protocols = [fix(p) for p in (node.protocols or [])]
        elif cls in ("EnumDecl", "ProtocolDecl"):
            node.name = fix(node.name)
        elif cls == "ExtendDecl":
            node.target = fix(node.target)
            node.protocols = [fix(p) for p in (node.protocols or [])]
        for f in node.__dataclass_fields__:
            walk(getattr(node, f, None))

    walk(decls)
