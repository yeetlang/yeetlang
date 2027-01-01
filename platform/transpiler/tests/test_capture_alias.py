#!/usr/bin/env python3
"""
test_capture_alias.py — the capture-list alias form, at the transpiler level
.

Pins what `gen_closure` emits for `with:<self as app>` and `with:<x as y>`, and
that the alias bindings it registers for the body don't leak past the closure:

  * `self as app` is a C++ init-capture of a shared owner, never a raw `this`:
    `app = ::std::static_pointer_cast<C>(shared_from_this())`;
  * the class (or its hierarchy root) gets `enable_shared_from_this` for it;
  * a bare `self` in the body beside the alias is REFUSED (closures as objects,
): `self` in a closure is its owner, never the enclosing
    object — the alias is the only way to it;
  * `x as y` for a local stays a by-reference init-capture, `&y = x`;
  * inside an extension body the enclosing object is the receiver parameter;
  * after the closure, a local that reuses the alias's name keeps its own type
    (the alias's type was restored, not left over), and the alias is not a
    name of the enclosing scope.
The runtime side (the body actually sending through the alias, sync and async,
nested, in extensions) is Yeet.Foundation.ControlBus/tests/ClosureCaptureTests.yeet.
"""
import contextlib
import io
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
from transpiler.codegen_core import CodeGenError

R = Reporter("Capture alias         (S3′: `self as app` is a shared owner; alias bindings scoped to the body)")


def transpile(src):
    """(cpp, None) or (None, error text)."""
    gen = CppCodeGen()
    gen.imported_modules = set()
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            return without_nil_checks(gen.generate(Parser(Lexer(src).tokenize()).parse())), None
    except CodeGenError as e:
        return None, str(e)


MAIN = "class App {\n    + (void) main { }\n}\n"

# ── emitted shape ────────────────────────────────────────────────────────────
R.section("what `self as app` lowers to")

SELF_AS = '''class Counter {
    Int n = 0;
    - (void) bump { self.n = self.n + 1; }
    - (void) go {
        Array#Int xs = @[1, 2];
        [xs forEach:@(Int)x with:<self as app> do:{ [app bump]; }];
    }
}
''' + MAIN
cpp, err = transpile(SELF_AS)
R.record("transpiles", err is None, err or "")
if cpp:
    R.record("a shared owner is init-captured under the alias",
             "[app = ::std::static_pointer_cast<::app::Counter>(shared_from_this())](int64_t x)" in cpp
             or re.search(r"\[app = ::std::static_pointer_cast<[^>]*Counter>\(shared_from_this\(\)\)\]\(int64_t x\)", cpp) is not None,
             [l for l in cpp.splitlines() if "forEach" in l])
    R.record("no raw `this` is captured for the alias",
             re.search(r"\[(this, )?app = ", cpp) is not None and "[this, app" not in cpp and "[app = " in cpp,
             [l for l in cpp.splitlines() if "forEach" in l])
    R.record("the body sends through the alias as a shared_ptr (`app->bump()`)", "app->bump()" in cpp, "")
    R.record("the class gets enable_shared_from_this for it",
             re.search(r"class Counter\s*:\s*public ::std::enable_shared_from_this<", cpp) is not None,
             [l for l in cpp.splitlines() if l.startswith("class Counter")])

BOTH = '''class Counter {
    Int n = 0;
    - (void) go {
        Array#Int xs = @[1, 2];
        [xs forEach:@(Int)x with:<self as app> do:{ app.n = self.n + x; }];
    }
}
''' + MAIN
cpp, err = transpile(BOTH)
# refused this (the Array was a declared-but-pending owner); built the
# owner: `self` in a HOF body IS the receiver array, so `self.n` is a member the Array lacks —
# the owner-member error, naming the Array, never a raw `this`.
R.record("a body that also uses bare `self` beside the alias: self is the ARRAY (I-Phase 2), which has no `n`",
         err is not None and "`self` is its Array" in str(err) and (cpp is None or "[this" not in cpp),
         err or [l for l in cpp.splitlines() if "forEach" in l])
