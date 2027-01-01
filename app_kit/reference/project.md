# Projects — layout, `yeet.json`, and the build workflow

How a Yeet *application* (or library) is laid out and built, so you can go from
`yeet new` to a running binary. This is the whole-project companion to `guide.md`
(the language) and `api/<Module>.md` (the stdlib). A complete, buildable example is
in `examples/hello_cli/`.

## Project layout

```
myapp/
  yeet.json           manifest — name, namespace, version, source dirs, targets
  main.yeet           the entry file (a class with `+ (void) main`)
  src/                the project's code; every FOLDER under src/ is a namespace
  tests/              *Tests.yeet suites, run by `yeet test` (mirrors src/)
  assets/             files embedded at build time, reachable via `Payload`
```

- **Three units.** The **file** is the unit of visibility: a file sees the prelude, the
  types it declares, and what it `import`s — nothing else, not even a sibling in its own
  folder. The **folder** is the unit of namespace: every folder under `src/` is a namespace,
  the project's root (`yeet.json` `namespace`) plus the folder path (`src/Backend/Primary/` in root
  `Shop` is `Shop.Backend.Primary`; folder names are capitalised identifiers). Files directly
  in `src/`, and the entry file, belong to the root namespace. The **project** is the unit of
  distribution (versioning, publishing, dependencies). Import a sibling the same way as a
  wad's or the stdlib's type: `import Shop: Greeter;`. See `guide.md` → Imports.
- The **entry file** is named by a target's `input` (conventionally `main.yeet`), at the
  project root or under `src/`; either way it is in the root namespace.
- `tests/` holds `class XTests : YeetTest { … }` suites; `yeet test` compiles and runs them.
- `assets/` is embedded into the binary at build time and read back through the prelude
  `Payload` class — no file I/O at runtime.

## `yeet.json`

The real manifest from the `yeet` CLI's own project (abbreviated), showing every field
you normally set:

```json
{
  "name": "yeet",
  "namespace": "Yeet",
  "version": "0.100.4",
  "src": "src",
  "tests": "tests",
  "payload": { "assets": "assets" },
  "targets": {
    "_":        { "input": "main.yeet",     "output": "yeet" },
    "platform": { "input": "platform.yeet", "output": "yeet-platform" }
  }
}
```

- **`name`** — the project name. **`namespace`** — the project's **root namespace**: what
  every folder under `src/` extends, and the C++ namespace its code is emitted in
  (`"Shop"` → `::Shop`, `src/Backend/` → `::Shop::Backend`). Any capitalised dotted path but
  bare `Yeet` (reserved for the platform); a wad's is `Author.Package`.
- **`version`** — the project version.
- **`src` / `tests`** — the source and test directories (defaults `src` / `tests`).
- **`payload`** — compile-time data embedded in the binary: an `assets` directory (files
  reachable via `Payload`), and/or key/value constants read through `Payload` (e.g. a
  `VERSION`). Zero runtime overhead — it's a baked-in map lookup.
- **`targets`** — one or more build targets: an `input` entry file → an `output` binary
  name. The `_` key is the default target (`yeet build` with no target builds it); add
  named targets (like `platform` above) for extra binaries from the same project.
