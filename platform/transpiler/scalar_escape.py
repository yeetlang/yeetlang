"""Scalar escape analysis — tranche 1 of the scalar-representation design (analysis only).

For one method, decide for each declared non-nullable Int / Float / Bool **local or
parameter** whether it could be carried as the raw C++ scalar instead of a tagged
Value — and if not, *why*, in one line a developer can act on. This session changes
no emission: the result feeds `--value-report`'s reason column, so what the compiler
*would* convert can be read across a codebase before anything converts.

What disqualifies a slot (the only things that make the slot itself need to BE a Value):

  nullable       declared `Int?` — the null needs the tag (never tracked here; reported)
  captured       named in a closure's `with:<…>` list under another name (`x as y`), as a
                 `copy` snapshot, or weakly. A plain capture (`with:<x>`) does not disqualify:
                 the closure holds a reference to, or a copy of, the raw slot
  assigned-from  initialised or later assigned from an expression whose inferred type is
                 not the slot's scalar: unknown (an untyped `const`, an untyped send) or a
                 different scalar (Int -> Float widening excepted). A nullable RHS never
                 reaches a non-optional slot — the checker rejects it — which is the
                 invariant (a declared Int is never null) a raw carrier rests on.

What does NOT disqualify it — these are boundary boxes, paid once at the crossing, and
the slot stays raw: passing it as an argument (the callee's slot is its own business),
returning it (returns are tranche 2), interpolating it, storing it into a property or
an untyped collection, comparing or combining it with a Value, reassigning it inside
`unchecked { }`. A `repeat n as i` index is an Int local and is tracked.

Scope rules, deliberately simple (design §5): names are per method, flat, as codegen's
own `_var_types` is — the language already treats an inner `Int x = …` in a block as an
assignment to the enclosing `x`. A slot that is never assigned after its declaration
and whose initialiser types correctly is eligible.
"""
from __future__ import annotations

import dataclasses
from typing import Dict, Iterator, List, Optional, Tuple

try:
    from .ast_nodes import (ASTNode, Assignment, ClosureExpr, IdentifierExpr, MethodDecl,
                            RepeatStatement, VarDecl, MessageSend, IntLiteral, FloatLiteral,
                            StringLiteral, BoolLiteral)
except ImportError:
    from ast_nodes import (ASTNode, Assignment, ClosureExpr, IdentifierExpr, MethodDecl,
                           RepeatStatement, VarDecl, MessageSend, IntLiteral, FloatLiteral,
                           StringLiteral, BoolLiteral)

SCALARS = ("Int", "Float", "Bool")


@dataclasses.dataclass
class Slot:
    name: str
    kind: str            # "local" | "param"
    type: str            # Int | Float | Bool
    line: int
    reason: Optional[str] = None     # None → raw-eligible

    @property
    def eligible(self) -> bool:
        return self.reason is None


def _walk(node) -> Iterator[ASTNode]:
    """Every AST node under `node`, depth-first, whatever field holds it."""
    if dataclasses.is_dataclass(node) and not isinstance(node, type):
        yield node
        for f in dataclasses.fields(node):
            yield from _walk(getattr(node, f.name))
    elif isinstance(node, (list, tuple)):
        for x in node:
            yield from _walk(x)


def _short(expr) -> str:
    """A short, recognisable rendering of an expression for the reason text."""
    if isinstance(expr, IdentifierExpr):
        return expr.name
    if isinstance(expr, MessageSend):
        sel = "".join(p.selector + (":" if p.argument is not None else "") for p in (expr.parts or []))
        return f"[… {sel or '?'}]"
    if isinstance(expr, (IntLiteral, FloatLiteral, BoolLiteral)):
        return str(getattr(expr, 'value', '?'))
    if isinstance(expr, StringLiteral):
        return '"…"'
    return type(expr).__name__


