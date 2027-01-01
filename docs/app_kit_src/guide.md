# Yeet language guide

Yeet is a compiled, object-oriented systems language with Objective-C–style
message-send syntax. It transpiles to C++17 and compiles with `g++` or `clang++`,
targeting Linux. This guide is the fast path to reading and writing Yeet; for the
exact grammar the compiler accepts see the platform's `docs/yeet_syntax_reference.md`,
for the standard library see `quickref.md` and `api/<Module>.md`, and for behaviours
that surprise people see `reference/known_issues.md`.

## A first program

A program is a class with a `+ (void) main` class method. `Console` gives you the
standard streams; `writeLine:` prints a line.

```yeet
class App {
    + (void) main {
        ConsoleStream out = [Console stdout];
        [out writeLine:"hello world"];
    }
}
```

Everything is a message send in square brackets: `[receiver selector:argument]`.
There are no free functions — all code lives in methods on classes (or enums).

## Values and variables

```yeet
String name = "Yeet";     // explicit type, mutable
Int count = 42;
Bool ready = true;
Float ratio = 0.5;
const tag = "fixed";      // immutable binding, type inferred
const Int max = 100;      // immutable, type explicit
Int n;                    // mutable, no initialiser
```

`const` makes a binding immutable; a leading type is optional when it can be
inferred. By convention type names are `TitleCase` and locals and properties
`camelCase`; the compiler does not depend on it (a name is a type or a value by
lookup, so `const WIDTH = 78;` and `Int ID = 7;` are ordinary locals).

**Nullability.** A class-typed local may hold `null` freely. A value-typed local
(`Int`, `Float`, `Bool`, `String`, an enum) may hold `null` only when its type is
written nullable, `Type?`:

<!-- yeet-setup: Map#String notes = [Map initWithKeys:String withValues:String]; -->
```yeet
Int? maybe = null;                    // ok — nullable
String? note = [notes get:"today"];   // a Map lookup may find nothing, so its result is nullable
```

## Message sends

```yeet
String upper = [name uppercased];              // no-argument send
Bool has = [name contains:"ee"];               // one keyword argument
Array part = [list slice:0 length:3];          // multiple keywords
String s = [[c value] toString];               // nesting: inner result is the next receiver
HTTPResponse r = [HTTP get:"https://example.com"];   // a class (static) send
```

Arguments are always passed by **keyword labels**, never positionally — a send
never contains commas. `[a b c]` is one send of selector `b` (not three things).
Commas appear only inside an array literal (below).

## Classes

```yeet
class Counter {
    Int _value;                       // a stored property

    - initWithValue:(Int)n {          // an initialiser (name starts with "init")
        self._value = n;
    }

    - (void) increment {              // an instance method
        self._value = self._value + 1;
    }

    - (Int) value {                   // return type always written, except on init
        return self._value;
    }

    + (Counter) zero {                // a class (static) method
        return [Counter initWithValue:0];
    }
}

Counter c = [Counter initWithValue:0];
[c increment];
Int v = [c value];
```

- `-` is an instance method, `+` a class method. The return type is in parentheses
  after the prefix and is **never omitted** — write `(void)` when nothing is
  returned. The one exception is an initialiser (a method whose name starts with
  `init`), which has no return type and is always an instance method.
