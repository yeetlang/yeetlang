#!/usr/bin/env python3
"""
test_send_to_optional.py — sending to an optional is a Yeet error (null_safety
design B-1, check 1).

The calculator nil-crash came from a guard-send result flowing into a plain
local and then being used unguarded:

    Array ks = [?props get:"k"];   // [?…] short-circuits to null -> ks is Array?
    Int n = [ks count];           // was a raw C++ error ('Array…' has no member
                                //  named 'size'); must be a Yeet diagnostic.

A message send or property access whose receiver may be null HERE — a guard-send
/ optional-dot result (`[?…]` / `.?`), a local/param declared `T?`, or a local
initialised from such a result — and which is itself unguarded must raise a
`CodeGenError` naming the fix. The guarded (`[?…]` / `.?`) and coalesced (`??`)
forms, and a plain non-null receiver, must still transpile.

Transpiles in-process (no g++): the transpiler layer of run_all_tests.py.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter, without_nil_checks
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen
from transpiler.codegen_core import CodeGenError

R = Reporter("Send to optional      (B-1: message / dot on an unguarded optional is a Yeet error)")


def _transpile(body, strict=False, extra=""):
    """Transpile `body` as the whole of App.main; returns the C++ or raises.
    `strict` enables the opt-in native-return enforcement (YEET_STRICT_NULL);
    `extra` prepends whole class/method declarations before App."""
    src = extra + "class App {\n  + (void) main {\n" + body + "\n  }\n}\n"
    gen = CppCodeGen()
    gen.imported_modules = set()
    gen._strict_null = strict   # force explicitly, independent of the env default
    return without_nil_checks(gen.generate(Parser(Lexer(src).tokenize()).parse()))


def expect_reject(name, body):
    """The body must fail transpilation with a CodeGenError (not some other
    error, and not a raw C++ error later) whose message names a fix."""
    try:
        _transpile(body)
    except CodeGenError as e:
        # The remedy now lives on the panel's `→` hint line (e.hint), not jammed
        # into the problem message; and it is tailored to the access kind — a
        # message send names the '[?' guard, a property read names '.?'. So the
        # diagnostic must offer a default ('??') plus the applicable guard
        # operator, across message + hint.
        both = str(e) + " " + (getattr(e, "hint", "") or "")
        named = ("??" in both) and ((".?" in both) or ("[?" in both))
        R.record(name, named, f"diagnostic did not name a ?? / .? / [?…] fix: {both!r}")
        return
    except Exception as e:  # noqa: BLE001
        R.record(name, False, f"wrong error: {type(e).__name__}: {e}")
        return
    R.record(name, False, "no CodeGenError raised — send-to-optional slipped through")


def expect_ok(name, body):
    try:
        _transpile(body)
        R.ok(name)
    except Exception as e:  # noqa: BLE001
        R.record(name, False, f"{type(e).__name__}: {e}")


R.section("rejected: an unguarded send / access reaches an optional")

# The calculator shape: a guard-send result in a plain local, then `.count`.
expect_reject("dot access on a nullable local (the calculator crash)",
              '    Map props = [Map init];\n'
              '    Array ks = [?props get:"k"];\n'
              '    Int n = [ks count];')

# The message-send form of the same.
expect_reject("message send to a nullable local",
              '    Map props = [Map init];\n'
              '    Array ks = [?props get:"k"];\n'
              '    String s = [ks get:0];')

# No intermediate local — access straight off the guard-send result.
expect_reject("dot access directly on a guard-send result",
              '    Map props = [Map init];\n'
              '    Int n = [?props get:"k"].count;')

# A declared `T?` local holding a nullable value (guard-send result).
expect_reject("send to a nullable local declared T?",
              '    Map props = [Map init];\n'
              '    Array? ks = [?props get:"k"];\n'
              '    Int n = [ks count];')

# Soundness: narrowing is block-local — a use AFTER the guard block is still flagged.
expect_reject("send outside the if-guard block is still rejected",
              '    Map props = [Map init];\n'
              '    Array ks = [?props get:"k"];\n'
              '    if (ks != null) { Int a = [ks count]; }\n'
              '    Int n = [ks count];')


R.section("accepted: guarded, coalesced, or plainly non-null")

# Flow narrowing: a `T?` local initialised to a non-null value is non-null here.
expect_ok("T? local initialised non-null",
          '    Array? ks = [Array init];\n'
          '    Int n = [ks count];')

# Flow narrowing: inside `if (x != null) {…}` the receiver is proven non-null.
expect_ok("if (x != null) { send x }",
          '    Map props = [Map init];\n'
          '    Array ks = [?props get:"k"];\n'
          '    if (ks != null) { Int n = [ks count]; }')

# Flow narrowing: after an early-exit null check, the receiver is non-null.
expect_ok("if (x == null) return; then send x",
          '    Map props = [Map init];\n'
          '    Array ks = [?props get:"k"];\n'
          '    if (ks == null) { return; }\n'
          '    Int n = [ks count];')

# `??` coalesces the optional away before it is stored.
expect_ok("coalesce into a non-null local, then send",
          '    Map props = [Map init];\n'
          '    Array ks = [?props get:"k"] ?? [Array init];\n'
          '    Int n = [ks count];')

# The send is itself guarded with `[?…]`.
expect_ok("guarded send [?ks get:0]",
          '    Map props = [Map init];\n'
          '    Array ks = [?props get:"k"];\n'
          '    String s = [?ks get:0];')

# The access is itself guarded with `.?`, then coalesced.
expect_ok("guarded dot ks.?count ?? 0",
          '    Map props = [Map init];\n'
          '    Array ks = [?props get:"k"];\n'
          '    Int n = [?ks count] ?? 0;')

# A plain non-null receiver is untouched.
expect_ok("plain non-null receiver still sends",
          '    Array ks = [Array init];\n'
          '    Int n = [ks count];')


R.section("native-return enforcement (opt-in: YEET_STRICT_NULL / gen._strict_null)")

# A native `T?` return (DataTree at:) used unguarded: off by default, error under strict.
_INLINE = ('    DataTree tree = [JSON parse:"{}"];\n'
           '    String s = [[tree at:"k"] stringValue] ?? "";')
ok_default = True
try:
    _transpile(_INLINE, strict=False)
except Exception as e:  # noqa: BLE001
    ok_default = False
R.record("native T? chain compiles with enforcement OFF (default, B-1 only)", ok_default)

raised = None
try:
    _transpile(_INLINE, strict=True)
except CodeGenError as e:
    raised = str(e)
except Exception as e:  # noqa: BLE001
    raised = f"__wrong__: {type(e).__name__}"
R.record("... and is rejected with enforcement ON", bool(raised) and not raised.startswith("__wrong__"), raised or "no error")

# The guarded form compiles even under strict.
ok_guarded = True
try:
    _transpile('    DataTree tree = [JSON parse:"{}"];\n'
               '    String s = [?[tree at:"k"] stringValue] ?? "";', strict=True)
except Exception as e:  # noqa: BLE001
    ok_guarded = False
R.record("guarded [?[tree at:k] stringValue] ?? \"\" compiles under strict", ok_guarded)

# Param check (design §5 check 2): a nullable arg into a non-null param.
_HELPER = ('class Box {\n'
           '  - (void) take:(DataTree) node { }\n'
           '  - (void) takeOpt:(DataTree?) node { }\n'
           '}\n')
raised_p = None
try:
    _transpile('    Box b = [Box init];\n'
               '    DataTree tree = [JSON parse:"{}"];\n'
               '    [b take:[tree at:"k"]];', strict=True, extra=_HELPER)
except CodeGenError as e:
    raised_p = str(e)
except Exception as e:  # noqa: BLE001
    raised_p = f"__wrong__: {type(e).__name__}"
R.record("nullable arg into non-null param rejected under strict",
         bool(raised_p) and not raised_p.startswith("__wrong__"), raised_p or "no error")

ok_optparam = True
try:
    _transpile('    Box b = [Box init];\n'
               '    DataTree tree = [JSON parse:"{}"];\n'
               '    [b takeOpt:[tree at:"k"]];', strict=True, extra=_HELPER)
except Exception as e:  # noqa: BLE001
    ok_optparam = False
R.record("... but accepted when the parameter is declared T?", ok_optparam)

R.section("the literal `null` is nullable (a NullLiteral counts as a nullable source)")
# Before this, `null` itself was invisible to _expr_is_nullable: a literal null passed to a
# `(T)` parameter, returned from a `(T)` method, or used to initialise a `T?` local (which
# then NARROWED the local to non-null!) all transpiled — the first two reached C++ as a
# nullptr-built std::string / a null return, the third was a soundness hole in narrowing.
_LIT = ('class Greeter {\n'
        '  - (String) hello:(String) name { return "hi " ++ name; }\n'
        '  - (String) maybe:(String?) name { return "hi " ++ (name ?? "nobody"); }\n'
        '  - (String?) opt { return null; }\n'
        '}\n')

def _strict_raises(body, extra=""):
    try:
        _transpile(body, strict=True, extra=extra)
    except CodeGenError as e:
        return str(e)
    except Exception as e:  # noqa: BLE001
        return f"__wrong__: {type(e).__name__}: {e}"
    return None

r = _strict_raises('    Greeter g = [Greeter init];\n    [g hello:null];', _LIT)
R.record("literal null into a non-null (String) parameter is rejected",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_raises('    Greeter g = [Greeter init];\n    [g maybe:null];', _LIT)
R.record("... and accepted by a (String?) parameter", r is None, r or "")
r = _strict_raises('', 'class Bad {\n  - (String) s { return null; }\n}\n')
R.record("`return null;` from a method declared (T) is rejected",
         bool(r) and not r.startswith("__wrong__") and "return" in r, r or "no error")
r = _strict_raises('', _LIT)
R.record("... and accepted from one declared (T?)", r is None, r or "")
r = _strict_raises('    Greeter g = [Greeter init];\n    String? s = null;\n    [g hello:s];', _LIT)
R.record("`T? s = null;` no longer narrows s to non-null (a later use is rejected)",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_raises('    DataTree t = null;')
R.record("`T t = null;` into a non-optional declaration is rejected",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_raises('    DataTree? t = null;\n    if (t == null) { return; }\n    [t hasKey:"k"];')
R.record("`T? t = null;` then an early-exit null check still narrows t for the rest of the block", r is None, r or "")

R.section("assert-narrowing: `[self assert:(x != null) …]` in a YeetTest proves x for the rest of the block")
# YeetTest's assert: throws TestFailure when false, so the statement is a guard in disguise;
# a test should not have to echo it with `guard (x != null);` on the next line. Only the exact
# contract narrows: receiver `self`, a YeetTest subclass, no override of assert: on the chain.
_YT = ('class YeetTest {\n'
       '  - (void) assert:(Bool) c { }\n'
       '  - (void) assert:(Bool) c message:(String) m { }\n'
       '}\n'
       'class Row {\n  - (String) text { return "t"; }\n}\n'
       'class Store {\n  - (Row?) find:(String) k { return null; }\n}\n')

def _strict_src(src):
    """Transpile a whole source under strict; the CodeGenError text, or None."""
    gen = CppCodeGen()
    gen.imported_modules = set()
    gen._strict_null = True
    try:
        gen.generate(Parser(Lexer(src).tokenize()).parse())
    except CodeGenError as e:
        return str(e)
    except Exception as e:  # noqa: BLE001
        return f"__wrong__: {type(e).__name__}: {e}"
    return None

def _test_class(body, base="YeetTest", extra=""):
    return (_YT + extra + f'class T : {base} {{\n  - (void) testIt {{\n    Store s = [Store init];\n{body}\n  }}\n}}\n')

_narrow_ok = '    Row? r = [s find:"k"];\n    [self assert:(r != null) message:"found"];\n    String t = [r text];'
r = _strict_src(_test_class(_narrow_ok))
R.record("assert:message: on `r != null` narrows r — the later send compiles", r is None, r or "")
r = _strict_src(_test_class('    Row? r = [s find:"k"];\n    [self assert:(r != null)];\n    String t = [r text];'))
R.record("... the one-part assert: too", r is None, r or "")
r = _strict_src(_test_class('    Row? r = [s find:"k"];\n    String t = [r text];'))
R.record("without the assert the same send is still rejected (the narrowing is not a blanket pass)",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_src(_test_class('    Row? r = [s find:"k"];\n    [self assert:(r == null)];\n    String t = [r text];'))
R.record("`assert:(r == null)` proves nothing about r (still rejected)",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_src(_test_class('    Row? r = [s find:"a"];\n    Row? q = [s find:"b"];\n'
                            '    [self assert:(r != null && q != null)];\n    String t = [r text] ++ [q text];'))
R.record("an &&-chain narrows every checked name", r is None, r or "")
r = _strict_src(_test_class('    Row? r = [s find:"k"];\n    if (1 == 1) {\n      [self assert:(r != null)];\n    }\n    String t = [r text];'))
R.record("narrowing is block-local: an assert inside an if-body does not reach past the if",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
# not the YeetTest contract -> no narrowing
r = _strict_src(_YT + 'class Plain {\n  - (void) assert:(Bool) c { }\n  - (void) run {\n    Store s = [Store init];\n'
                '    Row? r = [s find:"k"];\n    [self assert:(r != null)];\n    String t = [r text];\n  }\n}\n')
R.record("a non-YeetTest class with its own assert: proves nothing (rejected)",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_src(_test_class('    Row? r = [s find:"k"];\n    [self assert:(r != null)];\n    String t = [r text];',
                            extra='class Soft : YeetTest {\n  - (void) assert:(Bool) c { }\n}\n', base="Soft"))
R.record("a YeetTest subclass that overrides assert: on the chain proves nothing (rejected)",
         bool(r) and not r.startswith("__wrong__") and "may be null" in r, r or "no error")
r = _strict_src(_test_class('    Row? r = [s find:"k"];\n    [self assert:(r != null)];\n    String t = [r text];',
                            extra='class Mid : YeetTest {\n  - (Int) two { return 2; }\n}\n', base="Mid"))
R.record("... but an intermediate subclass that does not touch assert: keeps the narrowing", r is None, r or "")

R.section("value optionals: `String? s == null` is has_value(); a narrowed `s` reads as its value")
# Before this, `s == null` on a `String?` was rejected ("Cannot compare 'String' to null") even
# though the binding is optional — so a value optional could only be consumed via `??` / `.?`.
# And a `String?` initialised non-null was narrowed but still emitted as the ::std::optional, so
# `[s length]` / `String t = s;` reached C++ as `s.length()` on an optional (a C++ error).
_VO = ('class Store {\n'
       '  - (String?) name:(Int) k { if (k == 1) { return "one"; } return null; }\n'
       '  - (Int?) count:(Int) k { if (k == 1) { return 7; } return null; }\n'
       '  - (String) greet:(String?) who { if (who == null) { return "nobody"; } return "hi " ++ who; }\n'
       '}\n')

def _strict_cpp(body, extra=""):
    """(C++ text, None) or (None, CodeGenError text) for App.main = body under strict."""
    try:
        return _transpile(body, strict=True, extra=extra), None
    except CodeGenError as e:
        return None, str(e)
    except Exception as e:  # noqa: BLE001
        return None, f"__wrong__: {type(e).__name__}: {e}"

cpp, err = _strict_cpp('    Store st = [Store init];\n    String? s = [st name:1];\n    if (s != null) {\n      Int n = [s length];\n      String t = s;\n    }', _VO)
R.record("`s != null` on a String? lowers to has_value() and narrows s", cpp is not None and "(s.has_value())" in cpp, err or cpp)
R.record("... a narrowed String? reads as the Value itself (Onevalue phase 3): `[s length]` -> s.size(), `String t = s` -> t = s",
         cpp is not None and ("s.length()" in cpp or "static_cast<int64_t>(s.size())" in cpp) and "::Yeet::Core::Value t = s;" in cpp, err or (cpp or "")[-400:])
cpp, err = _strict_cpp('    Store st = [Store init];\n    String? s = [st name:1];\n    if (s == null) { return; }\n    String u = s ++ "!";', _VO)
R.record("`s == null` is !has_value(), and the early-return idiom narrows for the rest of the block",
         cpp is not None and "(!s.has_value())" in cpp and '(s + "!")' in cpp, err or (cpp or "")[-300:])
cpp, err = _strict_cpp('    Store st = [Store init];\n    Int? k = [st count:1];\n    guard (k != null) else { return; }\n    Int j = k + 1;', _VO)
R.record("Int? works the same (guard narrows; `k + 1` reads k.unbox<int64_t>())", cpp is not None and "yeet_int_add(k.unbox<int64_t>(), " in cpp, err or (cpp or "")[-300:])
cpp, err = _strict_cpp('    Store st = [Store init];\n    Bool b = ([st name:3] == null);\n    Bool b2 = (null != [st count:3]);', _VO)
R.record("a value-optional SEND compared to null is has_value() on the call (both operand orders)",
         cpp is not None and "(st->name((int64_t)3)).has_value()" in cpp and "(st->count((int64_t)3)).has_value()" in cpp,
         err or (cpp or "")[-300:])
cpp, err = _strict_cpp('    Store st = [Store init];\n    String g = [st greet:null];', _VO)
R.record("a `(String?)` PARAMETER compared to null inside its method is has_value(), and reads as itself once narrowed (a String is a Value)",
         cpp is not None and "(!who.has_value())" in cpp and 'who.unbox<' not in cpp, err or (cpp or "")[-300:])
cpp, err = _strict_cpp('    String s = "plain";\n    if (s == null) { return; }')
R.record("a plain (non-optional) String compared to null is still the Yeet error",
         err is not None and not err.startswith("__wrong__") and "Cannot compare 'String' to null" in err, err or "accepted")
cpp, err = _strict_cpp('    Store st = [Store init];\n    String? s = [st name:1];\n    s = null;\n    if (s != null) {\n      s = "again";\n      String t = s;\n    }', _VO)
R.record("writing to the binding never derefs: `s = null` / `s = \"again\"` target the optional itself",
         cpp is not None and "s = ::std::nullopt;" in cpp and 's = "again";' in cpp and "::Yeet::Core::Value t = s;" in cpp,
         err or (cpp or "")[-300:])
cpp, err = _strict_cpp('    Store st = [Store init];\n    String? s = [st name:1];\n    Int n = [s length];', _VO)
R.record("an UNnarrowed value optional is still rejected as send-to-optional (nothing weakened)",
         err is not None and not err.startswith("__wrong__") and "may be null" in err, err or "accepted")

R.section("a PROPERTY is a binding too: null / a T? value into a non-optional property is rejected")
# A reported case: `request.characterSlug = null;` on a
# `String` property compiled to `r->characterSlug = nullptr;` — std::string::operator=(const char*)
# strlen()s address 0 → SIGSEGV at the assignment. The local/param/return sinks were checked; the
# property-assignment sink (`self.prop = …`, `obj.prop = …`) was not.
_PROP = ('class Addr { Int n; }\n'
         'class Req {\n  String slug;\n  String? note;\n  Addr home = [Addr init];\n  Addr? away;\n  weak { Addr owner; }\n}\n'
         'class Src { - (String?) find { return null; } }\n')
_SELFPROP = _PROP + 'class Req2 {\n  String slug;\n  - (void) clearSelf { self.slug = null; }\n}\n'
r = _strict_raises('    Req q = [Req init];\n    q.slug = null;', _PROP)
R.record("the handoff's line: `obj.stringProp = null` is rejected (it used to segfault in strlen)",
         bool(r) and not r.startswith("__wrong__") and "'q.slug' is not optional" in r, r or "accepted")
r = _strict_raises('    Req2 q = [Req2 init];\n    [q clearSelf];', _SELFPROP)
R.record("... and `self.stringProp = null` inside the class",
         bool(r) and not r.startswith("__wrong__") and "'self.slug' is not optional" in r, r or "accepted")
r = _strict_raises('    Req q = [Req init];\n    q.home = null;', _PROP)
R.record("a reference-typed non-optional property too (`Addr home`)",
         bool(r) and not r.startswith("__wrong__") and "'q.home' is not optional" in r, r or "accepted")
r = _strict_raises('    Req q = [Req init];\n    Src s = [Src init];\n    q.slug = [s find];', _PROP)
R.record("a `T?` result (not just the literal) into a non-optional property, naming why",
         bool(r) and not r.startswith("__wrong__") and "'q.slug' is not optional" in r and "can return null" in r, r or "accepted")
r = _strict_raises('    Req q = [Req init];\n    q.slug = "";', _PROP)
R.record("the handoff's fix, `q.slug = \"\"`, is fine", r is None, r or "")
r = _strict_raises('    Req q = [Req init];\n    q.note = null;\n    q.away = null;', _PROP)
R.record("null into `String?` / `Addr?` properties is fine", r is None, r or "")
r = _strict_raises('    Req q = [Req init];\n    q.owner = null;', _PROP)
R.record("null into a weak property is fine (weak is optional by nature)", r is None, r or "")
cpp, err = _strict_cpp('    Req q = [Req init];\n    q.note = null;', _PROP)
R.record("`String? prop = null` emits ::std::nullopt (nullptr does not convert to an optional<string>)",
         cpp is not None and "q->note = ::std::nullopt;" in cpp, err or (cpp or "")[-300:])

sys.exit(R.finish())
