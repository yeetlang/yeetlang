"""
codegen_readonly.py — the `readonly` and `const` property rules (
).

Two immutability shapes, two keywords, no runtime constant:

  const Type name = expr;   bound to its value AT the declaration. The
                            initialiser is required (the parser rejects
                            `const Type name;`), and the property is never an
                            assignment target — not in init, not anywhere.
  readonly Type name;       fixed per INSTANCE. Every initialiser of the
                            declaring class sets it, as `self.name = …`,
                            exactly once on every path; after init it is
                            frozen. Only instance properties can be readonly
                            (the parser rejects it on a local).

Everything here is a build-time (codegen) error. The checks, run from
check_semantics before any C++ is emitted:

  R1  a class that declares a readonly property declares at least one
      initialiser (the compiler's implicit `[X init]` would leave it unset);
  R2  every initialiser of the declaring class assigns each readonly property
      exactly once on every path — a definite-assignment walk over the init's
      statements (if/else, guard, match, try/catch, repeat/until), where a
      `return` is a path end, a `throw` is not a path (a failed init sets
      nothing), a loop may run zero or many times, and an assignment inside a
      closure never counts (it may run later, or more than once);
  R3  a subclass of a class with readonly properties reaches one of that
      class's initialisers from every one of its own: an explicit
      `[super initWith…]`, or — when it chains implicitly, or declares no
      init at all — the parent must declare an explicit `- init`;
      `[X init]` on such a class is rejected the same way;
  R4  a readonly property is assigned nowhere else: not from a method, a
      computed property, an `extend` block, a subclass's init, a closure, or
      through another object (`other.name = …`, checked in gen_assignment
      with codegen's own receiver typing);
  R5  a const property is never assigned (an object-typed instance const
      used to emit a plain member, so `self.lead = …` compiled).

The ownership analysis treats a readonly reference like a const one (a fixed
edge), so `readonly Manager lead;` keeps the auto-weakening the old
`const Manager lead;` had.
"""

try:
    from .ast_nodes import (ClassDecl, ExtendDecl, PropertyDecl, InitDecl, MethodDecl,
                        ComputedPropertyDecl, VisibilityBlock, WeakBlock, StrongBlock,
                        Assignment, DotAccess, SelfExpr, SuperExpr, TypeRefExpr,
                        MessageSend, ClosureExpr, ExprStatement, VarDecl,
                        ReturnStatement, ThrowStatement, BreakStatement, ContinueStatement,
                        IfStatement, GuardStatement, MatchStatement, TryCatchStatement,
                        RepeatStatement, UntilStatement, BoolLiteral, WildcardPattern,
                        LiteralPattern, DataTreeLiteral, EnumDecl)
    from .codegen_core import CodeGenError
except ImportError:
    from ast_nodes import (ClassDecl, ExtendDecl, PropertyDecl, InitDecl, MethodDecl,
                           ComputedPropertyDecl, VisibilityBlock, WeakBlock, StrongBlock,
                           Assignment, DotAccess, SelfExpr, SuperExpr, TypeRefExpr,
                           MessageSend, ClosureExpr, ExprStatement, VarDecl,
                           ReturnStatement, ThrowStatement, BreakStatement, ContinueStatement,
                           IfStatement, GuardStatement, MatchStatement, TryCatchStatement,
                           RepeatStatement, UntilStatement, BoolLiteral, WildcardPattern,
                           LiteralPattern, DataTreeLiteral, EnumDecl)
    from codegen_core import CodeGenError


# ── class shape helpers ──────────────────────────────────────────────────────

def _flat_members(decl):
    for m in getattr(decl, "members", None) or []:
        if isinstance(m, (VisibilityBlock, WeakBlock, StrongBlock)):
            yield from _flat_members(m)
        else:
            yield m


def own_readonly_props(decl):
    """The readonly PropertyDecls `decl` itself declares (visibility and
    weak/strong blocks included)."""
    return [m for m in _flat_members(decl)
            if isinstance(m, PropertyDecl) and getattr(m, "is_readonly", False)]


def _chain(codegen, class_name):
    """The class and its ancestors, nearest first."""
    out, seen, cur = [], set(), class_name
    while cur and cur in codegen.classes and cur not in seen:
        seen.add(cur)
        out.append(codegen.classes[cur])
        cur = codegen.classes[cur].superclass
    return out


def chain_readonly_props(codegen, class_name):
    """[(declaring ClassDecl, PropertyDecl)] for every readonly property the
    class has, its own first."""
    out = []
    for cls in _chain(codegen, class_name):
        for p in own_readonly_props(cls):
            out.append((cls, p))
    return out


def find_prop_owner(codegen, class_name, prop_name):
    """(declaring ClassDecl, PropertyDecl) for `prop_name` on `class_name` or an
    ancestor, else (None, None)."""
    for cls in _chain(codegen, class_name):
        for m in _flat_members(cls):
            if isinstance(m, PropertyDecl) and m.name == prop_name:
                return cls, m
    return None, None


def _inits(decl):
    return [m for m in _flat_members(decl) if isinstance(m, InitDecl)]


def has_explicit_noarg_init(decl):
    return any(m.selector_parts == ["init"] and not m.params for m in _inits(decl))


