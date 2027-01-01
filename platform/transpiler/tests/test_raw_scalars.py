#!/usr/bin/env python3
"""Tranche 1, sessions 2a/2b/2c — eligible Int / Float / Bool locals and parameters are carried raw.

Pins:
  * the b_loop shape: both hot locals are int64_t and every operator in the loop is the
    raw checked helper (no Value temporary) — the 241 → 16 instructions/iteration result;
  * (2b) an eligible Float local is a double through yeet_arg_float, an eligible Bool
    local a bool through yeet_arg_bool; `%` with a Float operand goes to
    yeet_float_remainder and `Int / Float` is the plain operator (not yeet_int_divide);
  * a slot the analysis disqualifies stays a Value (captured under another name, assigned from untyped,
    nullable), and returns / properties stay Values (D2 holds there);
  * (2c) an eligible PARAMETER keeps its Value in the signature (callers, virtual
    dispatch, the home-lane trampoline unchanged) and is rebound raw at the top of the
    body — `auto& __yeet_p_n = n; { int64_t n = yeet_arg_int(__yeet_p_n); … }` — one
    unbox per call; a mistyped parameter, or one captured under another name, stays a Value;
    a plainly captured local or parameter is raw, in the frame and in the closure;
    inits are not split;
  * the shapes on which raw and Value would disagree —
    `if (n)` on a number, `!n`, Bool arithmetic, a Float shift, Bool-vs-number `==` — are
    compile errors (texts pinned in test_codegen), so the carrier never meets them;
  * a Float slot holds a Float: a Value-carried
    non-nullable Float local is stored through yeet_float_box with the switch on OR off
    (the coercion is a semantic fix, not part of the carrier choice);
  * the kill switch YEET_RAW_SCALARS=0 gives byte-identical output to a program with no
    eligible slot, and for any program the on/off difference is confined to raw-slot
    lines (declaration, assignment, `for (int64_t`) — the "nothing else changes" rule;
  * the report marks an emitted-raw slot as RAW, with its carrier.
Runtime semantics (overflow still throws on a raw local; unchecked wraps on one; Float
and Bool raw locals agree with the Value carrier; `Float f = 3` is 3.0) are pinned in
Yeet.Core/tests/AuditRegressionTests.yeet.
"""
import os, sys, io, re, contextlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))
sys.path.insert(0, HERE)
from transpiler.lexer import Lexer                                   # noqa: E402
from transpiler.parser import Parser                                 # noqa: E402
from transpiler.codegen import CppCodeGen                            # noqa: E402
from _report import Reporter                                         # noqa: E402

R = Reporter("Raw scalars           (tranche 1 / 2a-2c: eligible Int, Float, Bool locals and params raw)")

LOOP = """class App {
    + (void) main {
        Int sum = 0; Int i = 0;
        until (i >= 1000) { sum = (sum + (i * 7)) % 1000003; i = i + 1; }
        repeat 3 as k { sum = sum + k; }
        [[Console stdout] writeLine:$"{sum}"];
    }
}
"""
MIXED = """// yeet:allow-multiclass
class Acc {
    Int prop;
    - (Int) add:(Int)a to:(Int)b { Int t = a + b; return t; }
    - (void) reasons:(Array)untyped {
        Int fromUntyped = [untyped at:0];
        Int cap = 1;
        Float fcap = 2;
        [untyped forEach:@(Int)x with:<cap as c2, fcap as fc2> do:{ Int inner = x + c2; }];
        Int? maybe = null;
        Float f = 1.5;
        Bool flag = fromUntyped > 0;
        Int fine = 2;
        self.prop = fine;
        Int plain = 5; Float fplain = 0.5; Bool seen = false;
        [untyped forEach:@(Int)x with:<plain, fplain, seen> do:{ plain = plain + x; fplain = fplain + x; seen = true; }];
    }
}
class App { + (void) main { Acc a = [Acc init]; [a reasons:@[]]; } }
"""
FLOATS = """class App {
    + (void) main {
        Int n = 3;
        Float f = n;
        Float g = 7.5;
        Float r = g % n;
        Float q = n / g;
        Float w = f / 2;
        Bool b = f > 1.0;
        Bool c = !b;
        Float acc = 0.0;
        repeat 4 as i { acc = acc + i * 0.5; }
        [[Console stdout] writeLine:$"{f} {r} {q} {w} {b} {c} {acc}"];
    }
}
"""
NONE_ELIGIBLE = """class App {
    + (void) main {
        Float f = 1.5; f = f * 2.0;
        String s = "x"; Bool b = true;
        Int cap = 3;
        Array xs = @[1];
        [xs forEach:@(Int)x with:<cap as c, f as g, b as d> do:{ String y = $"{x}{c}{g}{d}"; }];
        [[Console stdout] writeLine:$"{f}{s}{b}"];
    }
}
"""


