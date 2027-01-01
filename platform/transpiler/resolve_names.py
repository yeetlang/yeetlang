"""resolve_names.py — a name is a value or a type by lookup, never by spelling.

Yeet's lexer has one kind of name and its parser decides only the SHAPE of a
program (a declaration, a send, an annotation, a pattern). Whether a bare name
in an expression — `dog`, `Animal`, `WIDTH`, `ID` — is a value or a type is
decided here, by looking the name up. Capitalising a type is a convention the
compiler neither needs nor polices (owner, : "the parser should not
be using a coding convention as a parser rule").

There are exactly two things a bare name in an expression can be:

  * a VALUE — a parameter, a local (`Type x`, `const x`, bare `x = …`), a
    closure parameter, a capture (`with:<x>`, `with:<x as y>`), or the binding
    of a `catch`, a `repeat … as i`, a match arm or a computed setter. All of
    these are declared in the text of the member the name sits in, so they are
    found by walking scopes; nothing outside the file is needed.
  * a TYPE — a class, enum or protocol: the program's, an imported one, a
    built-in. (Properties are never bare — `self.x` — and Yeet has no free
    functions or globals.)

So the rule is: the innermost value binding in scope wins; a name with no value
binding in scope names a type. `Window window = [Window init];` declares
`window`; `const Cols = 3;` makes a later `Cols` the constant even where a type
`Cols` is imported; before that line, and in the initialiser itself, `Cols` is
still the type. Type positions (annotations, `catch:(T)`, a superclass, an
import list) are types by grammar and never come here.

The pass runs in two steps:

  resolve(program)        straight after parsing (Parser.parse does it), on one
                          file: every NameExpr becomes an IdentifierExpr or a
                          TypeRefExpr by the rule above.
  settle(codegen, prog)   when code generation starts and every type of the
                          build is known: a TypeRefExpr whose name is no type at
                          all was a value the member never declared (a typo, a
                          property written without `self.`, a name used above
                          its declaration). It is handed on as an IdentifierExpr
                          so the one "is not declared" diagnostic judges it, with
                          the nearest value AND the nearest type as its hint.

Scopes are real: a block's locals end with the block, a closure adds its
parameters and captures, an arm / catch / repeat binding lives in its body. A
closure still classifies the enclosing method's locals as values (using one it
did not capture is the capture error, reported by codegen — never a type).

YEET_NAME_REPORT=<file> appends one line per decision (`R<TAB>value|type<TAB>
name<TAB>line` for resolve, `S<TAB>name<TAB>line` for a settle) — the survey
the change was verified with (tools/name_survey.py reads it).
"""
import os

try:
    from .ast_nodes import (NameExpr, IdentifierExpr, TypeRefExpr, ClosureExpr, Statement,
                            VarDecl, IfStatement, GuardStatement, MatchStatement,
                            TryCatchStatement, RepeatStatement, UntilStatement, UncheckedBlock,
                            LiteralPattern, EnumPattern, ClassDecl, EnumDecl, ProtocolDecl,
                            ExtendDecl, PropertyDecl, ComputedPropertyDecl, MethodDecl, InitDecl,
                            VisibilityBlock, WeakBlock, StrongBlock, Program)
except ImportError:                                  # loaded as a top-level module
    from ast_nodes import (NameExpr, IdentifierExpr, TypeRefExpr, ClosureExpr, Statement,
                           VarDecl, IfStatement, GuardStatement, MatchStatement,
                           TryCatchStatement, RepeatStatement, UntilStatement, UncheckedBlock,
                           LiteralPattern, EnumPattern, ClassDecl, EnumDecl, ProtocolDecl,
                           ExtendDecl, PropertyDecl, ComputedPropertyDecl, MethodDecl, InitDecl,
                           VisibilityBlock, WeakBlock, StrongBlock, Program)


def _report(line):
    path = os.environ.get("YEET_NAME_REPORT")
    if path:
        with open(path, "a") as f:
            f.write(line + "\n")


class Scope:
    """The value names visible at one point: a chain of blocks, innermost first."""
    __slots__ = ("names", "parent")

    def __init__(self, parent=None, names=()):
        self.names = set(n for n in names if n)
        self.parent = parent

    def bind(self, name):
        if name:
            self.names.add(name)

    def has(self, name):
        s = self
        while s is not None:
            if name in s.names:
                return True
            s = s.parent
        return False

    def child(self, names=()):
        return Scope(self, names)


