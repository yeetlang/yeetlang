#!/usr/bin/env python3
"""
test_no_cxx_leak.py — invalid programs are rejected in Yeet terms, before g++.

The transpiler's contract is that a program it accepts compiles, and a program
it can't compile is reported against the Yeet source (a located parse or
codegen error), never as a g++ diagnostic about generated C++. Issue 2.24 broke
that silently: a property and a method of one name passed every check and
failed in g++ ("conflicts with a previous declaration"), and no test asserted
the contract for it. Closures were another leak: an enclosing local a closure
doesn't capture was a g++ "not captured" error when read, and when assigned
with `name = expr;` it silently declared a new closure-local instead.

This corpus lists programs that must be rejected, each with the words its Yeet
error must contain. It is pure (no g++): a program here that transpiles
without an error is a leak. The compile-and-run counterpart — programs that
must be accepted, compile and run — is test_feature_matrix.py.

    python3 test_no_cxx_leak.py
"""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/
sys.path.insert(0, _HERE)
from _report import Reporter  # noqa: E402

R = Reporter("No C++ leak     (invalid programs fail in Yeet terms, before g++)")

MAIN = "class App {\n    + (void) main { }\n}\n"

_RGB = "class RGB {\n    readonly Int r;\n    - initWithR:(Int)r { self.r = r; }\n}\n"