def gen(src, raw=True, report=False):
    prog = Parser(Lexer(src).tokenize()).parse()
    cg = CppCodeGen()
    cg.raw_scalars = raw
    cg.value_report = report
    with contextlib.redirect_stderr(io.StringIO()):
        cpp = cg.generate(prog)
    return cpp, cg


RAW_LINE = re.compile(r"\b(int64_t|double|bool) \w+ = |yeet_arg_(int|float|bool)\(|for \(int64_t |^\s*(inline |virtual |static )*(int64_t|double|bool) [\w:]+\(|^\s*(int64_t|double|bool) \w+\{")


def test_loop_locals_are_raw_and_operators_bind_raw():
    cpp, _ = gen(LOOP)
    assert re.search(r"int64_t sum = ::Yeet::Core::yeet_arg_int\(\(int64_t\)0\);", cpp), cpp
    assert re.search(r"int64_t i = ::Yeet::Core::yeet_arg_int\(\(int64_t\)0\);", cpp), cpp
    assert "for (int64_t k = 0; k < (int64_t)3; ++k)" in cpp, cpp
    body = cpp[cpp.index("while"):cpp.index("writeLine")]
    assert "::Yeet::Core::Value" not in body, body        # no Value temporary in the loop
    assert "yeet_int_remainder(::Yeet::Core::yeet_int_add(sum, ::Yeet::Core::yeet_int_mul(i, (int64_t)7)), (int64_t)1000003)" in body, body


def test_float_and_bool_locals_are_raw():
    cpp, _ = gen(FLOATS)
    assert re.search(r"double f = ::Yeet::Core::yeet_arg_float\(n\);", cpp), cpp       # Int -> Float widening at the store
    assert re.search(r"double g = ::Yeet::Core::yeet_arg_float\(7\.5\);", cpp), cpp
    assert re.search(r"double r = ::Yeet::Core::yeet_arg_float\(::Yeet::Core::yeet_float_remainder\(g, n\)\);", cpp), cpp
    assert re.search(r"double q = ::Yeet::Core::yeet_arg_float\(\(n / g\)\);", cpp), cpp   # Int / Float: not yeet_int_divide
    assert "yeet_int_divide(n, g)" not in cpp, cpp
    assert re.search(r"bool b = ::Yeet::Core::yeet_arg_bool\(\(f > 1\.0\)\);", cpp), cpp
    assert re.search(r"bool c = ::Yeet::Core::yeet_arg_bool\(\(!b\)\);", cpp), cpp
    assert re.search(r"double acc = ::Yeet::Core::yeet_arg_float\(0\.0\);", cpp), cpp
    assert re.search(r"acc = ::Yeet::Core::yeet_arg_float\(\(acc \+ \(i \* 0\.5\)\)\);", cpp), cpp
    body = cpp[cpp.index("int64_t n ="):cpp.index("writeLine")]
    assert "::Yeet::Core::Value" not in body, body        # the whole method body is raw


