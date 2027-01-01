# Native Modules in Wads — a Guide for Authors

A wad can ship **native modules**: C and C++ code that Yeet programs use as ordinary Yeet types. This guide writes one, `Bob.Gizmo.Counter` in the wad `Bob.Gizmo`, generates its interface, uses it from the wad's own code and tests, checks it, uses it from an app and publishes the wad. An app can ship native modules of its own the same way (§9). Every file below is complete, and every output is what the command printed (paths shortened, long reports cut where marked `…`).

The rules a native module follows are the **native wad contract**, [`yeet_native_wad_contract.md`](yeet_native_wad_contract.md) (R0–R8); this guide says what they ask of a wad's author and what checks them. The stdlib and `platform/extern` follow the same rules, checked by the same tools. Serial (`platform/modules/Yeet.Hardware.Serial`, a platform module: a wad of native modules only that the platform hosts, design v0.1) is the first-party reference, and the test wad `Alice.Native` (`platform/transpiler/tests/native_wad`) a third-party one.

## 1. The files

```
bob-gizmo/                              the wad Bob.Gizmo
  yeet.json
  src/Gizmo.yeet                        its Yeet code, which uses its native module
  tests/CounterTests.yeet               its tests
  tests/GizmoTests.yeet
  extern/                               its native modules
    bob_gizmo_counter.h                 Bob.Gizmo.Counter: its C ABI and its C++ view
    bob_gizmo_counter.cpp               the C ABI's implementation
    manifests/counter.manifest.json     what Yeet sees, and how each send becomes C++
    interfaces/Bob.Gizmo.yeeti          the wad's Yeet surface, generated from the manifests
```

`yeet.json`:

```json
{
  "name": "gizmo",
  "namespace": "Bob.Gizmo",
  "version": "0.1.0"
}
```

`yeet new lib Bob.Gizmo` scaffolds a wad (`yeet.json`, `src/`, `tests/`); its native modules go in `extern/`. There is no module list: each manifest in `extern/manifests/` is a native module, and it names the module's files. A build loads the `extern/` of its own project and of each wad the program uses, and compiles the native modules the program imports into it, with or without the SDK; a wad's native code is never part of the SDK. A module path provided twice in one build stops it.

## 2. Names come from the module's path (R1)

The module's path is `Bob.Gizmo.Counter`. It is under the wad's namespace (the namespace plus at least one segment), every segment is a capitalised identifier (`[A-Z][A-Za-z0-9]*`), and the author `Yeet` is reserved for first-party code. Every other name is derived from the path:

| | Rule | `Bob.Gizmo.Counter` |
|---|---|---|
| Import | the path | `import Bob.Gizmo.Counter: Counter;` |
| Manifest `module` and `path` | the path | `Bob.Gizmo.Counter` |
| C++ namespace | the segments, joined with `::` | `::Bob::Gizmo::Counter` |
| C ABI prefix | lowercased, joined with `_`, plus `_` | `bob_gizmo_counter_` |
| Macro prefix | uppercased, joined with `_`, plus `_` | `BOB_GIZMO_COUNTER_` |
| Header and source | lowercased, joined with `_` | `bob_gizmo_counter.h`, `bob_gizmo_counter.cpp` |
| Further files | `<base>_<part>` | `bob_gizmo_counter_<part>.h`, `.cpp` |
| Library | the same | `bob_gizmo_counter` |

Each name the module exports to Yeet is a C++ type of the same name in its namespace (R0): Yeet's `Counter` is `::Bob::Gizmo::Counter::Counter`. Helpers without a Yeet name are fine, inside the namespace.

An exported name belongs to one module among all those a build loads, the stdlib's, every platform module's, `Yeet.Testing`'s and every wad's: a native module can't export `Mutex`, which `Yeet.Foundation.Thread` does. The build stops on it (`'Mutex' is exported by both Yeet.Foundation.Thread and Bob.Gizmo.Counter`), and `yeet wad check` reports it (`R0.unique`). Types declared in Yeet source may share a name across modules (imports design D13).

## 3. The header: a C ABI and a C++ view (R2, R3)