def _is_node(x):
    return hasattr(x, "__dataclass_fields__")


def _name(node, scope):
    if scope.has(node.name):
        _report(f"R\tvalue\t{node.name}\t{node.line}")
        return IdentifierExpr(name=node.name, line=node.line, col=node.col)
    _report(f"R\ttype\t{node.name}\t{node.line}")
    return TypeRefExpr(name=node.name, line=node.line, col=node.col)


def _walk(node, scope):
    """Resolve every name under `node` (an expression, a part of one, or a list /
    tuple of them) against `scope`; returns the node to put in its place."""
    if node is None:
        return None
    if isinstance(node, NameExpr):
        return _name(node, scope)
    if isinstance(node, list):
        for i, e in enumerate(node):
            node[i] = _stmt(e, scope) if isinstance(e, Statement) else _walk(e, scope)
        return node
    if isinstance(node, tuple):
        return tuple(_walk(e, scope) for e in node)
    if not _is_node(node):
        return node
    if isinstance(node, ClosureExpr):
        # Its parameters and what it captures, under the names the body uses.
        inner = scope.child([node.param_name, node.param2_name]
                            + [(c.alias or c.name) for c in (node.captures or [])
                               if (c.alias or c.name) != "self"])
        _block(node.body, inner)
        return node
    if isinstance(node, Statement):
        return _stmt(node, scope)
    for f in node.__dataclass_fields__:
        v = getattr(node, f, None)
        if isinstance(v, (list, tuple)) or _is_node(v):
            setattr(node, f, _walk(v, scope))
    return node


def _block(stmts, scope, names=()):
    """A `{ … }`: its own scope, holding `names` (the bindings its header makes)
    and every local declared in it, each from its declaration on."""
    if stmts is None:
        return
    inner = scope.child(names)
    for i, st in enumerate(stmts):
        stmts[i] = _stmt(st, inner)


def _stmt(st, scope):
    if isinstance(st, VarDecl):
        st.value = _walk(st.value, scope)        # the initialiser does not see the name it declares
        scope.bind(st.name)
    elif isinstance(st, IfStatement):
        st.condition = _walk(st.condition, scope)
        _block(st.body, scope)
        for ei in st.else_ifs or []:
            ei.condition = _walk(ei.condition, scope)
            _block(ei.body, scope)
        _block(st.else_body, scope)
    elif isinstance(st, GuardStatement):
        st.condition = _walk(st.condition, scope)
        _block(st.else_body, scope)
        _block(st.cleanup, scope)
        st.throw_expr = _walk(st.throw_expr, scope)
    elif isinstance(st, MatchStatement):
        st.subject = _walk(st.subject, scope)
        for arm in st.arms or []:
            bound = []
            for p in arm.patterns or []:
                if isinstance(p, LiteralPattern):
                    p.value = _walk(p.value, scope)
                elif isinstance(p, EnumPattern) and p.binding:
                    bound.append(p.binding)
            _block(arm.body, scope, bound)
    elif isinstance(st, TryCatchStatement):
        _block(st.try_body, scope)
        for c in st.catches or []:
            _block(c.body, scope, [c.binding])
    elif isinstance(st, RepeatStatement):
        st.count = _walk(st.count, scope)
        _block(st.body, scope, [st.index_name])
    elif isinstance(st, UntilStatement):
        st.condition = _walk(st.condition, scope)
        _block(st.body, scope)
    elif isinstance(st, UncheckedBlock):
        _block(st.body, scope)
    elif _is_node(st):
        # return / throw / an expression statement / an assignment: expressions only
        for f in st.__dataclass_fields__:
            v = getattr(st, f, None)
            if isinstance(v, (list, tuple)) or _is_node(v):
                setattr(st, f, _walk(v, scope))
    return st


def _member(m):
    top = Scope()
    if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
        for x in m.members or []:
            _member(x)
    elif isinstance(m, PropertyDecl):
        m.default_value = _walk(m.default_value, top)
    elif isinstance(m, ComputedPropertyDecl):
        _block(m.getter, top)
        _block(m.setter, top, [m.setter_param])
    elif isinstance(m, (MethodDecl, InitDecl)):
        _block(m.body, top, [p.name for p in (m.params or [])])
    elif _is_node(m):
        _walk(m, top)


