"""
Semantic analysis — a validation pass that runs AFTER parsing and type
registration but BEFORE any C++ is emitted.

Purpose: catch mistakes that are syntactically valid (so the lexer and parser
accept them) but semantically wrong, and report them in Yeet source terms with
the offending node's own line/col. Without this pass these errors slip through
codegen unchecked and only surface as g++ diagnostics about the *generated* C++
(e.g. "base operand of '->' is not a pointer" for a message sent to null), which
leak C++ concepts the user never wrote.

Each violation is raised as a CodeGenError carrying (line, col), so it flows
through the same source-annotated error box as parse and codegen errors.

This pass is intentionally incremental. It currently checks:
  - message sends to the `null` literal (an invalid receiver)
  - a property and a method of one class (or its ancestors) that would share a
    C++ member name (issue 2.24)
  - a non-void method that can reach the end without returning a value (A9):
    warning in a debug build, hard error in a release build
  - the readonly / const property rules
    (A method that omits its return type entirely is now rejected earlier, by
    the parser — only constructors (`- init…`) may omit it.)
Planned next (the symbol tables it needs already exist on the codegen):
  - unknown selector on a known user class
  - argument-count (arity) mismatch on a known user class
"""

import dataclasses
import re
import sys

from .ast_nodes import (ASTNode, InitDecl, TypeAnnotation, MessageSend, NullLiteral, ClassDecl, PropertyDecl,
                        MethodDecl, VisibilityBlock, WeakBlock, StrongBlock, ComputedPropertyDecl,
                        ExtendDecl, EnumDecl, TypeRefExpr, DotAccess, BinaryOp, UnaryOp, MessagePart)
from .codegen_core import CodeGenError, _block_always_terminates
from .codegen_readonly import check_readonly, check_definite_assignment, check_extension_visibility
from .qualify import yeet_text
from . import resolve_names as _resolve_names


def walk(node):
    """Yield `node` and every ASTNode descendant, depth-first.

    Children are discovered generically by walking dataclass fields. We recurse
    through *any* dataclass, not just ASTNode subclasses, because some wrappers
    (e.g. MessagePart, MethodParam) are plain dataclasses that nonetheless hold
    child expressions — a message send's argument lives on MessagePart.argument.
    Non-dataclass values (ints, strings, line/col) are ignored; lists and tuples
    are traversed element-wise. The AST is a tree, so no cycle guard is needed.
    """
    if dataclasses.is_dataclass(node) and not isinstance(node, type):
        yield node
        for f in dataclasses.fields(node):
            yield from walk(getattr(node, f.name, None))
    elif isinstance(node, (list, tuple)):
        for item in node:
            yield from walk(item)


def _selector_label(msg: MessageSend) -> str:
    """Human-readable selector for an error message, e.g. 'formatWith:' or 'bark'."""
    segments = [p.selector for p in msg.parts if p.selector]
    if not segments:
        return "a message"
    has_args = any(p.argument is not None for p in msg.parts)
    name = ":".join(segments) + (":" if has_args else "")
    return f"'{name}'"


def _check_message_send(msg: MessageSend) -> None:
    # Invalid receiver: you cannot send a message to null. Codegen would lower
    # this to `nullptr->method(...)`, which g++ rejects in its own terms.
    if isinstance(msg.receiver, NullLiteral):
        raise CodeGenError(
            f"Cannot send {_selector_label(msg)} to null — null is not an object",
            getattr(msg, "line", 0),
            getattr(msg, "col", 0),
        )


def _flat_members(decl):
    for m in decl.members:
        if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
            for sub in m.members:
                if isinstance(sub, (WeakBlock, StrongBlock)):
                    yield from sub.members
                else:
                    yield sub
        else:
            yield m


def _check_member_name_clash(codegen, decl: ClassDecl) -> None:
    """A property and a method become members of one C++ class, so they can't
    share a name: `String mode;` with `- (void) mode:(String)m` would be both a
    data member and a function `mode`. g++ rejects it in its own terms
    ("conflicts with a previous declaration"), so report it here. Ancestors
    count too: a subclass member hides the inherited one."""
    chain = []
    cur = decl
    while cur is not None:
        chain.append(cur)
        cur = codegen.classes.get(cur.superclass) if cur.superclass else None
    props = {}
    methods = {}
    for cls in chain:
        cls_meta = codegen._class_uses_metaclass(cls)
        for m in _flat_members(cls):
            if isinstance(m, PropertyDecl):
                props.setdefault(m.name, (cls, m))
            elif isinstance(m, MethodDecl):
                if m.is_class_method and cls_meta:
                    continue    # lives on the metaclass, not the class
                cpp = codegen.method_cpp_name(m.selector_parts)
                methods.setdefault(cpp, (cls, m))
    for name, (mcls, m) in methods.items():
        if name not in props:
            continue
        pcls, p = props[name]
        if mcls is not decl and pcls is not decl:
            continue    # reported on the class that declares one of them
        sel = ":".join(m.selector_parts) + (":" if m.params else "")
        where_p = "" if pcls is decl else f" (inherited from {pcls.name})"
        where_m = "" if mcls is decl else f" (inherited from {mcls.name})"
        node = m if mcls is decl else p
        raise CodeGenError(
            f"Class {decl.name} has a property '{p.name}'{where_p} and a method "
            f"'{sel}'{where_m}, which would share the C++ member name '{name}'. "
            f"Rename one of them (for example the method to 'set{name[:1].upper()}{name[1:]}:' "
            f"or 'use{name[:1].upper()}{name[1:]}:').",
            getattr(node, "line", 0), getattr(node, "col", 0))