# (name, source, words the error must contain)
REJECT = [
    ("property and setter-style method share a name (2.24)",
     "class Thing {\n    String mode;\n    - (void) mode:(String)m { self.mode = m; }\n}\n" + MAIN,
     ["mode", "share the C++ member name"]),
    ("property and getter-style method share a name",
     "class Thing {\n    String name;\n    - (String) name { return \"n\"; }\n}\n" + MAIN,
     ["name", "share the C++ member name"]),
    ("a subclass method named like an inherited property",
     "class Base {\n    Int count;\n}\nclass Sub : Base {\n    - (Int) count { return 1; }\n}\n" + MAIN,
     ["count", "inherited from Base"]),
    ("a subclass property named like an inherited method",
     "class Base {\n    - (Int) size { return 1; }\n}\nclass Sub : Base {\n    Int size;\n}\n" + MAIN,
     ["size", "inherited from Base"]),
    ("a property in a strong { } block named like a method",
     "class Thing {\n    strong {\n        Thing? next;\n    }\n    - (Thing) next { return self; }\n}\n" + MAIN,
     ["next", "share the C++ member name"]),
    ("a protocol method taking an untyped Array (2.18)",
     "protocol P {\n    - (Int) send:(Array)items\n}\n" + MAIN,
     ["untyped Array", "Array#Int"]),
    # S8: capturing the very Array a HOF iterates — inside the body
    # `self` already IS that Array (a const view), so the capture only hands back a mutable handle.
    ("capturing the Array a forEach: is iterating",
     "class App {\n    + (void) main {\n        Array#Int bob = [Array initWithType:Int];\n        [bob append:1];\n        [bob forEach:@(Int)x with:<bob> do:{ [bob append:x]; }];\n    }\n}\n",
     ["captures", "iterating over"]),
    # S8: structurally mutating the iterated Array through the const `self` view.
    ("mutating the iterated Array via self inside forEach:",
     "class App {\n    + (void) main {\n        Array#Int bob = [Array initWithType:Int];\n        [bob append:1];\n        [bob forEach:@(Int)x do:{ [self removeLast]; }];\n    }\n}\n",
     ["mutates", "iterating over"]),
    ("a message sent to the null literal",
     "class App {\n    + (void) main {\n        [null frob];\n    }\n}\n",
     ["null"]),
    ("[Class new] is not a constructor",
     "class Thing { }\nclass App {\n    + (void) main {\n        Thing t = [Thing new];\n    }\n}\n",
     ["new", "init"]),
    ("an extension method defined twice in one module",
     "extend String+Dup {\n    - (String) a { return self; }\n    - (String) a { return self; }\n}\n" + MAIN,
     ["defined more than once"]),
    ("an extension that shadows a built-in String method",
     "extend String+Shadow {\n    - (String) uppercased { return self; }\n}\n" + MAIN,
     ["shadows a built-in"]),
    # `length` is a String built-in still lowered by hardcoded codegen (not in a
    # manifest routing table), so the shadow diagnostic must catch it from the
    # canonical codegen_core table — guards the _TRANSITIONAL_BUILTIN_SELECTORS
    # retirement.
    ("an extension that shadows a hardcoded String built-in (length)",
     "extend String+Len {\n    - (Int) length { return 0; }\n}\n" + MAIN,
     ["shadows a built-in"]),
    # closures see only their parameters, captures and own locals
    ('closure assigns an uncaptured outer local (bare `name = expr;`)',
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s do:{ out = s; }];\n    }\n}\n',
     ["'out'", "doesn't capture", 'with:<out>']),
    ('closure reads an uncaptured outer local',
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s do:{ [[Console stdout] writeLine:out]; }];\n    }\n}\n',
     ["'out'", "doesn't capture", 'with:<out>']),
    ('closure uses an uncaptured outer local inside an if',
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s do:{ if (s == "a") { out = s; } }];\n    }\n}\n',
     ["'out'", 'with:<out>']),
    ('closure reads an uncaptured method parameter',
     'class App {\n    - (void) go:(String)tag {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s do:{ [[Console stdout] writeLine:tag]; }];\n    }\n    + (void) main { }\n}\n',
     ["'tag'", 'with:<tag>']),
    # The inner forEach iterates the SAME array via `self` (S8: never capture the array
    # being iterated); the defect under test is that the inner's `with:<out>` names `out`,
    # which the outer closure didn't capture, so `out` isn't in scope at the inner.
    ("nested closure uses a local its enclosing closure didn't capture",
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s do:{ [self forEach:@(String)u with:<out> do:{ out = u; }]; }];\n    }\n}\n',
     ['with:<out>', "'out'"]),
    ("with:<...> names something that isn't in scope",
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s with:<nope> do:{ out = s; }];\n    }\n}\n',
     ['with:<nope>', "isn't a local or parameter"]),
    ("a bare property name used without self.",
     "class Thing {\n    Int n;\n    - (Int) get { return n; }\n}\n" + MAIN,
     ["self.n"]),
    # Capture-list grammar: the enclosing object
    # is captured under a name of its own; `=` and a bare `self` are parse errors.
    ("a bare `self` in a capture list",
     "class App {\n    Int n;\n    - (void) go {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s with:<self> do:{ self.n = 1; }];\n    }\n    + (void) main { }\n}\n",
     ["self as app"]),
    ("`name = self` in a capture list (the design doc's old spelling)",
     "class App {\n    Int n;\n    - (void) go {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s with:<app = self> do:{ app.n = 1; }];\n    }\n    + (void) main { }\n}\n",
     ["'=' is not capture syntax", "self as app"]),
    ("`self as app` inside a class method (S6: no enclosing instance)",
     "class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s with:<self as app> do:{ [app main]; }];\n    }\n}\n",
     ["self as app", "class method"]),
    # `weak self as app` was built : `app` is NULLABLE in the body, so a
    # plain access to it is the null-safety error — in Yeet terms, before g++.
    ("`weak self as app`: a plain access to the nullable `app` is the null-safety error",
     "class App {\n    Int n;\n    - (void) go {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s with:<weak self as app> do:{ app.n = 1; }];\n    }\n    + (void) main { }\n}\n",
     ["app", "null"]),
    # ── ──────────────────────────────────────────────────────────
    # P2-10: `throw` took any value; a value that is not an object could not be caught by any clause.
    ("throwing a String (P2-10)",
     'class App {\n    + (void) main {\n        throw "boom";\n    }\n}\n',
     ["`throw` needs an object", "a String"]),
    ("throwing an Int (P2-10)",
     "class App {\n    + (void) main {\n        throw 5;\n    }\n}\n",
     ["`throw` needs an object", "an Int"]),
    ("an object read from an untyped Array into a class-typed local (P2-12)",
     "class B { Int x; }\nclass App {\n    + (void) main {\n        Array a = @[];\n        [a append:[B init]];\n"
     "        B b = [a at:0];\n    }\n}\n",
     ["'b' needs a B", "untyped Array"]),
    ("an object read from an untyped Array and returned as a class (P2-12)",
     "class B { Int x; }\nclass App {\n    + (B) pick:(Array)a { return [a at:0]; }\n    + (void) main { }\n}\n",
     ["this method's return needs a B", "untyped Array"]),
    ("an Array stored in an untyped Array (P2-12)",
     "class App {\n    + (void) main {\n        Array a = @[];\n        Array outer = @[];\n        [outer append:a];\n    }\n}\n",
     ["an untyped Array holds single values", "stores an Array"]),
    ("two classes with `+ main` (N-4)",
     "class One {\n    + (void) main { }\n}\nclass Two {\n    + (void) main { }\n}\n",
     ["one entry point", "'One' and 'Two'"]),
    ("a misspelt local (P2-17)",
     "class App {\n    + (void) main {\n        Int total = 5;\n        Int n = totl + 1;\n    }\n}\n",
     ["'totl' is not declared", "no parameter, local or capture"]),
    ("an undeclared name inside an interpolation slot (P2-17)",
     "class App {\n    + (void) main {\n        Int total = 5;\n        String s = $\"{totl + 1}\";\n    }\n}\n",
     ["'totl' is not declared"]),
    ("an undeclared name as a message argument, in an instance method (P2-17)",
     "class A {\n    Int kept;\n    - (Int) twice:(Int)amount { return amount * 2; }\n"
     "    - (Int) go { return [self twice:amout]; }\n}\nclass App {\n    + (void) main { }\n}\n",
     ["'amout' is not declared"]),
    ("an undeclared name inside a closure body (P2-17)",
     "class App {\n    + (void) main {\n        Array#Int xs = @[1, 2];\n        Int sum = 0;\n"
     "        [xs forEach:@(Int)x with:<sum> do:{ sum = sum + y; }];\n    }\n}\n",
     ["'y' is not declared"]),
    ("throwing null (P2-10)",
     "class App {\n    + (void) main {\n        throw null;\n    }\n}\n",
     ["`throw` needs an object", "null"]),
    # P2-12: four programs that reached g++.
    ("a mutating send to a const Array local (P2-12)",
     "class App {\n    + (void) main {\n        const a = @[1, 2];\n        [a append:3];\n    }\n}\n",
     ["'append:' mutates 'a'", "is a const"]),
    ("a mutating send to a const Map local (P2-12)",
     'class App {\n    + (void) main {\n        const m = [Map initWithKeys:String withValues:Int];\n        [m set:"a" to:1];\n    }\n}\n',
     ["'set:to:' mutates 'm'", "is a const"]),
    ("a type named like another class's generated companion (P2-12)",
     "class Node { Int v; }\nclass Node_meta { Int v; }\n" + MAIN,
     ["'Node_meta' cannot be a type name", "companion"]),
    ("a parameter redeclared with another type in a block (P2-12)",
     "class App {\n    + (Int) ids:(Float)id flag:(Bool)t {\n        if (t) { Int id = 5; return id + 2; }\n        return [id toInt];\n    }\n    + (void) main { }\n}\n",
     ["Redeclaration of 'id'", "a parameter of this method"]),
    # Class constants: each of these reached g++.
    ("a class constant with no type",
     "class Shape {\n    const SIDES = 4;\n}\n" + MAIN,
     ["class constant 'SIDES' has no type", "const Type SIDES"]),
    ("a readonly property with no type",
     "class Shape {\n    readonly name;\n}\n" + MAIN,
     ["readonly property 'name' has no type"]),
    ("a bare class-constant name in an instance method",
     "class Shape {\n    const Int SIDES = 4;\n    - (Int) n { return SIDES; }\n}\n" + MAIN,
     ["Class constant 'SIDES' must be accessed as 'Shape.SIDES'"]),
    ("a bare lower-case class-constant name in a class method",
     "class Shape {\n    const Int sides = 4;\n    + (Int) n { return sides + 1; }\n}\n" + MAIN,
     ["Class constant 'sides' must be accessed as 'Shape.sides'"]),
    ("a bare inherited class-constant name",
     "class Shape {\n    const Int SIDES = 4;\n}\nclass Square : Shape {\n    - (Int) n { return SIDES; }\n}\n" + MAIN,
     ["Class constant 'SIDES' must be accessed as 'Shape.SIDES'"]),
    ("a private class constant read from another class",
     "class Shape {\n    private {\n        const Int SECRET = 7;\n    }\n}\n"
     "class App {\n    + (void) main {\n        Int x = Shape.SECRET;\n    }\n}\n",
     ["'SECRET' is a private class constant of Shape"]),
    ("a private property read from another class",
     "class Shape {\n    private {\n        Int secret = 7;\n    }\n}\n"
     "class App {\n    + (void) main {\n        const s = [Shape init];\n        Int x = s.secret;\n    }\n}\n",
     ["'secret' is a private property of Shape"]),
    ("a private property assigned from another class",
     "class Shape {\n    private {\n        Int secret = 7;\n    }\n}\n"
     "class App {\n    + (void) main {\n        const s = [Shape init];\n        s.secret = 3;\n    }\n}\n",
     ["'secret' is a private property of Shape"]),
    ("a protected property read from an unrelated class",
     "class Shape {\n    protected {\n        Int inner = 7;\n    }\n}\n"
     "class App {\n    + (void) main {\n        const s = [Shape init];\n        Int x = s.inner;\n    }\n}\n",
     ["'inner' is a protected property of Shape", "subclasses"]),
    ("a mutating send to a class-constant Array",
     "class Shape {\n    const Array XS = @[1, 2];\n}\n"
     "class App {\n    + (void) main {\n        [Shape.XS append:3];\n    }\n}\n",
     ["'append:' mutates 'Shape.XS'", "is a class constant"]),
    ("a mutating send to a class-constant Array through self",
     "class Shape {\n    const Array XS = @[1, 2];\n    - (void) grow { [self.XS append:3]; }\n}\n" + MAIN,
     ["'append:' mutates 'Shape.XS'", "is a class constant"]),
    ("an object-typed const read through the class name",
     "class Ink {\n    Int v = 3;\n}\nclass Palette {\n    const Ink accent = [Ink init];\n}\n"
     "class App {\n    + (void) main {\n        Ink i = Palette.accent;\n    }\n}\n",
     ["'Palette.accent' reads a property through the class name", "not an immutable class"]),
    ("an instance property read through the class name",
     "class Palette {\n    Int size = 3;\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.size;\n    }\n}\n",
     ["'Palette.size' reads a property through the class name", "instance property"]),
    # A const of an immutable class is a class constant; these are its refusals.
    ("a const of a class with a mutable property, read through the class name",
     "class Ink {\n    Int v = 3;\n}\nclass Palette {\n    const Ink accent = [Ink init];\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.accent.v;\n    }\n}\n",
     ["Ink is not an immutable class", "'v' is not readonly"]),
    ("a const of a class holding a readonly collection, read through the class name",
     "class Bag {\n    readonly Array#Int xs;\n    - init { self.xs = @[1]; }\n}\n"
     "class Palette {\n    const Bag B = [Bag init];\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.B.xs.count;\n    }\n}\n",
     ["Bag is not an immutable class", "'xs' is a collection"]),
    ("a const of a class whose subclass adds a mutable property",
     _RGB + "class RGBA : RGB {\n    Int alpha = 1;\n    - initWithR:(Int)r { [super initWithR:r]; }\n}\n"
     "class Palette {\n    const RGB RED = [RGB initWithR:255];\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.RED.r;\n    }\n}\n",
     ["RGB is not an immutable class", "'alpha' (in RGBA) is not readonly"]),
    ("a const of a class that holds a mutable object",
     _RGB + "class Ink {\n    Int v = 3;\n}\n"
     "class Mid {\n    readonly RGB c;\n    readonly Ink k;\n"
     "    - init { self.c = [RGB initWithR:1]; self.k = [Ink init]; }\n}\n"
     "class Palette {\n    const Mid M = [Mid init];\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.M.c.r;\n    }\n}\n",
     ["Mid is not an immutable class", "'k' is a Ink, which can change"]),
    ("a const object computed from self, read through the class name",
     _RGB + "class Palette {\n    Int base = 4;\n    const RGB mine = [RGB initWithR:self.base];\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.mine.r;\n    }\n}\n",
     ["its value is computed from self"]),
    ("assigning a field of a shared constant object",
     _RGB + "class Palette {\n    const RGB RED = [RGB initWithR:255];\n}\n"
     "class App {\n    + (void) main {\n        Palette.RED.r = 0;\n    }\n}\n",
     ["readonly property 'r' of RGB cannot be assigned"]),
    ("rebinding a shared constant object",
     _RGB + "class Palette {\n    const RGB RED = [RGB initWithR:255];\n}\n"
     "class App {\n    + (void) main {\n        Palette.RED = [RGB initWithR:1];\n    }\n}\n",
     ["const property 'RED' of Palette cannot be assigned"]),
    ("a bare name for a shared constant object",
     _RGB + "class Palette {\n    const RGB RED = [RGB initWithR:255];\n    + (Int) f { return RED.r; }\n}\n" + MAIN,
     ["Class constant 'RED' must be accessed as 'Palette.RED'"]),
    ("a private shared constant object read from another class",
     _RGB + "class Palette {\n    private {\n        const RGB HIDDEN = [RGB initWithR:9];\n    }\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.HIDDEN.r;\n    }\n}\n",
     ["'HIDDEN' is a private class constant of Palette"]),
    ("a brace literal bound to a Map class constant",
     'class Shape {\n    const Map M = @{"a": 1};\n}\n' + MAIN,
     ["declared as a Map", "builds a DataTree"]),
    ("a brace literal bound to a Map local",
     'class App {\n    + (void) main {\n        Map m = @{"a": 1};\n    }\n}\n',
     ["declared as a Map", "builds a DataTree"]),
]

