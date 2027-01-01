# Yeet Module Selection — Design

Status: **proposed; nothing implemented.** Decisions taken with the owner on
 are recorded in §8. Amends the platform-modules design §1 ("installed
= present") and §3.4 (the `requires` skip). Anchors are by symbol; line numbers drift.

---

## 1. The rule

A platform build is made from the modules that are **present and selected**. Present is
what it always was: a directory under `platform/modules/` whose `extern/manifests/` holds a
manifest. Selected is new: every present module, minus the ones a selection excludes.

- **A selected module must have everything it needs, and its tests must pass.** A missing
  system library, header, tool or service is a failure that names what is missing and how
  to install it, never a skip.
- **An excluded module is not part of that platform build.** It has no library in the SDK,
  no entry in the registry and no tests in the gate. Its files stay on disk.
- **Nothing is deleted to exclude a module.** The owner tests the platform under several
  module sets, which deleting would make impractical.
- **The selection is a property of the platform tree, not of the user.** It needs nothing
  in `~/.config/yeet`, so a fresh copy of the tree works before `yeet setup` has run.

---

## 2. Today, stage by stage

| Stage | Where its module list comes from |
|---|---|
| Registry, codegen, SDK build, monolithic build, contract tools, receivers pass | `platform_dirs.module_roots()` / `platform_extern_dirs()` |
| Version fingerprint | `platform_dirs.fingerprint_dirs()`, which is `module_roots()` |
| Gate: module tests, C++ tests, SDK prune (`yeetp._prune_sdk_sources`) | `platform_dirs` |
| App build against an installed SDK | The **tree's** registry. The SDK does not record which modules it holds |
| `install_deps.sh`, `check_deps.sh` | Hard-coded package and probe lists |
| `yeet-platform list`, `deps`, `remove` | `CmdModule.installedModulesIn:` scans the directory itself (Yeet) |
| `tools/gen_app_kit.py`, `tools/verify_docs.py`, `tools/check_lane_kinds.py`, `check_blocking.py`, `tools/survey_calls.py`, `tools/rollout_check.py` | Each globs `platform/modules/*` itself |
| About 12 test files | Each globs `platform/modules/*` itself |

The first three rows already share one function. The design puts the selection there and
moves every other row onto it.

The manifests are **committed**. `yeet-platform build` regenerates each generated manifest
only to compare it with the committed one (O6, `tools/check_manifest_regen.py`); it never
writes one. So the module list can be read from a fresh copy before anything is installed.

---

## 3. Design

### 3.1 The selection file

`platform/modules.local.json`, untracked (added to `.gitignore`):

```json
{ "exclude": ["Yeet.Database.MySQL", "Yeet.Graphics.UI"] }
```

- **Absent file:** every present module is selected. This is the default, and a fresh copy
  needs nothing created.
- **Names are module paths.** An unknown name is an error, never a silent no-op, so a typo
  cannot change what is built.
- **Only `exclude`.** Including a module again means taking it out of the list.

### 3.2 One command changes the selection

**Only `yeetp.py modules` changes the selection** (§3.5). `build`, `deps`, `install_deps.sh`
and `check_deps.sh` take no module options: they read the file. So dependencies cannot be
installed for one selection and the platform built for another.

| Command | Effect |
|---|---|
| `yeetp.py modules` | Show the selected modules |
| `yeetp.py modules --all` | Show every present module, the excluded ones tagged |
| `yeetp.py modules --exclude PATH[,PATH…]` | Exclude these, and write the file |
| `yeetp.py modules --include PATH[,PATH…]` | Select these again, and write the file |
| `yeetp.py modules --include-all` | Clear every exclusion, and write the file |
| `yeetp.py modules --config FILE` | Make FILE's selection the current one, and write the file |

A build matrix is a set of selection files, each made current with `--config` before a
build.

The one exception is a machine with no Python yet: `install_deps.sh --exclude PATH` installs
`python3`, then runs `yeetp.py modules --exclude PATH` before anything else. It changes the
selection through the same command, so it cannot disagree with the build.

### 3.3 One function, two lists

`platform_dirs` gets the selection and two clearly named lists:

- **`present_roots()`**: every module directory on disk. For what describes the tree's
  source: the version fingerprint, the committed app kit (K1), the committed `.yeeti`
  interfaces, and source-level tests that check every file.
- **`module_roots()`**: present minus excluded. For everything that builds, links or tests:
  the registry, codegen, the SDK, the gate, the dependency lists.

The fingerprint must use `present_roots()`. If it used the selection, toggling an exclusion
would change the fingerprint and `yeet-platform build` would bump `platform/version.txt` on
every toggle.

### 3.4 Validation

The selection is checked wherever it is read, with the rules `remove` already enforces
(platform modules design §3.3, `modpaths.is_compulsory`):

1. Core and every Foundation module cannot be excluded (§8, decision 7). Only the other
   packages' modules can: Database, Graphics, Hardware, Media, Net and System, 22 today.
2. A module cannot be excluded while a selected module's `build.dependencies` or `tests/`
   import it. The message names the dependent module. Today that means: excluding Bitmap
   needs Render and UI excluded too, and Theme needs UI; HTTP needs OTLP; Sockets needs
   WebSocket, and also HTTP and FFI, whose tests import Sockets.
3. An unknown name fails (§3.1).

### 3.5 `yeetp.py modules`

The single implementation of "which modules does this build have":

- **Showing** (`modules`, `modules --all`): one line per module: its path, compulsory or
  optional, its system libraries and whether each is present. With `--all`, excluded
  modules are listed too, tagged `excluded`.
- **Changing** (`--exclude`, `--include`, `--include-all`, `--config`): validate the result
  (§3.4) before writing anything, write the file, and say what changes ("drops
  libyeet_graphics_ui.a; blend2d and xcb are no longer needed"). A change that fails
  validation writes nothing.
- **`--json`**: the same output, for the CLI.

`yeet-platform modules` delegates to it.

### 3.6 Dependencies follow the selection

- **One table maps a system library to its package.** It merges `yeetc._HEADER_PACKAGES`
  and the probes in `check_deps.sh`, keyed by the library names manifests use
  (`curl` → `libcurl4-openssl-dev`).
- **`yeetp.py deps --apt`** prints the packages for the selected modules' `system_libraries`,
  plus the toolchain's own: compilers, cmake, Catch2, python3-clang, lldb.
- **`install_deps.sh`** installs `python3` first, then installs what `yeetp.py deps --apt`
  lists for the current selection (its one option, `--exclude`, is §3.2's exception). It
  builds Blend2D from source only when
  `Yeet.Graphics.UI` is selected.
- **`check_deps.sh`** reports the toolchain and the selected modules' libraries, using the
  same table.

Installed packages are never removed. Excluding a module only stops requiring them.

### 3.7 The SDK records its module set

`yeet-platform build` writes `<sdk>/modules.json`: the platform version, the selected
modules, the excluded ones, and the selection file they came from (`null`: none).

- **What can be imported is the tree's selection.** Importing an excluded module fails at
  `check`: "module 'Yeet.Database.MySQL' is excluded from this platform build", with the
  `yeet-platform modules --include` command that selects it again.
- **What can be linked is what the SDK holds.** A program importing a selected module whose
  library the SDK lacks (it was built with a different selection, or before the module
  existed) is built from source, with a warning, as a UI program already was against an SDK
  built without Blend2D (`yeetc._sdk_for_program`). It never reaches the link and fails
  there. The library in `lib/` is the signal, so an SDK from before this design works too.

*Implemented. This replaces the first draft's rule that the SDK's set overrides
the tree's: building from source covers an SDK that is out of step with the selection with
no second rule.*

### 3.8 The gate

- **It states its selection first:** "Building 36 of 38 modules. Excluded:
  Yeet.Database.MySQL, Yeet.Graphics.UI (platform/modules.local.json)." An excluded module
  is not a skip; it is not part of this build, and the line says so.
- **Module tests, C++ tests, O6 and the contract tools run over the selected modules.**
- **A program that needs an excluded module is left out by name**, with the module named
  ("imports Yeet.Graphics.UI, excluded from this platform build"). With no selection file
  nothing is ever left out, so a full gate stays exactly as strict. How each runner decides:
  - *Program runners* (`run_tests.py`, `run_demo_tests.py`, `run_demo_builds.py`, the docs
    gate): the program's imports (`platform_dirs.excluded_imports`); the docs gate also counts
    an excluded module's exported names, since a block may lean on the compiler's suggested
    import (`platform_dirs.uses_excluded`).
  - *Python suites*: `Reporter.left_out(name, source)` before a case builds a program, or
    `require_selected(source)` raising `LeftOut` inside one. A failure whose detail is the
    compiler's own refusal ("module 'X' is excluded from this platform build") for a module
    the selection really excludes is recorded as left out too, so a case that reaches the
    compiler is never a failure for that reason alone.
  - A left-out case is counted with the skips in the `##YEETTEST` line and listed apart in
    the footer ("left out: N (excluded modules)").
- **Tests of the tree's source read every present module**, the selection ignored:
  `Registry.for_platform(dir, present=True)` and `platform_dirs.present_extern_dirs()` for the
  registry invariants, the symbol checker, bindings, migration and the other suites that pin
  what the manifests say. `yeet migrate` reads the present registry too: it rewrites source.
- **The SDK prune already removes the files of a module no longer listed**
  (`_prune_sdk_sources`), so excluding a module and rebuilding drops its library.

### 3.9 The CLI

- **New:** `yeet-platform modules`, delegating to `yeetp.py modules`.
- **`list` and `deps`** ask `yeetp.py modules --json` instead of scanning, so there is one
  implementation.
- **`remove`** keeps deleting a *fetched* module (one in `platform/modules.lock`). For a
  module that is part of the tree it refuses and points to `yeet-platform modules --exclude`.

### 3.10 Closing the bypasses

- **Tools:** each tool in §2 that globs `platform/modules/*` uses `platform_dirs`:
  `present_roots()` for documentation and source checks, `module_roots()` for anything that
  builds.
- **Tests:** each test file that globs the directory is classified the same way. A test of
  the tree's source checks every present module; a test of the platform checks the
  selected ones.
- **A lint test** fails any new Python outside `platform_dirs.py` that globs
  `platform/modules/*`, so the next bypass is caught when it is written.

---

## 4. The two scenarios

**A fresh copy of the tree, nothing installed, no `~/.config/yeet`:**

```text
./install_deps.sh                                   # everything present
./install_deps.sh --exclude Yeet.Database.MySQL     # or: start without MySQL
cd cli && python3 ../platform/transpiler/yeetc.py build
./yeet setup --transpiler "$(cd ../platform/transpiler && pwd)"
yeet-platform build
```

`install_deps.sh --exclude` writes `platform/modules.local.json`, so the later build uses
the same selection without being told again.

**Everything installed; now drop UI (or MySQL):**

```text
yeet-platform modules --exclude Yeet.Graphics.UI    # checks dependents, writes the file
yeet-platform build                                 # rebuilds; UI's library leaves the SDK
yeet-platform modules --include Yeet.Graphics.UI    # and back
yeet-platform modules --all                         # every module, the excluded tagged
```

**A build matrix:**

```text
yeet-platform modules --config matrix/no-ui.json    && yeet-platform build
yeet-platform modules --config matrix/no-mysql.json && yeet-platform build
yeet-platform modules --include-all                 && yeet-platform build
```

---

## 5. argon2 becomes required

**Decision: option 1.** argon2 moves from Crypto's
`build.optional_system_libraries` to its `system_libraries`.

- **Why:** a module that is selected must have its dependencies, and argon2 has tests
  (`CryptoArgon2Tests.yeet`, `tests/cpp/test_password_jwt.cpp`,
  `tests/cpp/test_crypto_audit_20261203.cpp`).
- **What goes:** the optional-library mechanism, whose only user is Crypto. That is
  `modpaths.system_header_present` and the optional branch of the system-library
  resolution, the matching code in `bandolier.py`, `yeetc._compile_monolithic` and
  `yeetp.py`'s link-set code, the schema entry in `platform/schemas/manifest.schema.json`,
  and the `__has_include(<argon2.h>)` branch in `yeet_foundation_crypto.cpp` with its
  "this build has no argon2" error. The selector descriptions that mention that case are
  rewritten.
- **The cost, accepted:** Crypto is compulsory (Foundation), so every program that imports
  it links libargon2, and the machine it runs on needs `libargon2.so` (Debian package
  `libargon2-1`), even if it never hashes a password. The CLI is one: `Fetcher.yeet` imports
  Crypto. This is what CRYPTO-7 had avoided.
- **Unchanged:** `Password.hash:` always uses argon2id. It never falls back to PBKDF2.

---

## 6. Tests: no environment skips

**Decision.** Two conditions may skip a test, and each skip is printed
with its reason:

- **No display.** A test that needs a real window or input skips when neither `DISPLAY` nor
  `WAYLAND_DISPLAY` is set. Everything that can run headless runs headless.
- **No `mysql.local.json`.** The live MySQL test runs against a real server only when the
  developer has written its credentials file; without the file it skips with a warning.
  With the file, any failure fails the build, including a config the test's safety rules
  refuse (a non-loopback host, a root or admin user), which until now printed SKIP and
  passed.

Every other missing dependency of a selected module fails.

What changes:

| Today | Becomes |
|---|---|
| Suites skip without lldb, lldb-dap, cmake, valgrind, jsonschema, Blend2D headers, the SDK's UI library, Python 3.10/3.11 | A failure naming the dependency |
| The gate skips module C++ tests without cmake or Catch2 | A failure |
| A module's `requires` that is unmet skips its tests; **a typo in `requires` skips** | A failure. A typo is an unknown requirement and always fails |
| O6 skips without `clang++` | A failure |
| `test_nullcoal` skips when the transpile fails; `test_driver` when an expected file is missing; `test_line_directives_compile` when the program did not build; two suites when an expected directory is absent | A failure: these hide real errors |
| `run_tests.SKIP_RUN` lists files that "need blend2d" | Only files that need a display stay; the rest run headless |
| `network_test`, `tcp_test`, `socket_test` "need a listening server" | They start their own local server |
| `test_mysql_live.py` lives in the transpiler suite; without `mysql.local.json` it succeeds quietly; a config its safety rules refuse prints SKIP and passes | Moves into `Yeet.Database.MySQL/live/` (not `tests/live/`: every folder under `tests/` is a namespace segment, so `live` would not build; see §9); without the file it skips with a warning in the gate's summary; with the file every failure fails, a refused config included |
| `Testing.yeet` has no skip | `[self requiresDisplay]` only; no general `skip:` |

Left as they are, because they are not dependencies: the reviewed known-failure lists and
the docs-gate waivers. They live in files, and every run prints them.

---

## 7. Steps

| Step | What | Check |
|---|---|---|
| S1 | `platform_dirs`: reading the selection file, validation, `present_roots()` / `module_roots()`; the fingerprint on `present_roots()` | Unit tests: absent file, an exclusion, unknown name, compulsory, dependents; toggling an exclusion leaves the fingerprint unchanged |
| S2 | `yeetp.py modules` (show, `--all`, `--exclude`, `--include`, `--include-all`, `--config`) and `deps --apt`; the library-to-package table | A failed validation writes nothing; every `system_libraries` entry in every manifest has a package |
| S3 | SDK `modules.json`; a module the SDK lacks is built from source; the check-time error | An app importing an excluded module fails at `check` with the message; one importing a module the SDK lacks builds and runs |
| S4 | Gate: the selection line; phases over the selection | A build with MySQL and UI excluded passes and its SDK lacks their libraries |
| S5 | `install_deps.sh` / `check_deps.sh` from `deps --apt`; Blend2D only with UI | A fresh container with UI excluded installs no XCB and builds no Blend2D |
| S6 | CLI: `yeet-platform modules`; `list` / `deps` through `--json`; `remove` for fetched modules only | CLI tests |
| S7 | Close the bypasses (§3.10) and add the lint test | The lint test fails on a planted glob |
| S8 | argon2 required (§5) | Crypto builds and tests with libargon2; a box without libargon2-dev fails with the package name |
| S9 | The test policy (§6) | Each converted skip has a test that it now fails |

S1 comes first: everything else reads the selection through it. S8 and S9 are independent
of S2–S7.

---

## 7a. Testing the selection

The main risk is a stage that ignores the selection, so the central test asks every stage
for its module list and compares them.

| Layer | What it proves | Cost | When |
|---|---|---|---|
| T1 Selection logic | No file selects everything; each `modules` option does what §3.2 says; excluding Core, a Foundation module, a module still needed (build or `tests/` imports) or an unknown name is refused and writes nothing; **a selection file that cannot be parsed is an error, never read as "no file"**; `--all` tags excluded modules | Seconds, on a temporary copy of `platform/modules` | Every gate |
| T2 Every stage agrees | For several selections (none, MySQL out, UI and its dependents out, only Core and Foundation), the registry, codegen's module list, the SDK `CMakeLists.txt` targets, the gate's test projects, `deps --apt`, `yeet-platform list --json` and the SDK's `modules.json` list the same modules. No compiling | Under a minute | Every gate |
| T3 No new bypasses | The lint test of §3.10 fails on a planted file that globs `platform/modules/*` | Seconds | Every gate |
| T4 Invariants | Toggling an exclusion leaves the fingerprint and `version.txt` unchanged; the app kit (K1) and `.yeeti` checks pass with modules excluded | Seconds | Every gate |
| T5 Apps against an SDK | With MySQL excluded, an app importing it fails at `yeet check` with "excluded from this platform build"; selecting it again without rebuilding the SDK builds that app from source, with a warning, and it runs; excluding then rebuilding drops the module's library, including then rebuilding restores it | Minutes | When the selection code changes |
| T6 Full builds | Everything selected; only Core and Foundation; no UI (no Blend2D, no XCB); no MySQL; each of the 22 optional modules excluded with what it forces out | One full platform build each | A separate script, before a release or when the selection code changes |
| T7 Fresh machine | In a clean container: `install_deps.sh --exclude Yeet.Graphics.UI` installs no XCB and builds no Blend2D; the CLI and platform build; the SDK has no UI library; an app importing UI fails at `check`; `modules --include-all` and a rebuild bring UI back | One container build | Before a release |

## 8. Decisions and open questions

Decided with the owner, :

1. **Exclusion steps around modules; nothing is deleted** (§1). Deleting would make testing
   under several module sets impractical.
2. **The selection lives in the tree**, so a fresh copy needs nothing in `~/.config/yeet`
   (§3.1).
3. **Only `yeetp.py modules` changes it** (§3.2). Other commands take no module options, so
   they cannot use different selections. `--all` lists every module with the excluded
   tagged; `--include-all` clears the exclusions.
4. **Developer native modules are not baked into the SDK.** Platform modules design §3.2
   (`platform/modules/` hosts `Yeet.*` only) stands.
5. **argon2 is required**, option 1 (§5).
6. **No environment skips except a missing display and the opt-in MySQL live test** (§6).
7. **Core and Foundation stay compulsory.** Yeet is for Linux desktop and server
   applications, not embedded systems, so there is no target where Foundation is too much.
   Foundation carries the concurrency model (ControlBus, Coordinator, EventLoop, Store,
   Timer) and the system layer (OS, Stream, Time, Data, Crypto, TLS). Higher-level
   services, HTTP among them, stay outside it, so alternatives can exist.
8. **The live MySQL test is opt-in by its credentials file** (§6). The module's own tests
   need no server: they test refused and unresolvable connections, config parsing and the
   protocol code.

Open:

1. **Kernel capabilities** that a container or VM may block: the TSan lane (address-space
   layout), the ASan/UBSan lane (leak detection needs ptrace), the debugger tests (ptrace).
   The proposal is to fail with how to enable each, checked in the gate's first seconds.
   **Decided : keep skipping, with a message** — these are what the kernel
   allows, not dependencies a selected module brings, so they stay as the probes are.
2. **Restoring an in-tree module after `remove`.** With exclusion, `remove` is only for
   fetched modules (§3.9). Confirm.

---

## 9. Implementation notes

S1 to S9 are implemented. Where the code differs from the text above, or a row of §6 turned
out to have nothing to change:

1. **The live MySQL test is `Yeet.Database.MySQL/live/`** (`run_live.py`, `main.yeet`,
   `mysql.local.json.example`), beside `tests/`, not inside it: `yeet test` reads every folder
   under `tests/` as a namespace segment and refuses `live`. `.gitignore` follows.
2. **`run_tests.SKIP_RUN` was stale.** None of its 70 names was a program in
   `tests/functional/` any more (they had moved into the modules' YeetTest suites and the
   demos). It is now `NEEDS_DISPLAY`, empty, and a name in it that is not a program fails.
3. **`network_test`, `tcp_test`, `socket_test` are demos.** `run_demo_builds.py` builds them
   and runs none of them (console demos are built only), so nothing skips them and nothing
   was changed. `tcp_test` already serves itself on localhost; `network_test` calls
   httpbin.org. Making them run in the gate would be new tests, not a removed skip.
4. **Left as they are, being kernel capabilities (§8 open item 1):** the TSan and ASan/UBSan
   lanes' probes, the debugger suites' "cannot launch a process here" (ptrace), and
   `test_fuzz`'s sanitizer build.
5. **Left as it is, not being a dependency:** `test_lexer_ascii`'s "native lexer binary not
   built" (the tools phase builds it after the transpiler phase).
6. **`yeet-platform list` and `deps`** read `yeetp.py modules --all --json`; `list` tags the
   excluded modules, `deps` lists the selected ones and names the excluded once.
7. **Tests of the tree's source read every present module** (`Registry.for_platform(dir,
   present=True)`, `platform_dirs.present_extern_dirs()`); `yeet migrate` too (§3.8, §3.10).
8. **A failure that is the compiler's own refusal of an excluded module** ("module 'X' is
   excluded from this platform build") is recorded as left out by `Reporter.fail`, so a
   suite needs an explicit `left_out` only where its check never reaches the compiler.
9. **The gate's closing lines repeat** the selection (when anything is excluded) and the
   MySQL live test's skip, after the timing table.