def analyse_method(cg, decl: MethodDecl) -> Dict[str, Slot]:
    """{name: Slot} for the method's declared non-nullable scalar locals and params.
    Must run while codegen's `_var_types` still holds the method's locals (i.e. after
    the body is generated, before the per-method restore), so `cg._infer_type` on a
    right-hand side resolves identifiers the way codegen itself did."""
    slots: Dict[str, Slot] = {}

    def track(name, kind, ann, line):
        if ann is None or getattr(ann, 'name', None) not in SCALARS:
            return
        if getattr(ann, 'nullable', False):
            return                              # never a candidate; reported separately
        if name not in slots:
            slots[name] = Slot(name, kind, ann.name, line or 0)

    for p in (decl.params or ()):
        track(p.name, "param", getattr(p, 'type_annotation', None), getattr(p, 'line', 0))

    nodes = list(_walk(decl.body))
    # Names declared inside a closure body live in the closure's own frame (a separate
    # C++ lambda), not the method's: tracked so they are *reported*, but not this tranche.
    in_closure = set()
    for n in nodes:
        if isinstance(n, ClosureExpr):
            for inner in _walk(n.body):
                if isinstance(inner, VarDecl) and inner.type_annotation is not None:
                    in_closure.add(inner.name)
                elif isinstance(inner, RepeatStatement) and inner.index_name:
                    in_closure.add(inner.index_name)
    # A local that shares its name with a NON-scalar parameter (a `repeat n as k` index under
    # a `kills:(BrokerCounter)k`, zombie_town) is two bindings under one name — the C++
    # inner scope for the index, the parameter outside it. The flat name table cannot tell
    # them apart, so such a slot is tracked and disqualified rather than silently decided.
    _nonscalar_params = {p.name for p in (decl.params or ())
                         if p.name and getattr(getattr(p, 'type_annotation', None), 'name', None) not in SCALARS}
    # The slot table is keyed by NAME for the whole method,
    # and `track` keeps the first declaration. Two declarations of one name are two C++
    # variables (sibling blocks, or a block and a later sibling) and may be two TYPES:
    #     if (a) { Float y = 1.5; }   if (b) { Int y = 9007199254740993; }
    # carried both as `double y` (the Int initialiser passes check_assign as the Int→Float
    # widening), so the Int was computed in floating point; and the other way round
    #     repeat 2 as a { … }   Float a = 7;        // `a / 2` printed 3.0
    # carried the Float as int64_t. So every declaration of a name is recorded with its
    # declared type, and a name whose declarations do not all agree is tracked and
    # disqualified — reported, and left a Value at every one of its declarations. A name
    # declared several times with the SAME scalar type (`Int i` in two loops) is unaffected.
    declared = {}                               # name -> [type as written, …]

    def note_decl(name, ann):
        if not name:
            return
        if ann is None:
            desc = "<inferred>"
        else:
            desc = (getattr(ann, 'name', None) or "<unknown>") + ("?" if getattr(ann, 'nullable', False) else "")
        declared.setdefault(name, []).append(desc)

    for p in (decl.params or ()):
        note_decl(p.name, getattr(p, 'type_annotation', None))

    shadowing = []
    for n in nodes:
        # A bare `name = value` parses as an annotation-less VarDecl too (assign-or-declare);
        # it is an assignment to an existing name far more often than a declaration, and
        # check_assign below already judges its right-hand side. Only a declaration that
        # states or fixes a type counts here: `Type name`, `const name = …`, a repeat index.
        if isinstance(n, VarDecl) and (n.type_annotation is not None or getattr(n, 'is_const', False)):
            note_decl(n.name, n.type_annotation)
        elif isinstance(n, RepeatStatement) and n.index_name:
            declared.setdefault(n.index_name, []).append("Int")
        if isinstance(n, VarDecl) and n.type_annotation is not None:
            track(n.name, "local", n.type_annotation, n.line)
            if n.name in _nonscalar_params:
                shadowing.append(n.name)
        elif isinstance(n, RepeatStatement) and n.index_name:
            class _IntAnn:                      # the implicit `as i` index is an Int
                name, nullable = "Int", False
            track(n.index_name, "local", _IntAnn, n.line)
            if n.index_name in _nonscalar_params:
                shadowing.append(n.index_name)

    if not slots:
        return slots

    def disqualify(name, reason):
        s = slots.get(name)
        if s is not None and s.reason is None:
            s.reason = reason

    for name in in_closure:
        disqualify(name, "declared inside a closure body — not this tranche")
    for name in shadowing:
        disqualify(name, f"shares its name with the non-scalar parameter `{name}`")
    for name, descs in declared.items():
        kinds = list(dict.fromkeys(descs))
        if len(kinds) > 1:
            disqualify(name, "declared more than once in this method with different types ("
                             + ", ".join(kinds) + ")")

    # 1. captured by a closure (explicit `with:<…>` list — the only way a body sees it).
    #    A PLAIN capture (`with:<total>`) no longer disqualifies (: a forEach that summed into a captured Int ran at 11× an indexed read, because the
    #    accumulator was a tagged Value written back to the frame on every element). The closure
    #    holds the slot under its own name, and what it holds is exactly what it held before, of
    #    the slot's C++ type: a reference when it runs in the creating frame (`[&total]`, or a
    #    `decltype(total)&` field of the owner object), a copy when it outlives it (`[total]`, a
    #    `decltype(total)` field). The body is generated in this method's name table, so it reads
    #    and writes the name as the raw scalar it is. Reassigning a copied capture was already an
    #    error (S3′, §1f), so no write is lost.
    #    What still disqualifies: a capture under ANOTHER name (`total as t` — the body's `t` is a
    #    different name in the flat table, with no slot of its own), a `copy` snapshot (cloned
    #    through yeet_lane_copy) and a `weak` capture (never a scalar's).
    for n in nodes:
        if isinstance(n, ClosureExpr):
            for cap in (n.captures or ()):
                cname = getattr(cap, 'name', None)
                if cname not in slots:
                    continue
                how = ("under another name" if getattr(cap, 'alias', None) else
                       "as a `copy` snapshot" if getattr(cap, 'copy', False) else
                       "weakly" if getattr(cap, 'weak', False) else None)
                if how:
                    disqualify(cname, f"captured {how} by a closure at line {getattr(n, 'line', '?')}")

    # 2. assigned from something that is not this scalar
    def check_assign(name, value, line):
        if name not in slots or value is None:
            return
        want = slots[name].type
        got = cg._infer_type(value)
        if got == want:
            return
        if want == "Float" and got == "Int":
            return                              # the one widening Yeet performs
        # A nullable right-hand side cannot reach here: the checker already rejects
        # assigning a `T?` to a non-optional slot ("is not optional, but it is assigned
        # a value that may be null"). That rule is what makes a declared Int never null,
        # which is the invariant a raw carrier rests on.
        if got is None:
            disqualify(name, f"assigned from an expression of unknown type at line {line} (`{_short(value)}`)")
        else:
            disqualify(name, f"assigned from {got} at line {line} (`{_short(value)}`)")

    for n in nodes:
        if isinstance(n, VarDecl):
            check_assign(n.name, n.value, n.line)
        elif isinstance(n, Assignment) and isinstance(n.target, IdentifierExpr):
            check_assign(n.target.name, n.value, n.line)

    # A use on which a raw scalar and a Value would DISAGREE (`if (n)` on an Int, Bool
    # arithmetic, a Float shift, Bool == number) is no longer a disqualifier: those are
    # compile errors  (after session 2b; codegen's
    # _check_truth_value and the BinaryOp / UnaryOp checks), so no slot reaches here
    # with one.

    return slots