def _check_duplicate_members(codegen, decl) -> None:
    """One class (or enum) cannot declare the same property twice, or two methods with
    the same selector. Yeet has no method overloading (design "No method overloading",
    ): a selector names one method, whatever its parameter types — which is
    why DataTree has `stringAt:` / `intAt:` rather than one `at:` per type. A class
    method and an instance method are different receivers and may share a selector.
    (/44: these passed the check and the C++ compiler said "cannot be overloaded
    with" / "redeclaration of" — or, for parameters of two classes, silently overloaded.)"""
    import os
    if os.environ.get("YEET_N3_OFF"):
        return
    props, methods = {}, {}
    _kind = "Enum" if isinstance(decl, EnumDecl) else "Class"
    for m in (_flat_members(decl) if hasattr(decl, "members") else (getattr(decl, "methods", None) or ())):
        if isinstance(m, PropertyDecl):
            first = props.setdefault(m.name, m)
            if first is not m:
                raise CodeGenError(
                    f"{_kind} {decl.name} declares the property '{m.name}' twice "
                    f"(first on line {getattr(first, 'line', '?')})",
                    getattr(m, "line", 0), getattr(m, "col", 0),
                    hint="remove one declaration, or rename it")
        elif isinstance(m, (MethodDecl, InitDecl)):
            params = m.params or []
            key = (bool(getattr(m, "is_class_method", False)), tuple(m.selector_parts), bool(params))
            first = methods.setdefault(key, m)
            if first is not m:
                sel = ":".join(m.selector_parts) + (":" if params else "")
                _same = ([getattr(q.type_annotation, "name", "") for q in params]
                         == [getattr(q.type_annotation, "name", "") for q in (first.params or [])])
                raise CodeGenError(
                    f"{_kind} {decl.name} declares the method '{sel}' twice"
                    f" (first on line {getattr(first, 'line', '?')})",
                    getattr(m, "line", 0), getattr(m, "col", 0),
                    hint="remove one declaration, or rename it" if _same else
                         "Yeet has no method overloading: a selector names one method, whatever "
                         "its parameter types — give the second its own name")


_PRIMITIVE_TYPE_NAMES = frozenset({
    "Int", "Float", "Bool", "String", "void", "Bytes", "Duration", "Date",
})


def _is_descendant(codegen, sub: str, anc: str) -> bool:
    """True if class `sub` is `anc` or descends from it via the source class chain."""
    t = sub
    seen = set()
    while t and t not in seen:
        if t == anc:
            return True
        seen.add(t)
        cls = codegen.classes.get(t)
        t = cls.superclass if cls else None
    return False


def _override_types_related(codegen, a, b) -> bool:
    """Whether two declared types are compatible for an override: the same type,
    or one a subclass of the other (a covariant return / contravariant parameter
    — the deliberate-refinement direction). Only a pair of *unrelated* types
    (String vs Int, Int vs a class, two classes with no ancestry) is a real
    override mismatch. A protocol / enum / stdlib / unknown name on either side is
    treated as related, so the check never guesses about types it can't resolve."""
    an = getattr(a, "name", None) if a is not None else "void"
    bn = getattr(b, "name", None) if b is not None else "void"
    if an == bn:
        return True
    if an in _PRIMITIVE_TYPE_NAMES or bn in _PRIMITIVE_TYPE_NAMES:
        return False   # one side is a primitive/void and the names differ: unrelated
    if an not in codegen.classes or bn not in codegen.classes:
        return True    # a protocol / stdlib / enum on one side — don't guess
    return _is_descendant(codegen, an, bn) or _is_descendant(codegen, bn, an)


def _ancestor_method(codegen, superclass, selector_key):
    """(ancestor_name, MethodDecl) for the nearest source ancestor that defines the
    instance method `selector_key`, or (None, None)."""
    t = superclass
    seen = set()
    while t and t in codegen.classes and t not in seen:
        seen.add(t)
        for am in _flat_members(codegen.classes[t]):
            if (isinstance(am, MethodDecl) and not am.is_class_method
                    and "_".join(am.selector_parts) == selector_key):
                return t, am
        t = codegen.classes[t].superclass
    return None, None


