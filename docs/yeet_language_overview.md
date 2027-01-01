# Yeet Language — Architecture Overview

## What Yeet Is

Yeet is a compiled, object-oriented systems language with an Objective-C
inspired message-send syntax. It transpiles to C++17 and compiles via g++
or clang++. The language targets Linux desktop application development with
a native UI toolkit (XCB + Blend2D renderer), though it is fully usable as
a general-purpose systems language without UI.

**Maturity:** Pre-release, under active development

---

## Syntax Overview

Yeet uses square-bracket message-send syntax for all method calls:

```yeet
// Variable declaration
String name = "hello";
Int count = 42;
Bool flag = true;
const tag = "fixed";   // immutable binding, type inferred

// Message sends (method calls)
ConsoleStream out = [Console stdout];
[out writeLine:"hello world"];
String upper = [name uppercased];
String result = $"{name} has {count} items";   // string interpolation

// Class definition
class Counter {
    Int _value;

    - initWithValue:(Int)n {
        self._value = n;
    }

    - (void) increment {
        self._value = self._value + 1;
    }

    - (Int) value {
        return self._value;
    }
}

// Instantiation and use
Counter c = [Counter initWithValue:0];
[c increment];
[out writeLine:[[c value] toString]];
```

**Method prefix conventions:**
- `+` = class method (static, on metaclass)
- `-` = instance method
- Return type in parentheses after the prefix: `- (Int) value`, `- (void) reset`. It is never omitted — except by a constructor (`- init…`), which has none.
- Properties are declared as `Type name;` inside the class body and accessed
  via `self.name`.

**Protocols.** Yeet has a first-class `protocol` construct — a bodyless list
of method signatures. Classes declare conformance with an angle-bracket list:

```yeet
protocol Printable {
    - (String) prettyPrint
}

class Point <Printable, Serializable> {
    Int x;
    Int y;
    - (String) prettyPrint { return $"({self.x}, {self.y})"; }
}
```

**Extensions (`extend`).** An `extend` block adds instance methods to an
existing type — a native type (`String`, `Int`, `Float`, `Bool`, `Array`,
`Map`, `Set`) or a user class — without subclassing or editing the original.
It can also retroactively declare conformance to a protocol the type does not
own, by listing the protocol(s) in angle brackets; the block must then supply
every method the protocol requires:

```yeet
extend String+Checks {
    - (Bool) isLong { return [self length] > 3; }
    - (Bool) longerThan:(Int)n { return [self length] > n; }
}

// Retroactive conformance: String satisfies Scorable via an extension.
extend String+Scoring <Scorable> {
    - (Int) score { return [self length] * 2; }
    - (Bool) isScorable { return [self isLong]; }
}
```

Extensions add **methods only** — no stored or computed properties, no `+`
class methods, no `init`. Inside the body, `self` is the receiver, and calls
to built-ins or other extensions on `self` work normally (`[self length]`,
`[self isLong]`). A method is sent (`[s score]`), never read with a dot, even
when it takes no argument. Built-ins always win: an
extension may not shadow a built-in method/property or an existing class
member (each is a compile error), and a namespace may add a selector to a type
only once. An extension on a base class is inherited by its subclasses
(resolution walks the superclass chain). Multiple `extend` blocks on the same
type are merged. **Every `extend` block names a category** —
`extend String+Truncation { … }` — a group of methods a file imports as a unit.
A file sees the extensions it declares itself; any other file's extensions on
a type — a sibling's, a wad's — need that category in an import from the
namespace that declares them — `import Alice.Strings: String+Truncation;` — and
sending one without it is a compile error that prints the line to add. There is no unnamed `extend Type`
and no bare `Type+` import; both are errors. The declaration, the import and
the file name (`String+Truncation.yeet`) read the same. Two namespaces may add
the same selector to one type: a send reaches the extension declared in the
file itself, else the one the file imports, and two imported ones are a compile
error at the send. Categories group methods for readers and imports only — they
don't change dispatch or generated code, and retroactive conformance applies
build-wide regardless of category.

**Closures (`do:` blocks).** A closure is typed `Do` (or `Int Do`, etc. for a
block that receives an argument). At the call site it is passed as a `do:{ }`
block, with an optional typed binding (`@(Int)i`) and an explicit capture list
(`with:<a, b>`); a captureless block uses `@with:<...>`:

