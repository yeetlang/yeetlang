# Yeet Language — Parser-Derived Syntax Reference

*Derived from `lexer.py`, `parser.py`, `resolve_names.py` and `ast_nodes.py`; names revised. Every example marked `yeet` is built by the docs gate (`tests/test_docs_compile.py`).*
*This describes exactly what the compiler accepts. It is not a design document.*

---

## File Structure

A `.yeet` file is a flat sequence of top-level declarations. There are no free functions. Only these are valid at the top level:

```text
import Package.Module: Name, Other;
class Name { ... }
enum Name { ... }
protocol Name { ... }
extend Type+Category { ... }
```

`import` names the types a file uses from a namespace — a folder of the project, a wad, or a platform module (see [Imports and Namespaces](#imports-and-namespaces)); it is terminated by `;`. There is no `include` (removed in imports v0.14): a multi-file program is a project, and every file of it sees only what it imports.

---

## Tokens

### Keywords
```text
class  enum  protocol  extend  const  readonly  computed
private  protected  weak  strong
init  self  super
if  else  match  guard  try  catch  throw
return  break  continue
repeat  until  unchecked  in  as  do  with
import  void
true  false  null
```

A keyword can't name a local, parameter, property or class. It can be a selector
keyword after the first, as in Objective-C: `- (Int) find:(String)n in:(String)s`
and `[finder find:"b" in:text]` are fine.

A local, parameter or property may be named like a C++ keyword that isn't a Yeet
one (`short`, `long`, `char`, `default`, ...); the compiler renames it in the
generated C++.

A name may also be one that the C headers define as a macro — `SIGINT`, `EINTR`, `NAN`,
`INFINITY`, `INT64_MAX`, `M_PI`, `BUFSIZ`, … — in any position: a class, an enum case
(`enum Signal { SIGINT SIGTERM }`), a selector, a property, a parameter or a local. The
build reads the macros its own includes define from the compiler and puts away the ones
the program names, so the name means what the program says and is shown unchanged by
`toString`, crash reports and the debugger (before, such a name reached
the C++ compiler as a number). Four are the exception, because the generated code itself
uses them: `EOF`, `NULL`, `errno` and `STDERR_FILENO` are fine as a local, parameter or
property (renamed in the C++), and are a compile error as a class, enum case or method
name — the error names the word and suggests another.

### Operators
```text
&&   ||                  logical AND, OR
==   !=                  equality
<    >   <=   >=         comparison
+    -   *    /    %     arithmetic (% is the remainder of truncated division: the dividend's sign; [x mod:n] wraps into 0…|n|-1)
++                       String concatenation
!                        logical NOT (prefix)
&    |   ^    ~          bitwise AND, OR, XOR, NOT
<<   >>                  bitwise shift
??                       null coalescing
.?                       null-safe property access
=                        assignment
```

`Int` is a 64-bit signed integer and arithmetic on it is checked: `+ - *` and unary `-` throw an
`Exception` when the result does not fit (no silent wraparound; the one opt-out is the
[`unchecked { }`](#unchecked) block, for code that *means* wrap-around); `/` throws on a
zero divisor and on `INT64_MIN / -1`, and `%` throws on a zero divisor (`INT64_MIN % -1` is `0`,
not a trap); `<<` and `>>` throw on a count outside 0…63. A shift is a bit operation — bits shifted out are dropped (`1 << 63` is the sign
bit), `>>` is arithmetic. `Float` arithmetic is IEEE 754 and never throws.

Arithmetic between an `Int` and a `Float` is a `Float` wherever it sits: `(n + f) / 2` is a
Float division. `Int / Int` is integer division (`7 / 2` is `3`); make either side a Float
for a real quotient.

`++` is the only way to join Strings. `+` is arithmetic and nothing else — `"a" + "b"`, `"n=" + n`
and `s + t` are compile errors that point at `++`. The two operators are kept apart on purpose: a
`+` that joined Strings would read as "objects can be added", and no Yeet type supports operator
overloading. To put a number in a String, `[n toString]` or `$"{n}"`.

Message arguments are type-checked by Yeet. Where a method or initialiser declares a parameter
`Int`, `Float`, `Bool` or `String`, an argument of another of those types is a compile error at the
send — there is no implicit Float→Int truncation, Bool↔Int, or String→Bool. The one implicit
conversion is the widening `Int` → `Float` (`[p moveBy:3]` where `moveBy:` takes a `Float`).
Convert explicitly otherwise: `[x toInt]`, `[x rounded]`, `[s toInt]`, `[n toString]`, `(n != 0)`.

### Punctuation
```text
[ ]    message send
@[ ]   array literal
( )    grouping, parameter types
{ }    block body
< >    protocol list, capture list
.      property access
,      array element separator (inside @[ ]), protocol/capture list separator
:      keyword argument separator, match arm separator
;      statement terminator
?      nullable type modifier
@      closure element binding (@(Type)name); array literal prefix (@[ ... ])
$      interpolated string prefix ($"...{expr}...")
_      wildcard (match arms only)
```

### Literals
```text
42            integer (decimal) — must fit a signed 64-bit Int (INT64_MIN…INT64_MAX);
              a decimal literal that doesn't fit is a compile error (no silent wrap)
0xFF          integer (hex) — a 64-bit two's-complement BIT PATTERN, so the high bit is
              the sign: 0x7FFFFFFFFFFFFFFF is INT64_MAX, 0x8000000000000000 is INT64_MIN,
              0xFFFFFFFFFFFFFFFF is -1. A hex literal above 0xFFFFFFFFFFFFFFFF (64 bits) is
              a compile error. (Use hex when you mean a bit pattern; decimal when you mean a number.)
0o755         integer (octal) and 0b1011 integer (binary) — NUMBERS in 0…INT64_MAX
              (0o755 is 493, 0b1011 is 11); a value above INT64_MAX is a compile error.
              Use 0x for a full-width 64-bit bit pattern (the high bit).
1_000         any integer or float literal may use '_' to group digits (1_000_000,
              0xFF_FF, 0b1111_0000); a '_' must sit between two digits.
3.14          float — dot only parsed as decimal point when followed by a digit
"hello"       string — double-quotes only
              escapes: \n  \t  \r  \\  \"  \xNN  \NNN(octal); any other
              escape (\q) is a compile error
$"hi {name}"  interpolated string — see String Interpolation below
true false    boolean
null          null literal
```

### Identifiers
- A name is letters, digits and `_`, not starting with a digit. There is **one** kind of name:
  `Animal`, `animal`, `WIDTH`, `ID` and `int` are the same token.
- `_` → wildcard token, only valid in match arm patterns

**Case is a convention, not a rule.** By convention a class, enum or protocol is written
`TitleCase` and a local, parameter or property `camelCase`; the compiler neither needs that nor
checks it. `class thing { }` is a class, `const WIDTH = 78;` and `Int ID = 7;` are locals, and
`Window window = [Window init];` declares `window` because the language is case-sensitive, not
because of which letter is capital. (Until a capitalised word was its own token and
the parser read "type" off the first letter: `const WIDTH` was then a type wherever it was
used, could not be captured by a closure, and a lower-case class did not parse.)

### What a name means

Where the grammar wants a type — after `class` / `enum` / `protocol` / `extend`, a superclass,
a conformance list, an import list, a type annotation, `Array#T`, `catch:(T)` — the name is a
type, whatever its spelling. Where it wants a name being declared, it is that.

A **bare name in an expression** (`[x go]`, `x.y`, `x + 1`, an argument) is one of two things,
decided by looking it up:

1. **a value**, if a parameter, local (`Type x`, `const x`, bare `x = …`), closure parameter,
   capture (`with:<x>`, `with:<x as y>`), or the binding of a `catch`, `repeat … as i`, match
   arm or computed setter of that name is **in scope** at that point;
2. otherwise **a type** — a class, enum or protocol the file can see.

Scopes are lexical: a local is in scope from its declaration to the end of its block (its own
initialiser does not see it); a closure adds its parameter and captures; an arm / catch / repeat
binding lives in its body. So **the innermost value binding wins**, silently: after
`const Cols = 3;` the name `Cols` is the constant even if a type `Cols` is imported, and before
that line (and in other blocks) it is still the type. Type positions only ever see types.

A bare name that is neither is one error, with the nearest of each offered:

```text
✖  'Countr' is not declared: this method has no parameter, local or capture of that name, and no type is called 'Countr'.
→  did you mean 'counter', or the type 'Counter'?
```

A type where a value is needed and a value where a type is needed (`n x = …;` with a
local `n`) are errors that say which it is. A type is a value in two places only: as the
receiver of a class-level send or a `Type.NAME` read, and in the type slots of a typed
collection's constructor (`[Array initWithType:T]`, `[Set initWithType:T]`,
`[Map initWithKeys:String withValues:V]`). Anywhere else — an operand (`Thing + 1`), an
argument (`[out writeLine:String]`), an array element, an interpolation slot, an operand
of `??`, or an instance method sent to a built-in type itself (`[String uppercased]`,
`String.length`) — it is a compile error (every position; before, only
operands were checked and the rest failed in the C++ compiler). Since a bare name that is
no value in scope is read as a type, this is also the error a mis-cased local gets
(`Name` for `name`, when a type `Name` exists); its hint says so.

A local, parameter, capture or binding that takes the name of a type the file can see
(`Counter Counter = [Counter init];`, a parameter `(Int)Console`) is legal — the innermost
value binding wins — and gets a **warning**, because from that line on `[Console stdout]`
is sent to the value. Properties are never bare
(`self.x`), and a class constant is named through its class (`Shape.SIDES`).

---

## Classes

```text
class Name { }
class Name : SuperClass { }
class Name <Protocol> { }
class Name <Proto1, Proto2> { }
class Name : SuperClass <Protocol> { }
```

Superclass uses `:`, protocols use `< >`. Superclass must come before protocols. Both are optional.

### Properties

```text
Type name;                 // mutable
Type? name;
Type name = expr;
readonly Type name;        // set exactly once, in every init of this class; never again
readonly Type? name;
const Type name = expr;    // bound at the declaration; never assigned (value types: a class constant)
```

A value-typed `const` (`Int`, `Float`, `Bool`, `String`, `Array`, `Set`, `Map`) is a class constant, read as
`ClassName.NAME` (a bare `NAME` is an error); its type is always written (`const NAME = 4;` is a parse error).
A `const` of an immutable class (every property `readonly`/`const`, each a scalar, `String`, plain enum or another
immutable class) is a class constant as well: one shared object, built on first read. A `const` of any other class
is a per-instance property.
A `const` property requires its value (`const Type name;` is a parse error that points at `readonly`);
a `readonly` property takes none. The compiler checks every initialiser of a class that declares a
readonly property: it must assign the property (`self.name = …`) exactly once on every path, and
nothing else may assign it — not a method, a computed property, an `extend` block, a subclass's
initialiser, a closure, or another reference (`other.name = …`). Such a class must declare an
initialiser, and a subclass of it must reach one of its initialisers from each of its own
(`[super initWith…:]`, or the parent's explicit `- init` when chaining implicitly); `[X init]` on a
class whose readonly properties only `initWith…:` sets is an error. `readonly` is not a local
modifier.

### Computed Properties

```text
computed Type name {
    get { ... }
    set(paramName) { ... }
}
```

Both `get` and `set` are optional individually. `set` receives the new value as `paramName`.

### Visibility Blocks

```text
private { ... }
protected { ... }
```

Any class members inside take that visibility. Blocks cannot be nested.

### Ownership Blocks

```text
weak { ... }
strong { ... }
```

Properties inside are marked weak or strong. Used to override the compiler's automatic ARC inference.

The compiler's guarantee is **no use-after-free, not no leak**. When it cannot
infer which reference in a mutual cycle is the back-reference (an ambiguous
cycle, or one where every edge is `const`/collection/pinned `strong`), it leaves
both references strong and emits a warning rather than risk freeing live memory —
so an un-annotated ambiguous cycle **leaks by design**. Resolve it by marking the
back-reference `weak { }` (or confirming the intent with `strong { }`).

For exact cycle analysis, **type your collections**: an `Array#T` property gives
the compiler a precise owning edge, whereas an untyped `Array` falls back to a
heuristic (it assumes the collection owns its holder, which can over-weaken). So
prefer `Array#Node children;` over `Array children;` when the element is a user
class.

### Methods — Instance

```text
- (ReturnType) name { ... }
- (ReturnType) keyword:(Type)param { ... }
- (ReturnType) kw1:(Type)p1 kw2:(Type)p2 { ... }
```

The return type is always written — `(void)` for a method that returns nothing:

```text
- (void) name { ... }
- (void) keyword:(Type)param { ... }
```

A member with no return type is a parse error (*"method 'name' has no return type. Declare it explicitly — use '(void)' if it returns nothing …"*), with one exception: a constructor, whose selector starts with `init` (`- init…`, see Initialisers), has none.

### Methods — Class (Static)

```text
+ (ReturnType) name { ... }
+ (ReturnType) keyword:(Type)param { ... }
```

### Initialisers

```text
- init { ... }
- initWithFoo:(Type)foo { ... }
- initWithFoo:(Type)foo bar:(Type)bar { ... }
```

Recognised by the method name starting with `init` optionally followed immediately by an uppercase letter (`initWith`, `initBy`, etc). `initialize` and `initiator` are NOT treated as initialisers — they parse as regular methods. An initialiser is always an instance method: `+ init…` is a parse error (it initialises the new instance), and it is the only member written without a return type — a regular method such as `initialize` must declare one.

The compiler auto-generates a no-arg constructor and static factory for any class that does not define `- init` explicitly.

---

## Enums

```text
enum Name {
    CaseName
    CaseName
}
```

Cases have no delimiter between them. Case names are plain identifiers.

### Associated Values

```text
enum Name {
    CaseName: {
        Type fieldName;
        Type fieldName;
    }
    SimpleCaseName
}
```

The associated value block is `caseName: { Type field; ... }` with semicolon-terminated fields. Cases with and without associated values can be mixed freely.

### Enum Methods

```text
enum Name {
    CaseA
    CaseB

    - (ReturnType) methodName { ... }
    + (ReturnType) className { ... }
}
```

Same method syntax as classes.

---

## Protocols

```text
protocol Name {
    - (ReturnType) methodName
    - (ReturnType) keyword:(Type)param
}
```

Method signatures only, no bodies. Only instance methods with explicit return types. No void-shorthand, no initialisers, no class methods, no properties.

---

## Extensions

```text
extend Type+Category {
    - (ReturnType) methodName { ... }
    - (ReturnType) keyword:(Type)param { ... }
    - (void) voidMethod { ... }
}
extend Type+Category <Proto1, Proto2> { ... }     // plus retroactive conformance
```

An `extend` block adds instance methods to an existing type: one of the native types `String`, `Int`, `Float`, `Bool`, `Array`, `Map`, `Set`, or a class the build declares. Every block names a **category** after the type (`extend String+Truncation`); the header is otherwise a class header without the `:` superclass. `<…>` declares conformance to protocols, and the block must then define every method they require.

- Instance methods only, each with its return type (`(void)` included). Class (`+`) methods, initialisers, properties, computed properties and visibility / ownership blocks are parse errors. Inside a method, `self` is the receiver.
- An extension may not shadow a built-in method or property, or a member of the class it extends (compile errors). A namespace adds a selector to a type once: a second one in the same namespace is an error at it. Several `extend` blocks on one type are merged.
- An extension on a class also applies to its subclasses.
- An extension method is sent like any method (`[s isLong]`); a dot form (`s.isLong`) is a compile error, as it is for every method.
- **Visibility:** a file sees the extensions declared in that same file. Any other file's extensions on a type — a sibling in the same folder included — need the category in an import from the namespace that declares them — `import Alice.Strings: String+Truncation;` — where Type is the type the `extend` block names, also when the receiver is a subclass (see [Imports and Namespaces](#imports-and-namespaces)). The standard library declares no extensions.
- **Categories:** every `extend` block names a category — `extend String+Truncation { … }` — and a file imports one with `import Alice.Strings: String+Truncation;`. There is no unnamed `extend Type` and no bare `Type+` import; both are parse errors. The declaration, the import and the file name (`String+Truncation.yeet`, by convention — one category per file, not enforced) read the same. A selector is unique per namespace and type *across* categories (a namespace cannot add `shorten` to String in two categories), so categories change neither dispatch nor generated code. Retroactive conformance (`<Proto>`) is recorded build-wide regardless of category: `extend String+Scoring <Scorable>` makes String conform for every file, not only those that import `String+Scoring`. Importing an unknown category is an error that lists the namespace's real categories on that type.
- **Several namespaces, one selector:** two namespaces (two folders of the app, the app and a wad, or two wads) may each add the same selector to one type. A send reaches the extension declared in the file itself if there is one, else the one the file imports. Two imported ones are an error at the send:

  ```text
  ✖  'shout' is an extension on String from Alice.Strings and Bob.Strings, and this file imports both
  →  import String's extension from only one of them in this file
  ```

  So is a send that could reach several wads' extensions when the file imports none of them (`… and this file imports neither`, with the hint `add it from one of them, e.g. import Alice.Strings: String+Shouting;`).

---

## Statements

All statements end with `;` except block statements (those ending with `}`).

### Variable Declaration

```text
const name = expr;        // immutable, type inferred
const Type name = expr;   // immutable, type explicit
Type name = expr;         // mutable, type explicit
Type name;                // mutable, no initialiser
Type? name = expr;        // nullable, may be assigned null
const Type? name = expr;  // nullable, immutable
name = expr;              // mutable, type inferred (bare assignment form)
```

A declaration is recognised by its shape, not by how its names are spelt: two names in a row
followed by `=` or `;` (`Window window = …;`, `Int ID = 7;`, `thing t;`) — Yeet has no
juxtaposition, a send is bracketed, so nothing else has that shape; `name? name` followed by `=`
or `;` (a ternary has a `:`); and `Array#T name` (`#` appears only in a type). A lone name
followed by `=` is the bare form.

A `const` is bound to its value at its declaration: `const Type name;` with the value assigned later is
a parse error (use a plain `Type name;`).

A local holds `null` only when it is declared `Type?` — a class-typed local as much as
an `Int` or a `String`. `Node n;` with no initialiser is a compile error (give it a value,
or write `Node? n;`), and so is returning a value that may be null from a method whose
return type is not optional.

The same holds for a **property** of a class type: `Node child;` is not optional, so
every initialiser of the class must assign it on every path, or it has a default
(`Node child = [Node init];`), or it is declared `Node? child;`. A class with no
initialiser of its own cannot declare one without a default — the implicit `init` assigns
nothing, so it would be null in every new object (before, it was enough
that something, somewhere in the program, assigned it). A `weak { }` property is the one
exception: it is null until set and again once its target is gone, whatever its type says.

A `Float` local holds a Float. The one implicit conversion, `Int` → `Float`, happens at the
store: after `Float f = 3;` or `f = n;` (an `Int` n), `f / 2` is `1.5` and `$"{f}"` is `"3.0"`
(before, the slot kept the Int and `f / 2` was integer division — the
declared type now decides, as it does for a parameter). There is no implicit truncation the
other way: `Int n = f;` with a `Float` f is a compile error (for locals and
properties as it already was for parameters) — a `Float` goes into an `Int` through `[x toInt]`
or `[x rounded]`.

A condition is a `Bool`. `if (n)`, `until (f)`, `!n`, `n && …` and `n ? a : b` with an `Int` or
`Float` are compile errors: write the comparison you mean, `(n != 0)` or
`(n > 0)`. An optional keeps its presence reading (`if (m)` with `Int? m` is "m is present").
A `Bool` is not a number: `b + 1`, `b < c`, `-b` and `b == 1` are compile errors (`(b ? 1 : 0)`
is the number you may mean); a `Float` has no bits: `f << 1`, `f & 1`, `~f` are compile errors.
Each of these was a runtime type error before; none is a conversion Yeet performs.

A method's, extension method's or closure's parameter is an ordinary binding in its body: it may be reassigned (`n = n + 1;`),
and a `Float` parameter holds a Float whatever it was called with (`[p half:3]` on a
`half:(Float)f` sees `3.0`).

A `Type?` local is read as its value only where it is proven non-null: after a `x != null` /
`x == null` guard on the path, or when it was initialised from something known non-null (a
literal, an `init`, `a ?? b`). A result that MAY be null — a `Map#V` `get:`/`remove:`, a method
or module selector declared `T?` — leaves it nullable, so `[x sel]` is the null-safety error
and `x ?? default`, `[?x sel]` or a guard is required (before, such a local
was wrongly treated as non-null and `x ?? d` dereferenced an empty optional).

### Assignment

```text
name = expr;
self.name = expr;
obj.prop = expr;
obj.a.b = expr;
```

### Conditional

```text
if (expr) { ... }
if (expr) { ... } else { ... }
if (expr) { ... } else if (expr) { ... } else { ... }
```

Conditions are parenthesised. Braces required.

### Guard

```text
// Swift-style: else body runs when condition is false, continues after
guard (expr) else { ... }

// Legacy: throws GuardException on failure
guard (expr);

// Legacy with cleanup and explicit throw
guard (expr) { cleanup } : throw expr;
guard (expr) { cleanup } : throw expr;
```

### Match

```text
match expr {
    TypeName.CaseName : { ... },
    .CaseName : { ... },
    TypeName.CaseName binding : { ... },
    .CaseName binding : { ... },
    literalExpr : { ... },
    _ : { ... }
}
```

- Arm separator is `:`. Arms may be separated by `,` (optional, trailing comma also optional).
- Dot-shorthand (`.CaseName`) is valid when the enum type can be inferred from the match subject.
- `binding` after the case name binds the associated value payload for access via `binding.fieldName`.
- `_` is the wildcard/default arm.
- Enum matches are exhaustiveness-checked — all cases must be covered or a wildcard present.
- Any other match (Int, String, Float, a computed value) must have a wildcard `_` arm — there is no case list to check against, and a value no arm names would otherwise fall through silently. The one exception: a `Bool` match naming both `true` and `false`.
- Arm body: block `{ ... }` or a single statement (no braces).

### Try / Catch

```text
try {
    ...
} catch:(ExceptionType)name {
    ...
}
```

`:` after `catch` is required — keyword-argument style. Multiple catch clauses allowed. No `finally`.

**A catch has a consequence.** A catch clause with an **empty body** is a compile error (since
): it would make the error vanish without a trace. A comment is not a statement, so a
comment-only body is empty too.

```text
try { [api fetch]; } catch:(NetworkException)e { }             // ✖ error: empty body
try { [api fetch]; } catch:(NetworkException)e { ok = false; } // ✓ any statement is a consequence
try { [api fetch]; } catch:(NetworkException)e { throw e; }    // ✓ re-throw
```

```text
✖  this `catch:(NetworkException)e` has an empty body, so a NetworkException thrown in the `try` disappears without a trace. A catch must do something
→  handle it (log e.message, set a flag, return a fallback), or re-throw with `throw e;` — or delete the try/catch to let the error propagate. (YEET_STRICT_CATCH=0 turns this check off for the build.)
```

The body does **not** have to use the error: "it failed, so do this instead" is handling, and
the compiler does not second-guess it. There is no in-source way to mark a catch as
intentionally empty — that would be the silent drop under another spelling. A project that
wants the old behaviour opts out for the whole build with the environment variable
`YEET_STRICT_CATCH=0` (also `false` / `no` / `off`), the same shape as `YEET_STRICT_NULL` and
`YEET_STRICT_LANES`. An *uncaught* throw was never silent — it ends the program with a crash
report — so it is unaffected.

### Repeat

```text
repeat expr { ... }
repeat expr as i { ... }
```

Runs the body `expr` times. With `as i`, `i` is a zero-based index counter.

`match expr {` and `repeat expr {` are the two places an expression is directly followed by a
block. There, a bare `name {` is the name and then the block — never the start of an enum
literal (`Shape { point }`); an enum literal as a subject is written in parentheses,
`match (Shape { point }) { … }`. Inside any `( )` or `[ ]` of the expression the literal is
available as usual. (This is a rule about position, so the parser needs no knowledge of which
names are enums.)

### Until

```text
until (expr) { ... }
```

Runs until `expr` is true (equivalent to `while (!expr)`). Condition parenthesised.

### Unchecked

```text
unchecked { ... }
```

A block in which `Int` arithmetic **wraps** instead of throwing: `+ - *` and unary `-` wrap in
two's complement (`INT64_MAX + 1` is `INT64_MIN`, `-INT64_MIN` is `INT64_MIN`), and `<< >>` mask
their count to 0…63 (`1 << 64` is `1`). `/` and `%` are unchanged — their checks are for traps
(a zero divisor, and `INT64_MIN / -1` for `/`; `INT64_MIN % -1` is `0`), not overflow — and so is everything that is not `Int`
arithmetic. The block is lexical: it is a C++ scope, it nests, and a method called from inside it
keeps its own checked arithmetic.

This is a **semantic** opt-out, not a performance mode. The overflow check is one predictable
branch and is not where time goes; write `unchecked` only around code that is *designed* around
wrap-around — hashes, checksums, PRNGs, some cryptography — where a throw would be the wrong
answer, not a slow one. Equivalent to C#'s `unchecked` and to writing Rust's `wrapping_add`
by name.

```yeet
- (Int) fnv1a:(Bytes)data {
    Int h = -3750763034362895579;          // FNV offset basis, as a signed 64-bit value
    unchecked {
        repeat [data count] as i { h = (h ^ [data byteAt:i]) * 1099511628211; }
    }
    return h;
}
```

### Jump Statements

```text
return;
return expr;
throw expr;
break;
break label;
continue;
```

---

## Expressions

### Operator Precedence (highest to lowest)

| Level | Operators |
|---|---|
| 1 | `!`  `~`  `-` (unary prefix) |
| 2 | `.prop`  `.?prop` (prefix) |
| 3 | `*`  `/`  `%` |
| 4 | `+`  `-` |
| 5 | `++` (concatenation) |
| 6 | `<<`  `>>` |
| 7 | `==`  `!=`  `<`  `>`  `<=`  `>=` |
| 8 | `&` (bitwise AND) |
| 9 | `^` (bitwise XOR) |
| 10 | `|` (bitwise OR) |
| 11 | `&&` (logical AND) |
| 12 | `||` (logical OR) |
| 13 | `??` (null coalescing; right-associative) |
| 14 | `? :` (conditional — lowest) |

`??` chains from the right: `a ?? b ?? c` is `a ?? (b ?? c)` — the first of them that is
present, else `c`. A prefix
operator may follow another: `!!flag`, `~~bits`, `- -n`, `-~n`.

A comparison binds tighter than the bitwise operators, as in C: `flags & mask == 0` is
`flags & (mask == 0)`, which is an error (a Bool is not a bitwise operand). Write
`(flags & mask) == 0`. `++` binds looser than `+` and `-`: `"n=" ++ a + b` is `"n=" ++ (a + b)`.

### Message Sends

```text
[receiver message]
[receiver keyword:arg]
[receiver kw1:arg1 kw2:arg2]
[TypeName message]
[TypeName keyword:arg]
[[inner message] outer:arg]
```

Always bracket-delimited. A message send never uses commas to separate arguments — multiple arguments are supplied through additional `keyword:` labels. Commas appear only inside an array literal `@[ ... ]` (below), never inside a bare `[ ... ]`.

**A method is sent; a property is read with a dot.** `obj.name` reads a stored field or a
`computed` property and nothing else. A method — of your class, an extension, or a platform
type, including one that takes no argument and only reports something (`count`, `length`,
`isEmpty`, `keys`, `exitCode`) — is sent: `[xs count]`, `[?resp ok]`. Its dot form is a
compile error whose hint is the send:

```text
Int n = xs.count;      // ✖ 'count' is a method of 'Array', not a property: a method is sent, not read with a dot
Int n = [xs count];    // ✔
```

`yeet migrate` rewrites the dot forms of earlier code. Bytes and MemoryMap report their size
as `count`, like the collections; `length` is a String's (and a MutableString's).

### Array Literals

Array literals are written with a leading `@`. The `@` is required: a bare `[ ... ]` — even empty or single-element — is parsed as a message send, and is a compile error wherever an array is expected.

```text
@[]                  // empty
@[expr]              // single element
@[expr, expr, expr]  // multiple elements
```

Elements are comma-separated. A selector that takes an array argument (for example `appendAll:`) receives it as `@[ ... ]`:

```text
[list appendAll:@[a, b]]
```

### String Interpolation

An interpolated string is a normal string literal prefixed with `$`. Inside it, `{ expr }` embeds the value of a single expression, stringified at its static type. A slot stringifies `Int`, `Float`, `Bool`, `String`, enums, and optionals of those (`null` for an absent one) — never an object or a collection: `$"{obj}"` is a compile error naming the type, and the conversion is written in the slot (`$"{[obj toString]}"`), so no method ever runs *implicitly* inside a literal and a reader can see every call. The slots are resolved by the compiler: a `{…}` inside a String that arrives at run time (input, a file, an environment variable) is text, never evaluated — there is no runtime template facility in Yeet. An interpolated string is a `String` to the type checker like any other literal.

```text
$"total: {count}"
$"pos {p.x},{p.y}"
$"hex {[color hex]}"        // any expression, including a message send
```

- Each `{ ... }` slot holds exactly one expression, which may itself contain a string literal (`$"got {[list contains:"x"]}"`).
- `{{` and `}}` produce literal `{` and `}`.
- The result is an ordinary `String`. Interpolation is the string-formatting mechanism (the older positional `formatWith:` was removed).

### Null Safety

```text
obj.?property     // null-safe read — short-circuits to null if obj is null
expr ?? default   // returns default if expr is null
```

`.?` reads what a dot reads on that type — a stored field or a computed property
(through its getter) — and a null receiver short-circuits before either runs. A
method has no dot form, so none has a `.?` form either, even one that takes no
argument: `[?recv sel]` is the nil-guarded send. It is skipped (yielding null) when
the receiver is null, so its result is a `T?`.

**An optional in a boolean position reads presence**: `if (maybe)` is true when
`maybe` is non-null, whatever it holds. The one type where that reading and the
value reading differ is `Bool?`, so a `Bool?` is **not allowed** where a Bool is
read — an `if` / `until` / ternary condition, or an operand of `!`, `&&`, `||`:

```text
if (![?tree hasKey:"k"]) { … }       // ✖ error: the operand of `!` reads a 'Bool?' as a Bool
if (!([?tree hasKey:"k"] ?? false))  // ✓ the Bool's value (absent counts as false)
if ([?tree hasKey:"k"] == null)      // ✓ presence, said explicitly
```

Coalesce it (`?? false`, `?? true`) to read the value, or compare with `null` to
test presence. Every other optional type keeps its presence truthiness.

**An optional never takes part in arithmetic, a shift, a bitwise operation, `++`, or an
ordering comparison** (`< > <= >=`): `a + 1`, `-a`, `f - 1.5`, `a > 2` with an `Int? a` /
`Float? f` are compile errors that name the operand and show the two ways to get a value.
`==`/`!=` are allowed (`a == 3` is "present and equal to 3"; `a == null` is the presence
test), and so is `??`. **Narrowing** proves a local non-null inside the region the test
protects: `if (a != null) { … }`, `if (a) { … }` (presence), `guard (a != null) else { … }`
and `if (a == null) { return; }` for the rest of the block; the right operand of `&&` after
a null check on the left (`a != null && a > 2`), the right operand of `||` after `a == null`,
each branch of a ternary, and the body of an `until` whose condition fails while `a` is
present (`until (a == null || a > 9) { a = a + 1; }`). Narrowing is lexical and ends with
the block — after the `if`, `a` is an optional again.

### Enum Case Access and Construction

Simple case (no associated values) — dot access:
```text
EnumName.CaseName
```

A native module's enum (listed in the module's interface as `enum Name { Case, … }` — `LogLevel`,
`BrokerOverflow`, `UIEventType`) is spelt the same way, with the module's own case names:
`LogLevel.Info`, `BrokerOverflow.DropOldest`. It is a value: a parameter, local or property of the
enum type holds it directly, and `==`/`<` compare cases. There is no message form (`[LogLevel info]`
is an error that names the dot spelling), and an unknown case is an error that lists the cases.

Associated-value case construction — object literal style:
<!-- yeet-decls: enum Shape { circle: { Float radius; } rectangle: { Float width; Float height; } point } -->
```yeet
const r = Shape { rectangle: { width: 4.0, height: 3.0 } };
const c = Shape { circle: { radius: 5.0 } };
const p = Shape { point };
```

The outer braces delimit the enum literal. The case name comes first. For associated-value cases, a nested block provides named fields in any order — the compiler maps them to declaration order. All fields are required; omitting any is a compile error.

Simple cases (no associated values) use the case name alone with no inner block.

Full example:
```yeet
enum Shape {
    circle: { Float radius; }
    rectangle: { Float width; Float height; }
    point
}

const c = Shape { circle: { radius: 5.0 } };
const r = Shape { rectangle: { width: 4.0, height: 3.0 } };
const p = Shape { point };
```

Associated-value cases are destructured via `match` — there is no other way to access their fields.
An enum that has such a case has no `==` (or ordering): comparing two of its values is a compile
error that points at `match`. A bare-case enum compares with `==`, `!=` and `<`.

An enum literal is a value of its enum: `const s = Shape { point };` types `s` as `Shape`, so
`match s { .point : … }` knows its enum. A match with `.case` arms whose subject is not known to
be an enum is a compile error.

### Type Construction

```text
[TypeName init]
[TypeName initWithFoo:val]
[Int: 42]             // explicit box — rarely needed
[String: "hello"]
```

### self and super

```text
self                  // current instance in - method; current class in + method
self.property         // read     (- methods only)
self.property = val   // write    (- methods only)
[self method]         // dispatches polymorphically — through instance for -, through class for +
[self keyword:arg]

[super method]        // static dispatch to parent — super only valid as message receiver
```

`self` inside a closure body resolves through the enclosing lexical scope. In a `-` method, that's the enclosing instance; in a `+` method, the enclosing class; in a top-level static context, `self` has no meaning.

**Handing `self` out.** `return self;`, `other.owner = self;`, `[k take:self]` (any message argument — a
program method's or a module's, e.g. `[BackgroundTimer cancel:self]`) and `with:<self as me>` all hand out a
shared owner of the current object — except inside an initialiser, where no owner exists yet and `self`
may not be passed on.

---

## Closures

Closures are blocks introduced by `@` binding syntax. Their shape is uniform across immediate-execution contexts (e.g., `forEach:`, `map:`, `sortedBy:compare:`) and deferred contexts (e.g., UI event handlers).

```text
[collection forEach:@(Type)elem do:{
    // elem is the current element
}]

// a capture may lead with an ownership qualifier: `[weak|copy] name [as alias]`.
// the enclosing object is captured under a name of its own (`self as name`), a strong owner;
// `weak self as name` holds it weakly and `name` is NULLABLE in the body (`[?name sel]`,
// `name != null`): null once the object is gone.
// `copy name` captures a detached snapshot — reads stay local, no cross-lane hop (D21):
// value types, and natives that declare a deep copy (e.g. DataTree). `[svc run:@with:<copy cfg> do:{…}]`.
// a bare `self` in the capture list is a parse error
[collection forEach:@(Type)elem with:<varA, self as owner> do:{
    [owner doSomething:varA];
}]

[collection sortedBy:@(Type)a compare:(Type)b do:{
    return a < b;    // a less-than comparator: true when a sorts before b
}]
```

- **A closure argument begins with `@`.** Its two spellings are `@(Type)name [with:<...>] do:{ ... }`
  (a bound parameter) and `@with:<...> do:{ ... }` (nothing to bind — a bare `Do` value, a
  Coordinator's `register:usingInvocation:`, `OS after:do:`, `ControlBus offload:`). The `do:` belongs
  to the closure, not to the selector — `[c executeThen:@(InvocationResultSet)r do:{ ... }]` is the
  selector `executeThen:` — which is why one send carries one closure. A bare `{ ... }` after a
  keyword (`[self didThrow:{... }]`) is a **parse error**; write
  `[self didThrow:@with:<> do:{ ... }]`.
- `@(Type)name` binds the element parameter. Type and name are required.
- **The body is a block.** A closure argument ends with `do:{ ... }` (or `async:{ ... }`),
  and a value is given back with `return`: `[xs map:@(Int)x do:{ return x * 2; }]`. Anything
  else after the closure's `do:` — `do:5`, `do:x * 2`, `do:[self save]` — is a parse error
  that shows the block form, and so is a closure with no `do:` at all (
  before, `[xs forEach:@(Int)x do:[self save]]` compiled to a closure that ran nothing).
- `with:<...>` is the explicit capture list. Comma-separated, angle-bracket delimited; `@with:<>` is
  the empty list.
- `self` in the capture list injects the enclosing self into the closure. The compiler may auto-inject `self` when the body references it without an explicit capture (since v0.37).
- `do:{ ... }` provides the body.
- A closure sees only its parameters, what it lists in `with:<...>`, the locals it declares, and
  `self`. Using a local or parameter of the enclosing method that it doesn't capture is a compile
  error, whether it reads it or assigns it with `name = expr;`:

  ```text
  String out = "none";
  [xs forEach:@(String)s do:{ out = s; }];              // error: add with:<out>
  [xs forEach:@(String)s with:<out> do:{ out = s; }];   // ok: assigns the enclosing out
  ```

  Every name in `with:<...>` must be a local or parameter of the enclosing scope. A nested
  closure can capture only what its enclosing closure can see.
- Two-parameter closures use `@(Type)a compare:(Type)b` or `@(Type)elem ancestors:(Type)anc`.

### Closures bound into EventHandler objects

A closure used as a UI event handler is wrapped in an `EventHandler` instance and becomes first-class — assignable to a variable, passable as an argument, shareable across widgets.

<!-- yeet-decls: class Doc { - (void) save { } } -->
<!-- yeet-setup: Doc doc = [Doc init]; Button btnSave = [Button init]; Button menuSave = [Button init]; -->
```yeet
EventHandler save = [EventHandler initWithClosure:@(UIEvent)ev with:<doc> do:{
    [doc save];
}];

[btnSave  onClick:save];   // same handler on multiple widgets
[menuSave onClick:save];
```

The inline form `[btn onClick:@(UIEvent)ev do:{...}]` is sugar for `[btn setOnClick:[EventHandler initWithClosure:@(UIEvent)ev do:{...}]]`. `[btn onClick:null]` clears the handler. The same three forms — a `do:{}` closure, an `EventHandler` value, or `null` — are the only valid arguments to every `on<Event>:` selector and to a window's `onKey:` (`[win onKey:null]` clears its key handlers); anything else, such as a literal, is a compile error.

---

## Type Annotations

```text
TypeName       // non-nullable
TypeName?      // nullable
void           // return type only — not valid for properties or variables
```

A type name is any name (`TitleCase` by convention; see [Identifiers](#identifiers)). No generic parameters in syntax (`Array<Int>` is not valid).

### Collections of related types

A typed collection names its element after `#`: `Array#Dog`, `Set#Dog`, `Map#Dog` (a Map
names its value type). A collection that mixes related classes is typed by a **protocol** they
share, not by their base class:

```text
Array#Dog dogs = …;
Array#Speaks all = dogs;    // OK: Dog conforms to Speaks; the array is copied
Array#Animal pets = dogs;   // refused, even though Dog is an Animal
```

Where a collection of a class is used as a collection of a protocol the class conforms to — at a
declaration, an argument or a return — it is converted by copying, element by element, keeping
the order (and a Set's membership). The same holds for `Set#` and `Map#`. A collection of a
subclass is never a collection of its base class; `yeet check` refuses it.

A closure's element binding names a type one element can be held as: its own type, a protocol
its class conforms to, a base class, or `Float` for an `Int`. Over an `Array#Dog`,
`@(Dog)d`, `@(Speaks)s` and `@(Animal)a` are fine; `@(String)x` is refused.

---

## Imports and Namespaces

```text
import Shop.Backend.Primary: Client, Auth;              // a namespace of this project (a folder under src/)
import Yeet.Graphics.UI: Window, Button, Label;      // a platform module's path: names
import Yeet.Foundation: File, Date;                  // a platform package: each name from its module
import Yeet.Graphics.Theme: ThemeRegistry as Themes; // alias (the file sees Themes, not ThemeRegistry)
import Alice.Charts.Render: Canvas;                  // a wad's namespace
import Alice.Strings: String+Truncation;             // one category of a namespace's String extensions
```

### Three units

| Unit | What it is | What it controls |
|---|---|---|
| **file** | one `.yeet` file | **visibility** — what names are in scope |
| **namespace** | one folder under `src/` (or `tests/`) | **naming** — the dotted name every type in it carries |
| **package** | one project: `yeet.json`, `src/`, `tests/` | **distribution** — versioning, publishing, dependencies |

- **A file sees exactly**: the prelude, the types it declares itself, and what it imports.
  Nothing else — not a file in another folder, and **not a sibling in its own folder**. Every
  cross-file name is imported, by name, from the namespace that declares it.
- **Every folder under `src/` is a namespace.** A file's namespace is the project's root
  namespace (`yeet.json`'s `namespace`) plus its folder path under `src/`, as dotted segments;
  the file name is not part of it. Every folder segment is a capitalised identifier
  (`[A-Z][A-Za-z0-9]*`); `src/backend/` is a build error. Files directly in `src/`, and the entry
  file at the project root, belong to the root namespace. Non-`.yeet` files under `src/` are
  ignored. `tests/` mirrors `src/` and is built only under `yeet test`.

  ```text
  yeet.json                       "namespace": "Shop"
  main.yeet                       namespace Shop
  src/App.yeet                    namespace Shop
  src/Backend/Primary/Client.yeet      namespace Shop.Backend.Primary      → ::Shop::Backend::Primary::Client
  src/Backend/Secondary/Client.yeet        namespace Shop.Backend.Secondary        → ::Shop::Backend::Secondary::Client
  tests/Backend/PrimaryTests.yeet      namespace Shop.Backend (yeet test only)
  ```
- **The root is declared, not located.** `yeet.json`'s `namespace` is the authoritative root of
  the package, wherever it sits on disk. An app may use any root but bare `Yeet` (reserved for
  the platform: first-party apps root at `Yeet.CLI`, `Yeet.Lexer`, …); a wad's root is
  `Author.Package`. A root must not be a platform module's path either.
- **A single-file script** (no `yeet.json`) is its own package: its root is the capitalised
  stem of its file name (`main.yeet` → `Main`), or `Main` when that isn't a capitalised
  identifier or would shadow a platform type. A multi-file program is a project.
- **Namespace nesting is naming only.** `Shop` and `Shop.Backend` are unrelated for scope. A name
  is imported from exactly the namespace that declares it: `import Shop: Client;` does not find
  a `Client` declared in `Shop.Backend.Primary` (the error says where it is). Only a platform
  **package** path expands over its modules (`import Yeet.Foundation: File, Date;`).

A missing import is a compile error whose hint is the line to add, computed from the build:

```text
✖  'Client' is not imported
→  add: import Shop.Backend.Primary: Client;
```

- **Prelude** (no import): exactly the 34 names `Yeet.Core` exports — `String`, `Int`, `Float`, `Bool`,
  `Array`, `Map`, `Set`, `Bytes`, `Entry`, `Math`, `Console`, `ConsoleStream`, `ConsoleInputStream`,
  `Stream`, `MutableString`, `StringBuilder`, `Match`, `MatchResult`, `MouseEvent`, `Payload`, `TypeRef`, `Equatable`,
  `YTObject`, `Invocation` (the owner of a closure that has no other owner: what self is inside a
  bare block value, OS after:do: and ControlBus offload: — and the unit a Coordinator runs),
  `InvocationResult` and `InvocationResultSet` (what a Coordinator's join delivers), and `Exception` with the core exceptions (`FileNotFoundException`, `FilesystemException`,
  `GuardException`, `HandleClosedException`, `IndexOutOfBoundsException`, `NullReferenceException`,
  `ParseException`). Under `yeet test`, `Yeet.Testing` (`YeetTest`, …) is in the prelude too.
- **Imports are per file** and never transitive: importing a namespace gives the names listed,
  never what that namespace itself imports. Names are separated by commas, an alias applies to
  the whole file, and listing a name twice or importing a name the file itself declares is an
  error (rename with `as`). Importing from your own namespace is normal — you name the
  namespace you are in.
- There is no wildcard. `import Shop.Backend;` (no list) is an error, and so are the old module
  forms (`import UI;`, `import UI: Window;`); `yeet migrate` rewrites old sources.
- **Import cycles** between files and namespaces of one package are allowed: an import is a
  visibility statement, not a load order. Dependency cycles between packages (wads) are an error.
- **Shadowing the prelude**: a namespace may declare a type named like a prelude type. The files
  that import it use it, and the declaration gets a warning:

  ```text
  warning: src/Math.yeet:1: 'Math' shadows the prelude type Math (Yeet.Core) — files that import it from this namespace use this type; rename it if that's not intended.
  ```

  Every other file keeps the prelude's. An alias can't hide a prelude name
  (`import Alice.Calc: Calculator as Math;` is an error).
- **One name in several namespaces**: two namespaces may each declare a type of one name (two
  back-ends each with a `Client`), and each file uses the one it imports. Only a file that
  juxtaposes both aliases:

  ```text
  import Shop.Backend.Primary: Client as PrimaryClient;
  import Shop.Backend.Secondary:   Client as SecondaryClient;
  ```

  A file that declares a name and imports another namespace's under the same name is an error:

  ```text
  ✖  'Chart' is declared in this file and also imported from Alice.Charts
  →  rename the import with `as`, e.g. Chart as ImportedChart
  ```
- **Extensions** (`Type+Category`): a method another file adds to a type (see
  [Extensions](#extensions)) is visible only with that category, `Type+Category`, in an import
  from the namespace that declares it. There is no bare `Type+` — every extensions entry names a
  category. Sending one without the import is an error at the send, hinting the entry to add:

  ```text
  ✖  'shout' is an extension on String from Alice.Strings, which this file doesn't import
  →  add: import Alice.Strings: String+Shouting;
  ```

  `Type+Category` binds no name (a file that names the type imports it as well), takes no alias,
  and must name a category the namespace declares on the type. The standard library, extern
  modules and `Yeet.Core` declare no extensions, so `Type+Category` from them is an error. A wad
  can't use its app's extensions.
- **Unused imports**: an entry the file doesn't use is a warning, and an error in a release
  build (`yeet release`, or `--release` on `build` / `run`). One report per import statement:

  ```text
  warning: main.yeet:1: 'Button' is imported but not used (an error in a release build) — write: import Yeet.Graphics.UI: Window;
  ```

  A name is used when the file writes it (or its alias) as a type; a `Type+Category` when the
  file sends one of that category's extensions. Calling methods on a value whose type the file
  never names needs no import. `yeet migrate` adds missing imports and `Type+Category` entries
  and removes unused entries.

### Wads (dependencies)

A wad is a package another package depends on: the same shape as an app (`yeet.json`, `src/`,
`tests/`), published to a git repository, its root `Author.Package`. `yeet wad load` resolves the
whole dependency graph — direct and transitive — into the app's single `vendor/`, **flat**, one
version per namespace, each wad at a dotted slot named after its root:

```text
vendor/remote/Alice.Charts/      fetched           root read from ITS yeet.json, not the slot's name
vendor/remote/Bob.Util/          a transitive dependency sits alongside, never nested
vendor/local/Carol.Dev/          hand-placed or linked
```

`yeet.json` declares each dependency with a source and either a SemVer **range** or an exact **ref**:

```jsonc
"wad": { "dependencies": {
  "Alice.Charts": { "source": "git+https://…", "version": "^1.2" },
  "Bob.Util":     { "source": "git+https://…", "ref": "v0.4.1" }
} }
```

Ranges: `^X.Y[.Z]` (same major; for `0.x`, same minor), `~X.Y[.Z]` (same minor), exact `X.Y.Z`;
a bare `X.Y` reads as `^X.Y.0`. Published versions are the repository's `vX.Y.Z` tags. The
resolver picks, per namespace, the highest version satisfying every requirer; none satisfying
all is an error naming the requirers. `yeet.lock` pins the result (version, commit, hash,
requirers). Two incompatible majors are made to coexist by the wad author baking the major into
the namespace (`Alice.Charts.V2`).

### Platform modules

Modules, by package:

| Package | Modules |
|---|---|
| `Yeet.Foundation` | `ControlBus`, `Crypto`, `Data`, `EventLoop`, `Geometry`, `Logging`, `Observe`, `OS`, `Reflect`, `Stream`, `Thread`, `Time`, `Timer` |
| `Yeet.Net` | `HTTP`, `OTLP`, `Sockets`, `WebSocket` |
| `Yeet.Database` | `MySQL`, `SQLite` |
| `Yeet.Graphics` | `Bitmap`, `Render`, `RichText`, `Theme`, `UI` |
| `Yeet.Hardware` | `GPIO`, `I2C`, `SPI`, `Serial`, `USB` |
| `Yeet.Media` | `Audio`, `MIDI` |
| `Yeet.System` | `DBus`, `FFI`, `Memory`, `Sandbox` |
| `Yeet` | `Testing` (`Yeet.Testing`) |

A module's full path is package + module, e.g. `Yeet.Net.Sockets`. A platform built
without a module (no manifest) reports "module … not found in this platform build". A native
module takes its identity from its manifest's `path`; a Yeet namespace from its folder. The two
never collide: a project's `extern/` manifest path must not equal one of its `src/` namespaces.

---

## Stale Artefacts in the AST

These exist in `ast_nodes.py` but are never produced by the parser or consumed by the codegen:

| Node / Field | What it was | Status |
|---|---|---|
*None tracked.*
