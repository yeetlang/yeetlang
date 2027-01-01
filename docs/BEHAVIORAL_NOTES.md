# Yeet — Behavioral Notes & Gotchas

Small behaviors that surprise people, all verified against the current stdlib.
These are stable contracts you can rely on, not bugs.

## Strings are measured in bytes

`String.length` returns the UTF-8 **byte** count, not the number of characters:

```yeet
[" 🎉 " length]   // counts bytes — a 4-byte emoji counts as 4
```

Index-based methods (`charAt:`, `substring:length:`, `substringFrom:to:`,
`indexOf:`) all operate on byte offsets for consistency. There is currently no
codepoint-count accessor, so slicing in the middle of a multi-byte character
will split it. For ASCII text this never matters; for emoji and accented text,
treat indices as byte positions.

## `matches:` is linear-time, and refuses what would make it slow

`[String matches:]` runs on Yeet's own regex engine (a Pike VM — Thompson's
NFA simulation with capture registers). Every pattern on every input finishes in
at most pattern-size × input-size time: there is no backtracking, so there is
no "evil regex". `(a+)+b` against a run of a's, which took 14 seconds on 28
characters with the previous engine and doubled every two more, takes
microseconds; a megabyte of input is fine, and there is no input or pattern
size cap.

The trade: two constructs can't be done in linear time and are refused when the
pattern is compiled — before any input is read — with an exception that names
them and says what to do instead:

<!-- yeet-setup: String s = "aa"; ConsoleStream out = [Console stdout]; -->
```yeet
try { const r = [s matches:"/(a)\\1/"]; }       // backreference
catch:(Exception)e { [out writeLine:e.message]; }
// matches: backreferences (\1) are not supported: this engine guarantees linear time,
// and a backreference makes matching NP-hard. Match the group, then compare the captures in Yeet.
```

Lookahead and lookbehind (`(?=…)`, `(?!…)`, `(?<=…)`, `(?<!…)`) are refused the
same way: test the two conditions with two `matches:` calls. Three size limits
are refused with the size and the limit in the message — a program over 10 000
instructions after counted repetition is expanded (`(?:a{1000}){1000}`), a
repeat count over 1 000 (`a{1001}`), and more than 4 000 000 entries of thread
state (instructions × capture slots: about 800 capture groups) — the same kind
of bound RE2, Go and Rust put on a pattern, chosen over a work budget or a
timeout so a match's outcome never depends on the machine's load. Nothing is
silently ignored and nothing silently matches differently: a pattern the engine
will not take is an error with a hint.

Semantics are ECMAScript's (leftmost match, greedy-by-priority, the same group
numbering), over bytes like the rest of `String`.

## Out-of-bounds and empty access throw — and you can catch them

Index and empty-collection errors raise a catchable yeet `Exception`, so
`try/catch` works:

```yeet
ConsoleStream out = [Console stdout];
try {
    String c = ["abc" charAt:10];     // throws — index out of bounds
} catch:(Exception)e {
    [out writeLine:"caught it"];
}
```

This holds for `charAt:`, `substring:…`, array `at:`, `first`, `last`,
`removeLast`, and `slice:length:`. `slice:length:` also throws if the requested
length runs past the end of the array — it never returns elements that weren't
there.

## Integer divide / mod by zero throws (float doesn't)

Integer division and modulo by zero raise a catchable `Exception`
("Integer division by zero" / "Integer mod by zero") — not a crash:

```yeet
try {
    Int x = (10 / 0);   // throws — "Integer division by zero"
} catch:(Exception)e { ... }
```

Floating-point division by zero follows IEEE 754 instead: it does **not** throw.
`1.0 / 0.0` yields infinity, and `0.0 / 0.0` yields NaN (which is not equal to
itself). Note there are no `isInfinite` / `isNaN` helpers yet, so guard divisors
explicitly when you need to avoid producing infinity or NaN.

## `mod:` is always non-negative

`mod:` is the wrap-around primitive: the result is always in `0…|n|-1`, whatever the
signs of the operands (Euclidean modulo), so a negative counter or index wraps instead
of going negative:

