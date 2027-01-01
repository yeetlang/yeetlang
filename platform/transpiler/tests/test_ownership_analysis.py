#!/usr/bin/env python3
"""
test_ownership_analysis.py — unit tests for the extracted pure ARC analysis.

Adversarial handoff §4.1/§4.6: ownership_analysis.analyse() is a free function
(data in, data out), so the graph build, Tarjan SCC, the break tiers and the
legacy heuristic can be exercised on hand-built graphs with no CppCodeGen and no
g++ — the thing that was impossible while the logic lived on the 6k-line god
object. Each case builds `(class_props, explicit)` directly, where

    class_props = {class: [(prop, type, is_const, is_coll, elem), ...]}
    explicit    = {"Class.prop": "weak" | "strong"}

and is_const is "const" / "readonly" / False (a truthy tri-state, not a bool).

Covered: diamond (no cycle), self-loop spine vs tree, const-asymmetry,
collection-asymmetry, Tier-3 ambiguity, transitive 3-cycle, the legacy
untyped-collection heuristic (and its self-loop skip), explicit authority, the
no-weakenable leak-safe case, and the readonly-as-const regression guard for the
one divergence that shipped (Python once dropped `readonly` owners from Tier 2).
A final case cross-checks that CppCodeGen's adapter yields the same decisions as
the pure function, pinning the §4.1 wiring.

    python3 test_ownership_analysis.py
    python3 test_ownership_analysis.py -v
"""

import os, sys

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)
from transpiler import ownership_analysis as oa                      # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter                                         # noqa: E402

R = Reporter("Ownership analysis    (pure module, hand-built graphs; §4.1/§4.6)")


def scalar(prop, type_, is_const=False):
    return (prop, type_, is_const, False, "")


def coll(prop, elem):
    # A typed collection: is_coll True, element type carried in `elem`.
    return (prop, "Array", False, True, elem)


def bare_coll(prop):
    # An untyped collection: is_coll True, no element type.
    return (prop, "Array", False, True, "")


def weak_keys(result):
    return sorted(k for k, v in result.ownership.items() if v == "weak")


def check(name, fn):
    return R.run(name, fn)


# ── no cycle ──────────────────────────────────────────────────────────────────

def test_diamond_no_weak():
    cp = {
        "A": [scalar("b", "B"), scalar("c", "C")],
        "B": [scalar("d", "D")],
        "C": [scalar("d", "D")],
        "D": [scalar("x", "String")],   # String is not a user class -> no edge
    }
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)
    assert r.unresolved == [], r.unresolved


def test_non_user_types_make_no_edges():
    cp = {"A": [scalar("n", "Int"), scalar("s", "String")]}
    r = oa.analyse(cp, {})
    assert r.ref_edges == [], r.ref_edges
    assert weak_keys(r) == [], weak_keys(r)


# ── two-node tiers ──────────────────────────────────────────────────────────

