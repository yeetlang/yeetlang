# Part 15 — Standard Library

## 15.1 Philosophy

The standard library provides the types and operations needed to write real programs. Every standard library type is a class — there are no primitives, no special-cased compiler builtins that violate the object model.

The library is organized into tiers:

- **Core types** — YTObject, Exception, String, Array, Map, Set, Math, Console, … (the prelude: §15.31 lists its 33 names). These are always available. No import required.
- **I/O types** — File, OS, Environment. System interaction.
- **Data types** — DataTree, JSON, XML. Structured data navigation and parsing.
- **Time types** — Date, Duration. Temporal operations.

Core types are implicitly available in every Yeet program. All other types require an `import` statement.

### Deliberate Omissions

The following features do not exist in Yeet. They are listed here explicitly because they are common in other languages and their absence is intentional.

**Subscript access syntax** — `array[0]` and `dict["key"]` are not part of the language. Square brackets are reserved for message sends and array literals (see §1.4 Delimiter Model). Collection access uses standard message sends: `[array get:0]`, `[map get:"key"]`, `[map set:"key" to:val]`. This preserves the rule that each delimiter pair has a single semantic role.

**`finally` blocks** — Yeet's `try`/`catch` does not include a `finally` clause. Resource cleanup is handled by ARC — when an object goes out of scope, its resources are released. Explicit cleanup that must run regardless of exceptions should be placed after the `try`/`catch` block.

**Structs as value types** — There are no value types at the language level (see §2.3). All classes are reference types, allocated on the heap, passed by reference, managed by ARC. The compiler may optimize data-only classes into stack-allocated values as an implementation detail, but this is invisible to the programmer and never affects semantics.

**Nil coalescing as a separate feature** — The `??` operator provides nil coalescing for nullable types. This is part of the existing type system and control flow, not a separate feature. `[map get:"key"] ?? 0` returns the value if present, or the default if null.

### Conventions in this document

Examples that write to or read from the console use the handle names `out`, `err`, and `input` for the three standard streams — that is, `ConsoleStream out = [Console stdout];`, `ConsoleStream err = [Console stderr];`, and `ConsoleInputStream input = [Console stdin];` (see §15.13). These declarations are elided in short examples.

This document does not list method signatures. The authoritative signature surface for every type is the module's generated interface file (`Yeet.<Module>.yeeti`), produced by `yeet wad interface` from the manifests — the source of truth — and kept honest by `yeet wad check`. Duplicating those signatures here would only let the two drift. This spec covers what the generated interface does not: semantics, behaviour, rationale, and the platform-side concerns behind the surface. Usage examples remain, since they teach patterns the signature list cannot.

## 15.2 YTObject

YTObject is the standard base class for Yeet programs. It is not implicit — classes must explicitly subclass YTObject to receive its functionality. Classes that do not subclass YTObject remain lean and carry no vtable overhead, preserving the compiler's ability to optimize pure data classes to structs in the future.

YTObject provides a default `describe` method that returns a human-readable representation of the object. The default implementation reflects the class name and all non-private properties.

### Subclassing

```
class Animal : YTObject {
    String name;
    Int age;

    - initWithName:(String)name age:(Int)age {
        self.name = name;
        self.age = age;
    }
}

const dog = [Animal initWithName:"Rex" age:3];
[out writeText:[dog describe]];
// "Animal(name: Rex, age: 3)"
```

### Default describe Behavior

The default `describe` method returns a string in the format `ClassName(prop1: value1, prop2: value2)`. Only non-private properties are included. Properties appear in declaration order.

If a property's value is itself a YTObject subclass, its `describe` method is called recursively. If a property's value is null, it appears as `null`.

```
class Owner : YTObject {
    String name;

    - initWithName:(String)name {
        self.name = name;
    }

    private {
        String secret;
    }
}

const owner = [Owner initWithName:"Alice"];
[out writeText:[owner describe]];
// "Owner(name: Alice)"
// Note: 'secret' is private — not included in default output
```

### Overriding describe

Subclasses can override `describe` to provide a custom representation.

```
class Animal : YTObject {
    String name;
    String species;
    Int age;

    - initWithName:(String)name species:(String)species age:(Int)age {
        self.name = name;
        self.species = species;
        self.age = age;
    }

    - (String) describe {
        return $"{self.name} the {self.species} (age {self.age})";
    }
}

const dog = [Animal initWithName:"Rex" species:"Dog" age:3];
[out writeText:[dog describe]];
// "Rex the Dog (age 3)"
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

The default `equals:` method compares by reference — two variables are equal only if they point to the same object. Subclasses can override `equals:` to provide value-based equality when it makes sense.

---

## 15.3 Comparable

Comparable is a protocol for types that have a natural ordering. Conforming types must implement the `compareTo:` method. The standard comparison operators (`<`, `>`, `<=`, `>=`) are derived automatically from `compareTo:`.

The built-in types Int, Float, and String conform to Comparable implicitly. User-defined classes conform explicitly.

### Protocol Definition

```
protocol Comparable {
    - (Int) compareTo:(Comparable)other
}
```

The `compareTo:` method returns:
- A negative Int if self is less than other
- Zero if self is equal to other
- A positive Int if self is greater than other

### Conforming to Comparable

```
class Score <Comparable> {
    String name;
    Int value;

    - initWithName:(String)name value:(Int)value {
        self.name = name;
        self.value = value;
    }

    - (Int) compareTo:(Comparable)other {
        return self.value - other.value;
    }
}

const a = [Score initWithName:"Alice" value:95];
const b = [Score initWithName:"Bob" value:87];

if (a > b) {
    [out writeText:"Alice wins\n"];
}
```

### Interaction with Collections

Array's `sorted` method requires that the element type conforms to Comparable. Calling `sorted` on an Array whose element type does not conform to Comparable is a compile-time error.

```
const scores = @[
    [Score initWithName:"Alice" value:95],
    [Score initWithName:"Bob" value:87],
    [Score initWithName:"Carol" value:91]
];

const ranked = [scores sorted];
// Bob (87), Carol (91), Alice (95)
```

### Derived Operators

Any type conforming to Comparable receives the following operators automatically, derived from `compareTo:`:

```
a < b        // [a compareTo:b] < 0
a > b        // [a compareTo:b] > 0
a <= b       // [a compareTo:b] <= 0
a >= b       // [a compareTo:b] >= 0
```

These are not overridable separately. They always follow from `compareTo:`.

---

## 15.4 Exception

Exception is the base class for all exceptions in Yeet. It guarantees a `message` property containing a human-readable description of the error. All exceptions — standard library, runtime, and user-defined — must subclass Exception.

### Base Class

```
class Exception {
    String message;   // a plain property of the native base: a subclass's init may set it

    - initWithMessage:(String)message {
        self.message = message;
    }
}
```

### User-Defined Exceptions

User exceptions subclass Exception and can add additional properties.

```
class FileNotFoundException : Exception {
    readonly String path;

    - initWithPath:(String)path {
        self.path = path;
        self.message = $"File not found: {path}";
    }
}

class ValidationException : Exception {
    readonly String field;

    - initWithField:(String)field message:(String)message {
        self.field = field;
        self.message = message;
    }
}
```

### Catching Exceptions

Catch clauses match by type. A catch clause for Exception catches any exception. More specific catch clauses should appear first.

```
try {
    const data = [reader read:"/missing"];
} catch:(FileNotFoundException)e {
    [out writeText:e.path];
} catch:(Exception)e {
    // catches anything else
    [out writeText:e.message];
}
```

### Standard Exceptions

The standard library and runtime throw the following exceptions. All are subclasses of Exception.

```
// Runtime exceptions
GuardException              // thrown by guard when no custom exception is specified
    const String message    // "Guard condition failed"

IndexOutOfBoundsException   // thrown by Array and String get: access
    const Int index         // the index that was out of bounds
    const Int count         // the size of the collection
    const String message    // "Index N out of bounds for size M"

NullReferenceException      // thrown when a message is sent to null
    const String message    // "Message sent to null"

HandleClosedException       // thrown when a native handle (a port, a connection) is used
    const String type       //   after close, or after an open that failed; the handle's type
    const String message    // "<Type>: the handle is closed"

// I/O exceptions (thrown by File / OS operations; the exception types are prelude)
FileNotFoundException       // thrown by File operations
    const String path       // the path that was not found
    const String message    // "File not found: /path"

FilesystemException         // thrown by filesystem operations that fail (rename, delete, mkdir, …)
    const String path       // the path the operation failed on
    const String message    // "<description>: /path"