def implicit_init_forbidden(codegen, decl):
    """True when the compiler's implicit no-arg constructor of `decl` must not
    be reachable from Yeet. The implicit `X() : Parent() {}` runs no initialiser
    of X and chains to the parent's no-arg constructor, so it is fine only when
    X declares no readonly property of its own and the parent's no-arg
    construction is itself fine: an explicit `- init` (which the R2 walk has
    verified), or, recursively, an implicit one that is. codegen_classes
    consults this to skip the `static init()` factory."""
    if has_explicit_noarg_init(decl):
        return False
    if own_readonly_props(decl):
        return True
    parent = codegen.classes.get(decl.superclass) if decl.superclass else None
    if parent is None:
        return False
    return implicit_init_forbidden(codegen, parent)


def _top_level_super_init(body):
    """The first top-level `[super init…]` statement of an init body, as the
    constructor lifts it into the C++ initialiser list, else None."""
    for stmt in body or []:
        if not isinstance(stmt, ExprStatement):
            continue
        e = stmt.expression
        if isinstance(e, MessageSend) and isinstance(e.receiver, SuperExpr):
            parts = [p.selector for p in e.parts if p.selector]
            if parts and parts[0].startswith("init"):
                return e
    return None


def _init_label(init):
    return ":".join(init.selector_parts) + (":" if init.params else "")


def _pos(node):
    return getattr(node, "line", None), getattr(node, "col", None)


# ── R2: definite assignment inside one init ─────────────────────────────────

_FIELDS_WITH_EXPRS = ("expression", "value", "condition", "subject", "count",
                      "throw_expr", "target")


class _Walk:
    """Per-init abstract run. A state maps each readonly property name to the
    set of possible assignment counts so far: 0, 1, or 2 (two or more). A
    None state is a path that has ended (returned, thrown, broken out)."""

    def __init__(self, codegen, cls, init, props, reject_closures=True):
        self.codegen = codegen
        self.cls = cls
        self.init = init
        self.names = [p.name for p in props]
        self.exits = []            # states at each `return` and at the end
        self.loop_exits = []       # stack: states at `break`/`continue` per loop
        self.twice = {}            # prop -> the assignment that may be its second
        # readonly forbids a closure assignment outright; definite-assignment (#10a)
        # merely does not count it (the closure may not run), so it leaves it alone.
        self.reject_closures = reject_closures

    # state algebra ------------------------------------------------------
    def start(self):
        return {n: frozenset({0}) for n in self.names}

    @staticmethod
    def join(*states):
        live = [s for s in states if s is not None]
        if not live:
            return None
        out = {}
        for n in live[0]:
            acc = frozenset()
            for s in live:
                acc |= s[n]
            out[n] = acc
        return out

    def bump(self, st, name, node):
        new = dict(st)
        new[name] = frozenset(min(c + 1, 2) for c in st[name])
        if 2 in new[name] and name not in self.twice:
            self.twice[name] = node
        return new

    # statements ---------------------------------------------------------
    def run(self, stmts, st):
        for s in stmts or []:
            if st is None:
                break              # unreachable code after a return/throw
            st = self.stmt(s, st)
        return st

    def _self_prop_target(self, s):
        t = s.target
        if isinstance(t, DotAccess) and isinstance(t.receiver, SelfExpr) and t.property_name in self.names:
            return t.property_name
        return None

    def _reject_closure_assignments(self, node):
        """A readonly assignment inside a closure never counts: the body may run
        after init returns, or more than once, or never."""
        if not self.reject_closures:
            return
        for c in _closures_in(node):
            for a in _assignments_in(c.body):
                name = self._self_prop_target(a)
                if name is not None:
                    raise CodeGenError(
                        f"readonly property '{name}' of {self.cls.name} must be set directly in "
                        f"the initialiser '{_init_label(self.init)}', not inside a closure — a "
                        f"closure body may run after init returns, more than once, or never.",
                        *_pos(a))

    def stmt(self, s, st):
        # closures anywhere in this statement's own expressions
        for f in _FIELDS_WITH_EXPRS:
            v = getattr(s, f, None)
            if v is not None:
                self._reject_closure_assignments(v)

        if isinstance(s, Assignment):
            name = self._self_prop_target(s)
            return self.bump(st, name, s) if name is not None else st
        if isinstance(s, ReturnStatement):
            self.exits.append(st)
            return None
        if isinstance(s, ThrowStatement):
            return None                       # a failed init sets nothing
        if isinstance(s, (BreakStatement, ContinueStatement)):
            if self.loop_exits:
                self.loop_exits[-1].append(st)
            return None
        if isinstance(s, IfStatement):
            branches = [self.run(s.body, st)]
            for ei in s.else_ifs or []:
                self._reject_closure_assignments(ei.condition)
                branches.append(self.run(ei.body, st))
            branches.append(self.run(s.else_body, st) if s.else_body is not None else st)
            return self.join(*branches)
        if isinstance(s, GuardStatement):
            # The condition holds: fall through unchanged. It fails: cleanup, then
            # either throw (a path end) or the else body (which may itself end
            # the path, or fall through).
            fail = self.run(s.cleanup, st) if s.cleanup else st
            if s.throw_expr is not None:
                fail = None
            elif s.else_body is not None:
                fail = self.run(s.else_body, fail)
            return self.join(st, fail)
        if isinstance(s, MatchStatement):
            arms = [self.run(a.body, st) for a in s.arms or []]
            exhaustive = any(isinstance(p, WildcardPattern) for a in s.arms or [] for p in a.patterns) \
                or not any(isinstance(p, LiteralPattern) for a in s.arms or [] for p in a.patterns)
            if not exhaustive:
                arms.append(st)               # no arm matched
            return self.join(*arms)
        if isinstance(s, TryCatchStatement):
            # An exception may interrupt the try body before or after any of its
            # statements, so a catch starts from any of those states.
            acc, seen = st, [st]
            for inner in s.try_body or []:
                if acc is None:
                    break
                acc = self.stmt(inner, acc)
                if acc is not None:
                    seen.append(acc)
            at_catch = self.join(*seen)
            results = [acc]
            for c in s.catches or []:
                results.append(self.run(c.body, at_catch))
            return self.join(*results)
        if isinstance(s, (RepeatStatement, UntilStatement)):
            forever = (isinstance(s, UntilStatement) and isinstance(s.condition, BoolLiteral)
                       and s.condition.value is False)
            self.loop_exits.append([])
            once = self.run(s.body, st)
            twice = self.run(s.body, self.join(st, once))   # a second trip bounds the counts
            breaks = self.loop_exits.pop()
            if forever:
                return self.join(*breaks) if breaks else None
            return self.join(st, once, twice, *breaks)
        # ExprStatement, VarDecl and anything else: no effect on the counts.
        return st

    # verdict ------------------------------------------------------------
    def check(self):
        end = self.run(self.init.body, self.start())
        if end is not None:
            self.exits.append(end)
        if not self.exits:
            return                 # every path throws: nothing is ever constructed
        for name in self.names:
            counts = frozenset().union(*(e[name] for e in self.exits))
            if 2 in counts:
                node = self.twice.get(name, self.init)
                raise CodeGenError(
                    f"readonly property '{name}' of {self.cls.name} may be set more than once in "
                    f"the initialiser '{_init_label(self.init)}' — a readonly property is set "
                    f"exactly once.",
                    *_pos(node))
            if 0 in counts:
                raise CodeGenError(
                    f"initialiser '{_init_label(self.init)}' of {self.cls.name} does not set the "
                    f"readonly property '{name}' on every path. Every initialiser of the class that "
                    f"declares a readonly property must assign it (self.{name} = …) before it returns.",
                    *_pos(self.init))


    # verdict for definite-assignment (#10a): props with 0 in their exit counts
    # (not assigned on some path). Reassignment (count 2) is fine here.
    def missing(self):
        end = self.run(self.init.body, self.start())
        if end is not None:
            self.exits.append(end)
        if not self.exits:
            return []              # every path throws: nothing is ever constructed
        out = []
        for name in self.names:
            counts = frozenset().union(*(e[name] for e in self.exits))
            if 0 in counts:
                out.append(name)
        return out