```yeet
class Repeater {
    - (void) each:(Int)count action:(Int Do)handler {
        repeat count as i { [handler invoke:i]; }
    }
}

Repeater r = [Repeater init];
Int total = 0;
[r each:5 action:@(Int)i with:<total> do:{
    total = total + i;
}];
```

**Other constructs:** `enum` (members are newline-separated, no commas),
`match`, `guard`, `try`/`catch`/`throw`, `repeat N { }` / `repeat N as i { }`,
null-coalescing `??`, null-safe access `.?`, and nullable types `Type?`.
`import Yeet.Graphics.UI: Window, Button;` names the types a file uses from a
namespace (a type used without an import is a compile error that prints the
line to add), and `Type+Category` in the list imports that namespace's
extensions on Type; an import the file doesn't use is a warning, and an error
in a release build. **The file is the unit of visibility, the folder the unit
of namespace, the project the unit of distribution** (imports design v0.14): a
file sees only the prelude, what it declares and what it imports — not even a
sibling in its own folder — and every folder under `src/` is a namespace, the
project's root (`yeet.json`'s `namespace`) plus the folder path
(`src/Backend/Primary/Client.yeet` in root `Shop` is `Shop.Backend.Primary`, imported
as `import Shop.Backend.Primary: Client;`). There is no `include`: a multi-file
program is a project. Two namespaces may declare the same name (a file that
needs both aliases one, `import Shop.Backend.Secondary: Client as SecondaryClient;`), and
a namespace's type may shadow a prelude name, with a warning. Dependencies
(wads) are the same shape as an app, resolved flat into `vendor/`, one version
per namespace, pinned in `yeet.lock`.

> For the exact grammar the compiler accepts, see `docs/yeet_syntax_reference.md`
> (parser-derived).

---

## Current Architecture

### Compilation Pipeline

```
.yeet source
    │
    ▼
Lexer (lexer.py)
    │  tokenizes the source
    ▼
Parser (parser.py)
    │  produces AST (ast_nodes.py)
    ▼
CppCodeGen (codegen.py + codegen_* modules)
    │  walks AST, emits C++ into its output streams (core, testing, build, user)
    │  selective includes: only the headers a program imports
    │  generates a slim main.cpp:
    │    #include "yeet_core.h"
    │    #include "yeet_foundation_os.h"    ← selective per import
    │    ...user class definitions...
    │    int main() { ... }
    ▼
g++ / clang++
    │  compiles main.cpp
    │  monolithic: + the imported modules' sources, as their manifests name them
    │  SDK:        links against the pre-built libraries (libyeet_core.a, …)
    ▼
native binary
```

### Two Build Modes

**Monolithic build** (default when no SDK is configured):
- `yeetc` generates a single C++ file and compiles it with g++ alongside the
  sources of the modules it imports (and their dependencies), as their
  manifests name them.
- One compilation unit, slower per-build. Always-available fallback.

**SDK build** (with an SDK installed: `yeet-platform test all`, then `install`):
- `yeetc` writes a slim `main.cpp` + `CMakeLists.txt` into a temp app dir.
- Links against pre-built `libyeet_core.a`, `libyeet_foundation_os.a`, etc.
- Much faster per-build (only user code recompiles).
- The SDK location is persisted to `~/.config/yeet/config`; a build silently
  falls back to monolithic if no built `.a` files are found.

Both modes honor a `debug` / `release` build mode (optimization + flags).

### Directory Structure