```yeet
[(-7) mod:3]    // → 2, not -1
[7 mod:-3]      // → 1 (a negative divisor does not make the result negative)
-7 % 3          // → -1: `%` is the remainder of truncated division, the dividend's sign, pairing with `/`
```

If you're coming from C/C++/Java (where `%` can be negative), `mod:` is the one you want
for wrapping; `%` behaves as it does there. (In an earlier release a negative divisor gave a
negative result — matching none of this note, the spec, or the manifest.)

## String formatting uses interpolation

The older positional `String formatWith:` was removed: its `%` placeholders were
filled left-to-right with no mismatch checking — extra `%` stayed literal, extra
arguments were dropped, a `%` inside an argument value was consumed as the next
placeholder, and there was no `%%` escape — all silently. Use **string
interpolation**, which names each value inline, so there is no positional
`%`-to-argument counting to get wrong:

```yeet
Int got  = 3;
Int want = 5;
$"got {got}, want {want}"    // → "got 3, want 5"
```

A slot may hold any single expression, including one with a nested string
literal: `$"got {[list contains:"x"]}"`.

## An `Array` captured by an escaping closure is a copy

A closure that runs later — a `subscribeAsync:` body, a widget `on<Event>:` handler,
a timer — captures what it lists in `with:<...>` **by value**, so it survives the
frame that created it (a captured variable the body *reassigns* is the one
exception: it stays by reference).
For an `Array` (a value), by value means the closure gets its own copy, taken
when the closure is created: it never sees later changes to the outer Array,
and in a `subscribeAsync:` body appends to it are invisible outside (in a
widget `on<Event>:` handler the copy is read-only, so a mutating send on it is
a compile error instead). `MutableString` and objects are reference types, so
their copies share one thing and mutations are visible:

```yeet
Array hits = [Array initWithType:String];
MutableString log = [MutableString init];
Subscription r = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<hits, log> do:{
    [hits append:msg.payload];     // appends to the closure's own copy
    [log append:msg.payload];      // shared — visible outside
}];
// after some publishes: [hits count] == 0, [log toString] holds every payload
```

A closure that runs *during* the call (`forEach:`, `map:`, `filter:`, …) captures by
reference, so there an `Array` capture does accumulate. When a deferred closure
needs to collect values, give it a `MutableString`, an object with an `Array`
property, or a counter object — `ConcurrencyStressTests` counts this way.

> **Heads-up:** the
> by-reference rule for synchronous closures goes away — every capture becomes a
> copy, in every closure kind, and assigning to a captured value-type local inside a
> closure body becomes a compile error. Write such a loop as a `repeat` loop, or use a
> reference-type accumulator as above. Until then nothing changes. The enclosing object
> is captured under a name, `with:<self as app>`; a bare `with:<self>` is already a parse
> error.

---

## A build does not depend on where it is built

The same project produces **byte-identical generated C++ and byte-identical binaries** —
debug (debug info included) and release — wherever it is checked out, whichever directory
the build is started from, and wherever the toolchain is installed. Nothing a build emits
carries an absolute path of your machine:

| where | what it carries |
|---|---|
| generated C++ (`// yeetfile:` markers), crash frames, the crash panel | the path from the project root: `src/Worker.yeet` |
| a debug build's `#line` directives and debug info | `/yeet-project/src/Worker.yeet`; a platform file is `/yeet-platform/…`, the generated file `/yeet-build/…` |

`yeet debug` (and the DAP server) map those prefixes back to the project on the machine
they run on, so breakpoints, stepping and source listings work unchanged — including for a
binary built somewhere else. A native debugger needs to be told once:
`settings set target.source-map /yeet-project /path/to/project` (lldb) or
`set substitute-path /yeet-project /path/to/project` (gdb).

To choose the spelling yourself, `yeet build`, `yeet release` and `yeet emit` take
`--remap-path-prefix FROM=TO` (repeatable; the longest `FROM` wins): paths under directory
`FROM` are written as `TO/…`. An empty `TO` makes them relative to `FROM`. This is Rust's
`--remap-path-prefix` and Go's `-trimpath`. A file outside the project and the platform is
written by its name alone (it has no stable location to be relative to).

What is *not* covered: the toolchain itself must match (same platform version, same g++ and
system libraries) — a different compiler produces different code.