# Programs that must be accepted: the near misses of the cases above, so the
# checks don't overreach.
ACCEPT = [
    # Class constants: the near misses of the rejections above.
    ("a class constant read through its class, self, a subclass and a class method",
     "class Shape {\n    const Int SIDES = 4;\n    - (Int) a { return Shape.SIDES + self.SIDES; }\n"
     "    + (Int) b { return Shape.SIDES; }\n}\nclass Square : Shape {\n    - (Int) c { return Square.SIDES; }\n}\n" + MAIN),
    ("a local shadowing a class constant's name",
     "class Shape {\n    const Int sides = 4;\n    + (Int) n { Int sides = 2; return sides + Shape.sides; }\n}\n" + MAIN),
    ("private and protected members used where they are visible",
     "class Shape {\n    private {\n        const Int SECRET = 7;\n        Int v = 1;\n    }\n"
     "    protected {\n        const Int INNER = 3;\n        Int w = 5;\n    }\n"
     "    - (Int) sum:(Shape)o { return Shape.SECRET + o.v + self.v; }\n}\n"
     "class Square : Shape {\n    - (Int) t { return Square.INNER + Shape.INNER + self.w; }\n}\n" + MAIN),
    ("a class-constant Array copied into a local and changed there",
     "class Shape {\n    const Array XS = @[1, 2];\n}\n"
     "class App {\n    + (void) main {\n        Array mine = Shape.XS;\n        [mine append:3];\n    }\n}\n"),
    ("a const of an immutable class, read through the class, self and an instance",
     _RGB + "class Palette {\n    const RGB RED = [RGB initWithR:255];\n"
     "    const RGB DARK = [RGB initWithR:(Palette.RED.r / 5)];\n"
     "    private {\n        const RGB HIDDEN = [RGB initWithR:9];\n    }\n"
     "    - (Int) a { return self.RED.r + Palette.HIDDEN.r; }\n"
     "    + (RGB) pick { return Palette.DARK; }\n}\n"
     "class App {\n    + (void) main {\n        const p = [Palette init];\n"
     "        RGB mine = Palette.RED;\n        Int i = mine.r + p.RED.r + [Palette pick].r;\n    }\n}\n"),
    ("an immutable class that holds another immutable class and a plain enum",
     _RGB + "enum Tone {\n    warm\n    cool\n}\n"
     "class Swatch {\n    readonly RGB c;\n    readonly Tone t;\n    readonly String name;\n"
     "    - initWith:(RGB)c { self.c = c; self.t = Tone.warm; self.name = \"x\"; }\n}\n"
     "class Palette {\n    const Swatch S = [Swatch initWith:[RGB initWithR:1]];\n}\n"
     "class App {\n    + (void) main {\n        Int i = Palette.S.c.r;\n    }\n}\n"),
    ("a const of a mutable class used as the per-instance property it is",
     "class Ink {\n    Int v = 3;\n}\nclass Palette {\n    const Ink accent = [Ink init];\n}\n"
     "class App {\n    + (void) main {\n        const p = [Palette init];\n        p.accent.v = 9;\n    }\n}\n"),
    ("untyped and typed Set class constants",
     'class Shape {\n    const Set S = [Set initWithArray:@["a", "b"]];\n'
     '    const Set#String T = [Set initWithArray:@["c"]];\n}\n' + MAIN),
    ("a class method may share a property's name (it lives on the metaclass)",
     "class Thing {\n    String mode;\n    + (String) mode { return \"m\"; }\n}\n" + MAIN),
    ("a computed property is a get_ method, not a clash",
     "class Thing {\n    computed Int size {\n        get { return 1; }\n    }\n"
     "    - (Int) other { return 2; }\n}\n" + MAIN),
    # S8 near-miss: reading the iterated Array through `self` (the const view) is fine;
    # only structural mutation / capturing the array itself is rejected.
    ("reading the iterated Array via self inside forEach:",
     "class App {\n    + (void) main {\n        Array#Int bob = [Array initWithType:Int];\n        [bob append:1];\n        Int total = 0;\n        [bob forEach:@(Int)x with:<total> do:{ total = total + [self count]; }];\n    }\n}\n"),
    ("a typed Array in a protocol method",
     "protocol P {\n    - (Int) send:(Array#Int)items\n}\n" + MAIN),
    ("selector keywords that are reserved words (2.4)",
     "class F {\n    - (Int) find:(String)n in:(String)s { return [s indexOf:n]; }\n}\n" + MAIN),
    ("locals named like C++ keywords (2.10)",
     "class App {\n    + (void) main {\n        const short = 1;\n        Int long = 2;\n    }\n}\n"),
    ('closure assigns a captured outer local',
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s with:<out> do:{ out = s; }];\n    }\n}\n'),
    ('closure declares its own locals (typed, const, and a fresh bare name)',
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s do:{ String t = s;\n            const u = t;\n            fresh = u; }];\n    }\n}\n'),
    # The outer captures only the genuinely-outer local `out`; the inner iterates the same
    # array via `self` (S8: the array being iterated is reached as `self`, never captured).
    ('nested closures that each capture what they use',
     'class App {\n    + (void) main {\n        Array#String xs = [Array initWithType:String];\n        String out = "none";\n        [xs forEach:@(String)s with:<out> do:{ [self forEach:@(String)u with:<out> do:{ out = u; }]; }];\n    }\n}\n'),
    # closures as objects: `self` in a closure is its OWNER; the enclosing object
    # is reached under a name (a bare `self` in a HOF body is now a Yeet error, not a leak)
    ('a closure reaches the enclosing object as `self as me` (no bare self)',
     'class App {\n    String last;\n    - (void) go {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s with:<self as me> do:{ me.last = s; }];\n    }\n    + (void) main { }\n}\n'),
    ("a nullable local (2.5)",
     "class App {\n    + (void) main {\n        Int? n = null;\n        App? a = null;\n    }\n}\n"),
    ('the enclosing object captured under a name, used by the body (`self as app`)',
     'class App {\n    Int n;\n    - (void) bump { self.n = self.n + 1; }\n    - (void) go {\n        Array#String xs = [Array initWithType:String];\n        [xs forEach:@(String)s with:<self as app> do:{ [app bump]; app.n = app.n + [s length]; }];\n    }\n    + (void) main { }\n}\n'),
    ('a local captured under a name (`limit as max`)',
     'class App {\n    + (void) main {\n        Array#Int xs = [Array initWithType:Int];\n        Int limit = 3;\n        [xs forEach:@(Int)x with:<limit as max> do:{ Int y = max + x; }];\n    }\n}\n'),
    # ── : the near-misses of the checks above ─────────────────────
    ("throwing an Exception, a subclass, a rethrown catch variable and a held Exception (P2-10)",
     "class MyErr : Exception { Int code; }\nclass App {\n    + (void) main {\n"
     '        try { throw [Exception initWithMessage:"a"]; } catch:(Exception)e { Bool caught = true; }\n'
     "        try { throw [MyErr init]; } catch:(MyErr)e { Bool caught = true; }\n"
     '        try { try { throw [Exception initWithMessage:"b"]; } catch:(Exception)e { throw e; } } catch:(Exception)e { Bool caught = true; }\n'
     '        Exception held = [Exception initWithMessage:"c"];\n        try { throw held; } catch:(Exception)e { Bool caught = true; }\n'
     "    }\n}\n"),
    ("every way a method declares a name: parameter, local, repeat index, catch binding, closure parameter and capture (P2-17)",
     "class App {\n    + (Int) f:(Int)p {\n        Int local = p;\n        const fixed = 2;\n"
     "        repeat 3 as i { local = local + i; }\n"
     "        try { local = local / fixed; } catch:(Exception)e { local = [e.message length]; }\n"
     "        Array#Int xs = @[1, 2];\n        Int sum = 0;\n"
     "        [xs forEach:@(Int)x with:<sum> do:{ sum = sum + x; }];\n"
     "        if (local > 0) { Int inner = 1; local = local + inner; }\n"
     "        return local + sum;\n    }\n    + (void) main { }\n}\n"),
    ("a match arm's binding is a declared name (P2-17)",
     "enum Shape {\n    circle: {\n        Int radius;\n    }\n    square: {\n        Int side;\n    }\n}\n"
     "class App {\n    + (Int) size:(Shape)s {\n"
     "        match s {\n            Shape.circle c : { return c.radius; }\n            Shape.square q : { return q.side; }\n        }\n"
     "        return 0;\n    }\n    + (void) main { }\n}\n"),
    ("an object read from a TYPED Array into a class-typed local",
     "class B { Int x; }\nclass App {\n    + (void) main {\n        Array#B a = @[];\n        [a append:[B init]];\n"
     "        B b = [a at:0];\n    }\n}\n"),
    ("an Int stored in an untyped Array, read back into an Int",
     "class App {\n    + (void) main {\n        Array a = @[];\n        [a append:5];\n        Int n = [a at:0];\n    }\n}\n"),
    ("throwing an object of a class that is not an Exception, caught by its own class (P2-10)",
     "class Plain { Int x; }\nclass App {\n    + (void) main {\n        try { throw [Plain init]; } catch:(Plain)e { Bool caught = true; }\n    }\n}\n"),
    ("reading a const Array, and mutating a non-const local of the same name in another method (P2-12)",
     "class Thing {\n    - (Int) f { const a = @[1, 2]; return [a at:0] + [a count]; }\n"
     "    - (void) g { Array#Int a = @[]; [a append:1]; }\n}\n" + MAIN),
    ("a parameter redeclared with its own type in a block is an assignment (P2-12)",
     "class App {\n    + (Int) ids:(Int)id flag:(Bool)t {\n        if (t) { Int id = 5; }\n        return id;\n    }\n    + (void) main { }\n}\n"),
    ("a property in the generated code's reserved namespace is renamed with its uses (P2-12)",
     "class W {\n    Int _yeet_line;\n    - (Int) get { self._yeet_line = 4; return self._yeet_line; }\n}\n" + MAIN),
]


