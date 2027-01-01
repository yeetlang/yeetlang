#!/usr/bin/env python3
"""
A by-value String parameter is moved at its last use, not copied.

A String (or other Value-carried) parameter is a `::Yeet::Core::Value` passed by value, and
copying one that holds a heap String is an atomic count up and, later, down. A method that
stores its parameter made three copies; only the caller's is needed (strings.copy_256: 102 -> 55 instructions). This file pins where the transpiler now writes
`::std::move`:
  * in every forwarding call it generates — trampoline -> impl, trampoline -> hop, an init's
    factory -> constructor — for parameters declared exactly `::Yeet::Core::Value name`;
    reference parameters (arrays, typed objects) are passed on untouched;
  * in the body, `target = p;` when that is the parameter's ONLY mention in the method and it
    is not in a loop or a closure;
and where it must not: a parameter mentioned twice (stored and returned, stored twice,
interpolated, captured, re-declared), a store inside a loop or a closure, a store that goes
through a conversion. YEET_PARAM_MOVE=0 switches all of it off.
Runtime behaviour (the caller keeps its value; what was stored is right) is pinned in
Yeet.Core/tests/ParamMoveTests.yeet.
"""
import os, sys, io, re, contextlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))
sys.path.insert(0, HERE)
from transpiler.lexer import Lexer                                   # noqa: E402
from transpiler.parser import Parser                                 # noqa: E402
from transpiler.codegen import CppCodeGen                            # noqa: E402
from _report import Reporter                                         # noqa: E402

R = Reporter("Parameter moves       (a stored String parameter is moved at its last use)")

SRC = """// yeet:allow-multiclass
class Box {
    String held = ""; String other = ""; Array#Int tags = @[]; Box? next = null; Int n = 0; Float f = 0.0;
    - initWithText:(String)t tags:(Array#Int)g next:(Box?)b count:(Int)c { self.held = t; self.tags = g; self.next = b; self.n = c; }
    - (void) keep:(String)s { self.held = s; }
    - (void) keepBoth:(String)a and:(String)b { self.held = a; self.other = b; }
    - (String) keepAndReturn:(String)s { self.held = s; return s; }
    - (void) keepTwice:(String)s { self.held = s; self.other = s; }
    - (void) keepInLoop:(String)s { repeat 3 as i { self.held = s; } }
    - (void) keepUntil:(String)s { until (self.n > 3) { self.held = s; self.n = self.n + 1; } }
    - (void) keepInBranch:(String)s { if (self.n > 0) { self.held = s; } }
    - (String) keepAndShow:(String)s { String d = $"<{s}>"; self.held = s; return d; }
    - (void) keepByClosure:(String)s { Array#Int xs = @[1]; [xs forEach:@(Int)i with:<s, self as me> do:{ me.held = s; }]; }
    - (void) keepLocal:(String)s { String mine = ""; mine = s; self.held = mine; }
    - (void) retag:(Array#Int)g { self.tags = g; }
    - (void) link:(Box?)b { self.next = b; }
    - (void) count:(Int)c { self.n = c; }
    - (void) scale:(Float)x { self.f = x; }
    - (Int) measure:(String)s { return [s length]; }
}
class App { + (void) main { ConsoleStream out = [Console stdout]; Box b = [Box init]; [b keep:"x"]; [out writeLine:b.held]; } }
"""


def gen(src=SRC, threaded=False):
    prog = Parser(Lexer(src).tokenize()).parse()
    cg = CppCodeGen()
    if threaded:      # as in a program that links the bus: the full trampoline (lane check + hop)
        cg._single_threaded_cache = False
    with contextlib.redirect_stderr(io.StringIO()):
        return cg.generate(prog)


def body(cpp, signature):
    """The text of the member whose definition line contains `signature`, up to its `}`."""
    i = cpp.index(signature)
    i = cpp.rindex("\n", 0, i) + 1
    return cpp[i:cpp.index("\n}", i)]