```cpp
// bob_gizmo_counter.h — Bob.Gizmo.Counter, a native module of the wad Bob.Gizmo.
#pragma once

#include "yeet_core.h"      // ::Yeet::Core::NativeHandle, HandleClosedException
#include <cstdint>

// The C ABI (R2): fixed-width types and opaque pointers, and nothing throws.
extern "C" {
    void*   bob_gizmo_counter_open(void);              // a new counter, or nullptr
    int64_t bob_gizmo_counter_add(void* counter, int64_t n);
    int64_t bob_gizmo_counter_total(void* counter);
    void    bob_gizmo_counter_close(void* counter);    // the release function (R5)
}

namespace Bob {
namespace Gizmo {
namespace Counter {

// The C++ view (R2): Yeet's Counter, a handle (R5). Copies share one counter,
// released at close or with the last copy; anything else on a closed counter
// throws HandleClosedException (raw() does).
class Counter : public ::Yeet::Core::NativeHandle {
public:
    using ::Yeet::Core::NativeHandle::NativeHandle;

    static Counter open() { return Counter(bob_gizmo_counter_open(), &bob_gizmo_counter_close); }

    int64_t add(int64_t n) { return bob_gizmo_counter_add(raw("Counter"), n); }
    int64_t total()        { return bob_gizmo_counter_total(raw("Counter")); }
};

}  // namespace Counter
}  // namespace Gizmo
}  // namespace Bob
```

- **The C ABI is the boundary** (R2): `extern "C"`, every function with the module's C prefix, and only fixed-width integers, `double`, `const char*` (UTF-8), a buffer and its length, and opaque `void*` handles. No C++ type and no exception crosses it.
- **The C++ view** is the only code that converts to Yeet's types, and the only code that throws (Yeet's exceptions, never a native one). It lives in the module's namespace and adds nothing outside it. Yeet's `Int` is `int64_t` in C++, `Float` is `double`, `Bool` is `bool` and `String` is `::std::string`; a type a manifest declares is spelt as its `types` entry says (§4).
- **Header hygiene** (R3): `#pragma once`; the header compiles on its own after Core's (`yeet_core.h`); no `using namespace` at namespace scope; every macro carries the module's macro prefix; another module's header is included by its R1 name, and its names are written in full (`::Yeet::Core::NativeHandle`).

The source implements the C ABI:

```cpp
// bob_gizmo_counter.cpp — the C ABI of Bob.Gizmo.Counter.
#include "bob_gizmo_counter.h"

#include <new>

extern "C" {

void* bob_gizmo_counter_open(void) { return new (::std::nothrow) int64_t(0); }

int64_t bob_gizmo_counter_add(void* counter, int64_t n) {
    int64_t* total = static_cast<int64_t*>(counter);
    return total ? (*total += n) : 0;
}

int64_t bob_gizmo_counter_total(void* counter) {
    return counter ? *static_cast<int64_t*>(counter) : 0;
}

void bob_gizmo_counter_close(void* counter) {   // takes nullptr, never throws
    delete static_cast<int64_t*>(counter);
}

}  // extern "C"
```

### Handles (R5)

`Counter` holds a native resource, so it is a **handle**: a class deriving from Core's `NativeHandle`, which does the lifetime work. Copying a handle shares the resource. The release function runs exactly once: at `close`, or when the last copy goes away, whichever comes first. `close` is optional and harmless twice; `isOpen` and the bool conversion ask without using the resource. Each operation takes the pointer through `raw("Counter")`, which throws `HandleClosedException` once the handle is closed. A handle made from `nullptr` is closed, so an open that fails returns a closed handle.