def transpile(src):
    """None if the program transpiles, else (kind, message)."""
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser, ParseError
    from transpiler.codegen import CppCodeGen
    from transpiler.codegen_core import CodeGenError
    try:
        program = Parser(Lexer(src).tokenize()).parse()
        gen = CppCodeGen()
        gen.imported_modules = {imp.module for imp in program.imports}
        import contextlib, io
        with contextlib.redirect_stderr(io.StringIO()):
            gen.generate(program)
        return None
    except CodeGenError as e:
        return ("codegen", str(e))
    except ParseError as e:
        return ("parse", str(e))


R.section("rejected by the transpiler, with a Yeet error")
for name, src, words in REJECT:
    try:
        res = transpile(src)
    except Exception as e:                       # a crash is a finding too
        R.fail(name, f"transpiler crashed: {type(e).__name__}: {e}")
        continue
    if res is None:
        R.fail(name, "transpiled without an error — g++ would be the first to object")
        continue
    missing = [w for w in words if w not in res[1]]
    R.record(name, not missing, f"{res[0]} error lacks {missing}: {res[1][:300]}")

R.section("near misses that must still be accepted")
for name, src in ACCEPT:
    try:
        res = transpile(src)
    except Exception as e:
        R.fail(name, f"transpiler crashed: {type(e).__name__}: {e}")
        continue
    R.record(name, res is None, f"{res}")

sys.exit(R.finish())