- Properties are declared `Type name;` in the class body and accessed `self.name`
  inside methods, `obj.name` from outside. A **computed** property has `get`/`set`
  blocks; add `weak`/`strong` or `private`/`protected` where needed. Two immutable
  shapes: `const Type name = expr;` is bound at the declaration and never assigned;
  `readonly Type name;` is set exactly once, as `self.name = …`, in every
  initialiser of the class that declares it, and never again (not from a method,
  a subclass's init, a closure, or another reference) — the compiler checks all of
  that at build time.
- A `const` of a value type (`Int`, `Float`, `Bool`, `String`, `Array`, `Set`, `Map`)
  is a **class constant**: one shared value, not a field of each instance. Read it
  through the class — `Shape.SIDES` — from anywhere, including a subclass
  (`Square.SIDES`) and class methods; a bare `SIDES` is an error. Its type is always
  written (`const SIDES = 4;` is an error), a collection constant cannot be mutated,
  and one declared in a `private { }` / `protected { }` block is visible only where
  that block allows. A `const` of a class is a class constant too — one shared object,
  `const RGB RED = [RGB initWithR:255 g:0 b:0];` read as `Palette.RED` — when that class
  is **immutable**: every property (its own, inherited, and its subclasses') is
  `readonly` or `const`, and is an `Int`, `Float`, `Bool`, `String`, a plain enum or
  another immutable class. The object is built the first time it is read. A `const` of
  any other class — one with an ordinary property, or a collection property (whose
  elements can change even when it is `readonly`) — or one whose value uses `self`, is
  still a property of each instance; reading it as `Palette.NAME` is an error that names
  what stops it. An immutable class with stored state has no home lane (see
  *Objects stay where they were made*, below), so a shared constant object is read and
  called from any lane directly, with no cross-lane call.
- Superclass with `:`, protocols with `<…>`: `class Button : UIControl <UIClickable>`.
  `[super method]` dispatches statically to the parent; `[self method]` dispatches
  polymorphically. A class with no explicit `- init` gets an auto-generated no-arg
  constructor — unless it (or an ancestor) has readonly properties that only an
  explicit initialiser sets, in which case `[X init]` is an error.

## Protocols and extensions

A `protocol` is a bodyless list of instance-method signatures; a class lists the
protocols it conforms to in angle brackets and must implement them.

```yeet
protocol Printable {
    - (String) prettyPrint
}

class Point <Printable> {
    Int x;
    Int y;
    - (String) prettyPrint { return $"({self.x}, {self.y})"; }
}
```

An `extend` block adds instance methods to an existing type — a native type or a
class — without subclassing. Every block names a **category** after the type, and
methods only (no properties, no `+` methods, no `init`):

```yeet
extend String+Checks {
    - (Bool) isLong { return [self length] > 3; }
}
```

An extension method is sent like any other method: `[s isLong]`. Another file's extensions need the category in an import
(`import Alice.Strings: String+Checks;`). The standard library declares no extensions.

## Collections and literals

Array literals use a leading `@`; a bare `[ … ]` is always a message send.

```yeet
Array nums = @[1, 2, 3];                 // array literal
Array empty = [Array initWithType:Int];  // typed, empty
[nums append:4];
Int first = [nums at:0];
Int n = [nums count];                    // a method, so it is sent

Set seen = [Set initWithType:String];                         // typed, empty
Map#Int scores = [Map initWithKeys:String withValues:Int];    // typed, empty: String keys, Int values
[scores set:"a" to:1];
Int a = [scores get:"a"] ?? 0;                                // a lookup may find nothing
```

Collections are typed at construction with `initWithType:` (`Set` also has
`initWithArray:`; a `Map` is keyed by String and names its value type, `[Map initWithKeys:String withValues:Int]`, and
is filled with `set:to:`, read with `get:` — whose result is optional — and reports
`count`, `keys`, `values` and `entries`; see `api/Yeet.Core.md`).
Elements inside `@[ … ]` are comma-separated — the only place commas appear in an
expression. A dot reads a property — a stored field or a `computed` one — and nothing
else: a method, even one that takes no argument, is sent (`[nums count]`, `[p area]`).
`nums.count` is a compile error whose hint is the send, and `yeet migrate` rewrites old code.

## Strings

Prefer **string interpolation** — `$"…{expr}…"` — which stringifies each embedded
expression at its static type:

```yeet
Int got = 3;
Int want = 5;
String msg = $"got {got}, want {want}";     // "got 3, want 5"
String pos = $"({p.x}, {p.y})";
```

`++` concatenates strings: `const line = ("Hello" ++ ", " ++ name);` — and only `++`:
`+` is arithmetic, and `"a" + "b"` is a compile error (so nobody concludes that objects
can be added). Note that
`String.length` counts UTF-8 **bytes**, and index methods work on byte offsets — see
`reference/known_issues.md`.

## Control flow

```yeet
if (x > 0) { … } else if (x < 0) { … } else { … }

repeat 3 { … }                 // run the body 3 times
repeat count as i { … }        // with a zero-based index i

until (done) { … }             // run until the condition is true

match shape {
    Shape.circle binding : { Float r = binding.radius; },
    .rectangle           : { … },          // dot-shorthand when the type is known
    _                    : { … }           // wildcard / default
}

try {
    String c = ["abc" charAt:10];          // throws — out of bounds
} catch:(Exception)e {
    [out writeLine:"caught"];
}
```

Conditions are parenthesised and bodies are braced. `guard (expr) else { … }` runs
its else-body when the condition is false. `throw expr;` raises; there is no
`finally`. A `catch` must do something: an empty catch body is a compile error (any
statement counts — it need not use the error; `YEET_STRICT_CATCH=0` opts a build out). Enum `match` is exhaustiveness-checked; a `match` on anything else
(Int, String, …) must end in a wildcard `_` arm, or it is a compile error.

## Closures (`do:` blocks)

A closure is typed `Do` (no argument) or `Int Do`, `String Do`, … (one argument of
that type). At the call site it is written as a `do:{ }` block. It sees only its
parameters, the locals it declares, `self`, and whatever it lists in `with:<…>`
(the explicit capture list); using an uncaptured enclosing local is a compile error.

```yeet
class Repeater {
    - (void) each:(Int)count action:(Int Do)handler {
        repeat count as i { [handler invoke:i]; }
    }
}

Int total = 0;
[r each:5 action:@(Int)i with:<total> do:{     // @(Int)i binds the argument
    total = total + i;                         // total is captured, so assignable
}];
// total == 10

[nums forEach:@(Int)n do:{ [out writeLine:[n toString]]; }];   // captureless arg
[t tick:@with:<total> do:{ total = total + 1; }];              // captureless, captures total
```

A captured value type (like `Array`) is copied **when the closure is created** if the
closure escapes (a `subscribeAsync:` body, a UI handler, a timer) — see
`reference/known_issues.md`. **A send may contain at most one closure**; when you
need to handle several events (success / error / completion), define a handler class
that conforms to a protocol with one method per event.

**`self` inside a closure is the closure's owner, never the enclosing object.** Every
closure body belongs to an object: a `subscribe:` body belongs to its `Subscription`
(`[self deactivate]` ends it from inside); a bare `Do` block, `[OS after:do:]`,
a Coordinator unit and a Broker's fault handler belong to an **`Invocation`**
(`self.label`, `[self setLabel:]`, `[self isCancelled]`). To reach the object whose
method you are writing, capture it under a name:

```yeet
[nums forEach:@(Int)n with:<self as me> do:{ me.total = me.total + n; }];
```

Inside the Array higher-order functions (`forEach:`, `map:`, `filter:`, `find:`, `any:`,
`all:`, `sortedBy:`), a Broker cell's `update:do:` and `DataTree traverse:`, `self` is the
**receiver** of the send — the array, the cell, the tree — as a read-only view for the
duration of the call (`[self count]`, `[self at:i]`); the receiver is evaluated once per send.
Inside a handler the receiver *stores* — a widget's `onClick:`/`onChange:`/…, a Window's
`onKey:` or dialog completion, a Socket's `onReadable:` — `self` is that widget, window or
socket (`[self setActive:true]` in `onClick:`, `[self unwatch]` in `onReadable:`), held by a
weak back-reference so the handler never keeps its owner alive; inside a Broker's
`onError:handler:` it is the subscription being overridden (`[self deactivate]`). Every closure
slot on the platform has its owner; each selector's documentation in `api/<Module>.md` says
who `self` is in its closure.

## Null safety

```yeet
String n = obj.?name ?? "default";   // .? short-circuits to null; ?? supplies a fallback
```

- `.?` reads what dot access reads — a stored field, a computed property, or a
  no-argument method — and short-circuits to `null` if the receiver is null. It has
  **no form for a send that takes arguments** (no `obj.?at:`).
- `??` returns its right side when the left is null.
- A plain send to a `null` receiver **fails loudly** (the program stops) rather than
  silently returning a zero value — `.?` and `??` are the opt-in way to tolerate null.
  The old postfix `?.` has been retired: a stray `?.` is now a hard error, write `.?`.
- A null check **narrows**. Inside `if (x != null) { … }`, `x` is non-null. After an
  `if (x == null) { … }` whose body always leaves — `return`, `throw`, or, in a loop,
  `continue` or `break` — `x` is non-null for the rest of the block, as it is after
  `guard (x != null) else { … }`. Narrowing follows the variable that was tested: a
  check on another variable does not narrow `x`, even where it implies it.
- A ternary with a `null` arm is an optional value: `String? s = ok ? name : null;`.

## Enums

Cases are newline-separated (no commas) and may carry associated values and methods:

```yeet
enum Shape {
    circle: { Float radius; }
    rectangle: { Float width; Float height; }
    point

    - (Float) area { … }
}

const c = Shape { circle: { radius: 5.0 } };   // construct with named fields
const p = Shape { point };                      // simple case
```

A simple case is read as `Shape.point`. Associated values are reached only by
destructuring in a `match` arm (`… binding : { binding.radius }`).

## Imports

```yeet
import Yeet.Graphics.UI: Window, Button, Label;        // module path: the names used
import Yeet.Foundation: File, Date;                    // package path: each name from its module
import Yeet.Graphics.Theme: ThemeRegistry as Themes;   // alias, applies to the whole file
```

A file must import, by name, every non-prelude type it uses; a missing import is a
compile error that prints the exact line to add. Imports are per file and never
transitive. `Yeet.Core`'s names are the **prelude** — available with no import
(String, Int, Float, Bool, Array, Map, Set, Bytes, Math, Console, Stream, the
Exception types, and more). Every other type is imported from the namespace that
declares it — a sibling file in the same folder included: the file is the unit of
visibility, the folder the unit of namespace (`src/Backend/Primary/Client.yeet` in root
`Shop` is `import Shop.Backend.Primary: Client;`). There is no `include`; a multi-file
program is a project. An unused import is a warning (an error in a release build).

## Concurrency and I/O

Yeet's concurrency primitive is **ControlBus**, not raw threads: publishers and
subscribers exchange string payloads over named topics.

```yeet
import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;

Subscription sub = [ControlBus subscribe:"greet" closureHandler:@(ControlBusPacket)m do:{
    [out writeLine:("got: " ++ m.payload)];
}];
[ControlBus publish:"greet" payload:"hello"];   // delivered synchronously, on this thread
```

`subscribe:` / `publish:` deliver synchronously on the current thread;
`subscribeAsync:` gives a subscriber its own background thread, with the payload
crossing the boundary as a string. Keep the returned `Subscription` alive for as long
as you want to receive messages — the bus holds only a weak reference (the compiler
warns when a handle never leaves the method that made it).

**Objects stay where they were made; calls go to them.** Every object lives on the
thread ("lane") that created it and runs only there — every object of every class you
write, with no keyword to ask for it (a class that extends a platform type such as
`TimerHandler` or `Overlay` follows that type's own thread rules instead; and an
**immutable** class — every property `readonly` or `const`, of immutable types, and at
least one of them stored — has nothing a lane needs to guard, so its objects are used
directly from any lane, like values). A program
that has no bus and no event loop has one thread, and pays nothing for any of this. Inside a `subscribe:…async:` body
you call objects from elsewhere exactly as you would anywhere —
`[stats bump]`, `Int n = [stats total]`, `stats.count` — and each call is carried to
the object's lane and **waited for**: the value or the exception comes back to you,
in order, as if it were local. Nothing in your source names a thread. Two things
follow. A cross-lane call is a round trip (tens of microseconds), so a loop of ten
thousand reads of another lane's object is slow and looks fast — `yeet check
--explain-lanes` lists the sites and `YEET_LANE_STATS=1` counts them; move the work
to where the objects are (a Coordinator unit, or a `subscribe:…async:` body, working its own objects) when it matters, or
put state that many threads *read* in a **Store** (`import Yeet.Foundation.Store:
Store;`): typed values under string keys — `[town setString:"snapshot" to:s]` on one
thread, `[town string:"snapshot" or:""]` on any other, no hop. `[Store named:"town"]`
gives every thread the same store by name. A read and then a write is two steps that
another thread can get between; the Store's atomic members do both under one lock:
`[s add:"hits" by:1]`, `[s tryTake:"slots" by:1]`, `[s compareAndSet:"phase" from:1
to:2]`, `[s setIfAbsent:"leader" to:"me"]`.
For numbers every thread bumps on every request — requests served, time taken — use a
**Meter** (`import Yeet.Foundation.Observe: Meter, MetricCounter, MetricGauge,
MetricHistogram, LogEvent;`), not a Store: `[[Meter shared] counter:"requests_total"]`
gives a counter whose `inc` is one atomic add, from any thread, with no lock and no
hop; `[m gauge:name]` and `[m histogram:name]` are its siblings, `labels:` / `at:` split
one instrument into series, and `[m prometheusText]` / `[m otlpJSON]` read everything
out. The same module's `LogEvent` is a log line as data: `[ev str:"user" is:id]`, then
`[log emit:ev level:LogLevel.Warn]` writes one JSON object per line through an ordinary
`Logger`. None of it raises — a bad recording is dropped and counted (`[m dropped]`).
`Yeet.Net.OTLP`'s `OTLPExporter` pushes a meter to an OpenTelemetry collector on a
timer, from a thread of its own. For traces, `[[Tracer shared] start:"name"]` gives a
`TraceSpan`; one started while another is open on the same lane is its child, and
`[span end]` finishes it. That is right inside one uninterrupted piece of work; a
handler on a lane that serves several at once (a request handler, a timer callback, a
subscriber) begins its own with `[tracer startRoot:"name"]`, so it is not filed under
whichever span that lane opened last. A lane does not know another lane's open span: pass
`[span traceparent]` (a String) into the unit or body and start the child there with
`[tracer start:"name" from:ctx]`.
And while one of your methods waits on such a call, its lane keeps serving calls
that arrive from other lanes — so another caller may run a method on **the same
object before yours resumes**. The rule: **finish an update before a call that may
cross a lane** — do not leave a field half-written across `[other doThing]` when
`other` may live elsewhere. A **debug build** (`yeet build`, the default) prints each
such (parked method, served call) pair once as it happens — a `note: HOMELANE
re-entry — …` line on stderr — so you can see where it happens in your program; a
release build is silent. `YEET_LANE_REENTRY=1` turns the report on in any build,
`YEET_LANE_REENTRY=0` turns it off.

A lane that is asleep or waiting still answers: `[OS sleepMs:]`, `[[Console stdin]
readLine]`, `prompt:` and `readKey` wait on the lane's mailbox as well as their own
thing, so a call from another thread is served at once and the sleep or read then
carries on. A primitive that cannot do that (a blocking HTTP request, waiting on a
process) is listed by `yeet check --explain-lanes` under H6; a caller stuck behind one
for five seconds prints a note saying which lane has stopped pumping, so a hang is
never silent. For non-blocking network I/O, the complementary primitive is the
**EventLoop**: sockets register readiness handlers (`onReadable:` etc.) and timers
ride the same loop, so many connections multiplex on one thread. The generated
`main` drains the loop after your `main` returns, so a server keeps running with no
boilerplate.

### Driving the event loop from your own input loop

A terminal app often owns its loop — a tick around
`[stdin readByteTimeout:ms]` that polls keys, redraws, and goes round again. The
readiness handlers still work there: nothing requires `[loop run]` or
`runUntilEmpty`. **Pump the loop once per tick with `[loop runOnce:0]`** — it
dispatches every handler whose fd is ready and returns immediately when none is,
so a quiet tick costs one poll and the input loop's cadence (and its Esc key)
stays intact. A peer served through `onConnection:`/`onReadable:` is then read
chunk by chunk across ticks instead of blocking one tick to completion:

```yeet
EventLoop loop = [EventLoop shared];
Socket share = [Socket listenOnHost:"0.0.0.0" port:0];   // port 0: the OS picks; [share localPort] says which
[share onConnection:@(Socket)peer do:{
    [peer onReadable:@(Bytes)req do:{ /* parse; [self writeString:…] replies */ }];
}];

until (done) {
    Int key = [stdin readByteTimeout:16];    // -1 when nothing arrived in time
    // … handle the key, redraw …
    [loop runOnce:0];                        // pump what's ready; returns at once when idle
}
```

Two things to know. Stored handlers capture **by value** (they outlive the frame
that registered them), so accumulate progress through a captured reference
object — a `MutableString`, or a small state class of your own — and inside a
handler `self` is the socket it is registered on. And a write to a watched
socket never blocks the tick: what the kernel won't take at once is queued and
flushed by the loop as the peer drains it (bound it with
`setOutboundLimit:policy:` if a slow peer must not buffer without limit).
`ManualLoopPumpTests` in the Sockets module is this pattern as a runnable test.

## Where to look next

- `quickref.md` — every type and selector signature, one file to grep.
- `api/<Module>.md` — the full typed surface of a module, with a description of every
  selector and property.
- `examples/` — short, runnable programs drawn from the platform's own demos.
- `reference/known_issues.md` — behaviours that surprise people (all verified).
- `reference/toolchain.md` — build modes, the `yeet` CLI, and how this kit is produced.