def _check_override_signatures(codegen, program) -> None:
    """An override must keep a signature compatible with the method it overrides.
    A declared type on a polymorphic call (`Animal a = [Dog init]; [a speak]`) is
    a promise the compiler must keep; before this check `class Dog : Animal {
    - (Int) speak }` over `- (String) speak` compiled and only failed at run time
    ("Value: expected String, found Int")."""
    for decl in program.declarations:
        if not isinstance(decl, ClassDecl) or not decl.superclass:
            continue
        for m in _flat_members(decl):
            if not isinstance(m, MethodDecl) or m.is_class_method:
                continue
            sel = "_".join(m.selector_parts)
            anc_name, anc = _ancestor_method(codegen, decl.superclass, sel)
            if anc is None:
                continue
            label = ":".join(m.selector_parts) + (":" if m.params else "")
            if not _override_types_related(codegen, m.return_type, anc.return_type):
                _rn = getattr(m.return_type, "name", None) or "void"
                _an = getattr(anc.return_type, "name", None) or "void"
                raise CodeGenError(
                    f"{decl.name}.{label} overrides {anc_name}.{label} but returns "
                    f"{_rn}, not {_an}. An override must return the same type (or a "
                    f"subclass) — a mismatch breaks a declared-type call on the base "
                    f"and only fails at run time.",
                    getattr(m, "line", 0), getattr(m, "col", 0))
            if len(m.params) == len(anc.params):
                for mp, ap in zip(m.params, anc.params):
                    if not _override_types_related(
                            codegen, getattr(mp, "type_annotation", None),
                            getattr(ap, "type_annotation", None)):
                        _mn = getattr(getattr(mp, "type_annotation", None), "name", None) or "?"
                        _an2 = getattr(getattr(ap, "type_annotation", None), "name", None) or "?"
                        raise CodeGenError(
                            f"{decl.name}.{label} overrides {anc_name}.{label} but "
                            f"parameter '{mp.name}' is {_mn}, not {_an2}. An override "
                            f"must keep each parameter's declared type.",
                            getattr(m, "line", 0), getattr(m, "col", 0))


def _iter_methods(program):
    """Yield (owner_name, MethodDecl) across the program's methods — class,
    extension and enum methods. Constructors are InitDecl (a separate node), so
    they never appear here."""
    def flat(members):
        for m in members or []:
            if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
                yield from flat(getattr(m, "members", []))
            else:
                yield m
    for decl in program.declarations:
        if isinstance(decl, ClassDecl):
            for m in flat(decl.members):
                if isinstance(m, MethodDecl):
                    yield (decl.name, m)
        elif isinstance(decl, ExtendDecl):
            for m in getattr(decl, "members", []):
                if isinstance(m, MethodDecl):
                    yield (decl.target, m)
        elif isinstance(decl, EnumDecl):
            for m in getattr(decl, "methods", []):
                if isinstance(m, MethodDecl):
                    yield (decl.name, m)


def _iter_computed_getters(program):
    """Yield (owner_name, ComputedPropertyDecl) for every computed property in a
    class whose getter has a body. A computed property is always typed, so its
    getter must return a value — the same termination requirement a non-void
    method has. A set-only property (no `get`) parses to an empty `getter`
    list, indistinguishable from `get { }`, so a getter with no statements is
    skipped rather than risk flagging a set-only property."""
    def flat(members):
        for m in members or []:
            if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
                yield from flat(getattr(m, "members", []))
            else:
                yield m
    for decl in program.declarations:
        if isinstance(decl, ClassDecl):
            for m in flat(decl.members):
                if isinstance(m, ComputedPropertyDecl) and getattr(m, "getter", None):
                    yield (decl.name, m)


def _class_provides(codegen, class_name: str, pm: MethodDecl) -> bool:
    """Whether `class_name` (or a superclass, or an `extend` block on either) has a
    method with the protocol method's selector and side (`-`/`+`), looking inside
    private/protected blocks too."""
    sel = "_".join(pm.selector_parts)
    t = class_name
    seen = set()
    while t and t in codegen.classes and t not in seen:
        seen.add(t)
        for mem in _flat_members(codegen.classes[t]):
            if isinstance(mem, MethodDecl) and "_".join(mem.selector_parts) == sel \
                    and bool(mem.is_class_method) == bool(pm.is_class_method):
                return True
        for (_ns, tt, s) in getattr(codegen, "_extensions", {}):
            if tt == t and s == sel:
                return True
        t = codegen.classes[t].superclass
    return False


def _class_method_for(codegen, class_name: str, pm: MethodDecl):
    """The method declaration `class_name` (or a superclass) provides for the protocol
    method `pm`, or None (missing, or provided by an `extend` block)."""
    sel = "_".join(pm.selector_parts)
    t, seen = class_name, set()
    while t and t in codegen.classes and t not in seen:
        seen.add(t)
        for mem in _flat_members(codegen.classes[t]):
            if isinstance(mem, MethodDecl) and "_".join(mem.selector_parts) == sel \
                    and bool(mem.is_class_method) == bool(pm.is_class_method):
                return mem
        t = codegen.classes[t].superclass
    return None


_COLLECTION_TYPE_NAMES = frozenset({"Array", "Map", "Set"})


def _proto_types_related(codegen, a, b) -> bool:
    """_override_types_related, and a collection against anything of another name is
    unrelated too (Map vs Float, Array vs a class)."""
    an = getattr(a, "name", None) if a is not None else "void"
    bn = getattr(b, "name", None) if b is not None else "void"
    if an != bn and (an in _COLLECTION_TYPE_NAMES or bn in _COLLECTION_TYPE_NAMES):
        return False
    return _override_types_related(codegen, a, b)