def test_disqualified_slots_and_non_locals_stay_values():
    cpp, _ = gen(MIXED)
    assert re.search(r"::Yeet::Core::Value fromUntyped = ", cpp), cpp
    assert re.search(r"::Yeet::Core::Value cap = ", cpp), cpp             # captured under another name
    # captured under their own names: raw in the frame, and the closure body reads and writes them raw
    assert re.search(r"int64_t plain = ::Yeet::Core::yeet_arg_int\(\(int64_t\)5\);", cpp), cpp
    assert re.search(r"double fplain = ::Yeet::Core::yeet_arg_float\(0\.5\);", cpp), cpp
    assert re.search(r"bool seen = ::Yeet::Core::yeet_arg_bool\(false\);", cpp), cpp
    assert "[&plain, &fplain, &seen]" in cpp, cpp
    assert "plain = ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_add(plain, x));" in cpp, cpp
    assert "fplain = ::Yeet::Core::yeet_arg_float((fplain + x));" in cpp, cpp
    assert "seen = ::Yeet::Core::yeet_arg_bool(true);" in cpp, cpp
    assert re.search(r"::Yeet::Core::Value inner = ", cpp), cpp           # closure-body local
    # a captured Float stays a Value AND is coerced: a Float slot holds a Float (2b)
    assert re.search(r"::Yeet::Core::Value fcap = ::Yeet::Core::yeet_float_box\(\(int64_t\)2\);", cpp), cpp
    assert re.search(r"double f = ::Yeet::Core::yeet_arg_float\(1\.5\);", cpp), cpp   # eligible Float: raw (2b)
    # flag's RHS `fromUntyped > 0` is a comparison ON a Value, but it types as Bool,
    # so the slot is eligible and raw: the Value op's bool result is stored unboxed.
    assert re.search(r"bool flag = ::Yeet::Core::yeet_arg_bool\(\(fromUntyped > \(int64_t\)0\)\);", cpp), cpp
    assert re.search(r"int64_t fine = ", cpp), cpp
    assert re.search(r"int64_t t = ::Yeet::Core::yeet_arg_int\(::Yeet::Core::yeet_int_add\(a, b\)\)", cpp), cpp
    assert re.search(r"int64_t prop = 0;", cpp), cpp                      # property: raw (tranche 2b)
    # 2c: the signature keeps the Values; the body rebinds them raw in its own block
    assert re.search(r"int64_t add_to\(::Yeet::Core::Value a, ::Yeet::Core::Value b\)", cpp), cpp   # 2a: raw Int return
    assert "auto& __yeet_p_a = a;" in cpp and "auto& __yeet_p_b = b;" in cpp, cpp
    assert "int64_t a = ::Yeet::Core::yeet_arg_int(__yeet_p_a);" in cpp, cpp
    assert "int64_t b = ::Yeet::Core::yeet_arg_int(__yeet_p_b);" in cpp, cpp
    assert "this->prop = ::Yeet::Core::yeet_arg_int(fine);" in cpp, cpp  # raw local → raw property through the helper


PARAMS = """// yeet:allow-multiclass
class Acc {
    - (Float) scale:(Float)f by:(Int)n { return f * n; }
    - (Bool) both:(Bool)x and:(Bool)y { return x && y; }
    - (Int) cap:(Int)c with:(Array#Int)xs { Int s = 0; [xs forEach:@(Int)v with:<c, s> do:{ s = s + v * c; }]; return s; }
    - (Int) bump:(Int)a { a = a + 1; return a; }
    - (Int) untyped:(Int)k from:(Array)ys { k = [ys at:0]; return k; }
    - initWithSeed:(Int)seed { Int t = seed * 2; self.seed = t; }
    - (Float) ratioOf:(Float)r over:(Array#Int)xs { Float keep = r; [xs forEach:@(Int)v with:<r as rr> do:{ Float k = rr + v; }]; return keep; }
    Int seed;
    + (Int) twice:(Int)n { return n + n; }
}
class App { + (void) main { Acc a = [Acc initWithSeed:1]; [a scale:1.0 by:2]; } }
"""