def test_forwarding_calls_move_value_parameters_only():
    cpp = gen()
    # trampoline -> impl
    assert "_keep_impl(::std::move(s));" in body(cpp, "void Box::keep(::Yeet::Core::Value s)"), cpp
    assert "_keepBoth_and_impl(::std::move(a), ::std::move(b));" in cpp, cpp
    assert "return _keepAndReturn_impl(::std::move(s));" in cpp, cpp
    # reference parameters are passed on as they are
    assert "_retag_impl(g);" in cpp and "_link_impl(b);" in cpp, cpp
    # an init's factory -> constructor: the Values are moved, the references are not
    assert "::std::make_shared<" in cpp
    fac = re.search(r"return ::std::make_shared<[^>]+>\(([^;]*)\);", cpp[cpp.index("initWithText_tags_next_count("):]).group(1)
    assert fac == "::std::move(t), g, b, ::std::move(c)", fac


def test_the_full_trampoline_moves_on_both_branches():
    cpp = gen(threaded=True)
    t = body(cpp, "void Box::keep(::Yeet::Core::Value s)")
    assert "_yeet_home_lane->is_current()" in t, t                  # the lane check is there
    assert t.count("_keep_impl(::std::move(s));") == 1, t           # inline branch, then `return;`
    assert "_keep_hop(::std::move(s));" in t, t                     # the other branch's last use
    hop = body(cpp, "Box::_keep_hop(::Yeet::Core::Value s)")
    assert "s = ::Yeet::Core::yeet_lane_copy(s)" in hop, hop        # the hop still CLONES (D5)
    assert "::std::move" not in hop, hop


def test_a_parameter_stored_once_is_moved_into_place():
    cpp = gen()
    assert "this->held = ::std::move(s);" in body(cpp, "Box::_keep_impl("), cpp
    both = body(cpp, "Box::_keepBoth_and_impl(")
    assert "this->held = ::std::move(a);" in both and "this->other = ::std::move(b);" in both, both
    assert "this->held = ::std::move(s);" in body(cpp, "Box::_keepInBranch_impl("), cpp   # a branch runs once
    ctor = body(cpp, "inline Box::Box(::Yeet::Core::Value t")
    assert "this->held = ::std::move(t);" in ctor, ctor


def test_a_parameter_mentioned_twice_or_stored_repeatedly_is_copied():
    cpp = gen()
    for sig in ("Box::_keepAndReturn_impl(", "Box::_keepTwice_impl(", "Box::_keepInLoop_impl(",
                "Box::_keepUntil_impl(", "Box::_keepAndShow_impl(", "Box::_keepByClosure_impl(",
                "Box::_measure_impl("):
        b = body(cpp, sig)
        assert "::std::move" not in b, (sig, b)
    assert "this->held = s;" in body(cpp, "Box::_keepTwice_impl("), cpp
    # a local is not a parameter: it is copied, whatever was stored into it
    assert "this->held = mine;" in body(cpp, "Box::_keepLocal_impl("), cpp


def test_references_and_converted_scalars_are_left_alone():
    cpp = gen()
    assert "this->tags = g;" in body(cpp, "Box::_retag_impl("), cpp
    assert "this->next = b;" in body(cpp, "Box::_link_impl("), cpp
    for sig in ("Box::_count_impl(", "Box::_scale_impl("):
        assert "::std::move" not in body(cpp, sig), (sig, body(cpp, sig))
    ctor = body(cpp, "inline Box::Box(::Yeet::Core::Value t")
    assert "::std::move(c)" not in ctor and "::std::move(g)" not in ctor and "::std::move(b)" not in ctor, ctor


def test_the_switch_turns_every_move_off():
    old = os.environ.get("YEET_PARAM_MOVE")
    os.environ["YEET_PARAM_MOVE"] = "0"
    try:
        off = gen()
    finally:
        if old is None:
            del os.environ["YEET_PARAM_MOVE"]
        else:
            os.environ["YEET_PARAM_MOVE"] = old
    on = gen()
    assert "::std::move(s)" not in off and "_keep_impl(s);" in off and "this->held = s;" in off, off
    # and the moves are the ONLY difference
    assert re.sub(r"::std::move\((\w+)\)", r"\1", on) == re.sub(r"::std::move\((\w+)\)", r"\1", off)
    assert on != off


if __name__ == "__main__":
    for fn in (test_forwarding_calls_move_value_parameters_only,
               test_the_full_trampoline_moves_on_both_branches,
               test_a_parameter_stored_once_is_moved_into_place,
               test_a_parameter_mentioned_twice_or_stored_repeatedly_is_copied,
               test_references_and_converted_scalars_are_left_alone,
               test_the_switch_turns_every_move_off):
        R.run(fn.__name__, fn)
    sys.exit(R.finish())
