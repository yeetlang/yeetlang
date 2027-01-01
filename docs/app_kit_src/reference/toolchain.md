# Toolchain & build notes

How Yeet code is built, how the standard library is wired, and how this app kit is
produced. (Source: `docs/yeet_language_overview.md`, the native-wad contract, and the
app-kit roadmap.)

## The `yeet` CLI

The toolchain is driven by the `yeet` command:

```text
Project:     new <cli|gui|lib> [name]   init [name]   setup [--transpiler DIR]
Development: run   build   release   debug   check   emit   fmt   doc   watch   test
             migrate   completion
Packages:    wad load | list | unload | bake | check | interface   publish
Platform:    yeet-platform build | test [scope]   install   history   rollback
             release <major|minor|patch>   bump <major|minor|patch>
```

`yeet help` prints the full list with each command's options.

A project is described by a `yeet.json` manifest: `name`, `namespace`, `version`,
`src`/`tests` directories, the wads it depends on, a `payload` section (compile-time
constants + an embedded `assets/` dir, reachable through the `Payload` class), and its
build `targets`. `yeet new` scaffolds `cli`, `gui`, or `lib` projects.

## Two build modes

Yeet transpiles to C++17 and compiles with `g++` or `clang++`.

- **Monolithic** (default, no SDK): `yeetc` emits one C++ file and compiles it together
  with the sources of the modules it imports (and their dependencies). One translation
  unit — slower per build, but always available.
- **SDK** (after `yeet-platform test all` and `install`): `yeetc` emits a slim `main.cpp` + `CMakeLists.txt`
  and links against pre-built static libraries (`libyeet_core.a`, `libyeet_foundation_os.a`,
  …). Only user code recompiles, so builds are much faster. The SDK path is remembered in
  `~/.config/yeet/config`; a build silently falls back to monolithic if the `.a` files
  aren't found.

Both honour a `debug` / `release` mode. Compilation emits **selective includes** — only
the module headers a program actually imports (a hello-world gets `yeet_core.h`; an HTTP
program gets that plus `yeet_net_http.h`).

## Modules are data-driven (manifests)

There is no central module list. A module exists when its manifest is present under
`platform/modules/<Path>/extern/manifests/<mod>.manifest.json`. A manifest declares, in
JSON, the module's C++ `header`/`sources`/`lib`, its `build` dependencies and system
libraries, its exported `types` (Yeet type → C++ type + value/pointer form), the flat C
`abi`, and its `routing` (selector → C++ call template + return type). The loader
(`bandolier.py`) builds the dispatch, return-type and type registries from the manifests
present, and injects the right `#include`s and link flags. Each module's generated
interface, `extern/interfaces/<Namespace>.yeeti`, is rendered from its manifest and is
documentation only — never compiled.

Every module's C++ lives in the namespace of its path (`::Yeet::Foundation::OS`), and its
files and library are named from it (`yeet_foundation_os.h`, `libyeet_foundation_os.a`).
The rules a native module follows are the **native-wad contract** (T1–T5), checked by the
tools under `platform/transpiler/tools/` and gated by `yeet-platform test all` (its
`contract` phase).

## Manifests are generated from C++ marks (so they can't drift)

Each stdlib module's manifest is **generated from annotations ("marks") in its C++
header** by `gen_manifest.py` (which reads the header's Clang AST). A module opts in with
`"generated": true` in its stub, which enrolls it in the **O6 gate**
(`check_manifest_regen.py`): the `contract` phase regenerates the manifest from the marks and
fails if it isn't byte-for-byte what's committed. So the surface in this kit is tied to
the C++ and cannot silently rot. Each selector's prose (`description`) is harvested from a
`///` comment above its mark, and describes behaviour only — never the signature or types,
which are derived.

Building the whole platform needs a host with the usual compilers plus the modules' system
dependencies — the GUI stack (XCB + Blend2D) for `Graphics.UI`, and
`libargon2` / OpenSSL for `Crypto`. A sandbox without those can still regenerate and check
the modules that don't need them, but `yeet-platform test all` (and the `.yeeti`
regeneration it runs) belongs on a full build host.

## This app kit

Everything under `app_kit/` is produced by `platform/transpiler/tools/gen_app_kit.py` from
the committed manifests — the single source of truth — woven together with the
per-selector descriptions and the hand-written prose under `docs/app_kit_src/`
(this guide, these reference pages, the module summaries, and the examples). Regenerate it
with one command, and verify it hasn't drifted with `--check`:

```
python3 platform/transpiler/tools/gen_app_kit.py .            # rewrite ./app_kit
python3 platform/transpiler/tools/gen_app_kit.py . --check    # exit 1 if it differs from a fresh run
```

The generated pages (`api/`, `quickref.md`, `reference/census.md`, `reference/dependencies.md`,
and the README index) change only when the manifests change; the hand-written pages change
only when their source under `docs/app_kit_src/` changes. To update a selector's
description, edit its `///` in the C++ header and regenerate the module's manifest — the kit
then picks it up on its next build.