def test_parameters_are_rebound_raw_in_the_body():
    cpp, cg = gen(PARAMS, report=True)
    reasons = {s["label"]: s["reason"] for s in cg._value_sites}
    # Float / Bool / Int parameters, each carrier, signature unchanged
    assert re.search(r"double scale_by\(::Yeet::Core::Value f, ::Yeet::Core::Value n\)", cpp), cpp   # 2a: raw Float return
    assert "double f = ::Yeet::Core::yeet_arg_float(__yeet_p_f);" in cpp, cpp
    assert "int64_t n = ::Yeet::Core::yeet_arg_int(__yeet_p_n);" in cpp, cpp
    assert "bool x = ::Yeet::Core::yeet_arg_bool(__yeet_p_x);" in cpp, cpp
    assert re.search(r"return ::Yeet::Core::yeet_arg_float\(\(f \* n\)\);", cpp), cpp   # the body computes raw; the return widens
    _tw = cpp[cpp.index("Acc_meta::twice(::Yeet::Core::Value n) {"):]
    _tw = _tw[:_tw.index("\n}")]
    assert "int64_t n = ::Yeet::Core::yeet_arg_int(__yeet_p_n);" in _tw and "return ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_add(n, n));" in _tw, _tw  # + method too
    # a plainly captured parameter is rebound raw like any other, and the in-frame closure holds
    # it — and the captured local it sums into — by reference, as raw scalars
    assert "int64_t c = ::Yeet::Core::yeet_arg_int(__yeet_p_c);" in cpp and reasons["param c"] == "RAW", (reasons, cpp)
    assert "int64_t s = ::Yeet::Core::yeet_arg_int((int64_t)0);" in cpp and reasons["local s"] == "RAW", (reasons, cpp)
    assert "[&c, &s](int64_t v)" in cpp, cpp
    assert "s = ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_add(s, ::Yeet::Core::yeet_int_mul(v, c)));" in cpp, cpp
    # reassigning a parameter is an assignment (it used to emit `auto a = …`, a g++ error)
    assert "int64_t a = ::Yeet::Core::yeet_arg_int(__yeet_p_a);" in cpp, cpp
    assert "a = ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_add(a, (int64_t)1));" in cpp, cpp
    assert "auto a = " not in cpp, cpp
    # a parameter assigned from an untyped source stays a Value
    assert "__yeet_p_k" not in cpp and reasons["param k"].startswith("assigned from an expression of unknown type"), reasons
    # a Value-carried Float parameter (captured under another name here) is widened in place: a Float slot
    # holds a Float in both carriers (the raw rebind widens through yeet_arg_float)
    assert "__yeet_p_r" not in cpp and "r = ::Yeet::Core::yeet_float_box(r);" in cpp, cpp
    off, _ = gen(PARAMS, raw=False)
    assert "f = ::Yeet::Core::yeet_float_box(f);" in off and "__yeet_p_f" not in off, off
    # an init's parameters are not rebound (locals in it still are)
    assert "__yeet_p_seed" not in cpp, cpp
    assert "int64_t t = ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_mul(seed, (int64_t)2));" in cpp, cpp
    assert reasons["param f"] == "RAW" and reasons["param n"] == "RAW" and reasons["param x"] == "RAW", reasons
    # the rebinding block closes before the method does: the C++ brace count balances
    assert cpp.count("{") == cpp.count("}"), (cpp.count("{"), cpp.count("}"))


SHADOW = """// yeet:allow-multiclass
class Cell { Int n; - init { self.n = 0; } }
class World {
    Cell kills = [Cell init];
    - (void) setupKills:(Cell)k count:(Int)len {
        self.kills = k;
        repeat len as k { Int wx = k + 1; self.kills.n = wx; }
    }
}
class App { + (void) main { World w = [World init]; [w setupKills:[Cell init] count:3]; } }
"""


def test_a_repeat_index_named_like_a_non_scalar_parameter_does_not_rebind_it():
    """zombie_town: `kills:(BrokerCounter)k` and, later in the
    same body, `repeat len as k`. The first 2c cut chose raw parameters BY NAME, so the
    BrokerCounter parameter was rebound as an int64_t and `self.kills = k` failed in C++.
    Parameters are chosen by slot kind now, and a local that shadows a non-scalar
    parameter is reported and left alone."""
    cpp, cg = gen(SHADOW, report=True)
    assert "__yeet_p_k" not in cpp, cpp                                   # the Cell parameter is untouched
    assert "this->kills = k;" in cpp or "self->kills = k;" in cpp, cpp
    assert "for (::Yeet::Core::Value k = 0;" in cpp, cpp                  # the index stays a Value: reported, not decided
    reasons = {s["label"]: s["reason"] for s in cg._value_sites}
    assert reasons["local k (repeat index)"].startswith("shares its name with the non-scalar parameter"), reasons
    assert "int64_t len = ::Yeet::Core::yeet_arg_int(__yeet_p_len);" in cpp, cpp   # the Int parameter still is


SIBLINGS = """class App {
    + (void) main {
        Bool t = true;
        if (t) { Float y = 1.5; [[Console stdout] writeLine:$"{y}"]; }
        if (t) { Int y = 9007199254740993; Int z = y + 2; [[Console stdout] writeLine:$"{z}"]; }
        if (t) { repeat 2 as a { [[Console stdout] writeLine:$"{a}"]; } }
        Float a = 7;
        Float half = a / 2;
        if (t) { Int same = 1; [[Console stdout] writeLine:$"{same}"]; }
        if (t) { Int same = 2; [[Console stdout] writeLine:$"{same}"]; }
        if (t) { String w = "s"; [[Console stdout] writeLine:w]; }
        if (t) { Int w = 3; [[Console stdout] writeLine:$"{w}"]; }
        [[Console stdout] writeLine:$"{half}"];
    }
}
"""


