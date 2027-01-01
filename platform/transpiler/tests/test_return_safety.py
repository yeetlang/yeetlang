#!/usr/bin/env python3
"""
test_return_safety.py — the return-safety rules, pinned.

Falling off the end of a non-void C++ function is undefined behaviour — g++
compiles it to a trap and the program dies with SIGILL — and a value-returning
`return` in a void function is invalid C++. Yeet catches both before any C++ is
emitted, in its own terms:

  1. every method declares its return type, `(void)` included — a bare `- name`
     / `+ name` is a parse error unless it is an `init…` constructor, and a
     constructor must be `-` (parser.py);
  2. the entry point `+ (Int) main` must return on every path — an always-on
     error in the main wrapper (codegen_expressions.gen_main_if_needed);
  3. every other non-void method must return on every path — a warning in a
     debug build, an error in a release build (codegen_semantics._check_method_returns);
  4. a `void` method must not `return <value>` — an error at the return
     statement (codegen_statements.py), except inside a closure body, whose
     `return` leaves the block, not the method.

The termination analysis (codegen_core._block_always_terminates) understands
`return`, `throw`, an `if` whose branches all terminate (with a final `else`),
a `match` whose arms all terminate, a `try/catch` whose try and every catch
terminate, and — since the of — the forever loop:
`until (false) { … }` with no `break` of its own can only be left by a
`return` or `throw`, so it terminates every path through it (§5). Any other
loop (`until (cond)`, `repeat N`) may fall through and is not assumed to.
"""
import contextlib
import io
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", ".."))
from _report import Reporter  # noqa: E402

from transpiler.lexer import Lexer  # noqa: E402
from transpiler.parser import Parser, ParseError  # noqa: E402
from transpiler.codegen import CppCodeGen  # noqa: E402
from transpiler.codegen_core import CodeGenError  # noqa: E402

R = Reporter("Return safety        (A9/D2: declared return types, every path returns, void returns nothing)")


def transpile(src, release=False):
    """(outcome, text): ('ok', emitted C++ + stderr), ('parse', message) or
    ('codegen', message)."""
    try:
        program = Parser(Lexer(src).tokenize()).parse()
    except ParseError as e:
        return "parse", str(e)
    gen = CppCodeGen()
    gen.imported_modules = {imp.module for imp in program.imports}
    gen._release_build = release
    err = io.StringIO()
    try:
        with contextlib.redirect_stderr(err):
            cpp = gen.generate(program)
    except CodeGenError as e:
        return "codegen", str(e)
    return "ok", cpp + "\n" + err.getvalue()


def rejected(name, src, kind, *words, release=False):
    got, text = transpile(src, release)
    if got != kind:
        R.fail(name, f"expected a {kind} error, got {got}: {text[:300]}")
        return
    missing = [w for w in words if w not in text]
    R.record(name, not missing, f"{kind} error lacks {missing}: {text[:300]}")


def accepted(name, src, *words, release=False, absent=()):
    got, text = transpile(src, release)
    if got != "ok":
        R.fail(name, f"rejected ({got}): {text[:300]}")
        return
    missing = [w for w in words if w not in text]
    present = [w for w in absent if w in text]
    R.record(name, not missing and not present,
             (f"output lacks {missing}; " if missing else "") + (f"output must not contain {present}" if present else ""))


def main_class(body, extra=""):
    return extra + "class App {\n" + body + "}\n"


# ── 1. every method declares its return type ─────────────────────────────────
R.section("1. every method declares its return type (parser)")

rejected("a bare `+ main` (no return type) is a parse error naming both explicit forms",
         main_class("    + main {\n    }\n"), "parse",
         "method 'main' has no return type", "(void)", "+ (void) main")
rejected("a bare instance method (`- render`) is a parse error",
         main_class("    - render {\n    }\n    + (void) main { }\n"), "parse",
         "method 'render' has no return type", "- (void) render")
rejected("...and inside an extend block too",
         "extend String+Extras {\n    - shout { }\n}\n" + main_class("    + (void) main { }\n"), "parse",
         "method 'shout' has no return type")
rejected("a `+ init…` constructor is a parse error: constructors are instance methods",
         main_class("    + initWithName:(String)n {\n    }\n    + (void) main { }\n"), "parse",
         "constructor", "must be declared with '-'")
accepted("`- init…` is a constructor (no return type), `- (void)` and `+ (Int)` are methods",
         "class Dog {\n    String name;\n    - initWithName:(String)n {\n        self.name = n;\n    }\n"
         "    - (void) bark { }\n    + (Int) legs { return 4; }\n}\n"
         + main_class("    + (void) main {\n        Dog d = [Dog initWithName:\"rex\"];\n        [d bark];\n    }\n"))
accepted("`initialize` (lower-case after `init`) is a method, so it needs a return type, and has one",
         main_class("    - (void) initialize { }\n    + (void) main { }\n"))
