#!/usr/bin/env python3
"""--value-report — every declared Int/Float/Bool slot carried as a Value is listed once.

The report is the boxing counterpart of --cycle-report (audit report §2
item 3): the developer-facing list of where scalar code pays the D2 cost, and the
prerequisite for any lever over it. These pin: every slot kind is captured (local,
param, return, property), all three scalar types are, a slot is listed once however
many times map_type is queried for its annotation, typed collections are not listed,
and nothing is recorded unless the flag is on.
"""
import os, sys, io, contextlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))
sys.path.insert(0, HERE)
from transpiler.lexer import Lexer                                   # noqa: E402
from transpiler.parser import Parser                                 # noqa: E402
from transpiler.codegen import CppCodeGen                            # noqa: E402
from _report import Reporter                                         # noqa: E402

R = Reporter("Value report          (--value-report: boxed declared scalars, D2)")

SRC = """// yeet:allow-multiclass
class Acc {
    Int count;
    Float total;
    Array#Int xs;
    - init { self.count = 0; self.total = 0.0; self.xs = [Array initWithType:Int]; }
    - (Int) addTwice:(Int)a and:(Int)b { return a + a + b; }
    - (Bool) isBig:(Int)n { Bool big = n > 100; return big; }
    - (String) name { return "acc"; }
}
class App {
    + (void) main {
        Acc a = [Acc init];
        Int t = [a addTwice:1 and:2];
        Float f = 1.5;
        String s = [a name];
    }
}
"""


def generate(src, flag):
    prog = Parser(Lexer(src).tokenize()).parse()
    cg = CppCodeGen()
    cg.value_report = flag
    with contextlib.redirect_stderr(io.StringIO()):
        cg.generate(prog)
    return cg


def test_every_slot_kind_and_scalar_type_is_listed():
    cg = generate(SRC, True)
    sites = {(s["kind"], s["label"], s["type"]) for s in cg._value_sites}
    assert ("property", "count", "Int") in sites, sites
    assert ("property", "total", "Float") in sites, sites
    assert ("param", "param a", "Int") in sites and ("param", "param b", "Int") in sites, sites
    assert ("return", "return", "Int") in sites, sites
    assert ("return", "return", "Bool") in sites, sites
    assert ("local", "local big", "Bool") in sites, sites
    assert ("local", "local t", "Int") in sites and ("local", "local f", "Float") in sites, sites


def test_strings_and_typed_collections_are_not_scalars():
    cg = generate(SRC, True)
    assert not any(s["type"].startswith("String") for s in cg._value_sites), cg._value_sites
    assert not any(s["label"] == "xs" for s in cg._value_sites), cg._value_sites


def test_each_slot_is_listed_once():
    cg = generate(SRC, True)
    keys = [(s["scope"], s["kind"], s["label"], s["line"]) for s in cg._value_sites]
    assert len(keys) == len(set(keys)), keys


def test_report_groups_by_method_and_totals():
    cg = generate(SRC, True)
    rep = cg.format_value_report()
    assert "Acc -addTwice:and:" in rep, rep
    assert "App +main" in rep, rep
    assert "Totals:" in rep and "param 3" in rep and "property 2" in rep, rep


def test_silent_without_the_flag():
    cg = generate(SRC, False)
    assert cg._value_sites == [], cg._value_sites
    assert "(none)" in cg.format_value_report()