def _props_with_weak(decl):
    """Yield (PropertyDecl, is_weak) for every stored property `decl` declares,
    tracking whether it sits inside a `weak { }` block."""
    def walk(members, weak):
        for m in members or []:
            if isinstance(m, WeakBlock):
                yield from walk(getattr(m, "members", None), True)
            elif isinstance(m, (VisibilityBlock, StrongBlock)):
                yield from walk(getattr(m, "members", None), weak)
            elif isinstance(m, PropertyDecl):
                yield (m, weak)
    yield from walk(getattr(decl, "members", None) or [], False)


def check_definite_assignment(codegen, program):
    """ (option a): a non-optional reference-typed property is
    null until assigned, and using it is an uncatchable SIGSEGV that try/catch can't
    intercept. Require every such property to be definitely assigned in every init,
    so it is never null when used. Optional (T?), weak (expected nullable), readonly
    / const (their own rules), defaulted, computed and non-reference (Int/Float/Bool
    /String default to 0/""/false, not null) properties are exempt."""
    for decl in program.declarations:
        if not isinstance(decl, ClassDecl):
            continue
        props = []
        for p, is_weak in _props_with_weak(decl):
            ta = p.type_annotation
            if (ta is None or is_weak or p.is_readonly or p.is_const
                    or getattr(p, "default_value", None) is not None
                    or getattr(ta, "nullable", False)):
                continue
            if codegen.is_ref_type(ta.name):
                props.append(p)
        if not props:
            continue
        inits = _inits(decl)
        # a class with NO explicit init was exempted entirely, as an
        # "externally-initialised data holder". But a non-optional reference property that is
        # NEVER assigned ANYWHERE in the program is definitely null, and using it is an
        # uncatchable nil access (the audit's `class A { Int x; A next; }` then `a.next.x`).
        # Flag exactly that — the precise rule. A property assigned somewhere (a static
        # factory's `lf._tree = …`, a two-phase `setup…` method, any `obj.p = …`) is left
        # alone, so the idiomatic data-holder / factory patterns are untouched (measured:
        # this flags zero correct classes across the platform tree). The with-init case below
        # keeps its stronger per-init definite-assignment rule.
        if not inits:
            # A class with
            # no initialiser of its own is built by the implicit `init`, which assigns nothing:
            # each of these properties is null in every new object, whatever a setup method or
            # a factory does afterwards. Until now that was refused only when NOTHING in the
            # program ever assigned the property, so `class Holder { Node
            # child; - (void) adopt:(Node)n { self.child = n; } }` compiled, and `[h peek]`
            # before `adopt:` was a null send on a property whose type says it cannot be null.
            # The type now means what it says: the property gets a value when the object is
            # made, or it is declared optional.
            #
            # A property the ownership pass has made weak to break a reference cycle (a tree
            # node's `Node parent;`, `Manager.dept` against `Department.lead`) is exempt exactly
            # as one written inside `weak { }` is: a weak reference is absent until set and
            # again once its target is gone, by nature, and reads of it are null-checked.
            _own = getattr(codegen, "_ownership", None) or {}
            _short = decl.name.split("::")[-1]
            props = [p for p in props
                     if _own.get(f"{decl.name}.{p.name}") != "weak" and _own.get(f"{_short}.{p.name}") != "weak"]
            if not props:
                continue
            p = props[0]
            raise CodeGenError(
                f"class {decl.name} declares the non-optional reference property '{p.name}' "
                f"({p.type_annotation.name}), but the class has no initialiser, so '{p.name}' is "
                f"null in every new {decl.name} until something assigns it",
                *_pos(p),
                hint=f"give it a default ({p.type_annotation.name} {p.name} = …;), add an initialiser "
                     f"that assigns it (- initWith…: {{ self.{p.name} = …; }}), or declare it optional "
                     f"({p.type_annotation.name}? {p.name};) if it really is absent at first")
        for init in inits:
            for name in _Walk(codegen, decl, init, props, reject_closures=False).missing():
                _p = next(p for p in props if p.name == name)
                raise CodeGenError(
                    f"initialiser '{_init_label(init)}' of {decl.name} does not assign the "
                    f"non-optional reference property '{name}' on every path — it would be null, "
                    f"and using it is a null send (a NullReferenceException at run time). Assign it (self.{name} = …) before "
                    f"every return, or declare it optional ({_p.type_annotation.name}? {name}).",
                    *_pos(init))