// Data exceptions (thrown by JSON / XML parsing; the exception types are prelude)
ParseException              // thrown by JSON.parse, XML.parse
    const String source     // "JSON" or "XML"
    const Int line          // line number where the error occurred, 0 if unknown
    const String message    // description of the parse error
```

### Design Note

Exception does not carry a stack trace. Stack traces are a debugging tool tied to the runtime implementation. If a future version of Yeet adds stack trace support, it will be a property on Exception that the runtime populates — user code will not need to change.

---

## 15.5 Int

Int represents a 64-bit signed integer. Literal shorthand: `42` is equivalent to `[Int: 42]`.

### Queries

```
const x = 42;
[x isZero]        // Bool — true if value is 0
[x isPositive]    // Bool — true if value > 0
[x isNegative]    // Bool — true if value < 0
[x abs]           // Int — absolute value
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

### Arithmetic and Comparison

Standard operators are available as shorthand: `+ - * / == != > < >= <=`. Integer division truncates toward zero.

---

## 15.6 Float

Float represents a 64-bit floating point number. Literal shorthand: `3.14` is equivalent to `[Float: 3.14]`.

### Queries

```
const f = 3.14;
[f isZero]        // Bool
[f isPositive]    // Bool
[f isNegative]    // Bool
[f isNaN]         // Bool — true if not a number
[f isInfinite]    // Bool — true if positive or negative infinity
[f abs]           // Float — absolute value
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.7 Bool

Bool represents a truth value. Literal shorthand: `true` and `false`.

### Queries

```
const flag = true;
[flag toggled]     // Bool — the opposite value
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.8 String

String represents a UTF-8 encoded text value. Literal shorthand: `"hello"` is equivalent to `[String: "hello"]`.

### Queries

```
const s = "hello world";
[s length]         // Int — number of characters
[s isEmpty]        // Bool — true if length is 0
[s first]          // String? — first character, or null
[s last]           // String? — last character, or null
[s uppercased]     // String — "HELLO WORLD"
[s lowercased]     // String — "hello world"
[s trimmed]        // String — whitespace removed from both ends
[s reversed]       // String — "dlrow olleh"
[s lines]          // Array of String — split on newlines
[s words]          // Array of String — split on whitespace
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

> **`toInt` / `toFloat` failure behaviour** — Every String parse is a `T?`, like `toIntWithRadix:`, `hexValue`, `Map get:` and `Array find:`: a string that is not a number is *absence*, not zero. `[s toInt] ?? 0` is the one-token default; `Int n = [s toInt];` is a compile error that says why; `const n = [s toInt]; guard (n != null) else { … }` is the validating form. A parsed `"0"` is `0`, a miss is `null`, and the two are no longer the same value. (In earlier releases these returned a silent `0` / `0.0`; the audit found `?? 0` at call sites that was the identity and misses indistinguishable from zeros.) Whitespace is not trimmed — parse `[s trimmed]`. For a command-line option, `[args intOption:"--jobs" or:4]` does the parse and reports a non-number as an error naming the flag.

### String Formatting

Formatted strings are produced with **string interpolation** — a string literal prefixed with `$`, with `{ expr }` slots that are stringified inline:

```
const msg      = $"{name} is {age} years old";
const greeting = $"Hello, {name}!";
const report   = $"{items} items, {errors} errors, {warnings} warnings";
```

A slot holds any single expression, including a message send and one containing a nested string literal (`$"got {[list contains:"x"]}"`); `{{` and `}}` produce literal braces. See `docs/yeet_syntax_reference.md` for the full rules.

> The older positional `String formatWith:(Array)` was removed: `%` placeholders were filled left-to-right with no mismatch checking (extra `%` stayed literal, extra arguments were dropped, and a `%` inside an argument value was consumed as the next placeholder), all silently. Interpolation names each value at its position, so there is nothing to miscount. Replace `["% is %" formatWith:@[a, b]]` with `$"{a} is {b}"`.

---

## 15.9 Array

Array is an ordered, typed collection. Literal shorthand: `@[1, 2, 3]` creates an Array of Int. The compiler infers the element type from the literal. Empty arrays require explicit construction.

### Construction

```
const numbers = @[1, 2, 3];                            // Array of Int (inferred)
const names = @["Rex", "Buddy"];                        // Array of String (inferred)
const empty = [Array initWithType:Animal];             // empty, explicit type
const filled = [Array initWithType:Int count:5 value:0]; // @[0, 0, 0, 0, 0]
```

### Queries

```
const a = @[1, 2, 3];
[a count]          // Int — number of elements: 3
[a isEmpty]        // Bool — false
```

A query is a method that takes no argument, so it is sent (`[a count]`); `a.count` is a compile
error. Index explicitly — `[a at:0]`, `[a at:[a count] - 1]` — which throws
`IndexOutOfBoundsException` on an empty array, and guard with `[a isEmpty]` where empty is expected.

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.10 Map

Map is a flat key-value collection. **Keys are Strings — always.** The value type is the one a Map names (`Map#Int`). A number or any other value used as a key is converted where it is used, explicitly (`[ages set:[id toString] to:3]`); nothing converts it for you. `[Map initWithKeys:String withValues:V]` is the constructor, and `String` is the only key type it accepts. In the signatures below, `K` is String.

### Construction

```
const ages = [Map initWithKeys:String withValues:Int];
const scores = [Map initWithKeys:String withValues:Float];
```

### Queries

```
[ages count]       // Int — number of key-value pairs
[ages isEmpty]     // Bool
[ages keys]        // Array of K — all keys
[ages values]      // Array of V — all values
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

### Usage

```
const ages = [Map initWithKeys:String withValues:Int];
[ages set:"Rex" to:3];
[ages set:"Buddy" to:5];

const age = [ages get:"Rex"];        // Int? — 3
const missing = [ages get:"Ghost"];  // Int? — null
const safe = [ages get:"Ghost"] ?? 0; // Int — 0
```

### Map Traversal — Entry

Map has an `entries` query that returns an Array of Entry objects (`[ages entries]`). Each Entry has a `.key` property and a `.value` property. Traversal uses the standard forEach closure syntax with no special binding extensions.

```
[[ages entries] forEach:@(Entry)entry do:{
    [out writeText:$"{entry.key} is {entry.value} years old\n"];
}];
```

Entry is a simple built-in type with two read-only properties:

```
// Provided by the language — not user-defined
class Entry {
    const key;       // the map key
    const value;     // the map value
}
```

This pattern requires no parser changes, follows existing closure syntax, and uses dot access for data — consistent with the rest of the language.

An Entry can also be passed to a method (or an init or an extension method, but not a protocol's method), which then takes the entries of any map (imports step 3-8b):

```
- (String) line:(Entry)entry {
    return $"{entry.key} is {entry.value} years old";
}

[[ages entries] forEach:@(Entry)entry with:<out> do:{
    [out writeLine:[self line:entry]];
}];
```

---

## 15.11 Set

Set is an unordered collection of unique values. Elements must support equality comparison.

### Construction

```
const tags = [Set initWithType:String];
const ids = [Set initWithType:Int];
const fromArray = [Set initWithArray:@["a", "b", "c"]];
```

### Queries

```
[tags count]       // Int
[tags isEmpty]     // Bool
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.12 Math

Math is a utility class with class methods only. It cannot be instantiated.

```
// Basic operations
[Math abs:-5]                    // Int: 5
[Math abs:-3.14]                 // Float: 3.14
[Math min:3 b:7]                 // Int: 3
[Math max:3 b:7]                 // Int: 7

// Rounding
[Math floor:3.7]                 // Int: 3
[Math ceil:3.2]                  // Int: 4
[Math round:3.5]                 // Int: 4

// Powers and roots
[Math pow:2 exp:10]              // Float: 1024.0
[Math sqrt:16.0]                 // Float: 4.0

// Random — NOT cryptographically secure. `Math.random*` is a per-thread Mersenne
// Twister (mt19937_64) seeded from the system RNG: fine for games, sampling, jitter
// and test data, but its output is predictable once enough is observed, so never use
// it for tokens, passwords, keys, nonces or anything security-sensitive. For those use
// `Random` in Yeet.Foundation.Crypto (a CSPRNG).
[Math randomInt]                 // Int — random integer
[Math randomIntFrom:1 to:10]     // Int — inclusive range
[Math randomFloat]               // Float — 0.0 to 1.0

// Constants (properties)
Math.pi                          // Float: 3.14159265358979...
Math.e                           // Float: 2.71828182845904...
```

---

## 15.13 Console

Console provides standard output, standard error, and standard input through stream handles. `Console` itself exposes a few static entry points; the actual reading and writing happens on the handles they return. No import required.