The release function (`bob_gizmo_counter_close`) must accept `nullptr`, must never throw, and may run on any thread, since the last copy can go away on one. A handle must not hold references back to Yeet objects (reference counting can't reclaim a cycle); a callback target is held weakly.

A type that isn't a resource takes one of the other forms (contract R4, "Forms"): `value`, copyable data with no resource behind it, never a pointer; or `ptr`, an object held by `::std::shared_ptr`.

### Lane kinds (R7)

Every `ptr`-form type says how an instance behaves when it crosses a lane, in one `///` line directly above
the class (a doc directive, not a macro — the class line stays plain):

```cpp
/// @lane handle          // one owner at a time: a socket, a file, a device; moved when captured across lanes
class Port { … };
/// @lane service         // callable from any lane — the C++ locks, is atomic, or posts to the owner's lane
/// @lane data            // an actor: home-laned like a Yeet class (tells queue, asks park)
/// @lane record          // immutable after construction: read from anywhere
```

On a `handle` or `data` class, a member the C++ makes safe from any lane says so itself — `/// @lane service`
above the member (a `Socket`'s `writeString:`, which posts to the reactor that owns the fd; its counters,
which are atomic). `gen_manifest.py` harvests both into the manifest (`types.<T>.lane_kind`; `lane_kind` on
the selector or property), and the line never reaches a description. An unmarked `ptr` type fails `yeet wad
check` (`R7.lane`); a kind the C++ doesn't bear out fails it too (L1 reads the member bodies: a `service`
member must lock, be atomic or post; a `record` has no non-const public member; a `handle` owns a descriptor
or a native context). When the rule cannot see why a member is safe, say so where it is: `// @lane-ok: <why>`
on the class or member — a reviewed comment, echoed in the gate's report. Application authors never see the
kinds; they are a module author's assertion about C++ (`platform/docs/HOMELANE-design.md` §6 — a historical design record, kept for rationale).

## 4. The manifest (R4)

```json
{
  "module": "Bob.Gizmo.Counter",
  "path": "Bob.Gizmo.Counter",
  "version": "0.1.0",
  "contract": "1.1",
  "exports": ["Counter"],
  "cpp": {
    "header": "bob_gizmo_counter.h",
    "sources": ["bob_gizmo_counter.cpp"],
    "lib": "bob_gizmo_counter"
  },
  "build": { "dependencies": ["yeet_core"], "system_libraries": [], "system_headers": [] },
  "types": {
    "Counter": { "cpp": "::Bob::Gizmo::Counter::Counter", "form": "handle",
                 "release": "bob_gizmo_counter_close" }
  },
  "abi": {
    "bob_gizmo_counter_open":  { "ret": "ptr",  "params": [] },
    "bob_gizmo_counter_add":   { "ret": "i64",  "params": ["ptr", "i64"] },
    "bob_gizmo_counter_total": { "ret": "i64",  "params": ["ptr"] },
    "bob_gizmo_counter_close": { "ret": "void", "params": ["ptr"] }
  },
  "routing": [
    { "receiver_type": "Counter", "receiver_form": "static", "selectors": [
        { "selector": "open", "call": "::Bob::Gizmo::Counter::Counter::open()", "returns": "Counter" }
    ] },
    { "receiver_type": "Counter", "receiver_form": "handle", "selectors": [
        { "selector": "add:", "param_types": ["Int"], "call": "add({0})", "returns": "Int" },
        { "selector": "total", "call": "total()", "returns": "Int" },
        { "selector": "close", "call": "close()", "returns": "void" },
        { "selector": "isOpen", "call": "isOpen()", "returns": "Bool" }
    ] }
  ]
}
```

