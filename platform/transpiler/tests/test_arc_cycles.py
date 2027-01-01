#!/usr/bin/env python3
"""
test_arc_cycles.py — ARC Gap A: SCC-based transitive cycle detection

Exercises _analyse_ownership directly (fast, no g++). Verifies:
  - transitive cycles of length 3 and 4 are detected and broken at exactly one
    scalar edge (the pairwise detector missed these entirely);
  - a diamond (shared child, no cycle) weakens nothing;
  - a fully ambiguous cycle is left strong and reported once, naming the cycle;
  - typed collections give exact edges (and Array#String no longer triggers the
    old "has any collection" false positive);
  - the 2-node Tier 1/2/3 outcomes and explicit weak/strong still hold;
  - self-references: a lone 'next' spine is never weakened; an ambiguous
    next/parent pair warns unless annotated.

    python3 test_arc_cycles.py
    python3 test_arc_cycles.py -v
"""

import os, sys, io, contextlib

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)
from transpiler.lexer import Lexer                                  # noqa: E402
from transpiler.parser import Parser                                # noqa: E402
from transpiler.codegen import CppCodeGen                           # noqa: E402
from transpiler.ast_nodes import ClassDecl, EnumDecl, ProtocolDecl  # noqa: E402

VERBOSE = "-v" in sys.argv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
R = Reporter("ARC cycle detection   (SCC transitive cycles, Gap A)")


def analyse(src):
    """Run ownership analysis on `src`; return (sorted weak keys, stderr text)."""
    prog = Parser(Lexer(src).tokenize()).parse()
    cg = CppCodeGen()
    for d in prog.declarations:
        if isinstance(d, ClassDecl):
            cg.classes[d.name] = d
        elif isinstance(d, EnumDecl):
            cg.enums[d.name] = d
        elif isinstance(d, ProtocolDecl):
            cg.protocols[d.name] = d
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        cg._analyse_ownership(prog)
    weak = sorted(k for k, v in cg._ownership.items() if v == "weak")
    return weak, err.getvalue()


def check(name, fn):
    return R.run(name, fn)


# ── Transitive cycles (the core of Gap A) ─────────────────────────────────────

def test_three_node_cycle_one_weak():
    # A -> B -> C, and C owns Array#A: a 3-node cycle the pairwise check missed.
    weak, _ = analyse("class A { B? b; } class B { C? c; } class C { Array#A items; }")
    assert len(weak) == 1, weak
    assert weak[0] in ("A.b", "B.c"), weak  # a non-const scalar back-ref, not the collection


def test_four_node_cycle_one_weak():
    weak, _ = analyse(
        "class A { B? b; } class B { C? c; } class C { D? d; } class D { Array#A items; }")
    assert len(weak) == 1, weak


def test_diamond_no_weak():
    # A -> B, A -> C, B -> D, C -> D : shared child, no cycle.
    weak, _ = analyse(
        "class A { B? b; C? c; } class B { D? d; } class C { D? d; } class D { String x; }")
    assert weak == [], weak


def test_ambiguous_cycle_left_strong_and_reported():
    weak, err = analyse("class A { B? b; } class B { C? c; } class C { A? a; }")
    assert weak == [], weak
    assert "cycle among [A, B, C]" in err, err  # one report naming the whole cycle


# ── Precision: typed vs untyped collections ───────────────────────────────────

def test_typed_collection_exact_break():
    weak, _ = analyse("class Zoo { Array#Beast all; } class Beast { Zoo? z; }")
    assert weak == ["Beast.z"], weak


def test_unrelated_typed_collection_no_false_positive():
    # Logger holds Array#String (not Sink). The old "has any collection" rule
    # would have wrongly weakened Sink.owner; exact edges must not.
    weak, err = analyse(
        "class Logger { Array#String lines; Sink? sink; } class Sink { Logger? owner; }")
    assert weak == [], weak
    assert "cycle among [Logger, Sink]" in err, err


def test_untyped_collection_fallback_still_weakens():
    # Bare Array keeps the historical heuristic (back-ref into a container).
    weak, _ = analyse("class Zoo { Array all; } class Beast { Zoo? z; }")
    assert weak == ["Beast.z"], weak


# ── 2-node tiers preserved ────────────────────────────────────────────────────

def test_const_asymmetry_two_node():
    weak, err = analyse(
        "class Dept { readonly Mgr lead; } class Mgr { Dept? dept; }")
    assert weak == ["Mgr.dept"], weak
    assert "is readonly" in err, err  # Tier 2 note preserved (readonly is a fixed edge, like const)


def test_explicit_weak_inside_cycle_honoured():
    # next + parent self-cycle, parent annotated weak: exactly that edge breaks.
    weak, err = analyse(
        "class Node { Node? next; weak { Node? parent; } }")
    assert weak == ["Node.parent"], weak
    assert err.strip() == "", err  # no warning when the designer chose the break


def test_explicit_strong_not_auto_broken():
    # A 2-node collection cycle, but the back-ref is pinned strong by the user.
    weak, _ = analyse(
        "class Zoo { Array#Beast all; } class Beast { strong { Zoo? z; } }")
    assert weak == [], weak


