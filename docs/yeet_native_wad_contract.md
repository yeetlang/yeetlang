# Yeet Native Wad Contract — v1.1

Status: **published (imports step 3-9b), and enforced.** The tools T1–T5 check it (§3): they fail `build-platform` for the stdlib, `platform/extern` and the native test wad, `yeet wad check` (T6) runs them on a wad, and `yeet publish` requires it. Every manifest in the tree declares `"contract": "1.1"`.
**1.1 (platform modules design v0.1, step P3b) spells the manifest's dependency fields out and separates the two kinds of dependency.** The `build` section's fields are `dependencies` (was `deps`), `system_libraries` (`sys_libs`), `system_headers` (`sys_headers`) and `native_dependency` (`native_dep`, with `cmake_variable`, `library_name`, `environment_variable`); a variant's `sys_libs` is `system_libraries` too. The wads a project depends on moved from `yeet.json`'s top-level `dependencies` to its `wad.dependencies` section. The old spellings are refused — by the registry in every build, by `yeet`'s project loader, by T1 — each with a pointer to the new name, and **`yeet migrate` rewrites both files** (`transpiler/field_names.py` is the one place that knows the names). R6 gained the dependency rules T2 checks (`R6.dependencies`, `R6.platform`). No other rule changed.
For wad authors: [`yeet_native_modules_guide.md`](yeet_native_modules_guide.md) writes, checks, uses and publishes a native module step by step.
Amended in imports step 3-10 (no rule for a module changed, so it stays 1.0): a project loads its own `extern/`, so a wad's own code and tests use its native modules when the wad is checked, tested or published on its own, and an app may ship native modules too (§1.1, R1); §6's first limit is gone. Amended in 3-11: T2 checks that each export belongs to one module (R0, `R0.unique`), and T5 reports a wad no build can load as a finding (§3); §6's last limit is gone. Amended in 3-12a and 3-12b: a wad may hold native modules only, with no Yeet sources, and the CLI fetches one; `yeet.lock`'s hash of a fetched wad covers its native code (§1.1, §6). Amended in 3-13 (the manifest doesn't change): a project's extern directory carries its generated interface, `interfaces/<Namespace>.yeeti`, which `yeet wad interface` writes from the manifests; T2 fails when it is missing or doesn't match them (R4, `R4.yeeti`), so `yeet wad check` and `yeet publish` require it (§1.1).
Amended with platform modules design v0.1 step P2 (no rule for a module changed, so it stays 1.0): a **platform module** is a wad of native modules only, hosted by the platform at `platform/modules/<Path>/` (its `yeet.json`, `extern/`, `tests/`), first-party (`Yeet.*`), built into the SDK and gated by `yeet-platform`; its project namespace is its module path (R1 reads "under the namespace" as "the namespace itself" there, checked by T2's `R1.path`), and `platform/extern` is a legacy location, empty since Serial moved to `platform/modules/Yeet.Hardware.Serial/`. The tools take the hosted directories from `transpiler/platform_dirs.py`.
Amended with Project Onevalue phase 6: generated code holds every primitive and every untyped value as Core's 16-byte `::Yeet::Core::Value`, and the conversion to a native's raw parameter is **generated from the route's `param_types`** — so `param_types` is required on every argument-taking route (**B1**), the seam must survive every module header (**R8**, T3), and T5 binds each result into the declared `returns`. A native's own signatures do not change.
History: v1.0 (`yeet_native_wad_contract_v1_0.md`, the contract as published, before the field names were spelled out); the drafts, the last of which, `yeet_native_wad_contract_v0_6.md`, records the adoption step by step; the imports design v0.13 (§0) records how its phase 3 implemented this contract.

Changes from v0.6:
- **Published as 1.0:** the rules are in force (§2, "Rules"), the adoption is complete (§4), and §1 describes the mechanism as built. The findings N1–N12, all resolved, are condensed in §1.4.
- **Each rule says what checks it** ("Checked"), and what no tool checks.
- **R4, R6:** `contract` is checked by T1, in the gates and in `yeet wad check`; the compiler doesn't read it. (v0.6 said the compiler rejects an unknown major version, and so did the manifest schema's description, corrected with this version.)
- **§6:** the limits that a native module's author meets today, with where each is tracked.

**Purpose.** This is the published, tool-enforced standard that native code follows to expose a Yeet interface. It applies equally to the stdlib, to `platform/extern`, and to third-party wads. If the stdlib were exempt there would be two standards, and only third-party code would ever test this one.

---

## 1. Native modules

### 1.1 Mechanism

A native module is a manifest in an **extern directory**: `platform/stdlib`, a platform module's `extern/` (`platform/modules/<Path>/extern`; the legacy `platform/extern` while a tree still has one), or a project's `extern/`, beside its `yeet.json` (a wad's, an app's, or a platform module's — which is a wad of native modules only, hosted by the platform). Each has the same layout:

```
manifests/<mod>.manifest.json   the module: exports, types, routing, files, build, abi (R4)
interfaces/<Namespace>.yeeti    the Yeet surface, generated from the manifests (checked by T2, not compiled)
interfaces/<Type>.yeet          the Yeet surface as protocols, written by hand (optional; checked by T2, not compiled)
<base>.h / <base>.cpp           the native code, named by the manifest (R1)
tests/                          verification programs (optional)
```

- There is no module list: every `manifests/*.manifest.json` present is a module (imports design §12 Q11). Order comes from `build.dependencies`.
- The stdlib's and the platform modules' (`platform/modules/*/extern`, and the legacy `platform/extern`'s) are compiled into the SDK. A project's own (its `extern/`) and each of its wads' are compiled into each program that uses them, monolithically and against the SDK: the resolver finds the project's `extern/` (since imports step 3-10) and `<wad>/extern` for each wad in a build. A wad's own code and tests use its native modules whether an app vendors the wad or the wad is checked, tested or published on its own, and a wad may hold native modules only, with no Yeet sources (imports step 3-12a). Every file is found through the manifest that names it.
- A module path provided twice in a build, or an exported name declared by two manifests, is a hard error.
- Each extern directory's **generated interface** lists its modules' Yeet surface for the people who use them: every exported type, with its form, its properties and its routed selectors, each with its parameter and result types. It is rendered from the manifests (imports step 3-13): a project's is `interfaces/<Namespace>.yeeti` (`Bob.Gizmo.yeeti`), written by `yeet wad interface`; `platform/extern`'s is `extern.yeeti` (`transpiler/wad_interface.py`); the stdlib's is `stdlib.yeeti` (`transpiler/gen_yeeti.py`, which also reads the transpiler's dispatch tables). Nothing compiles it. T2 fails when a project's or `platform/extern`'s is missing or doesn't match the manifests, and the transpiler's tests (`verify_yeeti.py`) when the stdlib's is out of date.
- Wads ship source (§5 Q5): `yeet publish` bundles a wad's `extern/`, and the hash `yeet.lock` records for a fetched wad, which the CLI checks before each run, build and test, covers its `extern/` as well as its `src/` (imports step 3-12b).

### 1.2 The binding principle

From Serial's header (`platform/modules/Yeet.Hardware.Serial/extern/yeet_hardware_serial.h`), ratified before this contract and kept by it:

> The source of truth is a flat C ABI — `extern "C"`, fixed-width types, opaque handle. No C++ overloads/templates/by-value C++ objects at the boundary. Yeet's rich types are marshalled by a paper-thin C++ view.

### 1.3 The object model a native author meets

| Concern | As built |
|---|---|
| C++ namespaces | Each module's own, from its path (R1): `::Yeet::Foundation::OS`, Core's `::Yeet::Core`, a wad's `::Alice::Charts`. `::Yeet` holds only first-party module namespaces, none inline. |
| Generated code | Includes the headers of the modules a program uses, defines `Payload`'s data (`::Yeet::Core::Payload::_constants()`), then emits each module's Yeet code, its extensions included, in its namespace (an app's root plus folder path, `::Shop::Backend::Primary`; a script's `::Main`; a wad's path; `::Yeet::Testing`; only the generated glue in `::app` — imports v0.14 M9), and `int main` at global scope. It names every type in full and writes no `using namespace`. |
| Yeet object | `::std::shared_ptr<T>`, created by a static `init()` that calls `make_shared`. A class without a superclass gets no common base; `YTObject` (Core) is opt-in by subclassing. |
| Values | **At a native's parameter** `Int` is `int64_t`, `Float` `double`, `Bool` `bool`, `String` `const ::std::string&` (or a `::std::string_view`); a nullable one `::std::optional<T>`; `Bytes` is Core's class (`::Yeet::Core::Bytes`), and it is the only Yeet type for byte data: file or network contents, packets, encoded or PCM audio; a typed primitive `Array#Int` / `Array#String` is a `::std::vector<int64_t>` / `<::std::string>`, an untyped `Array` a `::std::vector<::Yeet::Core::Value>`. A `::std::vector` of a narrow scalar (`uint8_t`, `int16_t`, `int32_t`, `float`, `char`, …) is no Yeet type at all: no Yeet code can build one, so `gen_manifest.py` refuses it at the boundary; `Map` and `Set` Core's `YeetMap`/`YeetSet` templates. A type a manifest declares is its `types.*.cpp`. **In generated code** every one of those primitives, nullable or not, and every untyped element is Core's 16-byte tagged `::Yeet::Core::Value` (Onevalue); the generated call converts to the native's parameter through the seam R8 names, by the route's declared `param_types`, and a native's result boxes back through `Value`'s constructor. |
| Exceptions | `::Yeet::Core::Exception : ::std::runtime_error`, and Core's hierarchy (`HandleClosedException` among them). |
| Crash frames | `::Yeet::Core::_YeetFrameGuard`, backed by the thread-local `::Yeet::Core::_yeet_call_stack`. |
| Type forms | `ptr`, `value`, `ref` and `handle` (R4, "Forms"). |
| Handles | Core's `NativeHandle` (R5). |

### 1.4 Findings N1–N12

Found while this contract was drafted (v0.6 gives each in full); all resolved.

| | Finding | Resolved |
|---|---|---|
| N1 | Wad extern loading wasn't wired. | Imports step 1b-3c: the resolver collects `<wad>/extern`, codegen routes it, the native code is compiled into the app (`test_wad_native.py`). |
| N2 | No manifest schema. | 3-3: `platform/schemas/manifest.schema.json`, checked by T1. |
| N3 | Manifest fields and files that nothing in the transpiler read: `abi`, `always_linked`, Serial's `build.system_includes` and `build.self_contained`, `interfaces/*.yeet`. | Documentation, checked: the tools read `abi` (a handle's `release`, T2) and `interfaces/*.yeet` (T2); Serial's two fields went in 3-4. `build.sys_headers` is read by nothing either (found in 3-9b). |
| N4 | Serial's C symbols carried `yeet_`, not R1's `yeet_hardware_serial_`. | 3-4; T4 checks every module's. |
| N5 | Third-party views inside `namespace Yeet`; codegen emitted `Payload` into it. | 3-4 (Serial, the test wad), 3-6a (Core declares `Payload`). |
| N6 | HTTP's header defined 15 unprefixed libcurl macros. | 3-5c: the shims moved into its source; T3 checks every header. |
| N7 | Module names were bare and global (`import Serial;`). | Paths: `path` in 1b-2, bare imports rejected in 1d, `module` is the path since 3-4 (Serial) and 3-5a (the stdlib). |
| N8 | Out-of-tree sources had to be named `yeet_stdlib_<mod>.*` (the build globbed the prefix). | 3-2, 3-4, 3-5b: every file is taken from its manifest. |
| N9 | Manifests didn't name every file (UI's named 2 of 7). | 3-2, 3-5b: every file is named by exactly one manifest, and the SDK is built from them. |
| N10 | Manifests and generated code relied on `using namespace Yeet;`. | Manifests written in full in 3-5c (checked by T2), codegen in 3-6b. |
| N11 | Modules named like types (16 of 36) made inline namespaces and broad `using namespace` ambiguous. | 3-5c: no inline namespaces; references between modules written in full. |
| N12 | Nine routing templates constructed another module's `Bytes`. | 3-8a: `Bytes` is Core's (§5 Q7). |

---

## 2. Rules

Each rule ends with what checks it. Rule ids in a tool's report (`R3.macros`, `T5.const`) name the rule and the check.

### R0. Homogeneity: every Yeet name is a C++ type

- Every name a module exports to Yeet maps to **exactly one C++ type with the same name**, in the module's C++ namespace (R1).
- A `using` alias to a smart pointer of that same type counts as the same name (e.g. `BitmapPtr = shared_ptr<Bitmap>`).
- Not allowed: Yeet names with no C++ type behind them (a static facade forwarding to another class), Yeet names whose C++ type has a different name, and routing-only pseudo-types exported as public names.
- **Internal routing keys** are allowed, marked `"internal": true` in the manifest. They are never exported and never importable.
- **Private C++ helpers** are allowed: helpers without a Yeet name (Core's regex engine behind `[String matches:]`, Core's `NativeHandle`) are implementation details. They are not exported, and they live in the module's namespace.
- An exported name is unique among all the manifests in a build (imports design D13). Types declared in Yeet source may share a name across modules.
- Core's built-in types (`Int`, `Float`, `Bool`, `String`, `Array`, `Map`, `Set`) are the exception: they map to C++ types of other names (`int64_t`, `::std::string`, `::std::vector`, Core's `YeetMap`), which codegen knows itself.