def _check_protocol_conformance(codegen, program) -> None:
    """: a class that declares `<P>` must implement every method P lists
    (itself, through a superclass, or through an `extend` block). This used to be
    left to C++ — the protocol is a pure-virtual base — so a missing method failed in
    g++ as `invalid new-expression of abstract class type` under a libstdc++
    template trace the error translator could not read. Same rule the `extend X <P>`
    blocks already get in _register_extensions, now for the class declaration."""
    for decl in program.declarations:
        if not isinstance(decl, ClassDecl) or not decl.protocols:
            continue
        for proto in decl.protocols:
            pdecl = codegen.protocols.get(proto)
            if pdecl is None:
                continue   # an unknown protocol name is reported by the import/binding pass
            # what the class provides must have the protocol's types: `- (Map) area`
            # for a protocol's `- (Float) area` went to C++ ("virtual function cannot have
            # deduced return type"). The override rule: the same type, or a subclass.
            import os as _os
            for pm in (pdecl.methods if not _os.environ.get("YEET_N3_OFF") else ()):
                impl = _class_method_for(codegen, decl.name, pm)
                if impl is None:
                    continue
                label = ":".join(pm.selector_parts) + (":" if pm.params else "")
                bad = None
                if not _proto_types_related(codegen, impl.return_type, pm.return_type):
                    bad = (f"returns {getattr(impl.return_type, 'name', None) or 'void'}, and '{proto}' "
                           f"declares it as returning {getattr(pm.return_type, 'name', None) or 'void'}")
                elif len(impl.params) == len(pm.params):
                    for ip, pp in zip(impl.params, pm.params):
                        if not _proto_types_related(codegen, getattr(ip, "type_annotation", None),
                                                    getattr(pp, "type_annotation", None)):
                            bad = (f"takes '{ip.name}' as {getattr(getattr(ip, 'type_annotation', None), 'name', None) or '?'}, "
                                   f"and '{proto}' declares that parameter as "
                                   f"{getattr(getattr(pp, 'type_annotation', None), 'name', None) or '?'}")
                            break
                if bad:
                    if _os.environ.get("YEET_N3_REPORT"):
                        with open(_os.environ["YEET_N3_REPORT"], "a") as _lf:
                            _lf.write("%s\t%s\tPROTO %s %s\n" % (decl.name, getattr(impl, "line", ""), label, bad))
                        continue
                    raise CodeGenError(
                        f"'{label}' in class '{decl.name}' {bad}",
                        getattr(impl, "line", None), getattr(impl, "col", None),
                        hint=f"a class that conforms to '{proto}' implements its methods with the types the protocol declares")
            missing = [pm for pm in pdecl.methods if not _class_provides(codegen, decl.name, pm)]
            if missing:
                def _ty(t):
                    if t is None:
                        return "void"
                    base = yeet_text(t.name)
                    if getattr(t, "element_type", "") and not getattr(t, "is_do", False):
                        base += "#" + yeet_text(t.element_type)
                    if getattr(t, "is_do", False):
                        base = (yeet_text(t.element_type) + " Do") if t.element_type else "Do"
                    return base + ("?" if getattr(t, "nullable", False) else "")
                def _sig(m):
                    side = "+" if m.is_class_method else "-"
                    rt = _ty(m.return_type)
                    if not m.params:
                        return f"{side} ({rt}) {m.selector_parts[0]}"
                    parts = []
                    for i, part in enumerate(m.selector_parts):
                        prm = m.params[i] if i < len(m.params) else None
                        ptype = _ty(prm.type_annotation) if prm is not None else "?"
                        pname = (prm.name if prm is not None and prm.name else "arg")
                        parts.append(f"{part}:({ptype}){pname}")
                    return f"{side} ({rt}) " + " ".join(parts)
                names = ", ".join("'" + ":".join(m.selector_parts) + (":" if m.params else "") + "'" for m in missing)
                raise CodeGenError(
                    f"class '{decl.name}' declares conformance to '{proto}' but does not implement "
                    f"{names}" + ("" if len(missing) == 1 else f" ({len(missing)} methods)"),
                    getattr(decl, "line", None), getattr(decl, "col", None),
                    hint="add to the class body:\n" + "\n".join(f"    {_sig(m)} {{ ... }}" for m in missing))


def _is_entry_main(m) -> bool:
    """The entry point `+ main` — governed by the main-wrapper's own checks, so
    the general method checks skip it to avoid double-reporting."""
    return m.is_class_method and m.selector_parts == ["main"] and not m.params