| Field | |
|---|---|
| `module`, `path` | the module's path, in both |
| `version` | the module's own version |
| `contract` | the contract version it follows, `"1.1"`. T1 rejects a manifest without one, or with a major version it doesn't know, and reports a `"1.0"` one (its `build` fields were abbreviated: `deps`, `sys_libs`, `sys_headers`, `native_dep`; `yeet migrate` rewrites a manifest to 1.1) |
| `exports` | the Yeet names it provides: the only source of truth for what `import Bob.Gizmo.Counter: …` may name |
| `cpp` | every file the module ships, by its R1 name: `header` (the one a program includes), further `headers`, `sources`, and `lib`. A wad's module is compiled into the program rather than built as a library, but `lib` is required |
| `build` | `dependencies`: the libraries (`cpp.lib`) of the native modules it links, Core's `yeet_core` among them — the platform's, this wad's own, or a module of a wad the wad's `yeet.json` lists in `wad.dependencies` (T2, `R6.dependencies`); `system_libraries`: the system libraries it links (`-l<name>`); `system_headers`: the system headers it includes (documentation) |
| `types` | each exported type's C++ spelling, in full, its `form`, and — for a `ptr` type — its `lane_kind` (R7, harvested from `/// @lane`); a `handle` form names its `release` function |
| `abi` | the C ABI: each function's result and parameter type codes (the platform's manifests use `i32`, `i64`, `ptr`, `buf`, `cstr` and `void`). The tools check only that a handle's `release` is listed |
| `routing` | how each send becomes C++: one block per receiver type and form |
| `properties` | property reads (`v.x`) by receiver type, each a template that places `{recv}` itself (Geometry's `Vec3`: `"x": { "call": "{recv}.x", "returns": "Float" }`) |

The schema is `platform/schemas/manifest.schema.json`; keys that start with `//` are comments.

**Routing.** A block's `receiver_form` says how a send renders: `static` is a class method, whose `call` is the whole C++ expression; `handle`, `value` and `ref` render `recv.call`; `ptr` renders `recv->call`; `free` places `{recv}` itself. In a `call` template, `{0}`, `{1}`, … are the arguments, `{recv}` is the receiver and `{args}` is the arguments as a comma-prefixed tail. A selector says what it `returns` (the compiler types the send's result from it) and gives its parameters' Yeet types in `param_types`, one per keyword. **Every parameter is typed** (contract R8, checked by B1): generated code holds a Yeet primitive as Core's `Value` and converts it to your native's `int64_t` / `double` / `bool` / `const std::string&` / `std::optional<T>` through the seam the declared type names (`yeet_arg_int`, `yeet_arg_string` as a view, `yeet_arg_opt_int`, …), never through C++ overload resolution — so an undeclared argument-taking route is a finding, not a skipped check. A slot that takes a closure, a handler or a generic element is declared `null` (it passes as it is); `gen_manifest.py` fills the types in from a `YEET_API` signature, a `YEET_SET` setter or a constructor. Take a String as `const ::std::string&` or `::std::string_view`, not by value: a heap String is then lent by reference and an inline one copied once. Take and return byte data as `::Yeet::Core::Bytes` (by `const&` in, by value out; its `_buf` is the `std::vector<uint8_t>` inside), never as a `std::vector<uint8_t>`: Yeet's integers are `int64_t`, so no Yeet code can build a vector of narrow integers, and `gen_manifest.py` refuses one at the boundary. A C++ test can't catch that mistake, because it passes a vector whatever the view declares: test every selector from Yeet too (§7). T5 compiles every typed send and binds its result into `returns`, so a return your C++ cannot produce is a finding too.

A template names only the module's own names, Core's and the C++ standard library's, written in full with the leading `::` (`::Bob::Gizmo::Counter::Counter::open()`, `::std::string()`). A name that would need a `using namespace` to resolve is a finding.

`close` and `isOpen` come from `NativeHandle`: routing them is all a handle type needs to offer both.

## 5. The interface: `yeet wad interface`

The people who use a wad read its native modules' Yeet surface in its **generated interface**, `extern/interfaces/<Namespace>.yeeti`. `yeet wad interface` writes it from the manifests (in the wad, or `yeet wad interface <dir>`):

```
$ yeet wad interface
  ✓ wrote extern/interfaces/Bob.Gizmo.yeeti
    from extern/manifests/; publish it with the wad (yeet wad check requires it)
```

`extern/interfaces/Bob.Gizmo.yeeti`:

```
// ────────────────────────────────────────────────────────────
// Bob.Gizmo.yeeti — GENERATED by `yeet wad interface`. Do not edit by hand.
// The Yeet surface of Bob.Gizmo's native modules, from their manifests
// (manifests/), which are the source of truth: `yeet wad check`
// fails when this file doesn't match them.
//
// + a class method; - a method sent to an instance.
// (T) before a selector is its result type, (void) that it returns
// nothing; a selector without one has no declared result type.
// A keyword's argument type comes from the manifest (param_types);
// a keyword without one has no declared type.
// ────────────────────────────────────────────────────────────

// ── Bob.Gizmo.Counter ───────────────────────────────────────
// import Bob.Gizmo.Counter: Counter;

class Counter {   // a handle: copies share it; released once, at close or with the last copy
    - (Int) add:(Int);   // @call
    - (void) close;   // @call
    - (Bool) isOpen;   // @call
    + (Counter) open;   // @call
    - (Int) total;   // @call
}
```