```
yeetlang/                     ← repository root
  platform/                   ← the toolchain + stdlib (the "platform")
    transpiler/               ← Python transpiler
      yeetc.py                ← CLI entry point + all subcommands
      yeetc_wrapper.py        ← thin launcher shim
      resolver.py             ← the module model: entry, src/, includes, wads
      registry.py             ← the module registry, built from the manifests present
      import_check.py         ← validates import paths and names against the registry
      bindings.py             ← per-file names, aliases, visibility, unused imports
      receivers.py            ← receiver types and the member each send reaches
      migrate.py              ← `yeet migrate`
      codegen.py              ← CppCodeGen: orchestration, multi-stream assembly; its
                                methods delegate to the codegen_*.py modules
      codegen_core.py         ← CodeGenError
      codegen_runtime.py      ← emit_header(): the #includes of the modules a program
                                imports, from their manifests
      codegen_classes.py      ← user class/metaclass generation
      codegen_messages.py     ← message dispatch routing (Yeet → C++ calls)
      codegen_statements.py   ← statement codegen
      codegen_expressions.py  ← expression codegen
      codegen_types.py        ← Yeet type annotation → C++ type mapping
      codegen_modules.py      ← per-program emission (Payload)
      codegen_semantics.py    ← semantic checks before emission
      bandolier.py            ← manifest loader (routing, types, module build facts)
      gen_yeeti.py            ← generates .yeeti interface stubs from dispatch tables
      wad_interface.py        ← generates a project's or platform/extern's interface (.yeeti)
      lexer.py
      parser.py
      ast_nodes.py
      tests/                  ← Python transpiler test suite
        run_all_tests.py
        test_regression.py / test_codegen.py / test_cpp_analysis.py
        test_quality.py / test_module_functionality.py / test_functional.py
        test_modules.py / test_nullcoal.py / ...

    stdlib/                   ← C++ standard library (first-class artifact)
      yeet_core.h/.cpp        ← Yeet.Core, the prelude
      yeet_<package>_<module>.h/.cpp
                              ← every other module, named from its path (native wad
                                contract R1): yeet_foundation_os, yeet_net_http,
                                yeet_graphics_ui (+ its parts yeet_graphics_ui_widgets.h,
                                …, and the headless backend yeet_graphics_ui_headless)
      manifests/              ← <mod>.manifest.json (declarative routing/types/abi/build;
                                every file the module ships, and its library)
      interfaces/             ← stdlib.yeeti (generated interface stubs)
      tests/                  ← C++ unit tests (Catch2): 22 files

    modules/                  ← platform modules (platform modules design v0.1): each a wad of
      Yeet.Hardware.Serial/     native modules only, hosted by the platform — Serial first (P2)
        yeet.json               ← namespace = the module path
        extern/                 ← manifests/serial.manifest.json, yeet_hardware_serial.h/.cpp,
                                  interfaces/Yeet.Hardware.Serial.yeeti (generated), Serial.yeet
        tests/                  ← SerialPortTests.yeet, the module's own suite; run by the gate
        README.md               ← the layout and the contract, Serial as the reference
      (platform/extern, the previous home of Serial, is a legacy location: scanned while a
       tree still has one, empty since P2)

    docs/                     ← platform-internal notes

  projects/                   ← Yeet programs, including the toolchain's own CLI
    yeet_cli/                 ← the `yeet` command, itself written in Yeet
      main.yeet
      yeet.json               ← version source of truth (payload.VERSION)
      src/                    ← CmdAdd, CmdInit, CmdInstall, CmdNew, CmdPackages,
                                CmdRemove, CmdSetup, CmdWatch, Package, Project,
                                ProjectFile, LockFile, Write
      assets/                 ← help.txt + project templates (cli/gui/lib)
    chat/ , chat-cli/           ← sample chat client (GUI and CLI)
    hexed/ , clock/ , artgen/ , calculator/ , themebuilder/ , fractal/  ← demo apps

  tests/                      ← end-to-end Yeet test suite (run_all.yeet aggregator)
  demos/                      ← standalone .yeet demos and verification programs
  editors/                    ← editor support (vim, sublime)
  docs/                       ← language docs (syntax reference, design, stdlib spec)
```

---

## Standard Library Modules