The stdlib's five violations (`Args`, `Window`, `MySQL`, `DBus`, `UIStyleable`, out of 178 names) were fixed in imports step 2c.

*Checked:* T2 (`R0.type`: an export with no same-named C++ type in the module's files, Core's built-in types exempt; `R0.internal`; `R0.unique`, since imports step 3-11: an export another module a build can load exports too, the stdlib's, `platform/extern`'s, `Yeet.Testing`'s or another checked module's), T4 (helpers' symbols are in the module's namespace). A name two manifests export stops the build, and T5 reports such a wad's modules as `T5.module` (no build can load them).

### R1. One naming map, derived from the module path

| Artifact | Rule | `Alice.Charts` | `Yeet.Graphics.UI` | `Yeet.Core` |
|---|---|---|---|---|
| Yeet import path | `Author.Package(.Module)*` | `Alice.Charts` | `Yeet.Graphics.UI` | `Yeet.Core` (the prelude, never imported) |
| C++ namespace (views, types, private helpers) | the path with `::` | `::Alice::Charts` | `::Yeet::Graphics::UI` | `::Yeet::Core` |
| C ABI symbol prefix | the segments lowercased, joined with `_`, plus `_` | `alice_charts_` | `yeet_graphics_ui_` | `yeet_core_` |
| Macro prefix | the segments uppercased, joined with `_`, plus `_` | `ALICE_CHARTS_` | `YEET_GRAPHICS_UI_` | `YEET_CORE_` |
| Header / source | the segments lowercased, joined with `_` | `alice_charts.h/.cpp` | `yeet_graphics_ui.h/.cpp` | `yeet_core.h/.cpp` |
| Library | the same | `alice_charts` | `yeet_graphics_ui` | `yeet_core` |
| Manifest `module` | the full path | `Alice.Charts` | `Yeet.Graphics.UI` | `Yeet.Core` |

