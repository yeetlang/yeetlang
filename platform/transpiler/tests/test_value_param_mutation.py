#!/usr/bin/env python3
"""
test_value_param_mutation.py — a mutating send to a value-typed parameter is a
Yeet-level error.

A codegen value type passed as a parameter is a `const T&` view — native wad
contract R4, app_kit known_issues, the T5 smoke pattern. Before this diagnostic,
sending a mutating selector to such a parameter either failed late in g++
(`append:`-family, with an impossible "declare without const" hint) or compiled
silently through a `const_cast` (`set:to:`/`set:at:`), leaking the mutation back
into the caller — the handoff's §3b reference-semantics bug.

This pins, at the transpiler level:
  * every value-collection mutator on every value-collection parameter kind
    (Array / Map / Set) is REJECTED at the send, before codegen (and so before
    the Array const_cast template can emit);
  * the §3b two-hop program is the regression canary — it must now fail to build;
  * the blessed patterns stay legal: mutate a LOCAL, copy-then-mutate a param
    under a new name, and read-only sends through a value parameter.
The runtime/behavioural side is not needed — this is a compile-gate.
"""
import contextlib
import io
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen
from transpiler.codegen_core import CodeGenError

R = Reporter("Value-param mutation   (R4: a value-typed parameter is a read-only const-ref view)")


def transpile(src):
    """(cpp, None) or (None, error text)."""
    gen = CppCodeGen()
    gen.imported_modules = set()
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            return gen.generate(Parser(Lexer(src).tokenize()).parse()), None
    except CodeGenError as e:
        return None, str(e)


MAIN = "\n    + (void) main { }\n"


def _wrap(method_body):
    return "class Box {\n" + method_body + MAIN + "}\n"


# ── every mutator on every value-collection parameter is rejected ─────────────
R.section("a mutating selector sent to a value-typed parameter is refused at the send")

REJECT = {
    "Array append:":    "+ (void) m:(Array#Int)a { [a append:9]; }",
    "Array prepend:":   "+ (void) m:(Array#Int)a { [a prepend:9]; }",
    "Array insert:at:": "+ (void) m:(Array#Int)a { [a insert:9 at:0]; }",
    "Array appendAll:": "+ (void) m:(Array#Int)a { [a appendAll:@[9]]; }",
    "Array remove:":    "+ (void) m:(Array#Int)a { [a remove:9]; }",
    "Array removeAt:":  "+ (void) m:(Array#Int)a { [a removeAt:0]; }",
    "Array removeLast": "+ (void) m:(Array#Int)a { [a removeLast]; }",
    "Array removeAll":  "+ (void) m:(Array#Int)a { [a removeAll]; }",
    "Array set:to:":    "+ (void) m:(Array#Int)a { [a set:0 to:9]; }",
    "Array set:at:":    "+ (void) m:(Array#Int)a { [a set:9 at:0]; }",
    "untyped Array append:": "+ (void) m:(Array)a { [a append:9]; }",
    "Set add:":         "+ (void) m:(Set#Int)s { [s add:9]; }",
    "Set remove:":      "+ (void) m:(Set#Int)s { [s remove:9]; }",
    "Set removeAll":    "+ (void) m:(Set#Int)s { [s removeAll]; }",
    "Map set:to:":      '+ (void) m:(Map#Int)d { [d set:"k" to:9]; }',
    "Map remove:":      '+ (void) m:(Map#Int)d { [d remove:"k"]; }',
    "Map removeAll":    "+ (void) m:(Map#Int)d { [d removeAll]; }",
}
for label, body in REJECT.items():
    cpp, err = transpile(_wrap(body))
    R.record(f"{label} — rejected with the read-only-view message",
             err is not None and "read-only" in err and "const reference" in err,
             err or "transpiled — the mutating send through a value parameter leaked")

# the const_cast must never reach the output for the Array set cases
for label, body in (("set:to:", REJECT["Array set:to:"]), ("set:at:", REJECT["Array set:at:"])):
    cpp, err = transpile(_wrap(body))
    R.record(f"Array {label} — no const_cast template emitted (rejected before codegen)",
             err is not None and cpp is None,
             "const_cast reached the output" if cpp and "const_cast" in cpp else (err or ""))