BOTH_OK = '''class Counter {
    Int n = 0;
    - (void) go {
        Array#Int xs = @[1, 2];
        [xs forEach:@(Int)x with:<self as app> do:{ app.n = [self count] + x; }];
    }
}
''' + MAIN
cpp, err = transpile(BOTH_OK)
R.record("the alias and the owner side by side: `app` is the enclosing object, `self.count` the array's",
         err is None and cpp is not None and "(this->__yeet_owner).size()" in cpp and "app->n" in cpp,
         err or [l for l in (cpp or "").splitlines() if "__yeet_owner" in l or "app->n" in l])

LOCAL_AS = '''class App {
    + (void) main {
        Array#Int xs = @[1, 2];
        Int limit = 3;
        [xs forEach:@(Int)x with:<limit as max> do:{ Int y = max + x; }];
    }
}
'''
cpp, err = transpile(LOCAL_AS)
R.record("`limit as max` on a local stays a by-reference init-capture `&max = limit` (sync: unchanged until Phase 3)",
         err is None and "[&max = limit](int64_t x)" in cpp,
         err or [l for l in cpp.splitlines() if "forEach" in l])

SUBCLASS = '''class Base {
    Int n = 0;
}
class Derived : Base {
    - (void) go {
        Array#Int xs = @[1];
        [xs forEach:@(Int)x with:<self as me> do:{ me.n = x; }];
    }
}
''' + MAIN
cpp, err = transpile(SUBCLASS)
R.record("in a subclass, enable_shared_from_this goes on the hierarchy root and the capture casts to the subclass",
         err is None
         and re.search(r"class Base\s*:\s*public ::std::enable_shared_from_this<", cpp) is not None
         and re.search(r"me = ::std::static_pointer_cast<[^>]*Derived>\(shared_from_this\(\)\)", cpp) is not None,
         err or [l for l in cpp.splitlines() if l.startswith("class Base") or "forEach" in l])

EXT = '''class Box {
    Int n = 0;
}
extend Box+Tally {
    - (Int) addAll:(Array#Int)xs {
        [xs forEach:@(Int)x with:<self as me> do:{ me.n = me.n + x; }];
        return self.n;
    }
}
''' + MAIN
cpp, err = transpile(EXT)
R.record("in an extension body the enclosing object is the receiver parameter, copied (`me = __self`)",
         err is None and "[me = __self](int64_t x)" in cpp,
         err or [l for l in cpp.splitlines() if "forEach" in l])

# ── scoping of the alias bindings ────────────────────────────────────────────
R.section("the alias is a name of the body only")

RESTORE = '''class Counter {
    Int n = 0;
    - (void) go {
        Array#Int xs = @[1, 2];
        [xs forEach:@(Int)x with:<self as app> do:{ app.n = x; }];
        String app = "later";
        Int k = [app length];
    }
}
''' + MAIN
cpp, err = transpile(RESTORE)
R.record("a later local named like the alias keeps its own type (the alias's type binding was restored)",
         err is None and '::Yeet::Core::Value app = "later";' in cpp and "app.size()" in cpp and "app->" not in cpp.split('"later"')[1],
         err or [l for l in cpp.splitlines() if "app" in l])

SIBLING = '''class Counter {
    Int n = 0;
    - (void) go {
        Array#Int xs = @[1, 2];
        [xs forEach:@(Int)x with:<self as app> do:{ app.n = x; }];
        [xs forEach:@(Int)x with:<app> do:{ app.n = x; }];
    }
}
''' + MAIN
cpp, err = transpile(SIBLING)
R.record("a sibling closure can't capture the alias (it is not a local of the enclosing scope)",
         err is not None and "isn't a local" in err and "'app'" in err,
         err or "transpiled — the alias leaked into the enclosing scope")

sys.exit(R.finish())