<!-- yeet-setup: Int count = 3; String label = "widgets"; -->
```yeet
ConsoleStream      out   = [Console stdout];   // standard output
ConsoleStream      err   = [Console stderr];   // standard error
ConsoleInputStream input = [Console stdin];    // standard input

// Text output
[out writeText:"hello"];                    // no newline
[out writeLine:"hello"];                    // with newline
[out writeLines:@["a", "b"]];               // each element on its own line
[out writeLine:$"{count} items: {label}"];  // formatted via interpolation
[out flush];                                // flush buffered output
[err writeLine:"error message"];            // to stderr

// Text input
String line   = [input readLine];           // one line; empty String at EOF (not optional)
String answer = [input prompt:"Name: "];    // writes the prompt, then reads a line
String secret = [input readPassword:"pw: "];// reads without echoing
Array  lines  = [input readLines];          // all lines until EOF
Bool   atEOF  = [input isEOF];              // true once input is exhausted
String key    = [input readKey];            // a single keypress (raw mode)

// Binary I/O — Bytes is Core's (the prelude), no import
Bytes buf   = [input readAllBytes];         // all of stdin as bytes
Bytes chunk = [input readBytes:1024];       // up to n bytes from stdin
[out writeBytes:buf];                       // write Bytes to stdout
[err writeBytes:buf];                       // write Bytes to stderr
```

`readLine` and `prompt:` return a plain `String` (empty at EOF), so no `??` unwrapping is needed. Binary reads and writes (`readAllBytes`, `readBytes:`, `writeBytes:`) use `Bytes` (§15.21), which is in the prelude: it joined Core in imports step 3-8a.

`Console` itself keeps only the three stream accessors. Every terminal fact and control is a
method of the STREAM it concerns, because each is per file descriptor — stdout may be
a pipe while stderr is still the terminal:

```
ConsoleStream out = [Console stdout];       // or [Console stderr]
[out isTerminal]                            // Bool: is this stream a TTY?
[out width]   [out height]                  // Int: the terminal's size, 0 when not a terminal
[out enterAlternateScreen];                 // Bool: the emulator's second screen (no scrollback), cursor hidden;
                                            //   false and nothing happens when not a terminal
[out drawFrame:text];                       // redraw text in place from the top-left (each line erased to its end,
                                            //   everything below erased: no flicker); plain text when not a terminal
[out leaveAlternateScreen];                 // cursor back, normal screen back with its previous contents —
                                            //   also done at exit and on a crash, so the terminal is never left switched

ConsoleInputStream in = [Console stdin];
[in isTerminal]
[in enableRawMode];  [in disableRawMode];   // termios raw mode on stdin, for readKey
String key = [in readKey];
```

A HUD is: `enterAlternateScreen` once, `drawFrame:` per tick, `leaveAlternateScreen` and then an
ordinary `writeText:` for the final frame and summary, which stay on the normal screen.

The terminal is put back however the program ends. Once a program has changed it — entered the
alternate screen, enabled raw mode, or written any escape sequence to a stream that is a terminal
(colours, a hidden cursor, cursor moves) — the runtime restores it at exit, on a crash or uncaught
exception, and on Ctrl-C / SIGTERM / SIGHUP: alternate screens left, attributes reset, cursor shown,
raw mode off. A program that never changed the terminal emits nothing. The demos'
HUDs all have this shape. The former `[Console terminalWidth]`/`terminalHeight`/`enableRawMode`/
`disableRawMode` statics are retired; `yeet migrate` rewrites them to the stream forms.

---

## 15.14 File

`import Yeet.Foundation.OS: File;`

File represents a file handle for reading and writing. File uses an instance-based model — you open a file, interact with it, and close it. ARC ensures the file handle is released if the object goes out of scope, but explicit close is good practice.

### Class Methods (stateless operations)

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

### Instance Methods (stateful handle)

```
// Open for reading
const file = [File open:"/path/to/file"];          // throws FileNotFoundException

// Open for writing (creates if absent, truncates if present)
const file = [File openForWriting:"/path/to/file"];

// Open for appending
const file = [File openForAppending:"/path/to/file"];

// Reading
- (String) readAll                                 // entire contents
- (String?) readLine                               // next line, null at EOF
- (Array) readLines                                // all lines as array

// Writing
- (void) write:(String)content
- (void) writeLine:(String)content                 // appends newline

// Control
- (void) close
- (Bool) isOpen
```

### Example

```
// Quick read
const contents = [File readAll:"/etc/hosts"];

// Line-by-line processing
const file = [File open:"data.txt"];
line = [file readLine];
until (line == null) {
    [out writeLine:line];
    line = [file readLine];
}
[file close];

// Writing
const out = [File openForWriting:"output.txt"];
[out writeLine:"hello"];
[out writeLine:"world"];
[out close];
```

---

## 15.15 OS

`import Yeet.Foundation.OS: OS;`

OS provides access to the operating system environment. Class methods only.

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.16 DataTree

`import Yeet.Foundation.Data: DataTree;`

DataTree is a nested data structure for navigating parsed documents — JSON, XML, configuration files, or any hierarchical key-value data. It is the universal in-memory representation for external structured data.

A DataTree node is either a **leaf** or a **branch**. A leaf holds a string value. A branch holds named children (for object-like structures) or ordered children (for array-like structures).

**All leaf values are stored as strings.** When a JSON parser encounters `"age": 3`, the DataTree stores `"3"` as a string leaf. When you need an Int, the typed accessor (`intValue`) parses the string. If the parse fails, you get null. This means one storage type, one representation, and casting happens on the way out — not on the way in.

### Construction

DataTree is typically created by a parser (JSON, XML, etc.) rather than manually. Manual construction is available for testing or building responses.

```
const data = [DataTree init];
[data set:"name" to:"Rex"];
[data set:"age" to:"3"];
[data set:"owner.name" to:"Alice"];              // creates intermediate nodes
[data set:"tags.0" to:"friendly"];               // creates array-like node
[data set:"tags.1" to:"loud"];
```

### Path Navigation

The `at:` method navigates a dot-separated path. Array elements are accessed by numeric index within the path. Returns `DataTree?` — null if any segment of the path does not exist.

```
// Navigate to a node
const rex = [data at:"users.rex"];                       // DataTree?

// Extract the leaf value as a specific type
const name = [[data at:"users.rex.name"] stringValue];   // String?
const age = [[data at:"users.rex.age"] intValue];        // Int?
const score = [[data at:"users.rex.score"] floatValue];  // Float?
const active = [[data at:"users.rex.active"] boolValue]; // Bool?

// With defaults via 'or'
const name = [[data at:"users.rex.name"] stringValue] ?? "unknown";
const age = [[data at:"users.rex.age"] intValue] ?? 0;

// Navigate to a branch, then drill further
const rex = [data at:"users.rex"];
const name = [[rex at:"name"] stringValue];
```

**`at:` is a path operator, not a key lookup.** The argument is always split on `.`
before any child is looked up, and empty segments are dropped — so `"a..b"`, `".a.b"`
and `"a.b."` all mean `a` then `b`. Two consequences follow:

- A child whose **key itself contains a dot** — common in config and API payloads
  (`"user.name"`, `"1.2.0"`, `"com.example.app"`) are reached with `at:` only because
  `at:` now tries the **exact key first** (see below); the dotted *path* is the fallback.
- `at:` tries the whole string as a literal child key before splitting on `.`. An exact
  literal key therefore wins over path interpretation, so a document author can no longer
  shadow a program's `at:"a.b"` path lookup by injecting a literal `"a.b"` key — the literal
  is what the program gets. The dotted path is used only when no exact child matches.
- A child with the **empty-string key** `""` is reachable with `at:""` (exact match).

The path-taking setters (`set:to:`, `setString:` and friends) are unchanged and remain
path-only: `[data set:"a.b" to:"x"]` creates nested `a` → `b`, never a literal key `"a.b"`.
To read exactly one level with the key taken literally (and skip the path fallback entirely),
use **`childKey:`**:

```
DataTree t = [JSON parse:"{\"a.b\": 1, \"a\": {\"b\": 2}}"];

[[t at:"a.b"] stringValue]          // "1"  — exact literal key "a.b" wins
[[t childKey:"a.b"] stringValue]    // "1"  — literal key "a.b" (never a path)
[t hasKey:"a.b"]                    // true — hasKey: is also literal

DataTree t2 = [JSON parse:"{\"a\": {\"b\": 2}}"];
[[t2 at:"a.b"] stringValue]         // "2"  — no literal "a.b", so path a → b
```

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

When reading documents you don't control, prefer `childKey:` one level at a time over
a single `at:` path, or validate that no key you depend on contains a `.` before using
`at:`.

### XML Attribute Access

XML elements can carry attributes in addition to text content. When the DataTree was produced by the XML parser, the `attribute:` method on a node retrieves a named attribute value.