def _closures_in(node):
    """Every ClosureExpr inside an expression (or statement) tree, outermost
    first; a closure's own body is not entered (its nested closures are
    reached through _assignments_in)."""
    stack = [node]
    while stack:
        n = stack.pop()
        if isinstance(n, ClosureExpr):
            yield n
            continue
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                v = getattr(n, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, "__dataclass_fields__"):
                    stack.append(v)


def _program_property_name_use(codegen, program):
    """: two program-wide sets of property NAMES —
      assigned: ever the target of `… .p = …` (any class, method, init or closure);
      read:     ever read as `… .p` anywhere EXCEPT as an assignment target.
    Name-based on purpose, so it errs toward NOT flagging (a name used on any object counts
    for every property of that name): it never produces a false positive. Memoised."""
    cached = getattr(codegen, "_prop_name_use_cache", None)
    if cached is not None:
        return cached
    assigned = set()
    assign_target_ids = set()
    for a in _assignments_in(program.declarations):
        t = getattr(a, "target", None)
        if isinstance(t, DotAccess):
            assigned.add(t.property_name)
            assign_target_ids.add(id(t))
    read = set()
    for d in _dot_accesses_in(program.declarations):
        if id(d) not in assign_target_ids:
            read.add(d.property_name)
    cached = (assigned, read)
    codegen._prop_name_use_cache = cached
    return cached


def _assignments_in(node):
    """Every Assignment anywhere under `node` (closures included)."""
    stack = [node]
    while stack:
        n = stack.pop()
        if isinstance(n, Assignment):
            yield n
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                v = getattr(n, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, "__dataclass_fields__"):
                    stack.append(v)


# ── R4/R5 on `self.` targets, R2/R3 per class ───────────────────────────────

def _check_self_assignments(codegen, owner_name, body, context, owner_label=None):
    """Every `self.p = …` in `body` (closures included) against the const and
    readonly rules. `context` is ("init", ClassDecl) for an init of that class
    (a top-level readonly assignment there is legal and counted by _Walk),
    ("method", label) otherwise."""
    kind = context[0]
    for a in _assignments_in(body):
        t = a.target
        if not (isinstance(t, DotAccess) and isinstance(t.receiver, SelfExpr)):
            continue
        decl_cls, pd = find_prop_owner(codegen, owner_name, t.property_name)
        if pd is None:
            continue
        if getattr(pd, "is_const", False):
            raise CodeGenError(
                f"const property '{pd.name}' of {decl_cls.name} cannot be assigned — a const is "
                f"bound to its value at its declaration. A property that is set once in init "
                f"is a readonly property: readonly {getattr(pd.type_annotation, 'name', 'Type')} {pd.name};",
                *_pos(a))
        if not getattr(pd, "is_readonly", False):
            continue
        if kind == "init":
            if context[1] is decl_cls:
                continue          # the declaring class's own init: counted by _Walk
            raise CodeGenError(
                f"readonly property '{pd.name}' is declared by {decl_cls.name} and set only by "
                f"{decl_cls.name}'s initialisers; the initialiser of {owner_label or owner_name} cannot "
                f"set it. Pass the value up with [super initWith…:] instead.",
                *_pos(a))
        raise CodeGenError(
            f"readonly property '{pd.name}' of {decl_cls.name} can only be set in an initialiser "
            f"of {decl_cls.name} — it is fixed once init completes, and {context[1]} runs after.",
            *_pos(a))