def test_one_name_declared_with_two_types_is_never_raw():
    """,. The slot table is keyed by name per method, first
    declaration wins: `Float y` in one block and `Int y` in a later sibling block were both
    emitted `double y` (9007199254740993 + 2 printed ...994), and `Float a = 7` after a
    `repeat ... as a` index was emitted `int64_t a` (a / 2 printed 3.0). A name whose
    declarations do not all agree on one type is now disqualified at every declaration;
    a name redeclared with the SAME scalar type keeps its raw carrier.
    (The run-time half — the two carriers PRINT the same — is test_scalar_output_diff.py.)"""
    cpp, cg = gen(SIBLINGS, report=True)
    assert "double y" not in cpp and "int64_t y" not in cpp, cpp          # neither `y` is raw
    assert "int64_t a" not in cpp and "double a" not in cpp, cpp          # neither `a` is raw
    assert "for (::Yeet::Core::Value a = 0;" in cpp, cpp                  # the index stays a Value
    assert "int64_t w" not in cpp, cpp                                    # String w / Int w
    assert cpp.count("int64_t same = ") == 2, cpp                         # same type twice: still raw
    assert "double half = " in cpp and "int64_t z = " in cpp, cpp         # their neighbours are untouched
    reasons = {s["label"]: s["reason"] for s in cg._value_sites}
    for label in ("local y", "local a"):
        assert reasons[label].startswith("declared more than once in this method with different types"), (label, reasons)


def test_a_repeat_index_can_be_captured_by_a_closure():
    """: a `repeat … as i` index is a local of the loop body, so
    `with:<i>` must be allowed — it used to error 'isn't a local or parameter of the
    enclosing scope' though i is a local everywhere else. gen() raises CodeGenError on
    the old behaviour, so reaching the asserts is the regression guard."""
    src = ("// yeet:allow-multiclass\n"
           "class M {\n"
           "    + (void) main {\n"
           "        Array#Int acc = @[];\n"
           "        repeat 3 as i {\n"
           "            [@[1] forEach:@(Int)x with:<i, acc> do:{ [acc append:i]; }];\n"
           "        }\n"
           "    }\n"
           "}\n")
    cpp, _ = gen(src)
    assert cpp is not None and "for (" in cpp, cpp


EXT = """extend String+Pad {
    - (String) padTo:(Int)n with:(Float)f flag:(Bool)b { Int k = n * 2; n = n + 1; Float g = f / 2; return $"{self}:{k}:{n}:{g}:{b}"; }
}
extend Int+Half { - (Float) halfOf:(Float)f { return (self + f) / 2; } }
class App { + (void) main {
    Array#Int xs = @[1, 2, 3];
    Array#Int ys = [xs map:@(Int)x do:{ x = x * 10; return x + 1; }];
    Int n = 4; Float f = 3; Float r = (n + f) / 2;
} }
"""


def test_extension_bodies_closure_params_and_mixed_inference():
    """Zip 17: (a) an extension method body gets the same seams as a class method's —
    raw locals, raw parameters rebound, Float parameters widened; (b) a closure may
    reassign its own parameter (it emitted a shadowing `auto x` before); (c) mixed
    Int/Float arithmetic infers Float, so `(n + f) / 2` is not routed to
    yeet_int_divide — with raw operands that truncated 7.0 to 7 (found by (a))."""
    cpp, cg = gen(EXT, report=True)
    assert "__ext_String_padTo_with_flag(::Yeet::Core::Value __self, ::Yeet::Core::Value n, ::Yeet::Core::Value f, ::Yeet::Core::Value b)" in cpp, cpp
    assert "int64_t n = ::Yeet::Core::yeet_arg_int(__yeet_p_n);" in cpp and "double f = ::Yeet::Core::yeet_arg_float(__yeet_p_f);" in cpp \
        and "bool b = ::Yeet::Core::yeet_arg_bool(__yeet_p_b);" in cpp, cpp
    assert "int64_t k = ::Yeet::Core::yeet_arg_int(::Yeet::Core::yeet_int_mul(n, (int64_t)2));" in cpp, cpp
    reasons = {(s["scope"], s["label"]): s["reason"] for s in cg._value_sites}
    assert reasons[("extend String -padTo:with:flag:", "param n")] == "RAW", reasons
    assert "x = ::Yeet::Core::yeet_int_mul(x, (int64_t)10);" in cpp and "auto x = " not in cpp, cpp   # (b)
    assert "yeet_int_divide((__self + f)" not in cpp and "((__self + f) / (int64_t)2)" in cpp, cpp   # (c), ext
    assert "double r = ::Yeet::Core::yeet_arg_float(((n + f) / (int64_t)2));" in cpp, cpp               # (c), method