```
// Given: <chapter id="1">Introduction</chapter>

const chapter = [data at:"book.chapter"];

// Text content — use stringValue on the node
const title = [chapter stringValue];                     // "Introduction"

// Attribute value — use attribute: to get a named attribute
const id = [[chapter attribute:"id"] stringValue];       // "1"
const idNum = [[chapter attribute:"id"] intValue];       // 1

// Attribute on the root element
// Given: <book isbn="978-0-123456-78-9">
const isbn = [[[data at:"book"] attribute:"isbn"] stringValue];
```

The `attribute:` method returns `DataTree?` — a leaf node containing the attribute's string value, or null if the attribute does not exist. This keeps the interface consistent: you always navigate to a node, then extract what you need.

For DataTrees produced by non-XML parsers (JSON, config files), `attribute:` always returns null — those nodes have no attributes.

### Scalar Access on Leaf Nodes

When you have a reference to a DataTree node, extract its value. Since all leaves are stored as strings, the typed accessors parse the string into the requested type. If the parse fails or the node is not a leaf, the result is null.

```
const node = [data at:"users.rex.name"];
[node stringValue]      // String? — the raw stored string
[node intValue]         // Int? — parsed from string, null if not a valid integer
[node floatValue]       // Float? — parsed from string, null if not a valid float
[node boolValue]        // Bool? — "true"/"false" parsed, null otherwise
```

### Path Existence

```
[data has:"users.rex"]                                   // Bool
[data has:"users.rex.email"]                             // Bool
```

### Mutation

```
[data set:"users.rex.age" to:"4"];                       // set value at path
[data remove:"users.rex.email"];                         // remove path
```

### Children and Iteration

```
// Count children at a path
[data countAt:"users"]                                   // Int

// Get all child keys at a path
const keys = [data keysAt:"users"];                      // Array of String

// Get children as an array of DataTree nodes
const users = [data childrenAt:"users"];                 // Array of DataTree

// Iterate children of a branch node
[[data childrenAt:"users"] forEach:@(DataTree)user do:{
    [out writeText:[[user at:"name"] stringValue]];
}];

// Iterate array elements at a path
[[data childrenAt:"tags"] forEach:@(DataTree)tag do:{
    [out writeText:[tag stringValue]];
}];
```

### Type Checking

```
const node = [data at:"users.rex"];
[node isLeaf]        // Bool — true if this node holds a string value
[node isBranch]      // Bool — true if this node holds children
[node isNull]        // Bool — true if the node is null (path was absent)
```

---

## 15.17 JSON

`import Yeet.Foundation.Data: JSON;`

JSON parses and generates JSON text. Parsing produces a DataTree. Serialization accepts a DataTree.

```
// Parse JSON string into a DataTree
const data = [JSON parse:jsonString];                    // DataTree, throws on invalid JSON

// Navigate the result
const name = [[data at:"users.0.name"] stringValue];
const age = [[data at:"users.0.age"] intValue] ?? 0;

// Serialize a DataTree back to JSON
const jsonString = [JSON stringify:data];                // compact
const pretty = [JSON stringify:data indent:2];           // pretty-printed
```

### Example

```
const json = "{\"name\": \"Rex\", \"age\": 3, \"tags\": [\"friendly\", \"loud\"]}";
const data = [JSON parse:json];

const name = [[data at:"name"] stringValue];             // "Rex"
const firstTag = [[data at:"tags.0"] stringValue];       // "friendly"

[data set:"age" to:"4"];
const updated = [JSON stringify:data];
```

---

## 15.18 XML

`import Yeet.Foundation.Data: XML;`

XML parses XML documents into a DataTree. The parser is designed for **data-oriented XML** — configuration files, API responses, feeds, serialized data structures. It is not a general-purpose document processing engine.

```
// Parse XML string into a DataTree
const data = [XML parse:xmlString];                      // DataTree, throws on invalid XML

// Navigate elements — text content via stringValue
const title = [[data at:"book.chapter.title"] stringValue];

// Access attributes via attribute: method
const id = [[[data at:"book.chapter"] attribute:"id"] stringValue];

// Serialize back to XML
const xmlString = [XML stringify:data];
```

### Mapping Rules

Element names become branch keys. Text content is the leaf value, accessed via `stringValue`. Attributes are accessed via the `attribute:` method on a node.

```xml
<book>
  <chapter id="1">
    <title>Introduction</title>
  </chapter>
</book>
```

Navigation:
```
[[data at:"book.chapter.title"] stringValue]                // "Introduction"
[[[data at:"book.chapter"] attribute:"id"] stringValue]     // "1"
[[[data at:"book.chapter"] attribute:"id"] intValue]        // 1
```

Multiple elements with the same name become array-indexed:
```xml
<book>
  <chapter>First</chapter>
  <chapter>Second</chapter>
</book>
```

```
[[data at:"book.chapter.0"] stringValue]                    // "First"
[[data at:"book.chapter.1"] stringValue]                    // "Second"
```

### What the XML Parser Supports

**Elements** — The core structural unit. Nested arbitrarily deep. Element names become branch keys in the DataTree.

**Attributes** — `<chapter id="1">` is accessible via the `attribute:` method on the element node: `[[[data at:"chapter"] attribute:"id"] stringValue]`. All attribute values are stored as strings.

**Text content** — `<title>Hello</title>` is the leaf value of the element: `[[data at:"title"] stringValue]` returns `"Hello"`. No special suffix or key is needed.

**CDATA sections** — `<![CDATA[raw text]]>` is treated as text content. The CDATA wrapper is stripped; the programmer receives the raw string as the element's text value.

**Self-closing elements** — `<item/>` maps to an empty branch node with no children and no text.

**Multiple same-named siblings** — Indexed numerically. `<item>A</item><item>B</item>` becomes `[[data at:"item.0"] stringValue]` and `[[data at:"item.1"] stringValue]`.

**XML declaration** — `<?xml version="1.0" encoding="UTF-8"?>` is parsed and respected for encoding purposes but not exposed in the DataTree.

**Built-in entity references** — `&amp;`, `&lt;`, `&gt;`, `&apos;`, and `&quot;` are decoded to their corresponding characters.

### What the XML Parser Does Not Support

These are deliberate exclusions, not missing features. They are out of scope for Yeet's data-oriented XML model.

**Namespaces** — `<soap:Envelope xmlns:soap="...">` is not namespace-aware. Namespace prefixes are stripped: `<soap:Envelope>` becomes `"Envelope"` in the tree. `<ns:item>` becomes `"item"`. This means two elements with different namespace prefixes but the same local name are treated as the same element. For data-oriented XML (config files, simple APIs), this is the correct behaviour. For namespace-heavy protocols (SOAP, XSLT), a dedicated XML library would be needed.

**DTD and DOCTYPE** — `<!DOCTYPE ...>` declarations are ignored entirely. External and internal DTD subsets are not processed. Entity declarations within DTDs are not resolved. This is both a simplification and a security measure — DTD processing enables XXE (XML External Entity) attacks.

**Custom entity references** — Entities beyond the five built-ins (`&amp;`, `&lt;`, `&gt;`, `&apos;`, `&quot;`) are not resolved. A reference like `&myEntity;` will cause a parse error. Entities defined in a DTD are not available because DTDs are not processed.

**Processing instructions** — `<?xml-stylesheet ...?>` and other PIs are ignored. They do not appear in the DataTree.

**Comments** — `<!-- comment -->` are ignored during parsing. They do not appear in the DataTree. If XML is parsed into a DataTree and serialized back, comments are lost.

**Mixed content** — `<p>Hello <b>world</b> and goodbye</p>` is a node containing both text and child elements in a specific interleaved order. The parser does not preserve interleaving order. The text segments `"Hello "` and `" and goodbye"` are concatenated as the parent element's text value; the `<b>` child is accessible as a child element. The relative ordering between text segments and child elements is lost. This is acceptable for data-oriented XML but makes the parser unsuitable for HTML, XHTML, or other document-markup formats.

**Whitespace handling** — Whitespace-only text nodes (indentation and formatting between elements) are discarded by default. Text nodes that contain any non-whitespace characters are preserved in full, including leading and trailing whitespace. The `xml:space="preserve"` attribute is not honoured.

**Schema validation** — XSD and RelaxNG schemas are not processed. The parser validates well-formedness (matching tags, proper nesting) but not schema conformance.

**XPath and XQuery** — Full XML query languages are out of scope. DataTree's dot-path navigation (`at:`) and value extraction (`stringValue`, `intValue`, etc.) are the query interface.

### Round-trip Fidelity