def resolve(program):
    """Replace every NameExpr of a parsed file. Returns the program."""
    for d in getattr(program, "declarations", None) or []:
        if isinstance(d, (ClassDecl, ExtendDecl)):
            for m in d.members or []:
                _member(m)
        elif isinstance(d, (EnumDecl, ProtocolDecl)):
            for m in d.methods or []:
                _member(m)
        elif _is_node(d):
            _walk(d, Scope())
    return program


def resolve_expression(expr, bound=()):
    """Resolve an expression parsed on its own (Parser.parse_expression), given
    the value names in scope where it stands."""
    return _walk(expr, Scope(None, bound))


# ── settle: once every type of the build is known ───────────────────────────

_EXTRA_TYPE_NAMES = frozenset({"Array", "Map", "Set", "Value", "Self", "Type", "Class",
                               "Closure", "Block", "Bytes", "Entry", "YTObject",
                               "Equatable", "Console", "Do"})


def known_type_names(codegen, program):
    """A predicate: is `name` a type this build knows — a built-in, a class / enum
    / protocol of the program or an imported wad, or a native type a manifest
    declares, routes or exports?"""
    declared = set()
    for d in getattr(program, "declarations", None) or []:
        if isinstance(d, (ClassDecl, EnumDecl, ProtocolDecl)) and getattr(d, "name", None):
            declared.add(d.name)
            declared.add(d.name.split("::")[-1])
    reg = getattr(codegen, "_bandolier", None)
    primitive = set(getattr(codegen, "_PRIMITIVE_KINDS", ()) or ())
    anyt = set(getattr(codegen, "_ANY_TYPES", ()) or ())
    exc = set(getattr(codegen, "RUNTIME_EXCEPTION_CLASSES", ()) or ())
    # A standard-library type that was removed or renamed is still a type name:
    # the send to it gets the migration hint (codegen_messages), not "not declared".
    try:
        from .codegen_messages import _REMOVED_STDLIB_NAMES as removed
    except ImportError:
        try:
            from codegen_messages import _REMOVED_STDLIB_NAMES as removed
        except ImportError:
            removed = {}

    def known(name):
        if not name:
            return True
        for n in (name, name.split("::")[-1]):
            if (n in declared or n in primitive or n in anyt or n in exc
                    or n in removed or n in _EXTRA_TYPE_NAMES):
                return True
            if codegen._type_kind(n) is not None:
                return True
            if reg is not None and (n in reg.exported_names or n in reg.routing):
                return True
        return False
    return known


def type_candidates(codegen):
    """The Yeet names of the types a build knows, for a "did you mean" hint."""
    reg = getattr(codegen, "_bandolier", None)
    return {n.split("::")[-1] for n in
            (set(codegen.classes) | set(codegen.enums) | set(codegen.protocols)
             | set(getattr(codegen, "_PRIMITIVE_KINDS", ()) or ())
             | (set(reg.types) if reg is not None else set()))}


def settle(codegen, program):
    """A TypeRefExpr that names no type is a value the member never declared:
    hand it on as an IdentifierExpr, to the diagnostics that judge a value."""
    known = known_type_names(codegen, program)

    def fix(node):
        if isinstance(node, TypeRefExpr) and not known(node.name):
            _report(f"S\t{node.name}\t{node.line}")
            return IdentifierExpr(name=node.name, line=node.line, col=node.col)
        return node

    seen = set()

    def walk(node):
        if isinstance(node, list):
            for i, e in enumerate(node):
                node[i] = walk(e)
            return node
        if isinstance(node, tuple):
            return tuple(walk(e) for e in node)
        if not _is_node(node) or id(node) in seen:
            return node
        seen.add(id(node))
        node = fix(node)
        for f in node.__dataclass_fields__:
            v = getattr(node, f, None)
            if isinstance(v, (list, tuple)) or _is_node(v):
                setattr(node, f, walk(v))
        return node

    for d in getattr(program, "declarations", None) or []:
        walk(d)
    return program