def test_divergent_uses_are_compile_errors_not_value_fallbacks():
    """The shapes on which raw and Value would disagree are rejected by the checker
. Nothing
    reaches the carrier decision with one, so the analysis has no rule for them."""
    from transpiler.codegen import CodeGenError
    for body in ("Int n = 0; if (n) { }", "Bool b = true; Bool c = b + b;",
                 "Float f = 1.5; Int s = f << 1;", "Bool d = false; Int k = 1; Bool e = d == k;"):
        try:
            gen("class App { + (void) main { " + body + " } }\n")
        except CodeGenError:
            continue
        raise AssertionError(f"not rejected: {body}")


def test_switch_off_is_identical_for_a_program_with_no_eligible_slot():
    on, _ = gen(NONE_ELIGIBLE, raw=True)
    off, _ = gen(NONE_ELIGIBLE, raw=False)
    assert on == off, "\n".join(l for l in on.splitlines() if l not in off.splitlines())
    # ... and the Float coercion is there in both: it is not part of the switch
    assert "::Yeet::Core::Value f = ::Yeet::Core::yeet_float_box(1.5);" in off, off
    assert "f = ::Yeet::Core::yeet_float_box((f * 2.0));" in off, off


def _unraw(line):
    """Strip the raw carrier back to the Value form: what the line would be with the
    switch off, if only the carrier changed. A Float slot's Value form keeps the
    coercion (yeet_float_box) the raw form gets from yeet_arg_float."""
    line = re.sub(r"\bint64_t (\w+) = ::Yeet::Core::yeet_arg_int\((.*)\);$", r"::Yeet::Core::Value \1 = \2;", line)
    line = re.sub(r"\bbool (\w+) = ::Yeet::Core::yeet_arg_bool\((.*)\);$", r"::Yeet::Core::Value \1 = \2;", line)
    line = re.sub(r"\bdouble (\w+) = ::Yeet::Core::yeet_arg_float\((.*)\);$", r"::Yeet::Core::Value \1 = ::Yeet::Core::yeet_float_box(\2);", line)
    line = re.sub(r"\bint64_t (\w+) = 0;$", r"::Yeet::Core::Value \1{0};", line)
    line = re.sub(r"\bdouble (\w+) = 0\.0;$", r"::Yeet::Core::Value \1{0.0};", line)
    line = re.sub(r"\bbool (\w+) = false;$", r"::Yeet::Core::Value \1{false};", line)
    line = re.sub(r"^(\s*\w+) = ::Yeet::Core::yeet_arg_(?:int|bool)\((.*)\);$", r"\1 = \2;", line)
    line = re.sub(r"^(\s*\w+) = ::Yeet::Core::yeet_arg_float\((.*)\);$", r"\1 = ::Yeet::Core::yeet_float_box(\2);", line)
    line = line.replace("for (int64_t ", "for (::Yeet::Core::Value ")
    # tranche 2b: a raw property member and a write into one
    line = re.sub(r"^(\s*)(int64_t|double|bool) (\w+) = ::Yeet::Core::yeet_arg_(?:int|bool)\((.*)\);$", r"\1::Yeet::Core::Value \3 = \4;", line)
    line = re.sub(r"^(\s*)double (\w+) = ::Yeet::Core::yeet_arg_float\((.*)\);$", r"\1::Yeet::Core::Value \2 = ::Yeet::Core::yeet_float_box(\3);", line)
    line = re.sub(r"^(\s*[\w>-]+->\w+) = ::Yeet::Core::yeet_arg_(?:int|bool)\((.*)\);$", r"\1 = \2;", line)
    line = re.sub(r"^(\s*[\w>-]+->\w+) = ::Yeet::Core::yeet_arg_float\((.*)\);$", r"\1 = ::Yeet::Core::yeet_float_box(\2);", line)
    # tranche 2a: a raw return type in a signature, and the return statement's helper
    line = re.sub(r"^(\s*(?:inline |virtual |static )*)(int64_t|double|bool) ([\w:]+\()", r"\1::Yeet::Core::Value \3", line)
    line = re.sub(r"^(\s*)return ::Yeet::Core::yeet_arg_(?:int|bool)\((.*)\);$", r"\1return \2;", line)
    line = re.sub(r"^(\s*)return ::Yeet::Core::yeet_arg_float\((.*)\);$", r"\1return ::Yeet::Core::yeet_float_box(\2);", line)
    return line