Each type is imported by name from its module path, per file —
`import Yeet.Foundation.OS: File, Path;` — or from its package
(`import Yeet.Foundation: File, Date;`). Core is the prelude (no import), its
33 names: String (incl. regex via `matches:` → MatchResult, Match), Int, Float,
Bool, Array, Map, Set, Bytes, Entry, Math, Console, ConsoleStream,
ConsoleInputStream, Stream, MutableString, StringBuilder, Payload, TypeRef,
Equatable, YTObject, Invocation (the owner of a closure with no other owner;
also the unit a Coordinator runs), InvocationResult and InvocationResultSet
(what a Coordinator's join delivers),
and Exception with its subclasses (FileNotFoundException,
FilesystemException, GuardException, HandleClosedException,
IndexOutOfBoundsException, NullReferenceException, ParseException).
`Yeet.Testing` (YeetTest, YeetTestRunner) is in the prelude under `yeet test`.

| Module | Types |
|--------|-------|
| `Yeet.Foundation.ControlBus` | ControlBus, ControlBusPacket, PacketHandler, Subscription |
| `Yeet.Foundation.Crypto` | AES, Base64, Certificate, Crypto, Hash, JWT, KeyPair, Password, Random |
| `Yeet.Foundation.Data` | CBOR, CSV, DataTree, JSON, MessagePack, Serializable, TOML, XML |
| `Yeet.Foundation.EventLoop` | EventLoop |
| `Yeet.Foundation.Geometry` | Mat4, Quat, Vec3, Vec4 |
| `Yeet.Foundation.Logging` | LogLevel, Logger |
| `Yeet.Foundation.Observe` | LogEvent, Meter, MetricCounter, MetricGauge, MetricHistogram, TraceSpan, Tracer |
| `Yeet.Foundation.OS` | Args, File, FileInfo, FileLock, FileWatcher, OS, Path, Process, ProcessResult, Signal, System, UnixSocket, WatchEvent |
| `Yeet.Foundation.Reflect` | Mirror, Reflectable |
| `Yeet.Foundation.Stream` | BufferStream, FileStream, NetworkStream, NullStream |
| `Yeet.Foundation.Thread` | Mutex, Thread |
| `Yeet.Foundation.Time` | Date, Duration |
| `Yeet.Foundation.Timer` | BackgroundTimer, TimerHandler, WindowTimerHandler |
| `Yeet.Net.HTTP` | HTTP, HTTPResponse, NetworkException, StreamHandler |
| `Yeet.Net.OTLP` | OTLPExporter |
| `Yeet.Net.Sockets` | Datagram, Socket, TLSContext, TLSSocket, UDPSocket |
| `Yeet.Net.WebSocket` | WebSocket, WebSocketConn, WebSocketMessage |
| `Yeet.Database.MySQL` | MySQL, MySQLDB, MySQLException, MySQLRow |
| `Yeet.Database.SQLite` | DB, DBRow, SQLiteException |
| `Yeet.Graphics.Bitmap` | Bitmap |
| `Yeet.Graphics.RichText` | RichText |
| `Yeet.Graphics.Theme` | ComponentStyle, ThemeRegistry |
| `Yeet.Graphics.UI` | Badge, Button, Checkbox, ContextMenu, Divider, Dropdown, EventHandler, Expander, GridContainer, HorizontalList, Image, Label, Menu, MenuBar, MenuItem, MultiLineTextInput, NumberInput, ProgressBar, RadioGroup, RenderContext, ScrollView, SelectList, Slider, Spacer, Splitter, StatusBar, Style, TabView, TextInput, Toggle, UIClickable, UIContainer, UIContainerBase, UIControl, UIDraggable, UIEditable, UIElement, UIEvent, UIEventType, UIStyleable, VerticalList, Window, ZStack |
| `Yeet.Hardware.Serial` | SerialPort |
| `Yeet.Media.Audio` | Audio, AudioClip |
| `Yeet.System.FFI` | Pointer |
| `Yeet.System.Memory` | MemoryMap |
| `Yeet.System.Sandbox` | Sandbox |

**Changes from prior layout:** the old `IO` module is now `OS`; the old
`Network` module was split into `HTTP` and `Net`, and the separate `Socket`
module was folded into `Net` (since renamed `Sockets`); Messaging became `ControlBus`. `Testing` and `Payload` are new. Modules are grouped into packages (`Yeet.Foundation`, `Yeet.Net`, `Yeet.Graphics`, …) and imported by name.

**Recent additions:** the `EventLoop` module (epoll readiness engine) is new and
foundational; `Net` (now `Sockets`) gained non-blocking mode + readiness handlers
(`onReadable:`/`onWritable:`/`onConnection:`/`onClose:`) and UDP
(`UDPSocket`/`Datagram`); `Crypto` gained `Random` (CSPRNG); `File` gained binary
I/O (`readAllBytes`/`readBytes:`/`writeBytes:`/`appendBytes:`); and
`BackgroundTimer` was rebased off thread-per-timer onto a `timerfd` on the loop.

**Stream protocol**: `Stream` (abstract base with `write(Bytes)`) lives in
`yeet_core.h` so it's always available. `ConsoleStream` and
`_StreamExec` (for `[OS exec:...]`) also live in core. Concrete
file/buffer/network streams are in `yeet_foundation_stream.h`.

---

## Module System (Bandolier)

Module wiring is **data-driven** rather than hardcoded:

- **No module list.** A module exists when its manifest is present (in `stdlib/`,
  `extern/`, or a wad's `extern/`). Emit and link order come from each
  manifest's `build.dependencies`; the import registry is built per build from the
  manifests present.
- **`bandolier.py`** loads per-module **manifests** (`manifests/<mod>.manifest.json`)
  and builds the routing, return-type, and type registries the dispatcher
  consults. It also injects per-module `#include` directives and build metadata.
- A manifest declares, in JSON: the C++ `header`/`sources`/`lib`, `build` deps
  and system includes, `types` (Yeet type → C++ type + value/pointer form),
  the flat C `abi`, and `routing` (selector → C++ call template + return type).
- **`interfaces/<Namespace>.yeeti`** is the generated interface of an extern
  directory's modules (the stdlib's `stdlib.yeeti`, `platform/extern`'s
  `extern.yeeti`, a wad's `Bob.Gizmo.yeeti`): every exported type with its
  properties and routed selectors, typed, rendered from the manifests
  (`gen_yeeti.py` for the stdlib, `yeet wad interface` for a project). It is
  documentation, never compiled; the contract tools (T2) fail when a project's
  or `platform/extern`'s doesn't match its manifests, `verify_yeeti.py` when
  the stdlib's doesn't.
- **`interfaces/<Mod>.yeet`** optionally holds a `protocol` declaration of the
  module's Yeet-callable surface, verified by parsing it with the real
  lexer/parser.

Every stdlib module ships a manifest, Core's included (`Yeet.Testing` is Yeet
source, `platform/Testing.yeet`). A module's key throughout the toolchain is
its path (`Yeet.Foundation.OS`).

**`extern/`** uses the same standard for **out-of-tree** native modules that are
opt-in rather than built into the stdlib, and so does a project's own
`extern/`, a wad's or an app's, beside its `yeet.json`. A wad may hold native
modules only, with no Yeet sources.
`Serial` (POSIX `termios`) is the worked example: a `.h/.cpp`, a manifest, its
generated interface, a `protocol` interface, and a test.

**Namespaces and the native wad contract.** Every module's C++ is in the
namespace of its path (`::Yeet::Foundation::OS`, Core's `::Yeet::Core`, a wad's
`::Alice::Charts`), and its files and library are named from it
(`yeet_foundation_os.h`, `libyeet_foundation_os.a`); manifests write every C++
name in full. Generated code does the same: each module's Yeet code goes in its
namespace's C++ namespace (`::Shop::Backend::Primary` for an app's folder, a
script's `::Main`, a wad's `::Alice::Charts`, extensions included; only the
generated `main()` and test harness are in `::app`), and it names every type in
full, with no `using namespace`, so two namespaces may declare one name. The rules a native module
follows are the native wad contract (`docs/yeet_native_wad_contract.md`,
R0–R6), and its tools T1–T5 (`platform/transpiler/tools/`) check them: they
fail `yeet-platform test all` (its `contract` phase) for the platform modules and the test wad,
`yeet wad check` runs them on a wad, and `yeet publish` requires it. A wad's
author starts from `docs/yeet_native_modules_guide.md`.