# ── §3b regression canary: mutation through two const-ref hops ────────────────
R.section("the §3b reference-semantics leak is closed")

CANARY = '''class Box {
    + (void) inner:(Array#Int)a { [a set:0 to:9]; }
    + (void) outer:(Array#Int)a { [Box inner:a]; }
    + (void) main {
        Array#Int t = @[1, 2];
        [Box outer:t];
    }
}
'''
cpp, err = transpile(CANARY)
R.record("the §3b program (set:to: through two hops) no longer builds",
         err is not None and "read-only" in err,
         err or "transpiled — set:to: still leaks through const-ref parameters")

# ── the blessed patterns stay legal ───────────────────────────────────────────
R.section("copy-then-mutate, local mutation, and read-only sends still compile")

ALLOW = {
    "mutate a LOCAL (set:to:)":
        "+ (void) m { Array#Int t = @[1, 2]; [t set:0 to:9]; }",
    "mutate a LOCAL (append:)":
        "+ (void) m { Array#Int t = @[1, 2]; [t append:9]; }",
    "copy a param to a new local, then mutate the copy":
        "+ (void) m:(Array#Int)a { Array#Int s = a; [s append:9]; [s set:0 to:1]; }",
    "read through an Array parameter (at:)":
        "+ (Int) m:(Array#Int)a { return [a at:0]; }",
    "query an Array parameter (count, contains:)":
        "+ (Bool) m:(Array#Int)a { return [a contains:9]; }",
    "read through a Map parameter (containsKey:, get:)":
        '+ (Bool) m:(Map#Int)d { return [d containsKey:"k"]; }',
    "query a Set parameter (contains:)":
        "+ (Bool) m:(Set#Int)s { return [s contains:9]; }",
    "a plain Int parameter is untouched by the check":
        "+ (Int) m:(Int)n { return [[n toString] length]; }",
}
for label, body in ALLOW.items():
    cpp, err = transpile(_wrap(body))
    R.record(label, err is None and cpp is not None, err or "")

# ── §5.2: the const_cast backstop is gone; set:to:/set:at: on a const view is caught ──
R.section("set:to:/set:at: no longer const_cast through a const receiver view")

# A local set:to:/set:at: lowers to a plain subscript assignment — no const_cast anywhere.
cpp, err = transpile(_wrap("+ (void) m { Array#Int t = @[1, 2]; [t set:0 to:9]; [t set:8 at:1]; }"))
R.record("a local set:to:/set:at: lowers to a bounds-checked element write (const_cast removed; value-string step 3 routed it through yeet_array_set_at)",
         err is None and "::Yeet::Core::yeet_array_set_at(t, (int64_t)0, (int64_t)9);" in cpp
         and "::Yeet::Core::yeet_array_set_at(t, (int64_t)1, (int64_t)8);" in cpp and "const_cast" not in cpp,
         err or cpp)

# Inside a HOF body `self` is a read-only const view of the iterated Array; an in-place
# write back through it used to slip past the const_cast (the value_param_mutation
# handoff's open question). It is now a clean error, like `append:` on `self`.
for sel, body in (("set:to:", "[self set:0 to:9];"), ("set:at:", "[self set:9 at:0];")):
    src = _wrap("+ (void) m { Array#Int t = @[1, 2]; [t forEach:@(Int)x do:{ " + body + " }]; }")
    cpp, err = transpile(src)
    R.record(f"HOF-body `self` {sel} is rejected as a read-only view (no const_cast leak)",
             err is not None and "read-only view" in err and cpp is None,
             err or "transpiled — set wrote back into the iterated Array through the const view")

# Reading the iterated Array through `self` in a HOF body stays legal.
cpp, err = transpile(_wrap(
    "+ (void) m { Array#Int t = @[1, 2]; [t forEach:@(Int)x do:{ Int v = [self at:0]; }]; }"))
R.record("reading the iterated Array through `self` (at:) in a HOF body still compiles",
         err is None and cpp is not None, err or "")

sys.exit(R.finish())