# ── tranche 1: the escape analysis behind the reason column (scalar_escape.py) ──────
ESC = """// yeet:allow-multiclass
class Esc {
    Int prop;
    - initWith:(Int)seed { self.prop = seed; }
    - (Int) passes:(Int)a to:(Array)sink {
        Array mine = [Array init];
        [mine append:a];                       // passing a raw slot boxes at the call, not a disqualifier
        self.prop = a;                         // storing into a property: boundary box
        return a;                              // returning: tranche 2's business, not a disqualifier
    }
    - (Float) widens:(Int)n { Float f = n; f = f + n; return f; }
    - (void) reasons:(Array)untyped {
        Int fromUntyped = [untyped at:0];
        Int cap = 1;
        [untyped forEach:@(Int)x with:<cap as c2> do:{ Int inner = x + c2; }];
        Int? nullable = null;                  // a `T?` can never be assigned to a non-optional: the checker rejects it
        Int reassigned = 1;
        unchecked { reassigned = reassigned * 31; }
        repeat 3 as i { reassigned = reassigned + i; }
        const c = [untyped count];
        Int fromCount = c;
        Int held = 2;                          // a plain capture: the closure holds the raw slot
        [untyped forEach:@(Int)x with:<held> do:{ held = held + x; }];
        Int snap = 3;                          // a `copy` snapshot is cloned: still a disqualifier
        [untyped forEach:@(Int)x with:<copy snap> do:{ Int seenSnap = snap + x; }];
    }
}
class App { + (void) main { Esc e = [Esc initWith:1]; [e reasons:@[]]; } }
"""


def _sites(cg):
    return {(s["scope"].split(" ", 1)[-1], s["label"]): s for s in cg._value_sites}


def test_eligible_slots_and_the_non_disqualifiers():
    st = _sites(generate(ESC, True))
    for key in (("-passes:to:", "param a"), ("-widens:", "param n"), ("-widens:", "local f"),
                ("-initWith:", "param seed"), ("-reasons:", "local reassigned"),
                ("-reasons:", "local i (repeat index)"), ("-reasons:", "local fromCount"),
                ("-reasons:", "local held")):
        assert key in st, (key, sorted(st))
        # eligible: None (not emitted raw in this session — a param, or Float/Bool) or
        # "RAW" (an Int local, emitted as int64_t since session 2a)
        assert st[key]["reason"] in (None, "RAW"), (key, st[key]["reason"])


def test_each_disqualifying_reason():
    st = _sites(generate(ESC, True))
    r = lambda label: st[("-reasons:", label)]["reason"]
    assert r("local fromUntyped").startswith("assigned from an expression of unknown type at line 13"), r("local fromUntyped")
    assert "[… at:]" in r("local fromUntyped")
    assert r("local cap") == "captured under another name by a closure at line 15", r("local cap")
    assert r("local snap") == "captured as a `copy` snapshot by a closure at line 25", r("local snap")
    assert r("local inner") == "declared inside a closure body — not this tranche", r("local inner")
    assert r("local nullable") == "nullable: the null needs the tag", r("local nullable")


def test_send_site_lookups_are_not_slots_and_init_params_are():
    cg = generate(ESC, True)
    labels = [(s["scope"], s["kind"], s["label"]) for s in cg._value_sites]
    assert all(l[2] for l in labels), labels                          # no unlabelled "slot"
    assert len(labels) == len(set(labels)), labels                    # one entry per declaration
    assert any(k == "param" and l == "param seed" for _, k, l in labels), labels
    rep = cg.format_value_report()
    assert "Tranche 1 (locals + parameters, non-nullable):" in rep, rep
    assert "raw-eligible" in rep, rep
    assert ("raw (emitted int64_t)" in rep), rep      # tranche 2b: the Int property is raw
    assert ("raw (emitted int64_t)" in rep or "return — not raw" in rep), rep   # tranche 2a: a return is RAW or says why not


if __name__ == "__main__":
    for fn in (test_every_slot_kind_and_scalar_type_is_listed,
               test_eligible_slots_and_the_non_disqualifiers,
               test_each_disqualifying_reason,
               test_send_site_lookups_are_not_slots_and_init_params_are,
               test_strings_and_typed_collections_are_not_scalars,
               test_each_slot_is_listed_once,
               test_report_groups_by_method_and_totals,
               test_silent_without_the_flag):
        R.run(fn.__name__, fn)
    sys.exit(R.finish())