def check_readonly(codegen, program):
    classes = [d for d in program.declarations if isinstance(d, ClassDecl)]

    for decl in classes:
        own = own_readonly_props(decl)
        inits = _inits(decl)

        # R1: the implicit no-arg init would leave the property unset.
        if own and not inits:
            names = ", ".join(f"'{p.name}'" for p in own)
            raise CodeGenError(
                f"class {decl.name} declares the readonly property {names} but no initialiser; "
                f"without one, [{decl.name} init] would create an instance that never sets it.",
                *_pos(decl),
                hint=f"add an initialiser that sets it:\n    - init {{ self.{own[0].name} = …; }}")

        # R2: every init of the declaring class sets each readonly exactly once.
        for init in inits:
            if own:
                _Walk(codegen, decl, init, own).check()
            _check_self_assignments(codegen, decl.name, init.body, ("init", decl), decl.name)

        # R3: a subclass reaches an initialiser of the readonly-declaring ancestor.
        inherited = [(c, p) for (c, p) in chain_readonly_props(codegen, decl.name) if c is not decl]
        if inherited and decl.superclass in codegen.classes:
            parent = codegen.classes[decl.superclass]
            anc, p0 = inherited[0]
            # The parent's no-arg construction: its explicit `- init`, or an
            # implicit one that chains on to an ancestor's explicit `- init`.
            parent_ok = not implicit_init_forbidden(codegen, parent)
            why = (f"{anc.name}'s readonly property '{p0.name}' is set only by {anc.name}'s "
                   f"initialisers")
            if not inits and not parent_ok:
                raise CodeGenError(
                    f"class {decl.name} declares no initialiser, so [{decl.name} init] would construct "
                    f"its {parent.name} part without running an initialiser — {why}.",
                    *_pos(decl),
                    hint=f"add an initialiser that calls one of {parent.name}'s:\n"
                         f"    - initWith…:(…)… {{ [super initWith…:…]; … }}")
            for init in inits:
                sup = _top_level_super_init(init.body)
                sel = [p.selector for p in sup.parts if p.selector] if sup is not None else None
                if sup is None and not parent_ok:
                    raise CodeGenError(
                        f"initialiser '{_init_label(init)}' of {decl.name} does not call an initialiser of {parent.name}, "
                        f"initialiser, so the {parent.name} part is constructed without one — {why}.",
                        *_pos(init),
                        hint=f"call one first: [super initWith…:…];")
                if sup is not None and sel == ["init"] and not parent_ok:
                    raise CodeGenError(
                        f"[super init] in '{_init_label(init)}' of {decl.name} reaches no initialiser: "
                        f"{parent.name} declares no '- init' — {why}.",
                        *_pos(sup),
                        hint=f"call one {parent.name} declares: [super initWith…:…];")

        # R4/R5 outside inits: methods and computed properties of this class.
        for m in _flat_members(decl):
            if isinstance(m, MethodDecl):
                label = ("class method " if m.is_class_method else "method ") + f"'{_init_label(m)}'"
                _check_self_assignments(codegen, decl.name, m.body, ("method", label))
            elif isinstance(m, ComputedPropertyDecl):
                _check_self_assignments(codegen, decl.name, m.getter, ("method", f"the getter of '{m.name}'"))
                if m.setter:
                    _check_self_assignments(codegen, decl.name, m.setter, ("method", f"the setter of '{m.name}'"))

    # R4/R5 in extend blocks.
    for decl in program.declarations:
        if isinstance(decl, ExtendDecl) and decl.target in codegen.classes:
            for m in decl.members or []:
                if isinstance(m, MethodDecl):
                    _check_self_assignments(codegen, decl.target, m.body,
                                            ("method", f"the extension method '{_init_label(m)}'"))

    # R3 for callers: [X init] where X's implicit no-arg init is forbidden.
    for decl in program.declarations:
        for node in _message_sends_in(decl):
            r = node.receiver
            if not isinstance(r, TypeRefExpr) or r.name not in codegen.classes:
                continue
            parts = [p.selector for p in node.parts if p.selector]
            if parts != ["init"] or any(p.argument is not None for p in node.parts):
                continue
            target = codegen.classes[r.name]
            if implicit_init_forbidden(codegen, target):
                anc, p0 = chain_readonly_props(codegen, target.name)[0]
                where = "" if anc is target else f" (declared by {anc.name})"
                others = [_init_label(i) for i in _inits(target)]
                hint = ("use one of its initialisers: " + ", ".join(f"[{target.name} {o}]" for o in others)) \
                    if others else f"declare `- init` on {target.name} and set self.{p0.name} in it"
                raise CodeGenError(
                    f"[{target.name} init] would leave the readonly property '{p0.name}'{where} unset: "
                    f"{target.name} declares no '- init', and a readonly property is set only by an "
                    f"initialiser.",
                    *_pos(node), hint=hint)


def _message_sends_in(node):
    stack = [node]
    while stack:
        n = stack.pop()
        if isinstance(n, MessageSend):
            yield n
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                v = getattr(n, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, "__dataclass_fields__"):
                    stack.append(v)


# ── gen_assignment hook: `other.p = …` with codegen's receiver typing ───────

# ── row6: extension visibility ──────────────────────────
# an extension method may read only the PUBLIC and
# PROTECTED properties of the type it extends. A `private` property is the
# declaring class's own; reaching it as `self.<private>` from an `extend` block
# is a build-time error, so an extension can't quietly depend on another class's
# internals. Checked before any C++ is emitted (from check_semantics).