rejected("...and without one it is rejected as a method, not accepted as a constructor",
         main_class("    - initialize { }\n    + (void) main { }\n"), "parse",
         "method 'initialize' has no return type")


# ── 2. `+ (Int) main` returns on every path ──────────────────────────────────
R.section("2. the entry point `+ (Int) main` returns on every path (always an error)")

rejected("an `(Int) main` that can fall off the end is a compile error, not a SIGILL at runtime",
         main_class("    + (Int) main {\n        Int x = 1;\n    }\n"), "codegen",
         "App.main", "+ (Int) main", "can reach the end without returning a value", "return <exit code>")
rejected("...an `if` without a final `else` does not count as returning",
         main_class("    + (Int) main {\n        Int x = 1;\n        if (x > 0) {\n            return 0;\n        }\n    }\n"),
         "codegen", "can reach the end without returning a value")
rejected("...even in a release build (the entry point check is always on)",
         main_class("    + (Int) main {\n        Int x = 1;\n    }\n"), "codegen",
         "can reach the end without returning a value", release=True)
accepted("`return 0;` at the end: accepted, and the wrapper uses the Int as the exit status",
         main_class("    + (Int) main {\n        return 0;\n    }\n"),
         "static_cast<int>(")
accepted("an `if` / `else if` / `else` whose branches all return: accepted",
         main_class("    + (Int) main {\n        Int x = 1;\n        if (x > 0) {\n            return 0;\n        } "
                    "else if (x < 0) {\n            return 2;\n        } else {\n            return 1;\n        }\n    }\n"))
accepted("a `match` whose arms all return: accepted",
         "enum Color {\n    Red\n    Green\n}\n"
         + main_class("    + (Int) main {\n        Color c = Color.Red;\n        match c {\n"
                      "            .Red : { return 0; },\n            .Green : { return 1; }\n        }\n    }\n"))
accepted("a `throw` terminates a path",
         main_class("    + (Int) main {\n        Int x = 1;\n        if (x > 0) {\n            return 0;\n        } "
                    "else {\n            throw [Exception initWithMessage:\"no\"];\n        }\n    }\n"))
accepted("a `try` whose body and every `catch` return: accepted",
         main_class("    + (Int) main {\n        try {\n            return 0;\n        } catch:(Exception)e {\n"
                    "            return 1;\n        }\n    }\n"))
accepted("`+ (void) main` may fall through (exits 0)",
         main_class("    + (void) main {\n        Int x = 1;\n    }\n"))


# ── 3. every other non-void method returns on every path ─────────────────────
R.section("3. a non-void method that can fall off the end: debug warns, release errors")

FALL = ("class Calc {\n    - (Int) pick:(Int)x {\n        if (x > 0) {\n            return 1;\n        }\n    }\n}\n"
        + main_class("    + (void) main {\n        Calc c = [Calc init];\n        Int n = [c pick:1];\n    }\n"))
accepted("debug build: emits, with a warning naming the method and the release consequence",
         FALL, "warning:", "`- (Int) pick:`", "can reach the end without returning a value",
         "an error in a release build")
rejected("release build: a compile error naming the method",
         FALL, "codegen", "`- (Int) pick:`", "declares a return type but can reach the end without returning a value",
         release=True)
rejected("...a `+` class method too",
         "class Util {\n    + (String) name:(Int)n {\n        if (n == 1) {\n            return \"one\";\n        }\n    }\n}\n"
         + main_class("    + (void) main {\n        String s = [Util name:1];\n    }\n"),
         "codegen", "`+ (String) name:`", release=True)
accepted("a method that returns on every path: no warning",
         "class Calc {\n    - (Int) pick:(Int)x {\n        if (x > 0) {\n            return 1;\n        }\n        return 0;\n    }\n}\n"
         + main_class("    + (void) main {\n        Calc c = [Calc init];\n        Int n = [c pick:1];\n    }\n"),
         absent=("warning:",), release=True)
accepted("a `(void)` method may fall through; a constructor has no return type to check",
         "class Dog {\n    Int n;\n    - initWithN:(Int)n {\n        self.n = n;\n    }\n    - (void) poke:(Int)x {\n"
         "        if (x > 0) {\n            self.n = x;\n        }\n    }\n}\n"
         + main_class("    + (void) main {\n        Dog d = [Dog initWithN:1];\n        [d poke:2];\n    }\n"),
         absent=("warning:",), release=True)
accepted("a protocol's bodyless declaration is not analysed",
         "protocol Sized {\n    - (Int) size\n}\n"
         "class Box <Sized> {\n    - (Int) size { return 1; }\n}\n"
         + main_class("    + (void) main {\n        Box b = [Box init];\n        Int n = [b size];\n    }\n"),
         absent=("warning:",), release=True)


# ── 4. a void method returns nothing ─────────────────────────────────────────
R.section("4. a `void` method must not return a value (an error at the `return`)")