---

## UI Architecture

The UI module uses XCB (X11 protocol) for window management and Blend2D
for 2D rendering. The widget hierarchy uses a base class plus capability
mixins (`UIClickable`, `UIDraggable`, `UIEditable`):

```
UIElement                    ← base (enable_shared_from_this, markDirty, _ui_post)
  UIControl : UIElement      ← adds hover/focus/blur/event handling
    Button        : UIControl, UIClickable
    Checkbox      : UIControl, UIClickable
    Toggle        : UIControl, UIClickable
    Slider        : UIControl, UIDraggable
    Dropdown      : UIControl, UIClickable
    SelectList    : UIControl, UIClickable
    RadioGroup    : UIControl, UIClickable
    NumberInput   : UIControl, UIClickable
    TextInput     : UIControl, UIClickable, UIDraggable
    MultiLineTextInput : UIControl, UIClickable, UIDraggable
    TabView       : UIControl
  UIContainerBase : UIElement
    VerticalList / HorizontalList / GridContainer
  Label / Image / Badge / Divider / Spacer / ProgressBar
  Splitter / ScrollView / ZStack / StatusBar       ← direct UIElement subclasses
  Window                  ← top-level window, XCB event loop
  MenuBar / Menu / ContextMenu / Tooltip / ToastManager / FileDialog ← chrome
```