def _member_visibility_map(cls):
    """prop name -> 'public' | 'protected' | 'private' for one class decl. The
    label comes from the enclosing `private { }` / `protected { }` block; a
    weak/strong block is transparent and keeps its surrounding visibility; a
    property at the top level is public."""
    out = {}
    def walk(members, vis):
        for m in members or []:
            if isinstance(m, VisibilityBlock):
                walk(m.members, m.visibility)
            elif isinstance(m, (WeakBlock, StrongBlock)):
                walk(m.members, vis)
            elif isinstance(m, PropertyDecl):
                out[m.name] = vis
    walk(getattr(cls, "members", None), "public")
    return out


def _dot_accesses_in(node):
    """Every DotAccess anywhere under `node` (statements, nested exprs, closures)."""
    stack = [node]
    while stack:
        n = stack.pop()
        if isinstance(n, DotAccess):
            yield n
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                v = getattr(n, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, "__dataclass_fields__"):
                    stack.append(v)


def check_extension_visibility(codegen, program):
    """#9 row6: reject `self.<private>` in an `extend` block on a user class."""
    for decl in program.declarations:
        if not (isinstance(decl, ExtendDecl) and decl.target in codegen.classes):
            continue
        for m in decl.members or []:
            if not isinstance(m, MethodDecl):
                continue
            for node in _dot_accesses_in(m.body):
                if not isinstance(node.receiver, SelfExpr):
                    continue
                owner_cls, pd = find_prop_owner(codegen, decl.target, node.property_name)
                if pd is None:
                    continue
                if _member_visibility_map(owner_cls).get(node.property_name, "public") == "private":
                    raise CodeGenError(
                        f"the extension method '{_init_label(m)}' on {decl.target} reads "
                        f"'{node.property_name}', a private property of {owner_cls.name}: an extension "
                        f"can use only the public and protected members of the type it extends.",
                        *_pos(node),
                        hint=f"make '{node.property_name}' protected in {owner_cls.name}, or add a "
                             f"public accessor and call that instead.")


def check_assignment_target(codegen, stmt):
    """Called from gen_assignment for every DotAccess target. `self.p` was
    settled by check_readonly; here the receiver is typed with codegen's own
    inference (a local, a parameter, a property, a send result) and a readonly
    or const property reached through it is rejected."""
    t = stmt.target
    if not isinstance(t, DotAccess) or isinstance(t.receiver, SelfExpr):
        return
    r = t.receiver
    if isinstance(r, TypeRefExpr):
        owner = r.name if r.name in codegen.classes else None
    else:
        owner = codegen._infer_type(r)
    if not owner or owner not in codegen.classes:
        return
    decl_cls, pd = find_prop_owner(codegen, owner, t.property_name)
    if pd is None:
        return
    if getattr(pd, "is_const", False):
        raise CodeGenError(
            f"const property '{pd.name}' of {decl_cls.name} cannot be assigned — a const is bound "
            f"to its value at its declaration.",
            *_pos(stmt))
    if getattr(pd, "is_readonly", False):
        raise CodeGenError(
            f"readonly property '{pd.name}' of {decl_cls.name} cannot be assigned through another "
            f"reference — it is set once, by {decl_cls.name}'s own initialiser (self.{pd.name} = …), "
            f"and fixed after.",
            *_pos(stmt))
    check_property_visibility(codegen, t)


# ── class constants ────────────────────────────────────────────
# `const Type NAME = expr;` of a value type is a CLASS constant: one shared,
# program-lifetime value, read as `ClassName.NAME`. The checks below turn the
# mistakes around it — and around private/protected properties generally — into
# Yeet diagnostics; each used to surface as a g++ error.

def find_class_const(codegen, class_name, name):
    """(declaring ClassDecl, PropertyDecl) when `name` is a class constant of
    `class_name` or an ancestor — whatever visibility block it sits in — else
    (None, None)."""
    cls, pd = find_prop_owner(codegen, class_name, name)
    if pd is not None and getattr(pd, "is_class_const", False):
        return cls, pd
    return None, None


def check_bare_class_const(codegen, name, node):
    """A class constant is named through its class: `Shape.SIDES`, never a bare
    `SIDES`. (An instance property likewise demands `self.`.) A local or
    parameter of the same name shadows it and is left alone, as is a name that
    is itself a type."""
    cur = getattr(codegen, "current_class", None)
    if not cur or name in getattr(codegen, "_var_types", {}):
        return
    if name in codegen.classes or name in (getattr(codegen, "enums", None) or {}):
        return
    owner, pd = find_class_const(codegen, cur, name)
    if pd is None:
        return
    raise CodeGenError(
        f"Class constant '{name}' must be accessed as '{owner.name}.{name}'.",
        *_pos(node))


def _receiver_class(codegen, recv):
    """The program class a dot-access receiver statically is, else None."""
    if isinstance(recv, TypeRefExpr):
        return recv.name if recv.name in codegen.classes else None
    try:
        rt = codegen._infer_type(recv)
    except Exception:
        return None
    rt = (rt or "").split("#")[0].rstrip("?")
    return rt if rt in codegen.classes else None