# ── Self-reference handling ───────────────────────────────────────────────────

def test_single_self_reference_is_spine():
    # A lone 'next' (linked-list spine) must never be auto-weakened.
    weak, err = analyse("class Node { Node? next; }")
    assert weak == [], weak
    assert err.strip() == "", err


def test_ambiguous_self_pair_warns():
    # next + parent, no annotation, no owner signal: ambiguous -> warn, no weaken.
    weak, err = analyse("class Node { Node? next; Node? parent; }")
    assert weak == [], weak
    assert "'Node.next' and 'Node.parent' both refer to their own class 'Node'" in err, err
    # the report offers both answers: a back-reference is weak, a tree's children strong
    assert "'weak { }'" in err and "'strong { }'" in err, err


def test_tree_children_marked_strong_are_not_reported():
    # l and r are two child edges, not a mutual
    # reference. Marked strong { }, the author has said so — it used to warn
    # "no weakenable reference", so a correct binary tree could not be silenced.
    weak, err = analyse("class T { strong { T? l; T? r; } Int v; }")
    assert weak == [], weak
    assert err.strip() == "", err


def test_one_of_two_self_references_marked_strong_still_reported():
    weak, err = analyse("class T { strong { T? next; } T? prev; }")
    assert weak == [], weak
    assert "both refer to their own class 'T'" in err, err


def test_untyped_collection_does_not_weaken_self_loop():
    # Adversarial  follow-up: Step 6's "holds an untyped collection"
    # heuristic must not apply to a self-loop — src and dst are the same class, so the
    # evidence says nothing about direction. Before the guard, a linked list whose
    # nodes carry an untyped Array had `next` weakened and the list freed past the head.
    weak, err = analyse("class Node { Node? next; Array payload; }")
    assert weak == [], weak
    assert err.strip() == "", err
    # The heuristic still fires for a genuine back-reference into such a class.
    weak, err = analyse("class Node { Array payload; } class Cursor { Node? at; }")
    assert weak == ["Cursor.at"], weak
    assert "untyped collection" in err, err


def test_cycle_report_names_self_reference_as_spine():
    # Adversarial : a lone self-reference beside a typed
    # non-user-type collection (Array#Int) reaches neither Step 5 nor Step 6. The
    # build stays silent (by design, see test_single_self_reference_is_spine), but
    # --cycle-report must not call the self-loop "no cycle".
    prog = Parser(Lexer("class Node { Node? other; Array#Int payload; }").tokenize()).parse()
    cg = CppCodeGen()
    for d in prog.declarations:
        if isinstance(d, ClassDecl):
            cg.classes[d.name] = d
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        cg._analyse_ownership(prog)
    assert err.getvalue().strip() == "", err.getvalue()   # build output unchanged
    report = cg.format_ownership_graph()
    assert "no cycle" not in report, report
    assert "assumed spine" in report, report
    assert "Self-references left strong" in report, report
    assert "will leak" in report, report
    # A genuine non-cyclic edge still reads "default (no cycle)".
    prog2 = Parser(Lexer("class A { B? b; }  class B { Int n; }").tokenize()).parse()
    cg2 = CppCodeGen()
    for d in prog2.declarations:
        if isinstance(d, ClassDecl):
            cg2.classes[d.name] = d
    with contextlib.redirect_stderr(io.StringIO()):
        cg2._analyse_ownership(prog2)
    report2 = cg2.format_ownership_graph()
    assert "default (no cycle)" in report2, report2
    assert "Self-references" not in report2, report2


if __name__ == "__main__":
    import os
    _tests = (
        test_three_node_cycle_one_weak,
        test_four_node_cycle_one_weak,
        test_diamond_no_weak,
        test_ambiguous_cycle_left_strong_and_reported,
        test_typed_collection_exact_break,
        test_unrelated_typed_collection_no_false_positive,
        test_untyped_collection_fallback_still_weakens,
        test_const_asymmetry_two_node,
        test_explicit_weak_inside_cycle_honoured,
        test_explicit_strong_not_auto_broken,
        test_single_self_reference_is_spine,
        test_ambiguous_self_pair_warns,
        test_tree_children_marked_strong_are_not_reported,
        test_one_of_two_self_references_marked_strong_still_reported,
        test_untyped_collection_does_not_weaken_self_loop,
        test_cycle_report_names_self_reference_as_spine,
    )
    # Run every case twice: once with whichever backend codegen would pick on this
    # machine (the native ownership_app when built), and once with the Python
    # analysis forced. The two are meant to be identical; a bug in one was invisible
    # for as long as the other was preferred.
    _saved = os.environ.get("YEET_OWNERSHIP_BIN")
    for label, forced in (("", False), (" [python-forced]", True)):
        if forced:
            os.environ["YEET_OWNERSHIP_BIN"] = os.path.join(os.path.dirname(__file__), ".no-such-binary")
        for fn in _tests:
            check(fn.__name__ + label, fn)
    if _saved is None:
        os.environ.pop("YEET_OWNERSHIP_BIN", None)
    else:
        os.environ["YEET_OWNERSHIP_BIN"] = _saved
    sys.exit(R.finish())