rejected("`+ (void) main { return 5; }` is a Yeet error, not g++'s",
         main_class("    + (void) main {\n        return 5;\n    }\n"), "codegen",
         "cannot return a value from a `void` method", "bare `return;`")
rejected("...the same for a `- (void)` instance method",
         "class Dog {\n    - (void) bark {\n        return \"woof\";\n    }\n}\n"
         + main_class("    + (void) main {\n        Dog d = [Dog init];\n        [d bark];\n    }\n"),
         "codegen", "cannot return a value from a `void` method")
accepted("a bare `return;` in a void method is fine",
         main_class("    + (void) main {\n        Int x = 1;\n        if (x > 0) {\n            return;\n        }\n    }\n"))
accepted("a value-returning closure body inside a void method is fine (its `return` leaves the block)",
         main_class("    + (void) main {\n        Array#Int xs = [Array initWithType:Int];\n"
                    "        Array ys = [xs map:@(Int)x do:{ return x * 2; }];\n    }\n"))
accepted("`return <value>` in an `(Int)` method is, of course, fine",
         main_class("    + (Int) main {\n        return 5;\n    }\n"))


# ── 5. loops: the forever loop terminates, any other loop may fall through ───
R.section("5. `until (false)` with no break of its own terminates a path; other loops don't (owner decision 2026-10-07)")

def method(body):
    return ("class Calc {\n    - (Int) f {\n" + body + "    }\n}\n"
            + main_class("    + (void) main {\n        Calc c = [Calc init];\n        Int n = [c f];\n    }\n"))

accepted("`until (false) { return 7; }`: the loop never exits on its own, so the method returns on every path",
         method("        until (false) {\n            return 7;\n        }\n"),
         absent=("warning:",), release=True)
accepted("...the return may be conditional inside it: the loop keeps going until it fires",
         method("        Int x = 0;\n        until (false) {\n            x = x + 1;\n            if (x > 3) {\n"
                "                return x;\n            }\n        }\n"),
         absent=("warning:",), release=True)
rejected("a `break` of its own lets control past the loop: a release error (and a debug warning)",
         method("        Int x = 0;\n        until (false) {\n            if (x > 3) {\n                break;\n            }\n"
                "            return x;\n        }\n"),
         "codegen", "`- (Int) f`", "can reach the end without returning a value", release=True)
rejected("...wherever the break sits: inside a `match` arm",
         "enum Color {\n    Red\n    Green\n}\n"
         + method("        Color c = Color.Red;\n        until (false) {\n            match c {\n"
                  "                .Red : { break; },\n                .Green : { return 1; }\n            }\n        }\n"),
         "codegen", "can reach the end without returning a value", release=True)
rejected("...or a `try`",
         method("        until (false) {\n            try {\n                break;\n            } catch:(Exception)e {\n"
                "                return 1;\n            }\n        }\n"),
         "codegen", "can reach the end without returning a value", release=True)
accepted("a `break` inside a nested `until` or `repeat` belongs to the inner loop: the outer still terminates",
         method("        Int x = 0;\n        until (false) {\n            until (x > 3) {\n                x = x + 1;\n"
                "                break;\n            }\n            repeat 2 {\n                break;\n            }\n"
                "            return x;\n        }\n"),
         absent=("warning:",), release=True)
rejected("a loop with a real condition may never run: `until (x > 3) { return 7; }` can fall through",
         method("        Int x = 0;\n        until (x > 3) {\n            return 7;\n        }\n"),
         "codegen", "can reach the end without returning a value", release=True)
rejected("`until (true)` is not the forever loop (it exits at once)",
         method("        until (true) {\n            return 7;\n        }\n"),
         "codegen", "can reach the end without returning a value", release=True)
rejected("`repeat N { return 7; }` finishes its N iterations: it can fall through",
         method("        repeat 3 {\n            return 7;\n        }\n"),
         "codegen", "can reach the end without returning a value", release=True)
accepted("the entry point shares the analysis: `+ (Int) main { until (false) { return 0; } }` is accepted",
         main_class("    + (Int) main {\n        until (false) {\n            return 0;\n        }\n    }\n"),
         absent=("warning:",), release=True)

# an EMPTY body (`- (Int) f { }`) was skipped by `not m.body`
# (an empty block is []), so it fell off the end to a SIGILL/SIGSEGV with no diagnostic.
rejected("an empty-bodied non-void method is a release error (it reaches the end at once)",
         method(""),
         "codegen", "`- (Int) f`", "can reach the end without returning a value", release=True)
accepted("...and a debug warning (still compiles)",
         method(""),
         "warning:", "`- (Int) f`", "can reach the end without returning a value")
accepted("an empty-bodied VOID method is fine (void may fall through)",
         "class Calc {\n    - (void) f {\n    }\n}\n"
         + main_class("    + (void) main {\n        Calc c = [Calc init];\n        [c f];\n    }\n"),
         absent=("warning:",), release=True)

sys.exit(R.finish())