def check_property_visibility(codegen, node):
    """`obj.p` / `Class.P` where p is private (or protected) to another class.
    No stricter than the C++ it replaces: `self.`/`super.` and extension bodies
    are left to their own rules, a private member is open to its declaring
    class, a protected one to that class and its descendants."""
    if isinstance(node.receiver, (SelfExpr, SuperExpr)) or getattr(codegen, "_ext_self", None):
        return
    rc = _receiver_class(codegen, node.receiver)
    if rc is None:
        return
    owner, pd = find_prop_owner(codegen, rc, node.property_name)
    if pd is None:
        return
    vis = _member_visibility_map(owner).get(node.property_name, "public")
    if vis == "public":
        return
    cur = getattr(codegen, "current_class", None)
    if vis == "private" and cur == owner.name:
        return
    if vis == "protected":
        t, seen = cur, set()
        while t and t not in seen:
            if t == owner.name:
                return
            seen.add(t)
            c = codegen.classes.get(t)
            t = c.superclass if c else None
    kind = "class constant" if getattr(pd, "is_class_const", False) else "property"
    where = (f"only inside {owner.name}" if vis == "private"
             else f"only inside {owner.name} and its subclasses")
    raise CodeGenError(
        f"'{node.property_name}' is a {vis} {kind} of {owner.name}: it can be used {where}.",
        *_pos(node),
        hint=f"declare '{node.property_name}' outside the {vis} block to make it public, "
             f"or add a public method on {owner.name} that returns it.")


def check_class_const_mutation(codegen, msg):
    """`[Shape.NAMES append:"x"]` (or through self / an instance): a class
    constant collection is shared and fixed; a mutating selector is refused."""
    recv = msg.receiver
    if not isinstance(recv, DotAccess):
        return
    if isinstance(recv.receiver, SelfExpr):
        rc = getattr(codegen, "current_class", None)
    else:
        rc = _receiver_class(codegen, recv.receiver)
    if not rc:
        return
    owner, pd = find_class_const(codegen, rc, recv.property_name)
    if pd is None:
        return
    # the same mutator table and selector spelling the const-local check uses
    try:
        from .codegen_messages import _VALUE_PARAM_MUTATORS, _closure_selector_string
    except ImportError:
        from codegen_messages import _VALUE_PARAM_MUTATORS, _closure_selector_string
    ctype = (getattr(pd.type_annotation, "name", "") or "").split("#")[0]
    muts = _VALUE_PARAM_MUTATORS.get(ctype)
    if not muts or _closure_selector_string(msg.parts) not in muts:
        return
    sel = _closure_selector_string(msg.parts)
    raise CodeGenError(
        f"'{sel}' mutates '{owner.name}.{pd.name}', but '{pd.name}' is a class constant: "
        f"a const {ctype} cannot be changed after its declaration.",
        *_pos(msg),
        hint=f"copy it into a local you own ({ctype} mine = {owner.name}.{pd.name};) and change that.")


def check_brace_literal_into_collection(type_ann, value, name, node):
    """`Map m = @{"a": 1};` — `@{ … }` builds a DataTree, not a Map; there is no
    Map literal. Named here rather than left to a g++ type error."""
    tn = (getattr(type_ann, "name", "") or "") if type_ann is not None else ""
    if tn not in ("Map", "Set", "Array") or not isinstance(value, DataTreeLiteral):
        return
    how = {"Map": "[Map initWithKeys:String withValues:Int] and fill it with set:to:",
           "Set": "[Set initWithArray:@[ … ]]",
           "Array": "an array literal, @[ … ]"}[tn]
    raise CodeGenError(
        f"'{name}' is declared as a {tn}, but '@{{ … }}' builds a DataTree — it is not a "
        f"{tn} literal.",
        *_pos(node),
        hint=f"build the {tn} with {how}, or declare '{name}' as a DataTree.")


def check_instance_prop_via_class(codegen, node):
    """`Palette.accent` where accent is an INSTANCE property (an object-typed
    `const`, or any ordinary property): only a class constant lives on the class.
    Left alone inside an instance method of the class or a subclass, where the
    spelling already compiled (it means the current instance's property)."""
    recv = node.receiver
    if not isinstance(recv, TypeRefExpr) or recv.name not in codegen.classes:
        return
    owner, pd = find_prop_owner(codegen, recv.name, node.property_name)
    if pd is None or getattr(pd, "is_class_const", False):
        return
    cur = getattr(codegen, "current_class", None)
    if cur and not getattr(codegen, "current_method_is_class_method", False) \
            and not getattr(codegen, "_ext_self", None):
        t, seen = cur, set()
        while t and t not in seen:
            if t == owner.name:
                return
            seen.add(t)
            c = codegen.classes.get(t)
            t = c.superclass if c else None
    tn = getattr(pd.type_annotation, "name", None) or "Type"
    _obj_const = getattr(pd, "is_const", False) and tn in codegen.classes
    _self_dep = _obj_const and pd.default_value is not None and _mentions_self(pd.default_value)
    if _obj_const:
        if _self_dep:
            obstacle = "its value is computed from self"
        else:
            obstacle = immutability_obstacle(codegen, tn) or "it is not immutable"
            obstacle = f"{tn} is not an immutable class — {obstacle}"
        why = (f"'{pd.name}' is a const {tn}, and a const object is shared by the class only "
               f"when it can never change; {obstacle}. So '{pd.name}' is a property of each "
               f"{owner.name} instance, not a class constant.")
    elif getattr(pd, "is_const", False):
        why = (f"'{pd.name}' is a const {tn}, which is a property of each {owner.name} instance, "
               f"not a class constant — a class constant is a const of a value type (Int, Float, "
               f"Bool, String, Array, Set, Map) or of an immutable class.")
    else:
        why = (f"'{pd.name}' is an instance property of {owner.name}, not a class constant.")
    raise CodeGenError(
        f"'{recv.name}.{pd.name}' reads a property through the class name: {why}",
        *_pos(node),
        hint=(f"read it from an instance (obj.{pd.name})." if _self_dep else
              f"make {tn} immutable — every property readonly, each an Int, Float, Bool, String "
              f"or another immutable class — to share it as {recv.name}.{pd.name}, or read it "
              f"from an instance (obj.{pd.name})." if _obj_const else
              f"read it from an instance (obj.{pd.name}), or expose a shared one through a class "
              f"method (+ ({tn}) {pd.name})."))


