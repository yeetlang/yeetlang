#!/usr/bin/env python3
"""
test_nullcoal.py — `??` (null-coalescing) lowering.

`a ?? b` lowers to `yeet_or(a, b)`. Two left-hand forms are checked:
  - an optional method result:      [kennel tagline] ?? "no tagline"
  - an optional-chained property:   rex.?name ?? "unknown"
    (the chain becomes an IIFE that returns an empty optional when `rex` is null,
    and that IIFE is what yeet_or receives)

Transpiles in-process (no g++): the transpiler layer of run_all_tests.py.
"""
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter, without_nil_checks
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen

SRC = '''
class Animal : YTObject {
    String name;
    - initWithName:(String)name {
        self.name = name;
    }
}
class Kennel {
    - (Animal?) findDog:(String)name {
        if (name == "Rex") { return [Animal initWithName:"Rex"]; }
        return null;
    }
    - (String?) tagline { return null; }
}
class App {
    + (void) main {
        const kennel = [Kennel init];
        const rex = [kennel findDog:"Rex"];
        const tag1 = [kennel tagline] ?? "no tagline";
        const rexSpecies = rex.?name ?? "unknown";
    }
}
'''

R = Reporter("Null-coalescing       (?? lowers to yeet_or)")

cpp = None
try:
    program = Parser(Lexer(SRC).tokenize()).parse()
    gen = CppCodeGen()
    gen.imported_modules = set()
    cpp = without_nil_checks(gen.generate(program))
    R.ok("program with ?? transpiles")
except Exception as e:  # noqa: BLE001
    R.fail("program with ?? transpiles", f"{type(e).__name__}: {e}")


def line_for(var):
    m = re.search(rf'^\s*const auto {var} = (.*);\s*$', cpp or "", re.M)
    return m.group(1) if m else None


if cpp is not None:
    tag1 = line_for("tag1")
    R.record("method result ?? literal -> yeet_or_as<String>(recv->method(), default) (the `String?` result names its type, Onevalue)",
             tag1 == '::Yeet::Core::yeet_or_as<::Yeet::Core::Value>(kennel->tagline(), ::std::string("no tagline"))',
             f"got: {tag1!r}")

    species = line_for("rexSpecies")
    R.record("optional chain ?? literal -> yeet_or_as<String>(<chain>, default)",
             species is not None
             and species.startswith("::Yeet::Core::yeet_or_as<::Yeet::Core::Value>(")
             and species.endswith(', ::std::string("unknown"))'),
             f"got: {species!r}")
    # The null branch is type-based (yeet_null_like<decltype(…)>::make(), an
    # unevaluated operand) since `.?` routes computed properties / extensions
    # under the guard: the old value form evaluated the access on
    # nullptr, fine for a field, a segfault for a routed getter.
    R.record("optional chain null-checks the receiver before ->name",
             species is not None
             and re.search(r'auto (_yopt\d+) = rex; if \(!\1\) return ::Yeet::Core::yeet_null_like<decltype\(\1->name\)>::make\(\)', species)
             is not None,
             f"got: {species!r}")
else:
    for name in ("method result ?? literal -> yeet_or_as<String>(recv->method(), default) (the `String?` result names its type, Onevalue)",
                 "optional chain ?? literal -> yeet_or_as<String>(<chain>, default)",
                 "optional chain null-checks the receiver before ->name"):
        R.fail(name, "transpile failed")   # hides a real error otherwise (§6)

# ── a `Bool?` in a boolean position is an error (imports v0.14 record) ─────────
# `if (optional)` reads presence (NullCoalBoolTests), which for every other type
# is what a reader means; for a Bool? it silently inverts: `![?t hasKey:k]` is
# "is null", not "is false". Twelve CLI paths did exactly that.
R.section("a Bool? read as a Bool is an error; `?? false` reads the value")

BOOL_SRC = """
class Flags {
    - (Bool?) on { return true; }
    - (Bool) sure { return true; }
}
class App {
    + (void) main {
        Flags? f = [Flags init];
        Flags g = [Flags init];
        Int n = 0;
        %s
    }
}
"""


def bool_case(body):
    try:
        program = Parser(Lexer(BOOL_SRC % body).tokenize()).parse()
        gen = CppCodeGen()
        gen.imported_modules = set()
        gen.generate(program)
        return None
    except Exception as e:  # noqa: BLE001
        return f"{type(e).__name__}: {e} | hint: {getattr(e, 'hint', '')}"


def refuses(label, body, where):
    err = bool_case(body)
    R.record(label, err is not None and "reads a 'Bool?' as a Bool" in err and where in err
             and "?? false" in err, err or "accepted")


def accepts(label, body):
    err = bool_case(body)
    R.record(label, err is None, err or "")


refuses("`!` on a nil-guarded Bool send", "if (![?f on]) { n = 1; }", "the operand of `!`")
refuses("a nil-guarded Bool send as an `if` condition", "if ([?f on]) { n = 1; }", "a condition")
refuses("... as a ternary condition", "n = [?f on] ? 1 : 2;", "a condition")
refuses("... as an `until` condition", "until ([?f on]) { n = n + 1; }", "a condition")
refuses("... as an operand of `&&` in an `if`", "if ([g sure] && [?f on]) { n = 1; }", "a condition")
refuses("... as an operand of `&&` in an expression", "Bool b = [g sure] && [?f on];", "the right operand of `&&`")
refuses("... as an operand of `||`", "if ([?f on] || [g sure]) { n = 1; }", "a condition")
refuses("a `Bool?`-typed method result", "if ([g on]) { n = 1; }", "a condition")
refuses("a `Bool?` local", "Bool? b = [g on];\n        if (!b) { n = 1; }", "the operand of `!`")
accepts("coalesced, it reads the value", "if (!([?f on] ?? false)) { n = 1; }\n        if (([g on] ?? true) && [g sure]) { n = 2; }")
accepts("compared with null, it reads presence", "if ([?f on] == null) { n = 1; }")
accepts("a plain Bool is fine", "if (![g sure]) { n = 1; }")
accepts("a non-Bool optional keeps its presence truthiness (NullCoalBoolTests)", "if (f) { n = 1; }\n        if (!f) { n = 2; }")

sys.exit(R.finish())