def _check_method_returns(codegen, program) -> None:
    """A method that DECLARES a non-void return type but can reach the end
    without returning a value compiles to a C++ function that falls off the
    end — undefined behaviour, a crash at runtime (the same failure the entry
    point `+ (Int) main` is already guarded against). Flag it here.

    Debug builds warn (so work-in-progress still compiles and runs); release
    builds reject it, mirroring how unused imports are handled (D12). The entry
    point `main` is excluded — it has its own dedicated, always-on check in the
    main-wrapper, so letting it through here would double-report it."""
    release = getattr(codegen, "_release_build", False)
    for owner, m in _iter_methods(program):
        rt = m.return_type
        # Void (explicit or implicit) may fall through; a bodyless declaration
        # has nothing to analyse.
        if rt is None or getattr(rt, "name", None) == "void":
            continue
        # `not m.body` also skipped an EMPTY body (`{ }`, which parses
        # to []), so `- (Int) f { }` fell off the end with no warning/error and crashed
        # (SIGILL debug / SIGSEGV release). Only a truly body-less node (never produced for
        # a class/extend/enum method — those always carry a block) has nothing to analyse;
        # an empty block most certainly can reach the end.
        if m.body is None:
            continue
        # The entry point is governed by the main-wrapper's own check.
        if _is_entry_main(m):
            continue
        if _block_always_terminates(m.body):
            continue
        sel = ":".join(m.selector_parts) + (":" if m.params else "")
        disp = ("+ " if m.is_class_method else "- ") + f"({getattr(rt, 'name', '?')}) " + sel
        line = getattr(m, "line", None)
        if release:
            raise CodeGenError(
                f"method `{disp}` on {owner} declares a return type but can "
                f"reach the end without returning a value — that compiles to "
                f"undefined behaviour (a crash at runtime). Add an explicit "
                f"`return <value>;` so every path returns.",
                line, getattr(m, "col", None))
        else:
            loc = f" (line {line})" if line else ""
            # yeet_text de-qualifies names (`::app::Calc` -> `Calc`) the same way
            # CodeGenError does, so the warning reads in Yeet terms.
            print(yeet_text(
                f"  warning: {owner} method `{disp}`{loc} can reach the end "
                f"without returning a value — undefined behaviour at runtime "
                f"(an error in a release build). Add an explicit `return "
                f"<value>;` on every path."),
                file=sys.stderr)

    # a computed property's getter is non-void (the property is
    # typed), so it falls off the end into undefined behaviour exactly as a method
    # does. The method loop above does not reach getters — a ComputedPropertyDecl
    # is not a MethodDecl — so they went unchecked and a getter with a path that
    # returned nothing crashed (SIGILL debug) or returned a garbage value (release).
    for owner, cp in _iter_computed_getters(program):
        if _block_always_terminates(cp.getter):
            continue
        rt = getattr(cp, "type_annotation", None)
        line = getattr(cp, "line", None)
        disp = f"computed ({getattr(rt, 'name', '?')}) {cp.name}"
        if release:
            raise CodeGenError(
                f"the getter of `{disp}` on {owner} can reach its end without "
                f"returning a value — that compiles to undefined behaviour (a "
                f"crash at runtime). Add an explicit `return <value>;` so every "
                f"path of the getter returns.",
                line, getattr(cp, "col", None))
        else:
            loc = f" (line {line})" if line else ""
            print(yeet_text(
                f"  warning: {owner} property `{disp}`{loc} has a getter that "
                f"can reach its end without returning a value — undefined "
                f"behaviour at runtime (an error in a release build). Add an "
                f"explicit `return <value>;` on every path of the getter."),
                file=sys.stderr)


def _check_inheritance_acyclic(codegen, program) -> None:
    """: `class A : A { }` (and `A : B`, `B : A`) made every
    superclass-chain walk — the first being _check_member_name_clash — loop forever,
    hanging `yeet check` / `yeet watch` and growing memory without bound. A cyclic
    hierarchy is invalid, so reject it here, before any walk runs."""
    for decl in program.declarations:
        if not isinstance(decl, ClassDecl) or not decl.superclass:
            continue
        seen = [decl.name]
        cur = codegen.classes.get(decl.superclass) if decl.superclass else None
        while cur is not None:
            if cur.name in seen:
                # Found a cycle reachable from this class. Report it on the class the
                # user wrote, naming the loop.
                if cur.name == decl.name:
                    cycle = " → ".join(seen + [cur.name])
                    raise CodeGenError(
                        f"class '{decl.name}' is part of an inheritance cycle "
                        f"({cycle}) — a class cannot be its own ancestor.",
                        getattr(decl, "line", None), getattr(decl, "col", None))
                break   # a cycle not through decl itself is reported on its own class
            seen.append(cur.name)
            cur = codegen.classes.get(cur.superclass) if cur.superclass else None


