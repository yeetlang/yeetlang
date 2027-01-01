#!/usr/bin/env python3
"""
test_arc_collection.py — ARC Gap B: collection-mediated cycle precision

Gap A already made typed collections produce exact graph edges. Gap B finishes
the job:
  - typed Array#X gives an exact break (item back-ref weak, container not);
  - an unrelated typed collection (Array#String) never weakens an owning ref
    (the old "has any collection" false positive is gone);
  - the remaining untyped-collection heuristic is tightened so a const (owner)
    reference is not weakened (handoff Gap B, item 2);
  - every collection-asymmetry inference now emits a note, so the previously
    silent Tier 1 path is auditable (handoff Gap B, item 3).

    python3 test_arc_collection.py
    python3 test_arc_collection.py -v
"""

import os, sys, io, contextlib

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)
from transpiler.lexer import Lexer                                  # noqa: E402
from transpiler.parser import Parser                                # noqa: E402
from transpiler.codegen import CppCodeGen                           # noqa: E402
from transpiler.ast_nodes import ClassDecl                          # noqa: E402

VERBOSE = "-v" in sys.argv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
R = Reporter("ARC collection ARC   (collection-asymmetry precision, Gap B)")


def analyse(src):
    prog = Parser(Lexer(src).tokenize()).parse()
    cg = CppCodeGen()
    for d in prog.declarations:
        if isinstance(d, ClassDecl):
            cg.classes[d.name] = d
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        cg._analyse_ownership(prog)
    weak = sorted(k for k, v in cg._ownership.items() if v == "weak")
    return weak, err.getvalue()


def check(name, fn):
    return R.run(name, fn)


# ── Handoff fixture 1: typed container/item is exact ──────────────────────────

def test_typed_container_item_back_ref_weak_container_not():
    weak, _ = analyse(
        "class Kennel { Array#Animal residents; } class Animal { Kennel? home; }")
    # The item's back-reference is weakened; the container's collection is not.
    assert weak == ["Animal.home"], weak
    assert "Kennel.residents" not in weak  # collection edge never weakened


# ── Handoff fixture 2: unrelated typed collection is not an ownership signal ──

def test_unrelated_array_string_does_not_weaken_owning_ref():
    # Cache holds Array#String (log lines) and a real owning ref to Worker.
    # The old heuristic would have weakened Worker.cache; exact matching must not.
    weak, _ = analyse(
        "class Cache { Array#String lines; Worker? worker; } class Worker { Cache? cache; }")
    assert "Worker.cache" not in weak, weak
    assert "Cache.worker" not in weak, weak  # neither side: it's an ambiguous plain cycle
    assert weak == [], weak


# ── Tightening (Gap B item 2): const reference is owner evidence ──────────────

def test_const_ref_into_untyped_collection_holder_not_weakened():
    weak, _ = analyse("class Owner { readonly Item it; } class Item { Array notes; }")
    assert weak == [], weak


def test_untyped_fallback_still_weakens_non_const():
    weak, err = analyse("class Owner { Item it; } class Item { Array notes; }")
    assert weak == ["Owner.it"], weak
    assert "untyped collection" in err, err  # heuristic note present


# ── Visibility (Gap B item 3): collection inferences emit notes ───────────────

def test_typed_collection_inference_is_noted():
    _, err = analyse(
        "class Kennel { Array#Animal residents; } class Animal { Kennel? home; }")
    assert "auto-weakened 'Animal.home'" in err, err
    assert "owns a collection of 'Animal'" in err, err


def test_untyped_collection_note_points_at_typed_fix():
    _, err = analyse("class Zoo { Array all; } class Beast { Zoo? z; }")
    assert "Array#Beast" in err, err  # note suggests the exact-analysis fix


if __name__ == "__main__":
    _TESTS = (
        test_typed_container_item_back_ref_weak_container_not,
        test_unrelated_array_string_does_not_weaken_owning_ref,
        test_const_ref_into_untyped_collection_holder_not_weakened,
        test_untyped_fallback_still_weakens_non_const,
        test_typed_collection_inference_is_noted,
        test_untyped_collection_note_points_at_typed_fix,
    )
    # Run every case twice: native-preferred and Python-forced (see test_arc_cycles.py;
    # the readonly Tier-2 miss hid behind the preferred backend ).
    import os
    _saved = os.environ.get("YEET_OWNERSHIP_BIN")
    for _label, _forced in (("", False), (" [python-forced]", True)):
        if _forced:
            os.environ["YEET_OWNERSHIP_BIN"] = os.path.join(os.path.dirname(__file__), ".no-such-binary")
        for fn in _TESTS:
            check(fn.__name__ + _label, fn)
    if _saved is None:
        os.environ.pop("YEET_OWNERSHIP_BIN", None)
    else:
        os.environ["YEET_OWNERSHIP_BIN"] = _saved
    sys.exit(R.finish())