- **`versionFile`** (optional) — a file the build stamps with a version before compiling
  (the CLI's is `assets/version.txt`, which its binary reads through `Payload`). `yeet release`
  writes the platform's version, `X.Y.Z`; `yeet build` writes `X.Y.Z.N`, one higher on each
  build, so a binary rebuilt since the last release says so. The platform version is the
  linked SDK's `version.txt`.
- **Depending on wads:** a project lists the wads it depends on under `wad.dependencies`,
  keyed by each wad's root namespace, with a `source` and either a SemVer `version` range
  (`"^1.2"`, `"~0.4.1"`, `"1.0.0"`) or an exact `ref` (a tag, branch or commit):
  `yeet wad load <git-url> [ref|range]` adds one, `yeet wad load` re-materialises them all.
  Every wad of the build — direct and transitive — is vendored **flat** into
  `vendor/remote/<Namespace>/` (one dotted folder per wad, never nested), one version per
  namespace: the highest published `vX.Y.Z` tag satisfying every requirer, pinned in
  `yeet.lock` with its commit, content hash and requirers. A hand-placed wad goes in
  `vendor/local/<Namespace>/`. A wad of native modules only has no `src/`. (Not shown
  above — this project has no wad deps.)

## The `yeet` CLI workflow

```
Project:     yeet new <cli|gui|lib> [name]     scaffold a project
             yeet init [name]                  make the current dir a project
             yeet setup --transpiler DIR       record where the transpiler is (once per machine)
Develop:     yeet run [target] [-- args…]      build + run
             yeet build [target] [--release]   build a binary (debug default)
             yeet test                          compile + run the tests/ suites
             yeet watch                          rebuild/rerun on change
             yeet check                          type/validate without emitting
             yeet emit                           emit the generated C++ (to inspect)
Packages:    yeet wad load <git-url> [ref]      add a wad, with its dependencies
             yeet wad list / unload <ns>        list the project's wads, or remove one
             yeet publish                       publish this project to git (interactive)
Platform:    yeet-platform bump <major|minor|patch>   advance the platform version
```

- **Debug vs release:** builds are debug by default; `--release` (or `yeet release`) turns
  on optimization *and* promotes some warnings to errors — notably **an unused import is a
  warning in debug but an error in release** (so a release build keeps imports honest).
- **Two build modes** (automatic): with a platform **SDK** installed (`yeet-platform install`),
  the app links against prebuilt stdlib libraries — fast, only your code recompiles. With no
  SDK it falls back to a **monolithic** build (your code + the imported modules' sources in
  one unit) — slower, always available. Either way the program is identical. Only the stdlib
  headers your program actually imports are compiled in (selective includes).

## Starting points (`yeet new <template>`)

Each template is a one-file starting point you grow from. The real scaffolds:

**`cli`** — a command-line tool. Reads `[OS args]`, branches on the first word, writes to
`[Console stdout]`. (`examples/hello_cli/` is a filled-in, multi-file version of this.)

**`gui`** — a desktop app. Opens a `Window`, loads a theme (`ThemeRegistry loadFromFile:`),
builds a `MenuBar`/`Menu`, lays out widgets in a `VerticalList` with `applyRole:` styling,
subscribes to `ControlBus` for menu actions, and `[win run]`:

```yeet
import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket;
import Yeet.Graphics.Theme: ThemeRegistry;
import Yeet.Graphics.UI: Label, Menu, MenuBar, VerticalList, Window;

class App {
    + (void) main {
        Window win = [Window initWithTitle:"MyApp" width:900 height:600];
        [ThemeRegistry loadFromFile:"dark_theme.json"];
        MenuBar bar = [MenuBar init];
        Menu fileMenu = [Menu initWithTitle:"File"];
        [fileMenu addItem:"Quit" itemKey:"app.quit" shortcut:"Ctrl+Q"];
        [bar addMenu:fileMenu];
        [win setMenuBar:bar];
        VerticalList content = [VerticalList init];
        [content applyRole:"panel"];
        Label heading = [Label initWithText:"MyApp"];
        [heading applyRole:"heading"];
        [content addChild:heading];
        [win addChild:content flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];
        [ControlBus subscribe:@(ControlBusPacket)msg with:<win> do:{
            if (msg.key == "app.quit") { [win close]; }
        }];
        [win run];
    }
}
```

**`lib`** — a reusable library (a wad): a public class under `src/` plus a `tests/` suite,
no `main`. Its types are imported by other projects under its namespace.

## Tests

A test suite subclasses `YeetTest` (in the prelude under `yeet test`); each `- (void) testX`
method asserts with `[self assert:…]` / `[self assertNot:…]`, each with an optional
`message:` (`[self assert:(a == b) message:"a equals b"]`). The assertions take a Bool:
compare in Yeet (`==`, `<`, `[x equals:y]`, `[s contains:t]`) and assert the result:

```yeet
class GreeterTests : YeetTest {
    - (void) testGreet {
        String r = [Greeter greet:"World"];
        [self assert:(r == "Hello, World!")];
    }
}
```

## A minimal end-to-end app (see `examples/hello_cli/`)

```
hello_cli/
  yeet.json           name "hello", target main.yeet → "hello"
  main.yeet           entry: writes [Greeter greet:"World"] to stdout
  src/Greeter.yeet    a Greeter class, in the root namespace Hello
  tests/GreeterTests.yeet
```

Build and run it with `yeet run` from the project directory (or `yeet build` then execute
`./hello`), and `yeet test` to run the suite. `main.yeet` and the test each write
`import Hello: Greeter;` — every file imports what it uses, from the namespace that declares
it, whether that is a sibling, a wad or the standard library.