def _check_type_names(codegen, program) -> None:
    """Every type a program names in a declaration exists. (: `Nope x = [Nope
    init];` passed the check and the C++ compiler said "'Nope' was not declared in this
    scope".) A name exists when it is a built-in, a class / enum / protocol of the
    program or of an imported wad, or a native type some manifest declares."""
    import os, difflib
    if os.environ.get("YEET_N3_OFF"):
        return
    known_extra = {"Array", "Map", "Set", "Value", "Self", "Type", "Class", "Closure", "Block", "Bytes", "Entry",
                   # Yeet.Testing's types exist only in a test build; naming one elsewhere has its
                   # own diagnostic (it points at `yeet test`), which this check must not pre-empt.
                   "YeetTest", "YeetTestRunner", "TestFailure", "TestSkipped"}

    def known(name):
        if not name or name in codegen._ANY_TYPES or name in known_extra:
            return True
        short = name.split("::")[-1]
        if codegen._type_kind(name) is not None or codegen._type_kind(short) is not None:
            return True
        # a native name with no `types` entry: a protocol or static class a manifest exports
        # (Equatable, Math, Payload), or a C++ base class in a member table (UIContainerBase)
        reg = getattr(codegen, "_bandolier", None)
        if reg is None:
            return True                                   # no registry: nothing to judge by
        return (short in reg.exported_names or short in reg.routing
                or any(short in tbl for tbl in reg.members.values())
                or short in getattr(codegen, "RUNTIME_EXCEPTION_CLASSES", ())
                or short in ("YTObject", "Equatable", "Console"))

    def candidates():
        return _resolve_names.type_candidates(codegen)

    def judge(nm, where, decl, what="a type this program knows"):
        if known(nm):
            return
        shown = yeet_text(nm)
        near = difflib.get_close_matches(shown, sorted(candidates()), n=1, cutoff=0.7)
        msg = f"'{shown}' is not {what}"
        hint = (f"did you mean '{near[0]}'?" if near else
                "declare the class, or import the module that provides it")
        if os.environ.get("YEET_N3_REPORT"):
            with open(os.environ["YEET_N3_REPORT"], "a") as _lf:
                _lf.write("%s\t%s\tTYPE %s | %s\n" % (getattr(decl, "name", ""), getattr(where, "line", ""), msg, hint))
            return
        raise CodeGenError(msg, getattr(where, "line", None), getattr(where, "col", None), hint=hint)

    # Every position that is a type by grammar is judged — a declared type, and
    # a superclass, a conformance list, an `extend` target, a `catch:(T)`, and
    # the enum of a literal or of a `Type.case` arm. A wrong name in any of the last five
    # used to reach the C++ compiler ("expected class-name before '{' token", "'Nope' does
    # not name a type"). The name is judged as written, whatever its case.
    for decl in program.declarations:
        if isinstance(decl, ClassDecl):
            if decl.superclass:
                judge(decl.superclass, decl, decl)
            for p in decl.protocols or []:
                judge(p, decl, decl)
        elif type(decl).__name__ == "ExtendDecl":
            judge(decl.target, decl, decl)
            for p in decl.protocols or []:
                judge(p, decl, decl)
        for node in walk(decl):
            kind = type(node).__name__
            if kind == "CatchClause":
                judge(node.exception_type, node, decl)
                continue
            if kind in ("EnumLiteral", "EnumPattern"):
                if node.type_name:
                    judge(node.type_name, node, decl)
                continue
            if not isinstance(node, TypeAnnotation):
                continue
            names = [node.name] + [p for p in re.split(r"[#,<>\s?]+", getattr(node, "element_type", "") or "") if p]
            for nm in names:
                if nm.split("::")[-1] == "TypeRef":
                    _refuse_typeref(node)
                judge(nm, node, decl)


def _refuse_typeref(node) -> None:
    """L3: TypeRef is not a type a program declares. A class name IS a
    TypeRef, in the one place a type is a value: the type slot of a typed collection's
    constructor (`[Array initWithType:Dog]`). A TypeRef local, parameter, property, return,
    element or closure binding could never hold anything (a String is refused, and a type
    name anywhere else is "a type, not a value"), so declaring one is refused where it is
    written. `@(TypeRef)x` compiled only because a closure's binding type went unchecked."""
    raise CodeGenError(
        "'TypeRef' is not a type a program declares: a class name is a TypeRef only where a "
        "type is asked for, in a typed collection's constructor",
        getattr(node, "line", None), getattr(node, "col", None),
        hint="pass the class name itself there — [Array initWithType:Dog] — or declare the "
             "element's own type (an `@(Dog)d` binding, an `Array#Dog` local)")


def _check_empty_catches(codegen, program) -> None:
    """Strict catch (C05.1): a catch clause whose body is empty swallows the error
    with no trace — the one way left to drop an error silently, since an uncaught
    throw ends the program loudly and the optional channel is already enforced.

    Only the EMPTY body is rejected (a comment is not a statement, so a
    comment-only body is empty). A body with any statement is the author's
    handling: it need not mention the error — "it failed, do this instead" is a
    legitimate handler. On by default; YEET_STRICT_CATCH=0 turns the check off for
    the whole build. There is no per-site ignore marker, by design."""
    if not getattr(codegen, '_strict_catch', True):
        return
    for decl in program.declarations:
        src = getattr(decl, '_source_file', None)
        for node in walk(decl):
            if type(node).__name__ != "CatchClause" or node.body:
                continue
            if src:
                # the error box names the file the clause is in (a merged build)
                codegen.current_source_file = src
            b, t = node.binding, node.exception_type
            art = "an" if t[:1] in "AEIOUaeiou" else "a"
            raise CodeGenError(
                f"this `catch:({t}){b}` has an empty body, so {art} {t} thrown in the `try` "
                f"disappears without a trace. A catch must do something",
                getattr(node, "line", 0), getattr(node, "col", 0),
                hint=(f"handle it (log {b}.message, set a flag, return a fallback), or re-throw "
                      f"with `throw {b};` — or delete the try/catch to let the error propagate. "
                      f"(YEET_STRICT_CATCH=0 turns this check off for the build.)"))