For each module it gives the import, and for each exported type its form, its properties and its routed selectors with their parameter and result types: `+` is a class method, `-` one sent to an instance. The manifests are the source of truth and nothing compiles the file, so run `yeet wad interface` again after changing a manifest: `yeet wad check` (§8) fails while the file is missing or doesn't match them, and so the bundle `yeet publish` writes (§10) always carries a current one. The stdlib's surface is in the same format, in `platform/stdlib/interfaces/stdlib.yeeti`.

A wad may also declare a type's surface by hand, as a protocol in `extern/interfaces/<Type>.yeet`. It is optional, and the compiler doesn't read it either; T2 checks it against the manifest both ways: each type it declares is exported, each method it declares is routed (`+` in the `static` block, `-` in the others), and each routed selector is declared.

## 6. Yeet code in the wad

```
import Bob.Gizmo.Counter: Counter;

class Gizmo {
    + (Int) countTo:(Int)n {
        Counter c = [Counter open];
        repeat n {
            [c add:1];
        }
        return [c total];
    }
}
```

The wad's Yeet code imports its native module as any program does. The build that compiles the wad's code compiles the native module with it, whether an app uses the wad or the wad is checked, tested or published on its own. Its types are imported by the wad's path (`import Bob.Gizmo: Gizmo;`).

A wad needn't have Yeet code at all: one that only wraps a C library is its `yeet.json` and its `extern/`, and programs import its native modules the same way. Such a wad is checked, published and fetched like any other.

## 7. Testing it: `yeet test`

The wad's tests use the native module too:

```
import Bob.Gizmo.Counter: Counter;

class CounterTests : YeetTest {
    - (void) testCopiesShareTheCounter {
        Counter c = [Counter open];
        Counter same = c;
        [c add:2];
        [self assert:([same add:3] == 5) message:"a copy shares the counter"];
    }

    - (void) testUseAfterCloseThrows {
        Counter c = [Counter open];
        [c close];
        [c close];
        Bool threw = false;
        try {
            [c total];
        } catch:(HandleClosedException)e {
            threw = true;
        }
        [self assert:threw message:"use after close throws HandleClosedException"];
    }
}
```

```
class GizmoTests : YeetTest {
    - (void) testCountTo {
        [self assert:([Gizmo countTo:3] == 3) message:"counts to three"];
    }
}
```

```
$ yeet test
  Project: ~/bob-gizmo/yeet.json

  yeet test  (2 test file(s), 1 source file(s))

  ✓ Compiled test suite (2 tests + 1 src)  7.7s

  CounterTests
    ✓  testUseAfterCloseThrows  0ms
    ✓  testCopiesShareTheCounter  0ms

  GizmoTests
    ✓  testCountTo  0ms

  --------------------------------------------------
  All 3 tests passed

  seed: 480258352  (use --seed N to reproduce)
```

## 8. Checking it: `yeet wad check`

In the wad (or `yeet wad check <dir>`):

```
$ yeet wad check
  Checking Bob.Gizmo's native modules (1 manifest) against the native wad contract, linking against the SDK ~/.config/yeet/sdk…

Native wad contract — the gate: any finding fails it (imports step 3-8c)
  over: wad Bob.Gizmo; SDK ~/.config/yeet/sdk

T1 check_manifest_schema — R4 manifest schema, R6 contract version
  1 module checked · clean

T2 check_native_names — R0 types, R1 names, R4 qualified names and files, R5 release functions, R6 dependencies
  1 module checked · clean
  note: 0 interfaces/*.yeet files checked
  note: 1 generated interface (.yeeti) checked

T3 check_header_isolation — R3 each header compiles alone, R3 macro prefixes, R5 value types aren't pointers, R8 Value's boundary ABI holds
  1 module checked · clean
  note: 1 headers compiled alone, 0 value-form types probed

T4 check_symbols — R1/R2 exported symbols: the module's namespace or its C prefix
  1 module checked · clean
  note: 4 strong symbols in 1 libraries or source sets; 4 in their module's namespace or with its C prefix

T5 gen_native_smoke — a smoke program per module: every export, every routed selector and property
  1 module checked · clean
  note: 5 routed selectors and properties: 5 compiled and linked against the SDK, 0 failed
  note: R5 behaviour: Bob.Gizmo.Counter's Counter: opened with [Counter open], closed twice, then sent 3 selectors

Summary
  T1 check_manifest_schema   clean  (0s)
  T2 check_native_names      clean  (0s)
  T3 check_header_isolation  clean  (1s)
  T4 check_symbols           clean  (1s)
  T5 gen_native_smoke        clean  (3s)

  ✓ the native wad contract gate passes
```