# ── object-typed class constants ───────────────────────────────
# `const RGB RED = [RGB initWithR:255 g:0 b:0];` is a CLASS constant — one
# shared object, read as `Palette.RED` — when RGB is an IMMUTABLE class: an
# object that cannot change is as safe to share as an Int. A const of any other
# class stays a property of each instance (sharing it would make a global
# variable with a `const` label). The parser cannot decide this (it needs the
# other class's declaration), so codegen promotes these consts before any
# analysis reads `is_class_const`.

_IMMUTABLE_LEAVES = ("Int", "Float", "Bool", "String")


def immutability_obstacle(codegen, class_name, _stack=None):
    """None when `class_name` is an immutable class, else one sentence saying
    what stops it. Immutable: a program class (not an exception, no native
    base) where every property — its own, its ancestors', its subclasses' — is
    `readonly` or `const`, of type Int / Float / Bool / String, an enum without
    payloads, or another immutable class. A collection property disqualifies:
    `readonly` fixes the binding, but elements can still be added to it."""
    classes = codegen.classes
    if class_name not in classes:
        return f"{class_name} is not a class of this program"
    if class_name in getattr(codegen, "_exception_classes", ()):
        return f"{class_name} is an exception class"
    stack = _stack or ()
    if class_name in stack:
        return None                       # a readonly self-reference: judged by the rest
    stack = stack + (class_name,)
    family, cur, seen = [], class_name, set()
    while cur and cur not in seen:
        if cur not in classes:
            return f"{class_name} extends {cur}, which is not a class of this program"
        seen.add(cur)
        family.append(classes[cur])
        cur = classes[cur].superclass
    for other, decl in classes.items():   # subclasses: a const RGB may hold one
        if other in seen:
            continue
        t, hop = decl.superclass, set()
        while t and t not in hop:
            if t == class_name:
                family.append(decl)
                break
            hop.add(t)
            t = classes[t].superclass if t in classes else None
    enums = getattr(codegen, "enums", None) or {}
    for decl in family:
        via = "" if decl.name == class_name else f" (in {decl.name})"
        for m in _flat_members(decl):
            if not isinstance(m, PropertyDecl):
                continue
            if not (getattr(m, "is_readonly", False) or getattr(m, "is_const", False)):
                return f"its property '{m.name}'{via} is not readonly"
            ta = m.type_annotation
            tn = getattr(ta, "name", None) or ""
            if getattr(ta, "element_type", None) or tn in ("Array", "Set", "Map", "List"):
                return (f"its property '{m.name}'{via} is a collection, whose elements "
                        f"can change even when the property is readonly")
            if tn in _IMMUTABLE_LEAVES:
                continue
            if tn in enums:
                if any(getattr(c, "associated_values", None) for c in enums[tn].cases):
                    return f"its property '{m.name}'{via} is an enum that carries values"
                continue
            if tn in classes:
                inner = immutability_obstacle(codegen, tn, stack)
                if inner is not None:
                    return f"its property '{m.name}'{via} is a {tn}, which can change: {inner}"
                continue
            return f"its property '{m.name}'{via} is a {tn or 'value'}, not a type known to be immutable"
    return None


def _mentions_self(node):
    stack = [node]
    while stack:
        n = stack.pop()
        if isinstance(n, (SelfExpr, SuperExpr)):
            return True
        if isinstance(n, (list, tuple)):
            stack.extend(n)
        elif hasattr(n, "__dataclass_fields__"):
            for f in n.__dataclass_fields__:
                v = getattr(n, f, None)
                if isinstance(v, (list, tuple)) or hasattr(v, "__dataclass_fields__"):
                    stack.append(v)
    return False


def promote_object_class_consts(codegen):
    """Mark every `const Class NAME = expr;` whose class is immutable, and whose
    value does not depend on `self`, as a class constant."""
    for decl in list(codegen.classes.values()):
        for m in _flat_members(decl):
            if not isinstance(m, PropertyDecl) or not getattr(m, "is_const", False):
                continue
            if getattr(m, "is_class_const", False) or m.default_value is None:
                continue
            tn = getattr(m.type_annotation, "name", None)
            if tn not in codegen.classes or _mentions_self(m.default_value):
                continue
            if immutability_obstacle(codegen, tn) is None:
                m.is_class_const = True
                m.is_object_class_const = True