**Thread model**: All widget mutations must happen on the UI thread.
Off-thread code uses `_ui_post()`, which captures a `weak_ptr` to the element
and schedules the mutation via an `eventfd` wake that interrupts the `select()`
in the run loop. `ControlBus::subscribeAsync` automatically routes callbacks
through `_ui_post`.

**ThemeRegistry**: Loads JSON theme files, maps role names (e.g. `"button"`,
`"input"`) to `ComponentStyle` value objects. `ComponentStyle` is passed by
value (not shared_ptr) to avoid cycles.

---

## Testing Architecture

### Three levels of tests

**1. C++ stdlib unit tests** (`platform/stdlib/tests/`)
- Direct Catch2 tests on the stdlib headers' functions and classes.
- Run by `yeet-platform test` (the `cpp` phase); fast, no transpiler needed.
- 60 test files, ~568 `TEST_CASE`s. Coverage now includes Set, string helpers,
  Bytes, array helpers, Map, format, JSON, crypto, date/duration,
  MutableString, color parsing, binary file I/O, UDP, the EventLoop, async
  sockets, loop-driven timers, and more.

**2. Python transpiler tests** (`platform/transpiler/tests/`)
- `test_regression.py` — modularization/codegen guards
- `test_codegen.py` — Yeet→C++ semantic mapping checks
- `test_cpp_analysis.py` — structural/pattern checks on generated C++
- `test_quality.py` — memory/concurrency/best-practice checks
- `test_module_functionality.py` / `test_modules.py` — module API correctness
- `test_functional.py`, `test_nullcoal.py` — feature-specific checks
- Run via `python3 platform/transpiler/tests/run_all_tests.py`

**3. End-to-end Yeet tests** (`tests/`)
- ~26 test suites (StringTest, IntTest, ArrayTest, MapTest, RegexTest, ...),
  aggregated by `run_all.yeet`. Roughly 856 assertions total.
- Compile and run actual `.yeet` programs.
- Run via `cd tests && yeet test` (or build `run_all` and execute it).

### Adding a new stdlib module

For a straightforward module, the work is now largely declarative:
1. `stdlib/yeet_<package>_<module>.h` + `.cpp` — C++ implementation, named from
   the module's path (native wad contract R1).
2. `stdlib/manifests/X.manifest.json` — routing, types, abi, build metadata.
3. Optionally an `interfaces/X.yeet` protocol if exposing a typed surface.
   There is no module list to update: a module exists when its manifest does.
4. `python3 transpiler/gen_yeeti.py`, so `stdlib.yeeti` lists the module
   (`verify_yeeti.py` fails until it does).

Modules whose mappings aren't 1:1 may still need transpiler changes
(`codegen_stdlib.py` / `codegen.py`). An optional module lives in its own
directory under `platform/modules/<Path>/` as a platform module (design v0.1) —
see `platform/modules/Yeet.Hardware.Serial/README.md` for the layout, the
contract and the tests.

---

## The `yeet` CLI

The toolchain is driven by the `yeet` command (Python entry `yeetc.py`; also
reimplemented in Yeet under `cli/`):

```text
Project:     new <cli|gui|lib> [name]   init [name]   setup [--transpiler DIR]
Development: run   build   release   debug   check   emit   fmt   doc   watch   test
             migrate   completion
Packages:    wad load | list | unload | bake | check | interface   publish
Platform:    yeet-platform build | test [scope]   install   history   rollback
             release <major|minor|patch>   bump <major|minor|patch>
```

`yeet help` prints the full list with each command's options.

Projects are described by a **`yeet.json`** manifest: `name`, `namespace`,
`version`, `src`/`tests` directories, the wads it depends on (`wad.dependencies`), a `payload` section
(compile-time constants + an `assets` dir embedded via the `Payload` class),
and `targets` (input `.yeet` → output binary). `yeet new` scaffolds `cli`,
`gui`, or `lib` projects from templates.

---

## Key Design Decisions