# ── a type name where a value is needed ─────────────────
#
# A bare name that is no value in scope is a type (resolve_names.py). A type is a value in
# exactly two places: the receiver of a class-level send or a `Type.NAME` read, and the type
# slots of a typed collection's constructor (`[Array initWithType:T]`, `[Set initWithType:T]`,
# `[Map initWithKeys:String withValues:V]`). Anywhere else it used to be emitted as the bare
# C++ name and the build failed in g++ ("'String' was not declared in this scope") — only an
# operand of a binary or unary operator was refused (codegen_expressions.py). Since the
# grammar change a mis-cased local (`Name` for `name`, when a type `Name` exists)
# lands here, so it has to be one rule over every position, not one check per operator.

_TYPE_SLOT_SELECTORS = frozenset({"initWithType", "initWithKeys", "withValues"})
_TYPE_SLOT_RECEIVERS = frozenset({"Array", "Set", "Map"})
# The built-in value types: no class constants, and their routing says which selectors are
# class-level (`form: static`) and which belong to a value (`form: value`).
_VALUE_TYPE_NAMES = ("String", "Int", "Float", "Bool", "Array", "Map", "Set", "Bytes")

_TYPE_AS_VALUE_WHERE = {
    "ArrayLiteral": "an array element",
    "InterpolatedString": "an interpolation slot",
    "OrExpr": "an operand of '??'",
    "TernaryExpr": "a '? :' expression",
    "VarDecl": "the value of a declaration",
    "Assignment": "an assignment",
    "ReturnStatement": "a 'return'",
    "ThrowStatement": "a 'throw'",
    "PropertyDecl": "a property's value",
    "ExpressionStatement": "a statement",
}


def _a(name):
    return ("an " if name[:1] in "AEIOU" else "a ") + name


def _check_type_as_value(codegen, program) -> None:
    known = None

    def is_type(name):
        nonlocal known
        if known is None:
            known = set(_resolve_names.type_candidates(codegen))
        return name in known or name.split("::")[-1] in known

    def own_type(name):
        return name in codegen.classes or name in codegen.enums or name in codegen.protocols

    def refuse(node, where, fallback):
        tn = yeet_text(node.name)
        raise CodeGenError(
            f"'{tn}' is a type, not a value: {where} needs a value.",
            getattr(node, "line", None) or getattr(fallback, "line", None),
            getattr(node, "col", None) or getattr(fallback, "col", None),
            hint=f"use an instance ([{tn} init…]) or a local of that type — if you meant a local or "
                 f"parameter, check its spelling and letter case; a type is passed by name only to "
                 f"[Array initWithType:], [Set initWithType:] and [Map initWithKeys:withValues:]")

    reg = getattr(codegen, "_bandolier", None)

    def check_receiver(send):
        """`[String uppercased]`: a value's method sent to the built-in type itself."""
        name = send.receiver.name
        if name not in _VALUE_TYPE_NAMES or own_type(name) or reg is None:
            return
        parts = [p.selector for p in send.parts if p.selector]
        if not parts:
            return                                          # `[Int: 42]`
        entry = (reg.routing.get(name) or {}).get("_".join(parts))
        if not entry or entry.get("form") != "value":
            return                                          # class-level, or unknown: reported elsewhere
        unary = len(send.parts) == 1 and send.parts[0].argument is None
        shown = "".join(x + ("" if unary else ":") for x in parts)
        raise CodeGenError(
            f"'{shown}' is a method of {_a(name)} value, and this sends it to the type {name}",
            getattr(send, "line", None), getattr(send, "col", None),
            hint=f"send it to a value: [x {shown}{'' if unary else '…'}] where x is {_a(name)}")

    def visit(node, parent, field, send):
        if isinstance(node, TypeRefExpr):
            if isinstance(parent, (MessageSend, DotAccess)) and field == "receiver":
                return
            if isinstance(parent, (BinaryOp, UnaryOp)):
                return                                      # refused with their own text at emission
            if not is_type(node.name):
                return                                      # not declared at all: its own error
            if isinstance(parent, MessagePart):
                recv = getattr(send, "receiver", None)
                if (parent.selector in _TYPE_SLOT_SELECTORS and isinstance(recv, TypeRefExpr)
                        and recv.name in _TYPE_SLOT_RECEIVERS):
                    return
                sel = parent.selector + ":" if parent.selector else "this send"
                refuse(node, f"the argument of '{sel}'" if parent.selector else sel, send)
            refuse(node, _TYPE_AS_VALUE_WHERE.get(type(parent).__name__, "this expression"), parent)
        if isinstance(node, (list, tuple)):
            for item in node:
                visit(item, parent, field, send)
            return
        if not dataclasses.is_dataclass(node) or isinstance(node, type):
            return
        if isinstance(node, MessageSend):
            send = node
            if isinstance(node.receiver, TypeRefExpr):
                check_receiver(node)
            elif any(p.selector == "" for p in node.parts):
                # `[xs :i]` — the bare-colon form is the box construction `[Int: 42]`, whose
                # receiver is a type. On a value it is a send with its selector missing, and
                # it used to be emitted as `xs.(i)` for g++ to refuse (found by the fuzzer's
                # accepted-mutant pass).
                raise CodeGenError(
                    "this send has no selector: after the receiver comes the name of a method",
                    getattr(node, "line", None), getattr(node, "col", None),
                    hint="write the selector before the colon, e.g. [xs at:i] — the bare-colon form "
                         "is only the construction [Int: 42], on a type")
        elif isinstance(node, DotAccess) and isinstance(node.receiver, TypeRefExpr):
            name = node.receiver.name
            if name in _VALUE_TYPE_NAMES and not own_type(name):
                raise CodeGenError(
                    f"'{name}.{node.property_name}' reads a property through the type name: "
                    f"'{node.property_name}' belongs to {_a(name)} value, and {name} has no class constants",
                    getattr(node, "line", None), getattr(node, "col", None),
                    hint=f"read it from a value: x.{node.property_name} where x is {_a(name)}")
        for f in dataclasses.fields(node):
            visit(getattr(node, f.name, None), node, f.name, send)

    for decl in program.declarations:
        visit(decl, program, "declarations", None)