Parsing XML into a DataTree and serializing back with `[XML stringify:data]` does not produce an identical document. Comments, processing instructions, namespace declarations, whitespace-only text nodes, CDATA boundaries, and attribute ordering may differ or be absent. DataTree preserves the *data* in an XML document, not its *formatting*.

---

## 15.19 Date

`import Yeet.Foundation.Time: Date;`

Date represents a point in time. Immutable — operations return new Date instances.

### Construction

```
const now = [Date now];
const specific = [Date year:2025 month:3 day:27];
const withTime = [Date year:2025 month:3 day:27 hour:14 minute:30 second:0];
const parsed = [Date parse:"" format:"yyyy-MM-dd"];    // Date? — null when the string does not match the pattern in full
```

### Queries

```
[now year]          // Int
[now month]         // Int — 1-12
[now day]           // Int — 1-31
[now hour]          // Int — 0-23
[now minute]        // Int — 0-59
[now second]        // Int — 0-59
[now dayOfWeek]     // Int — 1 (Monday) through 7 (Sunday)
[now dayOfYear]     // Int — 1-366
[now timestamp]     // Int — Unix timestamp in seconds
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.20 Duration

`import Yeet.Foundation.Time: Duration;`

Duration represents a span of time. Immutable.

### Construction

```
const d = [Duration seconds:90];
const d = [Duration minutes:5];
const d = [Duration hours:2 minutes:30];
const d = [Duration days:7];
```

### Queries

```
[d totalSeconds]    // Int — entire duration in seconds
[d totalMinutes]    // Int — entire duration in minutes (truncated)
[d totalHours]      // Int — entire duration in hours (truncated)
[d totalDays]       // Int — entire duration in days (truncated)

// Components (broken down)
[d seconds]         // Int — seconds component (0-59)
[d minutes]         // Int — minutes component (0-59)
[d hours]           // Int — hours component
[d days]            // Int — days component
```

### Methods

Signatures are in the module's generated `.yeeti` interface (see *Conventions* above).

---

## 15.21 Bytes

Core (the prelude): no import. (It was the module `Yeet.Foundation.Bytes` until imports step 3-8a; `yeet migrate` removes the old import.)

`Bytes` is a mutable binary buffer for low-level data manipulation. It is a value type — assignment copies the buffer. Used for binary protocol construction, socket I/O, and cryptographic operations.

### Construction

```
Bytes b    = [Bytes withLength:8];      // zeroed buffer of n bytes
Bytes b    = [Bytes empty];             // empty, growable buffer
Bytes b    = [Bytes fromString:"hello"]; // buffer from UTF-8 string (no null terminator)
```

### Queries

```
[b count]   // Int — current byte count
```

### Reading

```
[b byteAt:0]         // Int — unsigned byte at offset
[b int16At:2]        // Int — big-endian 16-bit int at offset
[b int24At:4]        // Int — big-endian 24-bit int at offset
[b int32At:6]        // Int — big-endian 32-bit int at offset
[b int64At:8]        // Int — big-endian 64-bit int at offset
[b cStringAt:0]      // String — null-terminated C string starting at offset
[b toString]         // String — entire buffer as UTF-8 string
[b slice:1 length:3] // Bytes — copy of sub-range
```

### Writing at offset

```
[b setByte:0xFF at:0]
[b setInt16:0x1234 at:2]
[b setInt24:0xABCDEF at:4]
[b setInt32:0x12345678 at:6]
```

### Appending (grows the buffer)

```
[b appendByte:0xFF]
[b appendInt16:0x0102]
[b appendInt24:0x030405]
[b appendInt32:0x06070809]
[b appendString:"hello"]        // UTF-8, no null terminator
[b appendCString:"hello"]       // UTF-8 + null terminator
[b appendBytes:other]           // concatenate another Bytes buffer
[b appendLenenc:300]            // MySQL-style length-encoded integer
                                // 1 byte if < 251, 3 bytes (0xFC + 16-bit) if < 65536
```

### Operations

```
[b xorWith:other]   // Bytes — XOR each byte, returns new buffer (lengths must match)
```

---

## 15.22 Socket

`import Yeet.Net.Sockets: Socket;`

Raw TCP socket — both client (outbound) and server (listening) modes. Blocking I/O. Throws `SocketException` on connection errors.

### Client — outbound connection

```
Socket sock = [Socket connect:"host" port:80];
Socket sock = [Socket connect:"host" port:80 timeoutMs:5000];
```

Returns `null` if the connection fails. With `timeoutMs:`, returns `null` on timeout.

### Server — listening socket

```
Socket server = [Socket listenOnPort:8080];
```

Binds to `127.0.0.1` (loopback only) on the given port. Returns `null` on failure. Use `SO_REUSEADDR` is set automatically.

### Accepting connections

```
Socket client = [server accept];                   // blocks until connection arrives
Socket client = [server acceptTimeoutMs:3000];     // returns null on timeout
```

Each accepted connection is a new independent `Socket`.

### Reading

```
Bytes data = [sock readBytes:16];     // read exactly n bytes (blocking)
Bytes data = [sock readUntilNull];    // read until 0x00 byte
String line = [sock readLine];        // read until 
, strips 

