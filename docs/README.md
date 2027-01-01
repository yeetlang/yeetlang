# Yeet Language

Yeet is a compiled, object-oriented programming language inspired by Objective-C's message-passing syntax and Smalltalk's philosophy that everything is an object.

## Licensing — in one paragraph

Yeet is GPLv3 **with a runtime library exception** (`LICENSE`, `LICENSE.RUNTIME-EXCEPTION`,
summarised in `LICENSING.md` at the repository root). Programs you build with Yeet are yours to
license as you like, closed source included; Yeet itself — the transpiler, the CLI, the standard
library — stays free, and a modified Yeet that is distributed must be released under the GPLv3.
The exception applies to programs built with a free Yeet; the same rule GCC uses.

## Install

Yeet runs on Linux; Debian, Ubuntu and Mint are scripted. From the repository root:

```bash
./check_deps.sh                    # what is installed and what is missing
sudo ./install_deps.sh             # install what is missing (Blend2D is built from source)
cd cli
python3 ../platform/transpiler/yeetc.py build      # builds the CLI as ./yeet
./yeet setup --transpiler "$(cd ../platform/transpiler && pwd)"
```

Put `cli/yeet` on your `PATH`. `yeet setup` records where the transpiler lives, in
`~/.config/yeet/config`; without it, a project outside this tree stops with "yeet driver
(yeetc.py) not found".

Optional, for faster builds: `python3 platform/transpiler/yeetp.py test all` builds the
SDK (pre-built static libraries) and the tools in a scratch area and runs every test
phase; `python3 platform/transpiler/yeetp.py install` then makes that build the active
SDK (`rollback` goes back). It needs every dependency `check_deps.sh` lists. Without the
SDK, each build compiles the modules it imports from source.

To build the platform without an optional module (MySQL, UI, …), exclude it first:
`python3 platform/transpiler/yeetp.py modules --exclude Yeet.Graphics.UI` (or
`sudo ./install_deps.sh --exclude Yeet.Graphics.UI`). The choice is kept in
`platform/modules.local.json`; `check_deps.sh`, `install_deps.sh` and `yeetp.py build`/`test`
then need and build only the selected modules. `yeetp.py modules --all` shows every module
and which are excluded; `--include-all` selects everything again.

## Quick Start

```bash
yeet new cli hello                 # scaffold a project: cli, gui or lib
cd hello
yeet run                           # build, then run
yeet test                          # run the project's tests
yeet check src/main.yeet           # syntax and codegen check, no compilation
```

## What Works

### Language Features
- Classes, inheritance, protocols, enums
- if/else, match, guard, try/catch
- repeat, until, break/continue
- Closures: forEach, map, filter, find, any, all, sortedBy
- Computed properties, YTObject, Exceptions
- `??` nil coalescing, `.?` null propagation
- `&&` / `||` boolean operators
- **String interpolation** — `$"{name} scored {points}"`
- Multi-file programs, module system
- `Equatable` protocol — user-defined equality via `equals:`
- **Character classification** — `isLetter`, `isDigit`, `isUppercase`, `isLowercase`, `isWhitespace`, `isPunctuation`, `isAlphanumeric`, `isBlank`, `asciiValue`, `[String fromAscii:]`
- **ARC ownership inference** — compiler auto-detects reference cycles and emits `weak_ptr` without programmer annotation
- **`weak { }` / `strong { }` blocks** — explicit override when compiler needs guidance

### ARC Ownership Inference

The compiler analyses inter-class references and automatically breaks retain cycles in generated C++. No annotation is required in the common cases:

```yeet
// Tier 1 — container/item pattern, inferred silently
class Kennel {
    Array residents;    // owns the collection
}
class Animal {
    Kennel? home;       // auto-weakened: scalar back-ref to a container class
}

// Tier 2 — fixed/mutable asymmetry, inferred with a compiler note
class Department {
    readonly Manager lead; // fixed reference (readonly or const): inferred owner
    - initWithLead:(Manager)m { self.lead = m; }
}
class Manager {
    Department? dept;   // auto-weakened (compiler note emitted)
}

// An untyped Array/Set/Map property that its class only ever sets to
// [Array initWithType:T] (or [Set initWithType:T], [Map initWithKeys:String
// withValues:V]) is treated as Array#T (Set#T, Map#V): an Array of Strings owns
// no class, so it never makes a reference to its class weak.

// Tier 3 — ambiguous: use weak { } to annotate explicitly
class Node {
    Node? next;         // strong: owns the next node
    weak {
        Node? parent;   // explicit back-reference
    }
}
```

**What the analysis does not do — read this if you are writing a server.** There is no
cycle collector at run time. The analysis is compile-time and structural: it breaks the
cycles it can *see in the class graph* and warns about the mutual pairs it can't
decide. Two shapes get no diagnostic at all, by design, and leak if you close the loop:

```yeet
class Node {
    Node? other;        // ONE self-typed property: assumed to be a list spine (next/child)
    Array#Int payload;  //   and left strong — a.other = b; b.other = a leaks both, forever
}
```

A lone self-reference is treated as a chain, because warning on every `next` would be
noise. If it is a back-reference, say so with `weak { }`. `yeetc --cycle-report` lists
every such edge as *"self-reference: assumed spine, not weakened"*, with the leak
caveat, so you can audit a codebase in one pass. Long-lived processes — sessions ↔
connections, trees with parent pointers, caches with back-pointers — are exactly where
these arise and exactly where a slow leak is fatal; run the report before you ship one.


### Standard Library

Core is the prelude — always available, no import: String (incl. `urlEncoded`, `urlDecoded`, regex via `matches:` → MatchResult / Match), Int, Float, Bool, Array, Map, Set, Bytes, Entry, Math, YTObject, Equatable, TypeRef, Exception and the core exceptions, StringBuilder, MutableString, Payload, Stream; Console plus the `ConsoleStream` / `ConsoleInputStream` I/O handles; string interpolation (`$"…{expr}…"`).

Everything else is imported by name, per file:

```
import Yeet.Foundation.OS: File, Path;
import Yeet.Graphics.UI: Window, Button;
import Yeet.Foundation: Date, Logger;    // package-level: each name from its module
```

A type used without an import is a compile error that prints the line to add; an import the file doesn't use is a warning, and an error in a release build. A wad's extensions on a type are imported with `Type+` (`import Alice.Strings: String+;`). Each module's names are its own: the app and a wad may declare the same type name (a file imports the other module's under an alias), and two modules may add the same extension method, a file's own module's winning over an import. `yeet migrate` updates older sources.