def forward_types(cg, decl) -> Dict[str, str]:
    """A per-method {name: type} approximating what codegen's `_var_types` holds once
    the body has been generated, built *before* generation from the AST alone: params,
    annotated locals, `repeat … as i` indexes, closure parameters, and untyped locals
    whose initialiser `cg._infer_type` can type in declaration order. Run with
    `cg._var_types` swapped for a copy — pre-registering a later-declared name in the
    real dict would trip the redeclaration-with-a-different-type check."""
    env = dict(cg._var_types)
    saved = cg._var_types
    cg._var_types = env
    # Typed collections: `[xs at:i]` infers Int only if xs's element type is known the
    # way codegen records it (codegen_statements ~line 342). Same copy-and-restore.
    elem = dict(getattr(cg, '_array_elem_types', {}) or {})
    mapv = dict(getattr(cg, '_map_value_types', {}) or {})
    saved_elem, saved_mapv = getattr(cg, '_array_elem_types', None), getattr(cg, '_map_value_types', None)
    cg._array_elem_types, cg._map_value_types = elem, mapv

    def note_collection(name, ann):
        et = getattr(ann, 'element_type', '') or ''
        if not (name and et):
            return
        if ann.name in ("Array", "Set"):
            elem[name] = et
        elif ann.name == "Map":
            mapv[name] = et
    try:
        for p in (decl.params or ()):
            if getattr(p, 'type_annotation', None) is not None and p.name:
                env[p.name] = p.type_annotation.name
                note_collection(p.name, p.type_annotation)
        for n in _walk(decl.body):
            if isinstance(n, VarDecl):
                if n.type_annotation is not None:
                    env[n.name] = n.type_annotation.name
                    note_collection(n.name, n.type_annotation)
                elif n.value is not None:
                    t = cg._infer_type(n.value)
                    if t:
                        env[n.name] = t
            elif isinstance(n, RepeatStatement) and n.index_name:
                env[n.index_name] = "Int"
            elif isinstance(n, ClosureExpr):
                for pn, pt in ((n.param_name, n.param_type), (n.param2_name, n.param2_type)):
                    if pn and pt is not None:
                        env[pn] = pt.name
        return env, elem, mapv
    finally:
        cg._var_types = saved
        if saved_elem is not None: cg._array_elem_types = saved_elem
        if saved_mapv is not None: cg._map_value_types = saved_mapv


def analyse_before_body(cg, decl) -> Dict[str, Slot]:
    """analyse_method, runnable BEFORE the body is generated (the emission needs the
    answer at the first declaration): the forward type pass supplies the environment —
    `_var_types` and the typed-collection element maps — on copies, restored afterwards."""
    env, elem, mapv = forward_types(cg, decl)
    saved = (cg._var_types, getattr(cg, '_array_elem_types', None), getattr(cg, '_map_value_types', None))
    cg._var_types = env
    if saved[1] is not None: cg._array_elem_types = elem
    if saved[2] is not None: cg._map_value_types = mapv
    try:
        return analyse_method(cg, decl)
    finally:
        cg._var_types = saved[0]
        if saved[1] is not None: cg._array_elem_types = saved[1]
        if saved[2] is not None: cg._map_value_types = saved[2]


def summarize(slots: Dict[str, Slot]) -> Tuple[int, int]:
    """(eligible, total)."""
    return sum(1 for s in slots.values() if s.eligible), len(slots)