```

`readBytes:` throws `SocketException` if the connection closes before n bytes arrive.

### Writing

```
[sock writeString:"GET / HTTP/1.0

"];
[sock writeBytes:data];
```

### State and cleanup

```
[sock isConnected]  // Bool
[sock close]
```

### Example — localhost echo

```
// Server (on its own thread via ControlBus)
Socket server = [Socket listenOnPort:9000];
Socket client = [server accept];
String line = [client readLine];
[client writeString:line + "
"];
[client close];
[server close];

// Client
Socket sock = [Socket connect:"127.0.0.1" port:9000];
[sock writeString:"hello
"];
String echo = [sock readLine];   // "hello"
[sock close];
```


---

## 15.23 Path

`Path` provides pure path manipulation — no I/O. Available with `import Yeet.Foundation.OS: Path;`.

All methods are class methods that take strings and return strings or bools.

<!-- yeet-setup: String requested = "docs/file.txt"; -->
```yeet
import Yeet.Foundation.OS: OS, Path;

const full = [Path join:"/home/user" with:"docs/file.txt"];  // "/home/user/docs/file.txt"
const base = [Path basename:"/home/user/docs/file.txt"];     // "file.txt"
const dir  = [Path dirname:"/home/user/docs/file.txt"];      // "/home/user/docs"
const ext  = [Path extension:"/home/user/docs/file.txt"];    // ".txt"
const stem = [Path stem:"/home/user/docs/file.txt"];         // "file"
const norm = [Path normalize:"/home/user/../user/docs"];     // "/home/user/docs"
const abs  = [Path absolute:"relative/path"];                // absolute from cwd
const ex   = [Path exists:"/tmp"];           // Bool
const isF  = [Path isFile:"/tmp/file.txt"];  // Bool
const isD  = [Path isDirectory:"/tmp"];      // Bool
const ok   = [Path root:"/srv/www" contains:requested];  // Bool — false for "../x", "/etc/passwd", a link out
```

| Message | Returns | Description |
|---|---|---|
| `[Path join:a with:b]` | `String` | Joins two path segments |
| `[Path basename:p]` | `String` | Filename including extension |
| `[Path dirname:p]` | `String` | Parent directory |
| `[Path extension:p]` | `String` | File extension including dot (`.txt`) |
| `[Path stem:p]` | `String` | Filename without extension |
| `[Path normalize:p]` | `String` | Resolves `.` and `..` |
| `[Path absolute:p]` | `String` | Makes path absolute from cwd |
| `[Path exists:p]` | `Bool` | True if path exists |
| `[Path isFile:p]` | `Bool` | True if path is a regular file |
| `[Path isDirectory:p]` | `Bool` | True if path is a directory |
| `[Path root:r contains:p]` | `Bool` | True when `p`, joined to `r`, stays inside `r` once `.`, `..` and every symlink are resolved. Always false for an absolute `p`. The check to run before opening a path you did not write (a request line, an archive entry); check, then `join:with:` the same two strings and open promptly |

---

## 15.24 OS — additional methods

### Process (PROC-1, PROC-4)

`import Yeet.Foundation.OS: Process, ProcessResult, Stdio;`

A `Process` is first a **description** of a program to run — an argv array, no shell — and then the
child once it runs. Its three standard streams are **inherited** from this process unless routed,
and its working directory and environment are inherited unless set. This is the shape of Rust's
`Command`/`Stdio`, Swift's `Process` and Python's `subprocess`: one description, per-stream routing as
data, inherit by default.

<!-- yeet-setup: String driver = "driver.py"; String file = "app.yeet"; String dir = "/tmp/work"; -->
```yeet
Process p = [Process command:@["python3", "-u", driver, "run", file]];
[p setDirectory:dir];                          // optional; inherited when not set
[p setEnvironment:"YEET_CRASH_STRUCTURED" to:"1"];
[p setStdout:Stdio.Capture];                   // Stdio.Inherit (default) | Stdio.Capture | Stdio.Discard
[p setStderr:Stdio.Discard];
ProcessResult r = [p execute];                 // runs to completion; captured streams are in the result
Int code = [r exitCode];  String out = [r stdoutText];   // inherited / discarded streams read as empty

Process h = [Process command:@["cat"]];        // or spawn it and drive it as a handle
[h setStdin:Stdio.Capture]; [h setStdout:Stdio.Capture];
[h spawn];
[h writeStdin:[Bytes fromString:"ping"]]; [h closeStdin];
Bytes chunk = [h readStdout];  Int rc = [h wait];   // pid, isRunning, terminate, kill, signalNumber: as before
```

`Stdio.Inherit` is what a shell does and the only routing that keeps the developer's terminal a
terminal for the child (`isTerminal`, window size, raw mode and the alternate screen all pass
through) — it is why `yeet run` now shows a program the terminal you are sitting at. `Stdio.Capture`
is a pipe to the parent; `Stdio.Discard` is `/dev/null`. A description runs once (`execute` or
`spawn`); a second attempt raises.

The one-shot statics are sugar over a description with **every stream captured** — their behaviour is
unchanged: `[Process run:argv]`, `[Process run:argv input:bytes]`, `[Process run:argv directory:dir]`
→ `ProcessResult`; `[Process start:argv]`, `[Process start:argv directory:dir]` → a spawned handle.
(`[OS shell:cmd]` and `[OS shellCapture:cmd]` run a *shell string* through `/bin/sh` — the one-line
convenience, and DANGER, since the whole string is interpreted by the shell;
`[OS exec:argv stdout:s stderr:s]` runs a child with no shell and routes its output into any two Streams.)

These methods supplement the core OS section:

| Message | Returns | Description |
|---|---|---|
| `[OS shellCapture:cmd]` | `String` | Runs the command through the shell, returns stdout (trailing newline stripped) |
| `[OS after:ms do:{ }]` | `void` | Fires closure on background thread after `ms` milliseconds |

```yeet
import Yeet.Foundation.OS: OS;

const branch = [OS shellCapture:"git branch --show-current"];

[OS after:500 do:{
    [out writeLine:"half a second later"];
}];
[OS sleepMs:1000];
```

---

## 15.25 Text — Regex and MutableString

Part of Core — no import needed. (This was once a separate Text module; `import Text;` is now an error — remove it, or run `yeet migrate`.)

### Regex

Regex is invoked via the `matches:` message on any `String`. Pattern syntax is ECMAScript. The `i` flag enables case-insensitive matching; `m` makes `^` and `$` match at line boundaries. All matches are always returned (global is implicit).

<!-- yeet-setup: String str = "a pattern in here"; -->
```yeet
const r = [str matches:"/pattern/i"];
```

**Linear time.** The engine is Yeet's own (a Pike VM in Core): a match takes at most pattern-size × input-size time and pattern-size memory, whatever the pattern and whatever the input, so an attacker-chosen pattern or subject cannot pin a core (CWE-1333, ReDoS). There is no cap on the input or the pattern length. The price is two constructs that would make linear time impossible, which are **refused when the pattern is compiled**, before any input is read, with an `Exception` that names the construct:

| Not supported | Instead |
|---|---|
| backreferences `\1`…`\9`, `\k<name>` | match the group, then compare the captures in Yeet |
| lookahead / lookbehind `(?=…)` `(?!…)` `(?<=…)` `(?<!…)` | test the two conditions with two `matches:` calls |

Three resource limits are refused the same way, with the size and the limit in the message, on the model of RE2, Go and Rust: a compiled program over 10 000 instructions (`(?:a{1000}){1000}` would be a million — a counted repetition is that many copies of its body), a repeat count over 1 000 (`a{1001}`; Go's limit is the same), and a program whose instructions × capture slots would exceed 4 000 000 thread-state entries (about 800 capture groups in one pattern; use `(?:…)` for groups you don't read). Within those limits the worst case is a pattern that keeps every instruction live on every byte: about 70 ns × instructions × bytes, so a few seconds for the largest allowed pattern on 64 KB of input, and microseconds for any real pattern. Named groups, atomic groups and possessive quantifiers are not ECMAScript and are a `Regex error`, as is a quantifier on a quantifier (`a**`). Everything else in the ECMAScript grammar is there: literals and escapes (`\n \t \r \f \v \0 \xHH \uHHHH \cX`), `.`, classes with ranges and negation, `\d \w \s \b \B` and their complements, `* + ? {n} {n,} {n,m}` and their lazy forms, capturing and `(?:` groups, `|`, `^` and `$`.

Matching is over **bytes**, like the rest of the `String` API: `m.start`/`m.end` are byte offsets, and `.` or `[^x]` match one byte of a multi-byte character. Case folding with `i` is ASCII.

**MatchResult** (returned by `matches:`):

| Property | Type | Description |
|---|---|---|
| `r.isMatch` | `Bool` | True if at least one match |
| `r.count` | `Int` | Number of matches |
| `r.matches` | `Array` | Array of `Match` objects |

**Match**:

| Property | Type | Description |
|---|---|---|
| `m.value` | `String` | The matched substring |
| `m.start` | `Int` | Start position |
| `m.end` | `Int` | End position (exclusive) |
| `m.groups` | `Array` | Capture group strings (a group that did not take part in the match is `""`) |

<!-- yeet-setup: ConsoleStream out = [Console stdout]; -->
```yeet
const r = ["" matches:"/([0-9]{4})-([0-9]{2})-([0-9]{2})/"];
[out writeLine:[r.isMatch toString]];  // true
const m = [r.matches get:0];
[out writeLine:m.value];               //
[out writeLine:[m.groups get:0]];      // 2026
```

### MutableString

Reference-type accumulator. Mutated in place; no captures needed in closures.

| Message | Returns | Description |
|---|---|---|
| `[MutableString init]` | `MutableString` | Empty buffer |
| `[MutableString initWithString:s]` | `MutableString` | Pre-filled |
| `[buf append:s]` | `void` | Appends string |
| `[buf appendLine:s]` | `void` | Appends string + `\n` |
| `[buf appendAll:arr]` | `void` | Appends each `String` in `arr` (Array of String) |
| `[buf prepend:s]` | `void` | Prepends string |
| `[buf insert:s at:i]` | `void` | Inserts string `s` at byte position `i` |
| `[buf deleteFrom:i length:n]` | `void` | Removes `n` characters starting at position `i` |
| `[buf setTo:s]` | `void` | Replaces entire content with `s` |
| `[buf clear]` | `void` | Empties buffer |
| `[buf toString]` | `String` | Current content |
| `[buf length]` | `Int` | Current length in bytes |
| `[buf isEmpty]` | `Bool` | True if length is 0 |

---

## 15.26 Crypto — Hash and Base64

`import Yeet.Foundation.Crypto: Base64, Crypto, Hash;` — requires libargon2 (package `libargon2-dev`) for argon2id password hashing; standard on most Linux. Every other primitive needs OpenSSL (package `libssl-dev`), which the module has linked since the asymmetric and certificate APIs were added: SHA-256, MD5, HMAC, PBKDF2 and AES are OpenSSL's implementations, and Base64, Random and HS256 JWT are built on them.

### Hash

| Message | Returns | Description |
|---|---|---|
| `[Hash sha256:s]` | `String` | SHA-256 hex digest (64 chars) |
| `[Hash md5:s]` | `String` | MD5 hex digest (32 chars) |
| `[Hash hmacSha256:s key:k]` | `String` | HMAC-SHA-256 hex digest (64 chars) |

### Base64

| Message | Returns | Description |
|---|---|---|
| `[Base64 encode:s]` | `String` | Base64-encode |
| `[Base64 decode:s]` | `String` | Base64-decode |

```yeet
import Yeet.Foundation.Crypto: Base64, Crypto, Hash;

const digest = [Hash sha256:"hello world"];  // 64-char hex string
const enc = [Base64 encode:"hello world"];   // aGVsbG8gd29ybGQ=
const dec = [Base64 decode:enc];             // hello world
```

---

## 15.27 Network — HTTP

`import Yeet.Net.HTTP: HTTP;` — requires libcurl on the system.

### HTTP class methods

| Message | Returns | Description |
|---|---|---|
| `[HTTP get:url]` | `HTTPResponse` | GET request |
| `[HTTP post:url body:b]` | `HTTPResponse` | POST with body |
| `[HTTP post:url body:b headers:h]` | `HTTPResponse` | POST with custom headers |
| `[HTTP put:url body:b]` | `HTTPResponse` | PUT request |
| `[HTTP delete:url]` | `HTTPResponse` | DELETE request |

Headers are `Array` of `String` in `"Key: Value"` format.

### HTTPResponse

| Message | Type | Description |
|---|---|---|
| `[resp status]` | `Int` | HTTP status code |
| `[resp ok]` | `Bool` | True if 200–299 |
| `[resp body]` | `String` | Response body |
| `[resp header:name]` | `String` | Response header value (lowercase name) |

### NetworkException

Thrown on connection failure, DNS error, or timeout. Inherits `Exception`.

```yeet
import Yeet.Net.HTTP: HTTP;
import Yeet.Foundation.Data: JSON;

const resp = [HTTP get:"https://api.example.com/data"];
if ([resp ok]) {
    const tree = [JSON parse:[resp body]];
}
```

---

## 15.28 ControlBus

`import Yeet.Foundation.ControlBus: ControlBus;` — process-wide publish/subscribe. No bus object is ever created; `ControlBus` is a global singleton.

### PacketHandler protocol

Implement `<PacketHandler>` to receive messages via an object:

```yeet
import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, PacketHandler;

class MyHandler <PacketHandler> {
    - (void) handlePacket:(ControlBusPacket)packet {
        [out writeLine:[packet.key cat:[": " cat:packet.payload]]];
    }
}

const h = [MyHandler init];
[ControlBus subscribe:"events" handler:h];
[ControlBus publish:"events" payload:"hello"];
[ControlBus unsubscribe:"events" handler:h];
```

### Closure subscribers

```yeet
[ControlBus subscribe:@(ControlBusPacket)msg do:{
    [out writeLine:msg.payload];
}];
```

`ControlBusPacket` has two properties: `msg.key` (topic) and `msg.payload`.

### Class methods

| Message | Returns | Description |
|---|---|---|
| `[ControlBus publish:topic payload:p]` | `void` | Publish to all subscribers |
| `[ControlBus subscribe:topic handler:obj]` | `void` | Register object handler |
| `[ControlBus subscribe:@(ControlBusPacket)msg do:{ }]` | `void` | Register closure handler |
| `[ControlBus unsubscribe:topic handler:obj]` | `void` | Remove object handler |
| `[ControlBus subscriberCount:topic]` | `Int` | Current subscriber count |
| `[ControlBus logCount]` | `Int` | Total events logged |
| `[ControlBus recentLog:n]` | `Array` | Last `n` log entries as strings |
| `[ControlBus setLogPayloadLimit:bytes]` | `void` | How many bytes of each payload the log keeps (256 unless set); a longer payload is cut and marked `…(+N more bytes)` |
| `[ControlBus logPayloadLimit]` | `Int` | The current limit |

Subscribers are held weakly — dead objects are pruned automatically.

---

## 15.29 SQLite — DB and DBRow

`import Yeet.Database.SQLite: DB, DBRow;` — requires libsqlite3 (standard on macOS and most Linux).

```yeet
import Yeet.Database.SQLite: DB;

const db = [DB open:"/path/to/db.sqlite"];
// or: [DB open:":memory:"]
```

### DB methods

| Message | Returns | Description |
|---|---|---|
| `[db exec:sql]` | `void` | Execute DDL or DML |
| `[db exec:sql params:arr]` | `void` | Execute with `?` binding |
| `[db query:sql]` | `Array` | Returns `DBRow` array |
| `[db query:sql params:arr]` | `Array` | Query with parameters |
| `[db queryOne:sql]` | `DBRow?` | First row or null |
| `[db queryOne:sql params:arr]` | `DBRow?` | Query one with parameters |
| `[db lastInsertId]` | `Int` | Last INSERT row ID |
| `[db close]` | `void` | Close connection |

Parameters are `Array` of `String`. SQLite coerces types internally.

### DBRow methods

| Message | Returns | Description |
|---|---|---|
| `[row text:col]` | `String?` | Column as String (null if SQL NULL) |
| `[row int:col]` | `Int?` | Column as Int |
| `[row float:col]` | `Float?` | Column as Float |
| `[row columnNames]` | `Array` | Column names for this row |

Throws `SQLiteException` (inherits `Exception`) on SQL errors.

```yeet
import Yeet.Database.SQLite: DB, DBRow;

const db = [DB open:":memory:"];
[db exec:"CREATE TABLE t (name TEXT, age INTEGER)"];

Array p = [Array initWithType:String];
[p append:"Rex"];
[p append:"4"];
[db exec:"INSERT INTO t VALUES (?, ?)" params:p];

const rows = [db query:"SELECT * FROM t"];
[rows forEach:@(DBRow)row do:{
    const name = [row text:"name"] ?? "null";
    const age  = [row int:"age"]  ?? 0;
    [out writeLine:[name cat:[" age " cat:[age toString]]]];
}];
[db close];
```

---

## 15.30 MySQL — MySQLDB and MySQLRow

`import Yeet.Database.MySQL: MySQL, MySQLDB, MySQLRow;` — pure TCP implementation, no libmysqlclient required.

<!-- yeet-setup: ConsoleStream out = [Console stdout]; -->
```yeet
import Yeet.Database.MySQL: MySQL;

const db = [MySQL connect:"localhost" port:3306
              database:"mydb" user:"root" password:"secret"];
if (db == null) {
    [out writeLine:"Connection failed"];
    return;
}
```

### MySQLDB methods

| Message | Returns | Description |
|---|---|---|
| `[db exec:sql]` | `void` | Execute DDL or DML |
| `[db exec:sql params:arr]` | `void` | Execute with `?` binding |
| `[db query:sql]` | `Array` | Returns `MySQLRow` array |
| `[db query:sql params:arr]` | `Array` | Query with parameters |
| `[db queryOne:sql]` | `MySQLRow?` | First row or null |
| `[db queryOne:sql params:arr]` | `MySQLRow?` | Query one with parameters |
| `[db lastInsertId]` | `Int` | Last INSERT row ID |
| `[db close]` | `void` | Close connection |

### MySQLRow methods

| Message | Returns | Description |
|---|---|---|
| `[row text:col]` | `String?` | Column as String |
| `[row int:col]` | `Int?` | Column as Int |
| `[row float:col]` | `Float?` | Column as Float |

Throws `MySQLException` on failure. `MySQLException` has an additional `errorCode` Int property.

**TLS and authentication:** `connect:…sslMode:` takes `"REQUIRED"`, which encrypts the
connection through `Yeet.Foundation.TLS`, or `"DISABLED"`, plaintext and the default. The
server's certificate is not verified, so `"VERIFY_CA"`, `"VERIFY_IDENTITY"` and `"PREFERRED"`
raise `MySQLException` rather than connect with less than was asked for. `caching_sha2_password`
works on both its paths: on a full authentication the password goes through the TLS tunnel, or,
without TLS, is RSA-encrypted with the server's public key, which is fetched only when
`allowPublicKeyRetrieval:` is true (or the connection is a Unix socket).

**Known limitations:** no certificate verification, no connection pooling.

---

## 15.31 Import Structure

Each file imports, by name, the types it uses — from the module's path, or from its package:

```
import Yeet.Foundation.OS: File, OS, Path;
import Yeet.Foundation.Data: DataTree, JSON, XML;
import Yeet.Foundation.Time: Date, Duration;
import Yeet.Foundation.Crypto: Base64, Hash;
import Yeet.Net.HTTP: HTTP, HTTPResponse;
import Yeet.Net.Sockets: Socket;
import Yeet.Foundation.ControlBus: ControlBus, PacketHandler;
import Yeet.Database.SQLite: DB, DBRow;
import Yeet.Database.MySQL: MySQL, MySQLDB, MySQLRow, MySQLException;

import Yeet.Foundation: File, Date, Hash;        // package-level: each name from its module
```

A type used without an import is a compile error whose hint is the line to add. Imports are per file and never transitive. An import the file doesn't use is a warning, and an error in a release build.

The standard library adds no methods to other modules' types (no extensions), so it is never imported with `Type+`; that form is for a wad's extensions (`import Alice.Strings: String+;`).

Core's types require no import: they are the prelude, the 33 names `Yeet.Core` exports (Int, Float, Bool, String, Array, Map, Set, Bytes, Entry, Math, Console, ConsoleStream, ConsoleInputStream, Stream, MutableString, StringBuilder, Match, MatchResult, Payload, TypeRef, Equatable, YTObject, Invocation — the owner of a closure that has no other owner, and the unit a Coordinator runs — InvocationResult and InvocationResultSet — what a Coordinator's join delivers — and Exception with the core exceptions). `Comparable` (15.3) is not among them: no module declares it yet. A module's own type may shadow a prelude name, with a warning (syntax reference, Imports).

---

## 15.32 Design Decisions Log (Standard Library)

**Why Map instead of Dictionary** — Modern languages have converged on "Map" (Rust, Go, Kotlin, Java). The name describes what the structure does — it maps keys to values — rather than a metaphor about books. It's five characters instead of ten.

**Why Map traversal uses Entry objects** — Map iteration returns an Array of Entry objects with `.key` and `.value` properties. This follows the existing single-element `@(Type)name` closure binding pattern — no parser extensions needed. The alternative (a two-element binding like `@(String)key value:(Int)value`) would add parser complexity for a single use case.

**Why DataTree exists separately from Map** — Map is a typed, flat, programmatic data structure — you know what's in it because you built it. DataTree is a nested document structure for external data — you're exploring data that came from outside your program (JSON, XML, config files). Different tools for different jobs.

**Why DataTree uses dot-path navigation** — `[data at:"users.rex.age"]` provides a single, consistent interface for reaching into nested structures regardless of the source format. JSON, XML, YAML, and manually constructed trees all use the same access pattern. This eliminates the need to learn separate navigation APIs for each format.

**Why DataTree leaves are strings** — All leaf values are stored as strings internally. When a JSON parser encounters `"age": 3`, the leaf stores `"3"`. Typed accessors (`intValue`, `floatValue`) parse the string on the way out. This gives one storage type, one representation, and eliminates the need for a variant/union type at the DataTree level. If the parse fails, you get null — which is the correct behaviour for "the data wasn't what I expected."

**Why at: returns DataTree? with separate value accessors** — DataTree has no compile-time type guarantees because external data has no compile-time type guarantees. The `at:` method navigates to a node, and `stringValue`, `intValue`, `floatValue`, `boolValue` extract the value as the desired type. This is the ObjC pattern — navigate first, extract second. It keeps the DataTree interface to one navigation method rather than four (`stringAt:`, `intAt:`, etc.) and makes the type expectation explicit at the extraction point.

**Why XML attributes use attribute: instead of path prefixes** — `[[[data at:"chapter"] attribute:"id"] stringValue]` keeps the path syntax clean — paths only contain element names and numeric indices. The `attribute:` method on a node handles the XML-specific case of element attributes. This avoids polluting the path language with XML-specific sigils and keeps the interface consistent: navigate to a node, then ask it for what you need.

**Why the XML parser is data-oriented only** — The parser supports elements, attributes, text, CDATA, and sibling indexing. It deliberately excludes namespaces (prefixes are stripped), DTDs (security risk, rarely needed), processing instructions, comments, mixed content ordering, and schema validation. These exclusions are documented as deliberate design choices. The parser handles config files, API responses, and data feeds. It does not handle HTML, XSLT, or namespace-heavy protocols.

**Why Date is immutable** — Temporal values should not change after creation. `addDays:` returns a new Date rather than mutating. This prevents a class of bugs where shared date references are modified unexpectedly.

**Why no Range type** — The `between:to:` method on Int and the `slice:length:` / `sliceFrom:to:` methods on Array and String cover the common range use cases without introducing a dedicated type. If patterns emerge that demand a Range, it can be added later.

**Why Set exists** — Uniqueness constraints are common enough to warrant a dedicated type rather than asking programmers to manually deduplicate arrays.

**Why Console.prompt: exists** — Reading input typically requires printing a prompt first. Combining both into one call eliminates a pattern that every interactive program would otherwise repeat.

**Why File has both class methods and instance methods** — Quick one-shot operations (`[File readAll:path]`, `[File exists:path]`) don't need a handle. Streaming reads and writes do. Both patterns are available; the programmer picks the one that fits.

**Why Int, Float, Bool, and String are named like classes**  — They are genuine objects that respond to messages, not C primitives with a syntactic veneer. `[42 toString]`, `[3.14 toInt]`, and `["hello" uppercased]` are all valid — message sends on literals work exactly as they do on variables. The uppercase names reflect this: they are types in the object model, indistinguishable from user-defined classes in the way you interact with them. Using lowercase aliases (as C, Java, Swift, and others do for their primitive types) would imply a two-tier type system. Yeet has one tier.

**Why Int, Float, Bool, and String are implemented with value semantics** — Performance. Heap-allocating every integer or boolean would make numeric code unusably slow. Value semantics is an implementation detail of the compiler, not a behavioural distinction. The programmer never sees a pointer, never calls `new`, and never manages memory for these types. The only observable consequence is that they cannot be mutated through an alias — which is rarely needed and covered by `MutableString` for the string case.

**Why YTObject is explicit, not implicit** — An implicit base class injected on every class is a special case — it violates Principle 2. It also prevents the compiler from optimizing pure data classes (no methods, no superclass) into structs, because every class would carry a vtable for the inherited `describe` method. Explicit subclassing means the programmer opts in to the overhead, and classes that don't need it stay lean. The name is a nod to NSObject from Objective-C.

**Why YTObject.describe only reflects non-private properties** — If you marked a property `private`, you had a reason. Debug output should not undermine visibility decisions. The default `describe` shows the public surface of the object. If you need private state in your debug output, override `describe` — that's an explicit choice made inside the class that owns the data.

**Why YTObject provides default reference equality** — Most objects are compared by identity, not by value. Two different Animal objects with the same name are still different animals. The default `equals:` uses reference comparison. Subclasses that represent value-like concepts (scores, coordinates, money) can override to compare by content.

**Why Comparable is a protocol, not a class** — Ordering is a specialized contract. Most classes never need it — sorting typically happens at the database layer, not in application code. Making Comparable a protocol means it's opt-in: you conform when you need ordering, and you pay nothing when you don't. This is the opposite trade-off from YTObject, where debug printing is common enough to warrant a base class with defaults.

**Why Comparable uses compareTo: instead of separate operators** — A single `compareTo:` method that returns an Int is the source of truth. The four comparison operators (`<`, `>`, `<=`, `>=`) are derived mechanically and cannot be overridden independently. This eliminates the class of bugs where `<` and `>` disagree, and means there is exactly one method to implement, test, and reason about.

**Why Exception is named Exception, not YTException** — `YTObject` uses the prefix because "Object" is a generic term a developer might want for their own domain models. "Exception" is specific enough that no one is going to name their business logic class `Exception`. The name says exactly what it is.

**Why Exception guarantees a message property** — Every exception, no matter how specialized, should be printable with a human-readable description. The `message` contract means catch clauses can always log something useful, even when catching the base `Exception` type. Specialized subclasses add domain-specific properties (path, index, line number) but the message is always there.

**Why Exception has no stack trace** — Stack traces are a runtime implementation detail. The exception type hierarchy defines the *contract* — what information is available when you catch an error. Stack trace support can be added as a runtime-populated property in a future version without changing user exception classes or catch clauses.

**Why a small set of standard exceptions** — The stdlib defines only the exceptions it actually throws: `GuardException`, `IndexOutOfBoundsException`, `NullReferenceException`, `HandleClosedException`, `FileNotFoundException`, `FilesystemException`, `ParseException`. These cover the runtime and stdlib surface. User code defines its own exceptions for its own error conditions. A sprawling exception taxonomy that tries to anticipate every possible failure is noise.

---

## 15.N Performance notes (hot paths)

The collection APIs are value types with value semantics, which keeps them simple and safe but
has two cost cliffs worth knowing for code on a hot path (P2-15):

- **A property that returns a collection returns a copy, every read.** Reading a property whose
  type is an `Array`, `Map`, or `Bytes` copies the whole collection on each access, because the
  value is returned by value. In a loop that reads such a property N times you pay N copies — for a
  large collection that is O(n²) overall (measured ≈0.63 ms per read of a 1M-element array). Read
  the property **once** into a local and work from the local inside the loop, rather than reading
  the property on each iteration.

- **`forEach:` is slower than an index loop on large collections.** `[a forEach:@(T)x do:{ … }]`
  calls the closure once per element, and the per-element closure-call overhead dominates for large
  N — about 12× slower than a `repeat`/index loop over the same data (≈8.3 ms vs ≈0.7 ms for 1M
  elements). `forEach:` is the clear, idiomatic choice for ordinary sizes; in a measured hot path
  over a very large collection, prefer an index loop.

Neither is a correctness issue, and for ordinary collection sizes neither is noticeable. `throw` /
`catch` is cheap (≈3.4 µs) and needs no special handling.

---

*Yeet Language — Standard Library Specification — Draft v0.1*