<!-- BEGIN GENERATED MODULE TABLE — `yeet-platform list --markdown` writes this from the installed manifests; do not edit by hand -->
| Module | Types |
|--------|-------|
| `Yeet.Database.MySQL` | MySQL, MySQLDB, MySQLException, MySQLRow |
| `Yeet.Database.SQLite` | DB, DBRow, SQLiteException |
| `Yeet.Foundation.ControlBus` | Broker, BrokerCounter, BrokerFault, BrokerFlag, BrokerOverflow, BrokerStatus, ControlBus, ControlBusPacket, PacketHandler, Subscription |
| `Yeet.Foundation.Coordinator` | Coordinator |
| `Yeet.Foundation.Crypto` | AES, Base64, Certificate, Crypto, Hash, HashAlgorithm, JWT, KeyPair, Password, Random |
| `Yeet.Foundation.Data` | CBOR, CSV, DataTree, JSON, MessagePack, Serializable, TOML, XML |
| `Yeet.Foundation.EventLoop` | EventLoop |
| `Yeet.Foundation.Geometry` | Mat4, Quat, Vec3, Vec4 |
| `Yeet.Foundation.Logging` | LogLevel, Logger |
| `Yeet.Foundation.OS` | Args, File, FileInfo, FileLock, FileWatcher, InterfaceAddress, OS, Path, Process, ProcessResult, Signal, Stdio, System, UnixSocket, WatchEvent |
| `Yeet.Foundation.Observe` | LogEvent, Meter, MetricCounter, MetricGauge, MetricHistogram, TraceSpan, Tracer |
| `Yeet.Foundation.Reflect` | Mirror, Reflectable |
| `Yeet.Foundation.Store` | Store |
| `Yeet.Foundation.Stream` | BufferStream, FileStream, NetworkStream, NullStream |
| `Yeet.Foundation.TLS` | TLSStream |
| `Yeet.Foundation.Time` | Date, Duration |
| `Yeet.Foundation.Timer` | BackgroundTimer, TimerHandler, WindowTimerHandler |
| `Yeet.Graphics.Bitmap` | Bitmap |
| `Yeet.Graphics.RichText` | RichText |
| `Yeet.Graphics.Theme` | ComponentStyle, ThemeRegistry |
| `Yeet.Graphics.UI` | Badge, Button, Checkbox, ContextMenu, Divider, Dropdown, EventHandler, Expander, FileDialogOverlay, GridContainer, HorizontalList, Image, Label, Menu, MenuBar, MenuItem, ModalOverlay, MultiLineTextInput, NumberInput, Overlay, ProgressBar, RadioGroup, RenderContext, ScrollView, SelectList, Slider, Spacer, Splitter, StatusBar, Style, TabView, TextInput, ToastOverlay, Toggle, UIClickable, UIContainer, UIContainerBase, UIControl, UIDraggable, UIEditable, UIElement, UIEvent, UIEventType, UIStyleable, VerticalList, Window, ZStack |
| `Yeet.Hardware.Serial` | SerialPort |
| `Yeet.Media.Audio` | Audio, AudioClip, AudioCodecException, AudioCodecs, AudioDecoder, AudioEncoder, AudioFramer, AudioOutput |
| `Yeet.Net.HTTP` | AsyncHTTP, AsyncRequest, CancelToken, CancelledException, ConnectionException, DNSException, HTTP, HTTPOptions, HTTPResponse, NetworkException, StreamHandler, StreamSink, TLSException, TimeoutException, URL |
| `Yeet.Net.OTLP` | OTLPExporter |
| `Yeet.Net.Sockets` | Datagram, Socket, SocketException, TLSContext, TLSSocket, UDPSocket |
| `Yeet.Net.WebSocket` | WebSocket, WebSocketConn, WebSocketMessage, WebSocketRequest |
| `Yeet.System.FFI` | Pointer |
| `Yeet.System.Memory` | MemoryMap |
| `Yeet.System.Sandbox` | Sandbox |
<!-- END GENERATED MODULE TABLE -->

`Yeet.Testing` (`YeetTest`, …) is in the prelude under `yeet test`.

A wad, or an app, can ship native modules, C and C++ code behind a manifest, written to the native wad contract ([`yeet_native_wad_contract.md`](yeet_native_wad_contract.md)); [`yeet_native_modules_guide.md`](yeet_native_modules_guide.md) writes one, checks it (`yeet wad check`) and publishes it.

### Tests and Demos

The transpiler ships two test suites plus a demo gallery:

- **`platform/transpiler/tests/run_all_tests.py`** — the full transpiler gate covering syntax, codegen, and behavior across many suites; `yeet-platform test compiler` (and `test all`) runs it as the `transpiler` phase.
- **`platform/transpiler/tests/run_tests.py`** — the functional suite, which compiles *and runs* `.yeet` programs and checks their output.
- **`demos/`** — ~80 example programs, from `hello`-style basics to `uigen` (SVG generator) and `fractal` (Mandelbrot renderer), a large gallery of UI widget demos (`button`, `slider`, `tabview`, `menubar`, …), and networking, SQLite, and MySQL examples.

Larger standalone applications (for example a CLI client and the SVG art generator) live in their own project repositories rather than under `demos/`.