It runs the contract's tools T1–T5 over the wad's native modules as a gate: a finding fails it, and so does a tool that can't run. With an SDK installed (`yeet-platform install`), T5 links its programs against it and checks the handles' behaviour; without one it compiles them only, and says so. A wad without native modules passes.

| Tool | Checks |
|---|---|
| T1 | the manifest against the schema, and its `contract` version (R4, R6) |
| T2 | each export is a same-named C++ type, and no other module's (R0); `module`, the path, the file and library names (R1); `types` and templates written in full, every header and source in `extern/` named by a manifest and present, the generated interface present and current, a hand-written protocol in agreement with the routing (R4); a handle's `release` in the `abi` (R5) |
| T3 | each header compiles alone after Core's and leaves no macro without the module's prefix (R3); no `value`-form type is a pointer (R5); after the module's main header Core's `Value` is still the declared boundary (R8) |
| T4 | the symbols the module's sources define: C ones carry the C prefix, C++ ones are in the module's namespace (R1, R2) |
| T5 | a program that takes every export as a parameter and sends every routed selector and property whose parameters are typed, compiled (and linked, against the SDK). For a handle type a class method opens without arguments (`[Counter open]`), R5's behaviour: closing twice is harmless, and once closed each other selector throws `HandleClosedException` or returns (a query). Each result is bound into its declared `returns` (R8) |
| B1 | every argument-taking route declares its `param_types` (R8) |

A finding names its rule and what to change. With a macro `MAX_COUNT` in the header and a C function `reset_counter` in the source:

```
$ yeet wad check
  Checking Bob.Gizmo's native modules (1 manifest) against the native wad contract, linking against the SDK ~/.config/yeet/sdk…

Native wad contract — the gate: any finding fails it (imports step 3-8c)
  over: wad Bob.Gizmo; SDK ~/.config/yeet/sdk

…

T3 check_header_isolation — R3 each header compiles alone, R3 macro prefixes, R5 value types aren't pointers, R8 Value's boundary ABI holds
  1 module checked · 1 finding in 1 module
  R3.macros      1  a macro without the module's prefix  (1 module)
      Bob.Gizmo.Counter: MAX_COUNT (bob_gizmo_counter.h), want the prefix BOB_GIZMO_COUNTER_
  note: 1 headers compiled alone, 0 value-form types probed

T4 check_symbols — R1/R2 exported symbols: the module's namespace or its C prefix
  1 module checked · 1 finding in 1 module
  R2.c-prefix      1  unmangled symbols without the module's C prefix  (1 module)
      Bob.Gizmo.Counter: sources: 1 symbol (e.g. reset_counter)
  note: 5 strong symbols in 1 libraries or source sets; 4 in their module's namespace or with its C prefix

…

Summary
  T1 check_manifest_schema   clean  (0s)
  T2 check_native_names      clean  (0s)
  T3 check_header_isolation  1 finding in 1 module  (1s)
  T4 check_symbols           1 finding in 1 module  (1s)
  T5 gen_native_smoke        clean  (3s)

  ✗ the native wad contract gate fails: 2 findings
```

## 9. Using it from an app

A program finds a wad in its project's `vendor/`: `vendor/remote/<Author>/<Package>` for one fetched with `yeet wad load <git-url> [ref]` (which also fetches the wads its `yeet.json` lists in `wad.dependencies`: `{"wad": {"dependencies": {"Alice.Charts": {"source": "git+…", "ref": "v1.2.0"}}}}` — the one kind of dependency `yeet.json` declares; a native module's link dependencies are its manifest's `build.dependencies`), `vendor/local/<Author>/<Package>` for one placed by hand. While you work on a wad, a symbolic link there to its directory does. A fetched wad is locked in `yeet.lock` with a hash of its `src/` and `extern/`, which the CLI checks before each `run`, `build` and `test`, so its native code can't change behind your back.