- **Segments** are capitalised identifiers, `[A-Z][A-Za-z0-9]*`, so every path is a valid C++ namespace that can't reach `std` or a keyword, and the lowercased names are unambiguous. Two paths that differ only in case are rejected (their file names would be the same). Segments are lowercased as written: `ControlBus` gives `controlbus`.
- **A project's native module** (a wad's, or an app's) has a path under the project's namespace: the namespace plus at least one segment (`Alice.Charts.Plot` in the wad `Alice.Charts`). An app that ships native modules therefore has a namespace whose segments follow these rules too.
- **`::Yeet` holds only module namespaces.** Core is `::Yeet::Core` like any other module. The `Yeet` author, the `::Yeet` namespace and the `yeet_`/`YEET_` prefixes are reserved for first-party code.
- **Apps and scripts** are never imported and their names aren't checked (imports design §11), so their generated code goes in one fixed namespace, `::app`, which no wad can reach (wad segments are capitalised).
- **Multi-file modules.** The main header is `<base>.h`; further files are `<base>_<part>.h/.cpp` (`yeet_graphics_ui_widgets.h`). A backend built as its own library is a variant: library `<base>_<variant>`, files `<base>_<variant>.h/.cpp` (UI's headless renderer, `yeet_graphics_ui_headless`). The manifest names them all (R4).
- **References between modules are written in full** (`::Yeet::Core::Exception`, `::Yeet::Foundation::OS::File`) in headers, manifests and generated code. Module namespaces are never inline, and nothing opens `::Yeet` or a package namespace with `using namespace` (N11).

*Checked:* T2 (`R1.module`; `R1.path`: segments, case, the project's namespace, the reserved author; `R1.files`), T4 (`R1.symbols/*`: C++ symbols in the module's namespace), T3 (`R3.macros`: the macro prefix). A project's namespace is also checked by `yeet wad check` and `yeet publish`, and a wad's by the resolver at import and by `yeet wad load` (the CLI's validator).

### R2. The ABI boundary

This rule keeps the binding principle (§1.2) and makes it enforceable:
- The C layer uses only fixed-width integers, `double`, `const char*` (UTF-8), buffer plus length, and opaque `void*` handles, and its functions carry the module's C prefix.
- No C++ types cross the C layer, and no exceptions cross it.
- The C++ view is the only place that converts to Yeet types, and the only place that throws. It throws Yeet exceptions, and never lets a native exception escape.
- The view lives in the module's C++ namespace (R1) and adds nothing outside it.

*Checked:* T4 (`R2.c-prefix`: unmangled symbols carry the C prefix; `R1.symbols/*`: the view's symbols are in the namespace). The C layer's types and exceptions aren't checked: the manifest's `abi` lists the functions, and nothing compares it with the header.

### R2.spi. Provider interfaces

R2 lets a module's C layer use only fixed-width integers, `double`, `const char*`, buffer plus length and opaque `void*`. A module that lets another native module plug in — a codec, a backend — needs to pass it a **table of function pointers**, a native-to-native interface R2 never anticipated. R2.spi permits exactly that shape and no more:

- A module may publish a *provider interface* in one of its headers: a C struct whose name carries the module's C prefix and ends in a version (`_v1`), whose first two fields are `uint32_t abi_version` and `uint32_t struct_size`, and whose other fields are R2 types or function pointers whose parameters and results are R2 types (a pointer to the interface's own prefixed C structs counts as R2 `ptr`).
- A provider passes its struct to the module's registration function as an opaque `const void*`; the registry validates `abi_version` and `struct_size`, then stores the pointer without copying or freeing it.
- Instances of the struct have static storage duration. Later versions **append** fields only, and a reader uses an appended field only when `struct_size` covers it, so an older provider stays loadable.

A provider (e.g. a codec wad) needs nothing new on its side: its only exported symbol is the prefixed descriptor, which T4 already accepts, and it registers explicitly from Yeet (a type with `+ install`), not through a static initialiser. The first provider interface is `yeet_media_audio_codec_v1` (Yeet.Media.Audio).

*Checked:* T3 compiles the header alone (R3). T2 (`R2.spi`) checks each published provider-interface struct — the `_vN` suffix, the module's C prefix, and the two leading fields — over every module's headers.

### R3. Header hygiene

- Each header is self-contained: it compiles on its own after Core's header (`yeet_core.h`).
- `#pragma once`.
- No `using namespace` at namespace scope.
- Every macro carries the module's macro prefix. Shims for system macros are `#ifndef`-guarded and don't define the system name themselves.
- A header defines nothing outside its own namespace, except `extern "C"` declarations that carry its C prefix.
- A header includes other modules' headers by their R1 names and names their types in full (R1).

*Checked:* T3 (`R3.isolation`: each header a manifest names compiles alone; `R3.macros`: no macro without the prefix, against Core's), T4 (what the module's objects define). Not checked: `#pragma once`, `using namespace`, and what a header declares without defining a symbol.

### R4. Manifest

- A published JSON Schema defines the manifest (`platform/schemas/manifest.schema.json`), with a required `"contract": "<major>.<minor>"` field (R6).
- `module` is the full path, as is `path`.
- Every `types.*.cpp` value, and every C++ name in a routing or property template, is fully qualified (`::Yeet::Foundation::OS::File`, `::std::shared_ptr<::Yeet::Foundation::OS::File>`) and belongs to the module's namespace, to Core, or to the C++ standard library. Generated code doesn't rely on `using` directives to resolve them (N10).
- Every function a template calls is the module's own (its C prefix or its namespace) or an allow-listed Core helper.
- The manifest names every file the module ships: headers, sources, and each variant's files. Codegen and the build take them from the manifest, never from a hardcoded list (N9).
- The `build` section spells its fields out (1.1): `dependencies` — the libraries (`cpp.lib` names) of the native modules this one links, Core's `yeet_core` among them, which give the build its header and link order; `system_libraries` (`-l<name>`), `system_headers` (documentation), `system_includes`, `native_dependency` (an out-of-band native library found at build time: `name`, `cmake_variable`, `probe_header`, `library_name`, `environment_variable`, `provision`, …). A variant's `system_libraries` replaces the module's. The 1.0 spellings (`deps`, `sys_libs`, `sys_headers`, `native_dep` with `cmake_var`/`lib_name`/`env`) are refused with a pointer; `yeet migrate` rewrites a manifest.
- `exports` is the single source of truth for which Yeet names the module provides (§5 Q3). The imports resolver and its registry (imports design D9) use it. `interfaces/*.yeet`, where present, is checked against the manifest: its types are exports, and its methods are the routed selectors. The generated interface (`interfaces/<Namespace>.yeeti`, §1.1) is rendered from the manifests, and must match them.

**Forms** (§5 Q4). Two manifest fields say how a type behaves in C++. The C++ spelling is always `types.*.cpp`; codegen doesn't read a type's `form`, which documents it and is checked by the tools (T2: a handle's `release`; T3: a value isn't a pointer). How a routed send renders is the routing block's `receiver_form`:

| `receiver_form` | The receiver in C++ | A routed send renders | Lifetime |
|---|---|---|---|
| `ptr` | `::std::shared_ptr<T>`, an object (`types.*.cpp` spells the `shared_ptr`) | `recv->call` | reference-counted; copies share the object |
| `value` | `T`: copyable data with no resource behind it, never a pointer (R5) | `recv.call` | copied. Parameters of a manifest's value type are passed by value; codegen's own value types (`String`, `Array`, `Map`, `Set`, …) by const reference, so a mutating selector can't be sent to such a parameter |
| `ref` | `T&`: an object owned elsewhere that outlives the program's use (EventLoop's `[EventLoop shared]`) | `recv.call` | owned by the module |
| `handle` | `T`, a class deriving from Core's `NativeHandle` (R5) | `recv.call` | R5: shared, released once, `close` optional |
| `static` | none: a class method | the template as written (a full expression) | – |
| `free` | the template places `{recv}` itself | the template as written | – |

A type's `form` in `types` takes the same names (`ptr`, `value`, `ref`, `handle`); `handle` requires `release` (R5). In a template, `{0}`, `{1}`, … are the arguments, `{recv}` the receiver and `{args}` the arguments as a comma-prefixed tail.

*Checked:* T1 (`schema`, `contract`), T2 (`R1.module`; `R4.types/*` and `R4.templates/*`: names written in full, in the module's namespace, Core's or std's; `R4.files`: every header and source named once and present; `R4.interfaces`; `R4.yeeti`: the generated interface is present and matches the manifests), T5 (every routed selector and property whose parameters are typed, `param_types`, compiles, and links against the SDK: `T5.codegen`, `T5.compile`, `T5.link`, `T5.const`, `T5.types`, `T5.module`; an untyped one isn't sent). The compiler doesn't read `contract`.

### R5. Lifetime and ownership: handles are automatic

A **handle** is any native resource that Yeet code holds through an opaque pointer, such as a port, window, stream, or connection. Handles follow the same lifetime model as ordinary Yeet objects: they are reference-counted and released when the last reference goes away.

1. **The manifest form `handle`.** A handle type is declared with `"form": "handle"` and a `"release"` entry naming its C ABI release function, listed in the module's `abi`:
   ```json
   "types": {
     "SerialPort": { "cpp": "::Yeet::Hardware::Serial::SerialPort", "form": "handle",
                     "release": "yeet_hardware_serial_close" }
   }
   ```
   `value` is for true values, copyable data with no resource behind it. It is never used for a pointer.
2. **One Core wrapper.** Core's `NativeHandle` (a private helper, R0: no Yeet name) holds the raw pointer and its release function. Every handle type derives from it and adds the operations its C ABI offers, so native authors write no lifetime code. Copying a handle in Yeet shares it; it doesn't duplicate the resource.
3. **Release runs exactly once**, triggered by whichever comes first: an explicit `close`, or the last reference going away. Copies share the state behind one mutex, so the release runs once even when copies are closed or dropped on several threads.
4. **`close` is optional and idempotent.** It releases a resource early, for example closing a port now. Calling it twice is harmless. `close`, `isOpen` and the bool conversion (`if (port)`) come from the wrapper; `isOpen` and the bool conversion are queries and never throw.
5. **Using a closed handle raises a Yeet exception, and never crashes.** Each operation takes the pointer through `raw("<Type>")`, which throws `HandleClosedException` (a Core subclass of `Exception`, in the prelude) once the handle is closed. A module's own type of that name shadows it with a warning (imports design D6).
6. **A handle made from `nullptr` is closed**: an open that fails returns a closed handle, which tests false, closes harmlessly and throws on anything else.
7. **Requirements on the release function:** it is safe to call with `nullptr`; it never throws; it can run on any thread, because the last reference may be dropped on a background thread.
8. **Cycles.** Reference counting can't reclaim cycles. A handle doesn't hold references back to Yeet objects; a callback target is held weakly.

*Checked:* T2 (`R5.release`: a handle names a `release` in its `abi`, with the module's C prefix), T3 (`R5.value`: no `value`-form type is a pointer), T5 against the SDK (`R5.behaviour`: for each handle type a class method opens without arguments, closing twice is harmless, and once closed each other selector throws `HandleClosedException` or returns, at least one throwing). Not checked: the release function's requirements (7) and cycles (8). Core's C++ tests (`test_native_handle.cpp`) test the wrapper.

### R6. Versioning

- A module declares its own `version` and the `contract` version it follows. This document is contract `1.1`; the toolchain knows major version 1 and reads 1.1's field names (R4): a manifest declaring `1.0` is reported, and `yeet migrate` rewrites it.
- **Two kinds of dependency, in two places.** A native module's link dependencies are its manifest's `build.dependencies` (R4), by library: per module, because a wad can ship several modules and link order among them is per module. The wads a project depends on are its `yeet.json`'s `wad.dependencies` (`{"Alice.Charts": {"source": "git+…", "ref": …}}`): what `yeet wad load` fetches into `vendor/remote` and locks. A wad that depends on another wad's native module declares that wad there; the platform's modules are never declared there (installed = present). A platform module's `requires` (design §3.4) is neither: an environment the machine must provide.
- Every `build.dependencies` entry resolves: to a module the platform hosts, to one of the wad's own, or to a module of a wad listed in `wad.dependencies`.
- A platform module (hosted; design §3.3) depends on the compulsory set — Core and every Foundation module — and, if it is optional, on modules of its own package (UI → Theme, OTLP → HTTP, WebSocket → Sockets); a compulsory module depends on compulsory modules only; a platform module has no `wad` section.
- A module provided twice in a build is a hard error.

*Checked:* T1 (`version` and `contract` present; `contract` of a known major, and not 1.0; the 1.0 field names, each with its new name). T2 (`R6.dependencies`: every `build.dependencies` entry resolves as above — another wad's module by its R1 library prefix against `wad.dependencies`, since a dependency wad isn't loaded by the check; `R6.platform`: a hosted module's dependencies, and no `wad` section or malformed `requires` on a platform module). The registry (every build: a module provided twice; a manifest with 1.0's names). Not checked: that a listed wad really ships the module (`yeet wad load` finds out).

### R7. Lane kinds: no type ships unclassified (Homelane; see `platform/docs/HOMELANE-design.md` §6 for design history)

- Every `ptr`-form type carries a **lane kind** — the one assertion about the C++ the compiler cannot make
  itself: how an instance behaves when it crosses a lane. The author writes it as a `///` directive on the
  class (never a macro, R3): `/// @lane handle` (one owner at a time: a socket, a file, a device — moved at a
  cross-lane capture), `/// @lane service` (callable from any lane: the C++ locks, is atomic, or posts to the
  object's home lane), `/// @lane data` (an actor, home-laned like a user class) or `/// @lane record`
  (immutable after construction). `gen_manifest.py` writes it to `types.<T>.lane_kind`. A `handle`-form
  (NativeHandle) type may carry one; a `value`/`ref` type never does (a value is copied across lanes).
- A member of a `handle` or `data` class may say `/// @lane service` (`lane_kind` on its selector or property
  entry): *this* member is safe from any lane. A `record` has nothing to override; a `service` type's members
  already are.
- The kind must be honest about the C++: a `service` member locks, is atomic or posts; a `record` has no
  non-const public member; a `handle` owns a descriptor or native context. The reviewed escape hatch is a
  `// @lane-ok: <reason>` comment on the class or member, echoed in the gate's report.

*Checked:* T2 (`R7.lane`: an unmarked `ptr`-form type is a finding — a hard error, no warning period; a kind
outside the four; a kind on a value; a member override that isn't `service` or sits on a type that admits
none). L1 `check_lane_kinds` (the clang-based checker: each kind's discipline, read from the member bodies;
the hatches listed). The compiler's use of the kinds — the H11 home check on a `handle`, the trampolines on a
`data` type — is Homelane's, not this contract's.

### R8. The value boundary (Project Onevalue)

> The Value representation (tags, size, inline-string limit) and the full boundary-helper
> table are generated from the source in [`yeet_value_abi.md`](yeet_value_abi.md).

- Generated code holds a Yeet primitive (`Int`, `Float`, `Bool`, `String`), a nullable primitive or enum and
  every untyped value as **one** type, Core's 16-byte tagged `::Yeet::Core::Value`. A native keeps its raw
  parameters (§1.3); the conversion between the two is **generated per call from the manifest**, never left
  to C++ overload resolution: each argument of a routed send goes through the seam its declared
  `param_types` entry names — `yeet_arg_int` / `yeet_arg_float` / `yeet_arg_bool` (unboxed by the declared
  type: a Float where an Int is declared is the type error; an Int widens to a Float parameter), `yeet_arg_string`
  (a view: a heap String by reference, an inline String by copy, never a promotion) and `yeet_arg_opt_*`
  for a nullable; a `null` entry declares an opaque slot (a closure, a handler, a generic element) that passes
  as it is; an exported type passes as it is; a literal is left bare.
- So **every argument-taking route declares its `param_types`**, one per keyword. A closure slot
  (`closure_args`), a type-argument slot (`type_args`) and a slot an `as_string` / `as_double` entry already
  converts are declared by those keys. `gen_manifest.py` reads the types off a `YEET_API` member, a `YEET_SET`
  setter (the field's type) and a constructor-with-args; a sugar route declares them by hand in the
  `module.json`.
- A route's `returns` is what the C++ produces: a native's `int64_t` / `double` / `bool` / `std::string` /
  `optional<T>` / `shared_ptr<T>` result boxes to exactly one Value through `Value`'s constructor (no wrapper is
  emitted), so the declared type is checked by compiling a binding of the result into it.
- No module header may alter the seam: after the module's main header Core's `Value` is still 16 bytes,
  `yeet_arg_int/float/bool` still return `int64_t/double/bool`, `yeet_arg_string` still binds to
  `const std::string&`, and every raw primitive still boxes. A stray overload of a `yeet_arg_*` name, a macro
  or a redefinition in a module header is a finding.
- A native that takes a String should take `const ::std::string&` or a `::std::string_view`, not a
  `::std::string` by value: the view then costs nothing for a heap String and one short copy for an inline one.
- A `Value` does **not** convert to `const ::std::string&` by itself (the conversion is
  `explicit`). A routed send never needed it — the seam is `yeet_arg_string` — so a native that compiled
  through the manifest is unaffected. Hand-written C++ in a wad that passed a `Value` where a
  `const std::string&` was expected now writes `v.str()` (a view, good until the lane has read eight more
  inline Strings this way) or `v.asString()` (a copy). `-DYEET_CORE_VALUE_STR_IMPLICIT=1` restores the implicit
  form for one release while a wad moves. An **unrouted** send to a native type (a selector no manifest
  declares for that receiver — manifests know no native inheritance, so `writeLine:` on a `FileStream` is
  one) hands a `String`-typed argument as a `YeetStrArg` view, which binds `const std::string&`,
  `std::string_view` and `std::string` but not `Value`: a native method that takes a `Value` String must
  be routed (B1 requires `param_types` on every argument-taking route; T5 compiles every routed selector).
- A native that takes a C `int` from a Yeet `Int` takes `int64_t` and narrows with
  `::Yeet::Core::yeet_narrow_int(v, "Type selector: param")`, which throws a catchable Exception outside the
  int range (audit §9; `tools/param_types_allowlist.txt` is empty and meant to stay so).

*Checked:* B1 `check_boundary_decl` (`undeclared`: an argument-taking route without `param_types`; all 1,053 in
the tree declare them). T3 (`R8.value_abi`: the probes above, compiled after each module's main header; proven
to fire on a deliberately hijacked header). T5 (`T5.compile`: each result bound into its declared `returns`;
the four primitives are one `Value`, so only an object-vs-primitive or void-vs-value misstatement is caught,
and a smoke method with an `Array` parameter is a template g++ only parses). Not checked: that a hand-declared
`param_types` entry is the type the C++ really takes — a wrong one is caught by the first program that sends
it (two were, by the demos, the day the boundary was spelled).

---

## 3. Tools and gates

The tools live in `platform/transpiler/tools/` (their README has the details). Each is static where it can be, exits non-zero on a finding, and takes extern directories or wads.

| Tool | Checks |
|---|---|
| T1 `check_manifest_schema` | R4: every manifest against the schema; R6: its `contract` version, and 1.0's field names reported with their 1.1 names. |
| T2 `check_native_names` | R7: every `ptr`-form type carries a `lane_kind` (`R7.lane`). R0: every export is a same-named C++ type in the module's files, no other module a build can load exports it too, and only exports (or `internal` keys) are routed. R1: `module`, the path's segments, a wad's namespace, file and library names. R4: `types` and templates written in full, in the module's namespace, Core's or std's; every header and source the module's directory holds is named by one manifest, and every named file exists; `interfaces/*.yeet` agrees with the routing; the generated interface (`interfaces/<Namespace>.yeeti`) is present and matches the manifests. R5: every `handle` type names a `release` function in the module's C ABI. R6: every `build.dependencies` entry resolves (`R6.dependencies`); a hosted module's dependencies stay in Core, Foundation and its own package, and a platform module has no `wad` section (`R6.platform`). |
| T3 `check_header_isolation` | R3: each header compiles alone after Core's (`g++ -fsyntax-only`) and defines no macro without the module's prefix (`-dM -E` against Core's). R5: no `value`-form type is a pointer (`static_assert(!std::is_pointer_v<T>)` in a generated probe). R8: after the module's main header Core's `Value` is still the boundary it declares (`R8.value_abi`: size, the `yeet_arg_*` signatures, every raw primitive boxing). |
| T4 `check_symbols` | R1, R2: `nm` over the module's objects (the SDK's libraries, or a wad's sources compiled): every strong symbol is `extern "C"` with the module's prefix or C++ inside the module's namespace. |
| T5 `gen_native_smoke` | A smoke program per module that takes every export as a parameter and sends every routed selector and property whose parameters are typed, compiled, and linked against the SDK when there is one. A mutating send to one of codegen's value types, which it passes as a const reference, is retried on a local copy, as a program would write it (`T5.const` only if the copy fails too). Against the SDK, it also checks R5's behaviour for each handle type a class method opens without arguments. A module of a project's `extern/` (a wad's or an app's) is built in a project that holds a copy of that folder as its own (imports step 3-10), so the project's Yeet sources play no part. Each result is bound into the route's declared `returns` (R8), so a declared return the C++ cannot produce is `T5.compile`. |
| B1 `check_boundary_decl` | R8: every argument-taking route declares its `param_types` (`undeclared`); a closure, type-argument, `as_string`/`as_double` or spread slot counts as declared, `null` declares an opaque slot. Pure Python over the manifests. |
| L1 `check_lane_kinds` | R7: each `/// @lane` kind against its C++ — a `service` member locks, is atomic or posts; a `record` has no non-const public member; a `handle` owns a descriptor or native context; `// @lane-ok:` hatches are reported. Skipped where clang++ is absent, like O6. |
| T6 `yeet wad check [dir]` | Runs T1–T5 as the gate over the native modules of the project (a wad, or an app) at or above `dir`, after the namespace rule `yeet publish` applies; against the installed SDK when there is one, else compiling T5's programs without linking them. A wad without native modules passes; a directory that isn't a wad is an error. The CLI hands it to `yeetc.py wad check`. `yeet wad interface [dir]` writes the generated interface T2 checks (imports step 3-13). |

`contract_report.py` runs T1–T5, O6, L1, K1, N1, F1, H6 and B1 and prints their report; with `--strict` it is **the gate**: a finding, or a tool that fails to run, fails it.

- **`build-platform`** runs the gate over `platform/stdlib`, every platform module's `extern/` and the native test wad after installing the SDK, and fails the build if it doesn't pass (`--fast` skips it, with the tests).
- **Wad authors** run T6, `yeet wad check`.
- **`yeet publish`** requires T6 to pass, and its bundle carries the wad's `extern/`, its generated interface included: native modules ship as source (§5 Q5).
- **Tests:** `test_contract_tools.py` (T1, T2, the gate's exit status), `test_contract_compile.py` (T3–T5), `test_wad_check.py` (T6, `yeet wad interface`, `yeet publish`), `test_contract_sdk.py` (T5's link mode and R5 checks, T4 over the SDK's libraries, T6 against the SDK).

**Yeet-side convention checks.** The compiler already warns on convention breaks, for example "defines 2 classes … one class per file is recommended". Import conventions (D4–D6 in the imports design) are checked by the compiler in the same style, so no separate linter is needed.

---

## 4. Adoption (complete)

Each phase was a step, or steps, of the imports design's phase 3 (its §0.8), each passing a full `build-platform`.

1. **Phase A (step 3-3):** the schema and the tools T1–T5, run report-only over the stdlib, `platform/extern` and the native test wad to size the work (the first report: imports design §0.9).
2. **Phase B (step 3-4):** Serial moved to R1–R5 as the reference implementation, first-party (`Yeet.Hardware.Serial`); handles (R5) and the forms were written down; the test wad adopted third-party names and gained a handle that needs no hardware.
3. **Phase C (steps 3-5 … 3-7):** the stdlib adopted the contract (3-5: module keys are paths; R1 file and library names; namespaces, manifests written in full, `contract`); generated code went into module namespaces and stopped adding anything to `::Yeet` (3-6); the language limits that depended on it were lifted (3-7: types keyed by module and name; extensions in their module's namespace).
4. **Phase D (step 3-8):** the stdlib's last findings were resolved (3-8a: `Bytes` joins Core, N12; 3-8b: T4's and T5's), then the gates blocked: in `build-platform`, in `yeet wad check` (T6) and in `yeet publish` (3-8c).
5. **v1.0 (step 3-9):** the docs and editors (3-9a), then this version and the guide for wad authors (3-9b). Amended in steps 3-10 … 3-13, as the header says.
6. **v1.1 (platform modules design v0.1, step P3b):** the dependency fields spelled out and separated (R4, R6), `yeet migrate`'s fields pass, T2's dependency rules; every manifest in the tree moved to 1.1 by that pass.
7. **Onevalue phase 6:** R8, the value boundary — `param_types` required on every argument-taking route (B1), the seam probed after every header (T3), results bound into `returns` (T5); every manifest in the tree declared by that pass (the generator's three new rules and hand declarations in the `module.json`s); the SDK ABI changed with it (a 16-byte `Value` where generated code held `int64_t` / `std::string` / `std::any`), marked by a minor bump of `platform/version.txt`.

---

## 5. Decisions

The questions the drafts left open, as decided (v0.6 has the reasoning).

1. **Stdlib file and library names follow R1** (`yeet_graphics_ui.h`, `libyeet_graphics_ui.a`), with no mapping table: a grandfathered table would be a second standard. Renamed in imports step 3-5b.
2. **Serial is first-party** (`Yeet.Hardware.Serial`, in the reserved `Yeet.` namespace) and the reference implementation. The third-party rules are exercised by the test wad (`Alice.Native.Tally`).
3. **The manifest's `exports` is the single source of truth** for a module's Yeet surface; `interfaces/*.yeet` is checked against the manifest (T2), and the generated interface is rendered from it (imports step 3-13).
4. **Handles are automatic (R5).** The `ptr`, `ref` and `value` forms are written down beside `handle` (R4, "Forms"), describing codegen's behaviour, with one fix: `ref` sends render `.`.
5. **Wads don't ship prebuilt libraries:** they ship source, compiled into the app. T4 checks the objects built from it.
6. **The platform has no hooks for any particular wad**, and none was needed to size the work.
7. **Templates that named another module's type (N12): `Bytes` moved into Core**, which settled all nine with R4 unchanged (imports step 3-8a).

---

## 6. Known limits

Limits a native module's author meets with this version, tracked in the imports design (§0.5):

- T5 sends a selector only when the manifest types every parameter (since R8 every argument-taking route does); closures, type, `self` and spread arguments aren't exercised, and its sends to an untyped `Array` are template code g++ only parses — so a `returns` lie on a route with an `Array` parameter, or a primitive declared as another primitive, is not caught by the binding.
- R5's behaviour is checked only against an installed SDK, and only for a handle type that a class method opens without arguments (Serial's `SerialPort` needs a device; `serial_test.yeet` tests it).
- The compiler doesn't read `contract`, and building a program runs none of the tools: a wad in `vendor/` is compiled as it is.

### 6.1 What the contract does not promise — the threat model in two sentences

- **First use is trust-on-first-use.** `yeet.lock` pins a dependency's commit and content hash, and every later `install` refuses a wad that differs — but on the *first* resolution there is no entry to check against, so whatever the fetch returned is what gets pinned. There is no signature and no publisher identity in this version; `yeet wad load` now says so on that first fetch. A registry story that opens this to strangers needs signed releases or a trusted-publisher model first (overview focus item #6).
- **A native wad is arbitrary code.** Its `extern/` tree is C++ compiled into your program and runs with your program's full privilege. The tools T1–T5 check *shape* — names, ABI, the value boundary, that every route compiles and binds — not *intent*: a wad that passes `yeet wad check` can still read your files or open a socket in a static initialiser. Installing one is the same act as adding a C++ dependency; `yeet wad load` prints a notice when the wad has an `extern/` tree. Read what you vendor.
- **The build-time tools run shell commands.** `yeet module` probes installed system libraries through `/bin/sh` (a pipeline with globs, which needs one); the library name comes from a manifest's `system_libraries` and is admitted only if it is letters, digits and `._+-` (`CmdModule safeLibName:`), so a hostile manifest gets "not present", not a shell. The CLI's remaining shell sites (`Publisher`, git plumbing) go through `[OS shell:]`/`[OS shellCapture:]` and are shell-quoted; the transpiler now warns at every non-literal `[OS shell:]`/`[OS shellCapture:]` so such a site has to be justified, and the argv forms with no shell (the Fetcher's `Process`, or `[OS exec:stdout:stderr:]`) are what they should move to.
