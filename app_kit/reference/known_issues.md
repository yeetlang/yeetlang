# Known issues & gotchas

Small behaviours that surprise people — all verified against the current platform.
These are stable contracts, not bugs. (Source: the platform's `docs/BEHAVIORAL_NOTES.md`
and the language/null-safety rules.)

## Strings are measured in bytes

`String.length` is the UTF-8 **byte** count, not the character count — a 4-byte emoji
counts as 4. The index methods (`charAt:`, `substring:length:`, `substringFrom:to:`,
`indexOf:`) all use byte offsets, so slicing inside a multi-byte character splits it.
There is no codepoint-count accessor. For ASCII this never matters; for emoji and
accented text, treat indices as byte positions.

## Out-of-bounds and empty access throw (and are catchable)

Index and empty-collection errors raise a catchable `Exception`, so `try/catch` works:

<!-- yeet-setup: ConsoleStream out = [Console stdout]; -->
```yeet
try {
    String c = ["abc" charAt:10];     // throws — index out of bounds
} catch:(Exception)e {
    [out writeLine:"caught it"];
}
```

This holds for `charAt:`, the `substring…` family, array `at:`, `first`, `last`,
`removeLast`, and `slice:length:` (which also throws if the length runs past the end —
it never returns elements that weren't there).

## Integer divide / mod by zero throws; float follows IEEE 754

Integer `/` or `mod:` by zero raises a catchable `Exception` ("Integer division by
zero" / "Integer mod by zero") rather than crashing. Floating-point division by zero
does **not** throw: `1.0 / 0.0` is infinity and `0.0 / 0.0` is NaN (which isn't equal
to itself). There are no `isInfinite` / `isNaN` helpers yet, so guard float divisors
explicitly when a NaN or infinity would be a problem.

## `mod:` is never negative for a positive divisor

`mod:` is Python-style — the result takes the sign of the divisor: `[(-7) mod:3]` is
`2`, not `-1`. If you come from C/C++/Java (where `%` can be negative), this differs.

## An Array captured by an *escaping* closure is a copy

A closure that runs later — a `subscribeAsync:` body, a widget `on<Event>:` handler, a
timer — captures each `with:<…>` name **by value**, taken when the closure is created.
For an `Array` (a value type) that means the closure gets its own copy: it never sees
later outer changes, and appends inside a `subscribeAsync:` body are invisible outside
(in a UI `on<Event>:` handler the copy is read-only, so mutating it is a compile error).
`MutableString` and objects are reference types, so their copies share one instance and
mutations are visible. When a deferred closure must collect values, give it a
`MutableString`, an object with an `Array` property, or a counter object.

```yeet
Array hits = [Array initWithType:String];
MutableString log = [MutableString init];
Subscription r = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<hits, log> do:{
    [hits append:msg.payload];     // appends to the closure's own copy — invisible outside
    [log append:msg.payload];      // shared — visible outside
}];
// after some publishes: [hits count] == 0, [log toString] holds every payload
```

A closure that runs *during* the call (`forEach:`, `map:`, `filter:`, …) captures by
reference instead, so there an `Array` capture does accumulate. An escaping closure may
not *reassign* a captured variable: that is a compile error, because the frame the
variable lived in is gone when the handler runs. Accumulate through a captured object
instead: set a field or call a method on it.

## Null safety: nil fails loudly; `.?` is dot-only; `?.` is retired

A plain send to a `null` receiver **stops the program** rather than silently returning
a zero value. `.?` and `??` are the opt-in null-safety:

- `.?member` short-circuits to `null` when the receiver is null, and reads only what
  dot access reads — a stored field, a computed property, or a **no-argument** method.
  There is no `.?` form for a send that takes arguments (no `obj.?at:`): bind the value
  and test it, or guard with `if (x != null) { … }`.
- `expr ?? default` yields `default` when `expr` is null.
- The old postfix `?.` operator has been **removed** — a stray `?.` is now a hard
  compile error. Write `.?`.

## One closure per message send

A send may contain at most one closure (`do:{ }`). When a subscriber must react to
several event kinds — success, error, completion, cancellation — define a handler class
that conforms to a protocol with one method per event (the `PacketHandler`,
`TimerHandler`, `WindowTimerHandler` protocols follow this shape).

## Keep a `Subscription` alive

`ControlBus` holds only a *weak* reference to a subscriber; the returned `Subscription`
owns the strong reference. If you drop it, the subscription is torn down and later
messages never arrive. Bind it to a variable that outlives the publishes.

## Mutating a value-type element of an array

`[arr get:i]` (and `[arr at:i]`) hands back a value element by **const** reference, so a
mutating send straight on it won't compile. Bind it to a local first and send to the local.
For a value type whose state is shared internally — a `Subscription`, a Broker cell — the copy
drives the same underlying state, so the mutation takes effect:

    Subscription s = [subs get:0];
    [s deactivate];                  // not  [[subs get:0] deactivate]

## Mutating a value-typed parameter

A value type (`Array`, `Map`, `Set`, …) passed as a parameter is a **read-only view** —
it arrives by const reference, so a mutating send to it is refused at compile time:

    + (void) bump:(Array#Int)xs {
        [xs append:9];               // ✖ 'append:' mutates a value-typed parameter
    }

Bind it to a local first — the copy is yours to change — or pass a class instance when the
caller must see the change:

    + (void) bump:(Array#Int)xs {
        Array#Int mine = xs;         // a copy
        [mine append:9];             // ok — local
    }

This applies uniformly to the whole mutator family (`append:`/`prepend:`/`insert:at:`/
`appendAll:`/`remove:`/`removeAt:`/`removeLast`/`removeAll` and `set:to:`/`set:at:` on an
Array, `set:to:`/`remove:`/`removeAll`/`merge:` on a Map, `add:`/`remove:`/`removeAll` on a
Set). Reads and queries (`at:`, `get:`, `count`, `contains:`, `containsKey:`, …) are fine.

## Smaller ones

- Array literals need the `@`: a bare `[ … ]` is a message send, so `@[]`, `@[x]` and
  `@[a, b]` are the only array-literal forms.
- Enum `match` is exhaustiveness-checked — cover every case or add a `_` wildcard arm.
- A `match` on anything that is not an enum (Int, String, …) must have a `_` arm; a
  `Bool` match naming both `true` and `false` is the one exception.
- Constructing an enum case with associated values is the brace literal
  `Shape { circle: { radius: 5.0 } }`; the message form `[Shape circle:5.0]` also builds
  and stores the same value.
- An unused import is a warning, and an error in a release build (`yeet release`).
- `Array<Int>`-style generic syntax does not exist; collections are typed at
  construction with `initWithType:`.