```
counting/
  yeet.json                     {"name": "counting", "namespace": "Carol.Counting", "version": "0.1.0"}
  main.yeet
  vendor/local/Bob/Gizmo/       the wad (here, a link to bob-gizmo/)
```

`main.yeet`:

```
import Bob.Gizmo: Gizmo;
import Bob.Gizmo.Counter: Counter;

class App {
    + (void) main {
        ConsoleStream out = [Console stdout];
        [out writeLine:("gizmo: " ++ [[Gizmo countTo:3] toString])];

        Counter c = [Counter open];
        [c add:2];
        Counter same = c;               // a copy shares the counter
        [same add:3];
        [out writeLine:("counter: " ++ [[c total] toString])];

        [c close];
        [same close];                   // harmless: the counter is released once
        try {
            [c total];
        } catch:(HandleClosedException)e {
            [out writeLine:e.message];
        }
    }
}
```

```
$ yeet run main.yeet
  Transpiling main.yeet...
  ✓ Transpiled main.yeet  0.0s
  Configuring main.yeet (cmake)...
  ✓ Configured main.yeet  0.2s
  Compiling main.yeet...
  ✓ Compiled main.yeet  1.6s  [SDK]
gizmo: 3
counter: 5
Counter: the handle is closed
```

**An app's own native modules.** An app can ship native modules the same way: an `extern/` folder beside its `yeet.json`, with each module's path under the app's namespace (`Carol.Counting.Native` in the app `Carol.Counting`). The app's build compiles the ones it imports into it. Run in the app, `yeet wad interface` writes their interface (`extern/interfaces/Carol.Counting.yeeti`) and `yeet wad check` checks them, as they do a wad's.

## 10. Publishing: `yeet publish`

```
$ yeet publish
  Validating Bob.Gizmo@0.1.0...

  ✓ src/Gizmo.yeet

  Checking Bob.Gizmo's native modules (1 manifest) against the native wad contract, linking against the SDK ~/.config/yeet/sdk…

Native wad contract — the gate: any finding fails it (imports step 3-8c)
…

  ✓ the native wad contract gate passes

  ✓ gizmo-0.1.0.tar.gz
    namespace: Bob.Gizmo  version: 0.1.0
    sha256: c0e376fd09407026...  files: 5 (4 under extern/)

  Tag the release v0.1.0 in your git repo, then share the tarball.
```

`yeet publish` checks each `.yeet` file under `src/`, runs `yeet wad check`, and only if both pass writes the bundle: `yeet.json`, `src/`, and every file under `extern/`, the generated interface among them. Wads ship source, never prebuilt libraries; each program compiles the native code it uses.

## 11. Limits

- **T5 compiles a send only when every parameter is typed** (`param_types`; since R8 every argument-taking route is); a selector that takes a closure, a type, `self` or a spread argument isn't sent. Its sends to an untyped `Array` are template code that g++ only parses, so a `returns` lie on such a route is not caught by the result binding, and the four primitives are one `Value`, so an `Int` declared as a `String` compiles.
- **R5's behaviour is checked only against an installed SDK**, and only for a handle type a class method opens without arguments. A handle that needs a device to open (Serial's `SerialPort`) is tested by its module's own suite (`platform/modules/Yeet.Hardware.Serial/tests/SerialPortTests.yeet`).
- **The compiler doesn't read `contract`**: T1 checks it, in `yeet wad check` and so in `yeet publish`. Building a program runs none of the tools, so a wad in `vendor/`, fetched or placed by hand, is compiled as it is.
- **Some rules have no tool**: nothing checks the `abi` codes against the header, `#pragma once`, or a `using namespace` in a header. Each rule in the contract says what checks it.

## See also

- [`yeet_native_wad_contract.md`](yeet_native_wad_contract.md): the rules R0–R8, the tools and the gates.
- `platform/schemas/manifest.schema.json`: every manifest field.
- `platform/transpiler/tools/README.md`: the tools T1–T5, run on their own (`contract_report.py`).
- `platform/modules/Yeet.Hardware.Serial/README.md` and Serial, the first-party reference and the first platform module; `platform/transpiler/tests/native_wad`, the test wad.