def _strip_param_rebinds(lines):
    """Undo session 2c's scaffolding in the ON output so the on/off comparison sees body
    lines only: drop `auto& __yeet_p_x = x;`, the `{` that follows, the raw rebind lines,
    the matching `}` (first one back at the block's indent), and one indent level in
    between. The bodies themselves are deeper than the block, so the first `}` at the
    block's indent is the block's own."""
    out, pending, block_indent = [], False, None
    for l in lines:
        st = l.strip()
        if re.match(r"(::Yeet::Core::yeet_float_settle\(\w+\); ?)+$", st):
            continue                                    # the Float-loop barrier: raw Floats only
        if re.match(r"auto& __yeet_p_\w+ = \w+;$", st):
            pending = True
            continue
        if re.match(r"(\w+) = ::Yeet::Core::yeet_float_box\(\1\);$", st):
            continue                                  # the in-place Float widening (either carrier)
        if pending and st == "{":
            block_indent, pending = l[:len(l) - len(l.lstrip())], False
            continue
        if block_indent is not None:
            if re.match(r"(int64_t|double|bool) \w+ = ::Yeet::Core::yeet_arg_\w+\(__yeet_p_\w+\);$", st):
                continue
            if l == block_indent + "}":
                block_indent = None
                continue
            if l.startswith(block_indent + "    "):
                l = l[4:]
        out.append(l)
    return out


def test_on_off_difference_is_confined_to_raw_slot_lines():
    for src in (LOOP, MIXED, FLOATS, PARAMS, EXT, SETTLE):
        on, _ = gen(src, raw=True)
        off, _ = gen(src, raw=False)
        on_l, off_l = _strip_param_rebinds(on.splitlines()), _strip_param_rebinds(off.splitlines())
        assert len(on_l) == len(off_l), (len(on_l), len(off_l))
        for a, b in zip(off_l, on_l):
            if a != b:
                assert RAW_LINE.search(b), f"non-raw-slot line changed:\n  off: {a}\n  on:  {b}"
                assert _unraw(b) == a, f"more than the carrier changed:\n  off:      {a}\n  on→unraw: {_unraw(b)}"


SETTLE = """// yeet:allow-multiclass
class Pure {
    + (Float) dot:(Float)a with:(Float)b { Float t = 0.0; repeat 3 as i { t = t + a * b + i; } return t; }
}
class App {
    + (Float) scaled:(Float)start by:(Array#Float)xs {
        Float total = 0.0; Int hits = 0;
        repeat 10 as i { start = start + i; total = total + start * 0.5; hits = hits + 1; }
        [[Console stdout] writeLine:$"{total} {hits}"];
        return start;
    }
    + (void) main {
        ConsoleStream out = [Console stdout];
        Float acc = 0.0; Float readOnly = 2.0; Float other = 1.0;
        repeat 5 as r {
            Float inner = 0.0;
            repeat 4 as c { acc = acc + r * readOnly + c; inner = inner + c; }
            other = other + inner;
        }
        Float x = 0.0;
        until (x >= 10.0) { x = x + 0.5; }
        Array#Int xs = @[1, 2];
        [xs forEach:@(Int)v with:<acc> do:{ repeat 2 as k { acc = acc + v; } }];
        [out writeLine:$"{acc} {other} {x} {[Pure dot:1.0 with:2.0]}"];
    }
}
"""