def _check_value_shadows_type(codegen, program) -> None:
    """: a WARNING when a local, parameter, capture or binding takes the
    name of a type the program can see. The rule is as the reference states it — the
    innermost value binding wins, silently — so `Console Console = …;` and a parameter
    `(Int)Counter` compile and mean what they say; but from that line to the end of the
    block every `[Console stdout]` goes to the value, and a reader (or a reviewer) has
    nothing to notice it by. A namespace type that shadows a prelude type already gets a
    warning; this is the same courtesy one scope further in. Never an error."""
    own = {n.split("::")[-1] for n in (set(codegen.classes) | set(codegen.enums) | set(codegen.protocols))}
    reg = getattr(codegen, "_bandolier", None)
    core = set(getattr(codegen, "_PRIMITIVE_KINDS", ()) or ())
    # The prelude: what Yeet.Core exports is in scope in every file (a module's own types
    # are not listed: a local called `button` in a file that never imports Button is no clash).
    modules = getattr(reg, "type_module", None)
    if isinstance(modules, dict):
        core |= {t for t, mod in modules.items() if mod == "Yeet.Core"}
    core |= set((((getattr(reg, "modules", None) or {}).get("Yeet.Core")) or {}).get("exports") or ())
    types = own | core
    if not types:
        return

    def names_of(node):
        kind = type(node).__name__
        if kind in ("VarDecl", "MethodParam"):
            yield node.name, ("local" if kind == "VarDecl" else "parameter")
        elif kind == "ClosureExpr":
            yield getattr(node, "param_name", None), "closure parameter"
            yield getattr(node, "param2_name", None), "closure parameter"
        elif kind == "CaptureItem":
            yield getattr(node, "alias", None), "capture alias"
        elif kind in ("CatchClause", "EnumPattern"):
            yield getattr(node, "binding", None), "binding"
        elif kind == "RepeatStatement":
            yield getattr(node, "index_name", None), "repeat index"

    saved = getattr(codegen, "current_source_file", None)
    try:
        for decl in program.declarations:
            codegen.current_source_file = getattr(decl, "_source_file", None) or getattr(codegen, "yeet_source_file", None)
            line = getattr(decl, "line", None)
            for node in walk(decl):
                line = getattr(node, "line", None) or line
                for name, what in names_of(node):
                    if isinstance(name, str) and name in types:
                        codegen._warn(
                            line,
                            f"the {what} '{name}' has the name of the type {name}: from here to the end "
                            f"of its scope '{name}' is this value, and [{name} …] is sent to it, not to the type",
                            hint="rename it if that is not intended (by convention a value is camelCase)")
    finally:
        codegen.current_source_file = saved


def check_semantics(codegen, program) -> None:
    """Validate the whole program before emission.

    `codegen` is passed so later checks can consult its already-populated type
    tables (`codegen.classes`, `codegen.enums`, `codegen.protocols`).
    """
    _check_inheritance_acyclic(codegen, program)
    for decl in program.declarations:
        if isinstance(decl, ClassDecl):
            _check_member_name_clash(codegen, decl)
            _check_duplicate_members(codegen, decl)
        elif isinstance(decl, EnumDecl):
            _check_duplicate_members(codegen, decl)
        for node in walk(decl):
            if isinstance(node, MessageSend):
                _check_message_send(node)
    _check_type_names(codegen, program)
    _check_type_as_value(codegen, program)
    _check_value_shadows_type(codegen, program)
    _check_empty_catches(codegen, program)
    _check_protocol_conformance(codegen, program)
    _check_override_signatures(codegen, program)
    _check_method_returns(codegen, program)
    # `readonly` properties are set exactly once, in every init of the
    # declaring class, and nowhere else; `const` properties are never assigned.
    check_readonly(codegen, program)
    check_definite_assignment(codegen, program)
    check_extension_visibility(codegen, program)
    # warn on a self-send in an init that a subclass overrides.
    try:
        from .codegen_classes import check_init_self_sends
    except ImportError:
        from codegen_classes import check_init_self_sends
    check_init_self_sends(codegen, program)