**Single-header extraction**: The stdlib was extracted from Python
string-emit templates into proper C++ files. Python codegen now generates a
slim scaffolding file that includes the stdlib headers rather than
regenerating thousands of lines of C++ on every build.

**Selective includes**: `codegen_runtime.py` emits only the stdlib headers a
program actually imports. A hello-world program gets `yeet_core.h`; an HTTP
program gets that plus `yeet_net_http.h`.

**Data-driven modules (Bandolier)**: Module routing, types and build metadata live in
declarative JSON manifests (one per module, no central index), loaded at transpile time by
`bandolier.py`. Every platform module's manifest is generated from marks in its C++ header.
The same standard powers out-of-tree modules in `extern/`.

**Version management**: `platform/version.txt` holds the platform's version, X.Y.Z. It
changes only on `yeet-platform release major|minor|patch` (which bumps that segment and
clears the lower ones, after every phase passed) or by hand with `yeet-platform bump`; either
also refreshes `cli/assets/version.txt`. An installed SDK is X.Y.Z.N, N one higher on each
`install`; each CLI carries its own X.Y.Z.M (M one higher on each rebuild, X.Y.Z on a
release) and shows the active SDK's version beside it.

**Compile-time payloads**: The always-available `Payload` class exposes
per-project compile-time constants and embedded assets declared in `yeet.json`.
At runtime `Payload::get(key)` is a map lookup — zero overhead.

**Concurrency model (Homelane)**: Every object lives on the lane (thread) that created it,
and any lane may use it. A send, a property read or a property write from another lane is
queued to the object's home lane, and the caller waits until it has run, `void` or not, so
code runs in the order a single-threaded reader expects. A lane that is waiting still serves
the calls that reach it, which is what prevents deadlock. Every user class is homed; a
same-lane call skips the check where the compiler can prove it. `--explain-lanes` reports
each cross-lane call site, and `YEET_LANE_STATS=1` counts them at run time. `ControlBus` is
the publish/subscribe primitive (`publish:payload:` with String payloads; `subscribeAsync:`
runs a subscriber off the main lane). Design rationale and history: `platform/docs/HOMELANE-design.md` (a historical design record, not a current-state spec).

For non-blocking I/O the complementary primitive is the **`EventLoop`** — a
single-threaded epoll readiness engine. Sockets register readiness handlers
(`onReadable:` etc.) and `BackgroundTimer` rides a `timerfd` on the same loop, so
many connections and timers multiplex on one thread instead of one thread per
blocking call. Lifetime is liveness-based (libuv/Node style): the loop stays
alive while ref'd handles exist, and the generated `main` drains it after the
user's `main` returns — so a headless server keeps running with no boilerplate,
while a program with no pending work still exits cleanly. Async handlers run in a
background context, so the same compile-time UI-thread guard that covers
`subscribeAsync` applies, and UI mutations marshal back via `_ui_post`.

**Single-closure-per-invocation rule**: A message send may contain at most one
closure argument (the `do:{ }` block). If a subscriber needs to respond to
multiple event types — success, error, completion, cancellation — the right
pattern is a handler class that conforms to a protocol and defines one method
per event. The `PacketHandler`, `TimerHandler`, and `WindowTimerHandler`
protocols all follow this pattern.

**Extensions lower to free functions**: Every `extend` method — on a native
type *or* a user class — is emitted as a free function
`__ext_<Target>_<selector>(receiver, args...)` in its namespace
(`::Shop::__ext_String_shout`, `::Alice::Strings::__ext_String_shout`), never as
a reopened class member, because a C++ class cannot be reopened once it has
been emitted (and extensions may live in other files, or in a wad). Native
receivers are passed by `const&`, class receivers by `shared_ptr`. A send calls,
by its full name, the extension the receiver pass attributed it to, so two
modules' extensions with one selector coexist. Call-site resolution runs as the
lowest-precedence *fallthrough*: built-in and class-member dispatch are tried
first, and the extension registry is consulted only if nothing else matched. A
fallthrough keeps built-ins authoritative without the codegen needing an
exhaustive catalog of every built-in selector.
The validation pass (unknown target, duplicate selector, built-in/member shadow,
conformance completeness) is therefore a friendly diagnostic rather than a
correctness dependency.

---

## Current Focus / Next Steps

This overview describes the platform as it is; it does not track work.