def test_float_loop_barrier_goes_around_outermost_loops_only():
    """: a raw Float local assigned in a loop is settled just before and just
    after the OUTERMOST loop, in a method that makes a call outside that loop."""
    cpp, _ = gen(SETTLE)
    S = "::Yeet::Core::yeet_float_settle"
    lines = [l.strip() for l in cpp.splitlines()]
    # main's nest: acc and other are assigned in it and declared outside; `inner` is declared
    # inside the loop and `readOnly` is only read, so neither is settled; one line each side
    nest = f"{S}(acc); {S}(other);"
    assert lines.count(nest) == 2, [l for l in lines if S in l]
    i = lines.index(nest)
    assert lines[i + 1].startswith("for (int64_t r = 0;"), lines[i:i + 2]
    # the inner loop is not settled on its own, and nothing settles `inner` or `readOnly`
    assert f"{S}(inner)" not in cpp and f"{S}(readOnly)" not in cpp, cpp
    j = next(k for k, l in enumerate(lines) if l.startswith("for (int64_t c = 0;"))
    assert S not in lines[j - 1], lines[j - 1:j + 1]
    # an until loop, and a Float parameter beside a local (Int `hits` is never settled)
    assert lines.count(f"{S}(x);") == 2, [l for l in lines if S in l]
    assert lines.count(f"{S}(start); {S}(total);") == 2, [l for l in lines if S in l]
    assert f"{S}(hits)" not in cpp, cpp
    # a method that makes no call outside its loop is left alone (the value is never live
    # across a call there, so the compiler already keeps it in a register)
    pure = cpp[cpp.index("Pure_meta::dot_with("):]
    pure = pure[:pure.index("\n}")]
    assert "for (int64_t i = 0;" in pure and S not in pure, pure
    # a loop inside a closure body is left alone (the captured Float is a reference there)
    clo = cpp[cpp.index("forEach("):]
    clo = clo[:clo.index("writeLine")]
    assert "k < (int64_t)2; ++k)" in clo and S not in clo, clo
    # every settle is one of the three lines above, twice
    assert sum(l.count(S) for l in lines) == 2 * (2 + 1 + 2), [l for l in lines if S in l]


def test_float_loop_barrier_has_its_own_switch_and_follows_the_raw_switch():
    off, _ = gen(SETTLE, raw=False)
    assert "yeet_float_settle" not in off, off
    old = os.environ.get("YEET_FLOAT_SETTLE")
    os.environ["YEET_FLOAT_SETTLE"] = "0"
    try:
        cpp, _ = gen(SETTLE)
    finally:
        if old is None:
            del os.environ["YEET_FLOAT_SETTLE"]
        else:
            os.environ["YEET_FLOAT_SETTLE"] = old
    assert "yeet_float_settle" not in cpp and "double acc = " in cpp, cpp


def test_report_marks_emitted_raw_slots():
    _, cg = gen(MIXED, raw=True, report=True)
    reasons = {s["label"]: s["reason"] for s in cg._value_sites}
    assert reasons["local fine"] == "RAW", reasons
    assert reasons["local t"] == "RAW", reasons
    assert reasons["local f"] == "RAW", reasons                            # Float, 2b
    assert reasons["local flag"] == "RAW", reasons                         # Bool, 2b
    assert reasons["local cap"].startswith("captured under another name"), reasons
    assert reasons["local fcap"].startswith("captured under another name"), reasons
    assert reasons["local plain"] == reasons["local fplain"] == reasons["local seen"] == "RAW", reasons   # plain captures
    assert reasons["param a"] == "RAW", reasons                           # 2c: parameters too
    rep = cg.format_value_report()
    assert "raw (emitted int64_t)" in rep and "raw (emitted double)" in rep and "raw (emitted bool)" in rep, rep
    assert "emitted raw this build" in rep, rep
    _, cg2 = gen(MIXED, raw=False, report=True)
    assert all(s["reason"] != "RAW" for s in cg2._value_sites)             # switch off: none emitted


if __name__ == "__main__":
    for fn in (test_loop_locals_are_raw_and_operators_bind_raw,
               test_float_and_bool_locals_are_raw,
               test_disqualified_slots_and_non_locals_stay_values,
               test_parameters_are_rebound_raw_in_the_body,
               test_a_repeat_index_named_like_a_non_scalar_parameter_does_not_rebind_it,
               test_one_name_declared_with_two_types_is_never_raw,
               test_a_repeat_index_can_be_captured_by_a_closure,
               test_extension_bodies_closure_params_and_mixed_inference,
               test_divergent_uses_are_compile_errors_not_value_fallbacks,
               test_switch_off_is_identical_for_a_program_with_no_eligible_slot,
               test_on_off_difference_is_confined_to_raw_slot_lines,
               test_report_marks_emitted_raw_slots,
               test_float_loop_barrier_goes_around_outermost_loops_only,
               test_float_loop_barrier_has_its_own_switch_and_follows_the_raw_switch):
        R.run(fn.__name__, fn)
    sys.exit(R.finish())