def test_const_asymmetry_breaks_mutable_backref():
    # A owns B by const ref; B points back mutably -> B.a is the back-reference.
    cp = {"A": [scalar("b", "B", "const")], "B": [scalar("a", "A")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == ["B.a"], weak_keys(r)
    assert "tier2" in r.reasons["B.a"], r.reasons
    assert any("inferred owner" in n for n in r.notes), r.notes


def test_readonly_counts_as_const_owner():
    # Regression guard for the shipped divergence: `readonly` must count as a
    # const owner (Tier 2), exactly as the native Bool isConst does. If it were
    # treated as mutable, this cycle would become Tier-3 ambiguous and weaken
    # nothing (a leak), diverging from native.
    cp = {"A": [scalar("b", "B", "readonly")], "B": [scalar("a", "A")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == ["B.a"], weak_keys(r)
    assert "readonly" in r.reasons["B.a"], r.reasons["B.a"]


def test_collection_asymmetry_breaks_scalar_backref():
    cp = {"Zoo": [coll("all", "Beast")], "Beast": [scalar("z", "Zoo")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == ["Beast.z"], weak_keys(r)
    assert "tier1" in r.reasons["Beast.z"], r.reasons


def test_unrelated_typed_collection_no_false_positive():
    # Logger holds Array#String (not Sink); the old "has any collection" rule
    # would wrongly weaken Sink.owner. Exact typed edges must not.
    cp = {"Logger": [coll("lines", "String")], "Sink": [scalar("owner", "Logger")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)


def test_tier3_ambiguous_left_strong_and_reported():
    cp = {"A": [scalar("b", "B")], "B": [scalar("a", "A")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)
    assert len(r.unresolved) == 1 and "could not infer" in r.unresolved[0]["label"], r.unresolved


# ── transitive cycle ──────────────────────────────────────────────────────────

def test_three_node_cycle_one_weak_with_note():
    # A -> B -> C, and C owns Array#A : a 3-node cycle with a collection owner.
    cp = {"A": [scalar("b", "B")], "B": [scalar("c", "C")], "C": [coll("items", "A")]}
    r = oa.analyse(cp, {})
    assert len(weak_keys(r)) == 1, weak_keys(r)
    assert weak_keys(r)[0] in ("A.b", "B.c"), weak_keys(r)
    assert any("cycle among [A, B, C]" in n for n in r.notes), r.notes


def test_break_edge_is_deterministic_min_key():
    # Two equally-valid back-references in a collection-owner cycle: the sorted
    # minimum key is chosen, deterministically.
    cp = {
        "Hub": [coll("spokes", "Node")],
        "Node": [scalar("hub", "Hub"), scalar("also", "Hub")],
    }
    r = oa.analyse(cp, {})
    assert weak_keys(r) == ["Node.also"], weak_keys(r)  # 'also' < 'hub'


# ── self references ────────────────────────────────────────────────────────────

def test_self_loop_spine_not_weakened():
    # A single self-reference (list 'next') is a spine, never weakened.
    cp = {"Node": [scalar("next", "Node")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)
    assert r.unresolved == [], r.unresolved


def test_self_loop_ambiguous_pair_reported():
    # Two self-references (prev/next or left/right) are ambiguous: leave strong,
    # report once with the prev/next vs left/right guidance.
    cp = {"Node": [scalar("prev", "Node"), scalar("next", "Node")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)
    assert len(r.unresolved) == 1 and "own class 'Node'" in r.unresolved[0]["label"], r.unresolved


def test_self_loop_pair_all_strong_is_silenced():
    # The author pinned both strong { } (a binary tree's left/right): no report.
    cp = {"Node": [scalar("left", "Node"), scalar("right", "Node")]}
    explicit = {"Node.left": "strong", "Node.right": "strong"}
    r = oa.analyse(cp, explicit)
    assert r.unresolved == [], r.unresolved
    assert r.ownership == {"Node.left": "strong", "Node.right": "strong"}, r.ownership


# ── Step 6: legacy untyped-collection heuristic ───────────────────────────────

def test_untyped_collection_heuristic_weakens_scalar():
    # A.b : B scalar; B holds a bare (untyped) collection -> heuristic weakens A.b.
    cp = {"A": [scalar("b", "B")], "B": [bare_coll("items")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == ["A.b"], weak_keys(r)
    assert "heuristic" in r.reasons["A.b"], r.reasons


def test_untyped_collection_heuristic_skips_self_loop():
    # Node.next : Node, and Node holds a bare collection. The self-loop guard must
    # skip Step 6 here, or every node past the head is freed.
    cp = {"Node": [scalar("next", "Node"), bare_coll("payload")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)


def test_untyped_collection_heuristic_skips_const():
    cp = {"A": [scalar("b", "B", "const")], "B": [bare_coll("items")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)


# ── explicit authority & leak-safe default ────────────────────────────────────

def test_explicit_weak_is_authoritative_and_breaks_cycle():
    cp = {"A": [scalar("b", "B")], "B": [scalar("a", "A")]}
    r = oa.analyse(cp, {"B.a": "weak"})
    assert r.ownership["B.a"] == "weak", r.ownership
    assert "explicit weak" in r.reasons["B.a"], r.reasons
    assert r.unresolved == [], r.unresolved  # chosen break resolves the cycle


def test_no_weakenable_edge_is_leak_safe_reported():
    # Both edges const -> nothing safe to weaken; leak-safe, reported.
    cp = {"A": [scalar("b", "B", "const")], "B": [scalar("a", "A", "const")]}
    r = oa.analyse(cp, {})
    assert weak_keys(r) == [], weak_keys(r)
    assert len(r.unresolved) == 1 and "no weakenable reference" in r.unresolved[0]["label"], r.unresolved


# ── adapter cross-check (pins §4.1 wiring) ────────────────────────────────────

def test_adapter_matches_pure_function():
    # The CppCodeGen adapter must produce exactly the pure function's decisions.
    import io, contextlib
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser
    from transpiler.codegen import CppCodeGen
    from transpiler.ast_nodes import ClassDecl
    src = "class Zoo { Array#Beast all; } class Beast { Zoo? z; }"
    prog = Parser(Lexer(src).tokenize()).parse()
    cg = CppCodeGen()
    for d in prog.declarations:
        if isinstance(d, ClassDecl):
            cg.classes[d.name] = d
    with contextlib.redirect_stderr(io.StringIO()):
        cg._analyse_ownership(prog)
    adapter = sorted(k for k, v in cg._ownership.items() if v == "weak")

    class_props, explicit = cg._collect_ownership_inputs(prog)
    pure = weak_keys(oa.analyse(class_props, explicit))
    assert adapter == pure == ["Beast.z"], (adapter, pure)


TESTS = [
    ("diamond: no weak", test_diamond_no_weak),
    ("non-user types make no edges", test_non_user_types_make_no_edges),
    ("const asymmetry breaks mutable back-ref", test_const_asymmetry_breaks_mutable_backref),
    ("readonly counts as a const owner (shipped-divergence guard)", test_readonly_counts_as_const_owner),
    ("collection asymmetry breaks scalar back-ref", test_collection_asymmetry_breaks_scalar_backref),
    ("unrelated typed collection: no false positive", test_unrelated_typed_collection_no_false_positive),
    ("tier-3 ambiguous: strong + reported", test_tier3_ambiguous_left_strong_and_reported),
    ("transitive 3-cycle: one weak + note", test_three_node_cycle_one_weak_with_note),
    ("break edge is deterministic (min key)", test_break_edge_is_deterministic_min_key),
    ("self-loop spine: not weakened", test_self_loop_spine_not_weakened),
    ("self-loop ambiguous pair: reported", test_self_loop_ambiguous_pair_reported),
    ("self-loop pair all strong: silenced", test_self_loop_pair_all_strong_is_silenced),
    ("untyped-collection heuristic weakens scalar", test_untyped_collection_heuristic_weakens_scalar),
    ("untyped-collection heuristic skips self-loop", test_untyped_collection_heuristic_skips_self_loop),
    ("untyped-collection heuristic skips const", test_untyped_collection_heuristic_skips_const),
    ("explicit weak is authoritative", test_explicit_weak_is_authoritative_and_breaks_cycle),
    ("no weakenable edge: leak-safe + reported", test_no_weakenable_edge_is_leak_safe_reported),
    ("adapter matches pure function", test_adapter_matches_pure_function),
]


def main():
    for name, fn in TESTS:
        check(name, fn)
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
