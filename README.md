# Yeet

Yeet is a compiled, object-oriented programming language inspired by Objective-C's
message-passing syntax and Smalltalk's philosophy that everything is an object. The
toolchain transpiles Yeet to C++ and compiles it to a native binary; the standard
library and platform modules are shipped as native code behind a stable module contract.

> **Full documentation lives in [`docs/README.md`](docs/README.md)** — language overview,
> the complete standard-library module table, the native-wad contract, and the design
> docs. This page is the short version.

## License

Yeet is GPLv3 **with a runtime library exception**, the same arrangement GCC uses.
Programs you build with Yeet are yours to license however you like, closed source
included; Yeet itself — the transpiler, the CLI, the standard library — stays free, and
a modified Yeet that is distributed must be released under the GPLv3. See
[`LICENSE`](LICENSE), [`LICENSE.RUNTIME-EXCEPTION`](LICENSE.RUNTIME-EXCEPTION), and the
plain-language summary in [`LICENSING.md`](LICENSING.md).

## Platform

Yeet runs on Linux. Debian, Ubuntu and Mint are scripted; the UI module builds against
Blend2D (built from source by the installer). Other distributions work with the listed
dependencies installed by hand.

## Install

From the repository root:

```bash
./check_deps.sh                    # what is installed and what is missing
sudo ./install_deps.sh             # install what is missing (Blend2D is built from source)
cd cli
python3 ../platform/transpiler/yeetc.py build      # builds the CLI as ./yeet
./yeet setup --transpiler "$(cd ../platform/transpiler && pwd)"
```

Put `cli/yeet` on your `PATH`. See [`docs/README.md`](docs/README.md) for the optional
pre-built SDK, excluding optional modules, and the full build story.

## Quick start

```bash
yeet new cli hello                 # scaffold a project: cli, gui or lib
cd hello
yeet run                           # build, then run
yeet test                          # run the project's tests
yeet check src/main.yeet           # syntax and codegen check, no compilation
```

## Documentation

- [`docs/README.md`](docs/README.md) — overview, standard library, module table
- [`docs/yeet_language_overview.md`](docs/yeet_language_overview.md) — the language
- [`docs/yeet_syntax_reference.md`](docs/yeet_syntax_reference.md) — syntax reference
- [`docs/yeet_native_modules_guide.md`](docs/yeet_native_modules_guide.md) and
  [`docs/yeet_native_wad_contract.md`](docs/yeet_native_wad_contract.md) —
  writing and shipping native modules
- [`CHANGELOG.md`](CHANGELOG.md) — releases and **known limitations**
- [`app_kit/reference/known_issues.md`](app_kit/reference/known_issues.md) — behavioural
  gotchas (byte-indexed strings, value-type semantics, closure capture, null safety)

## Contributing

Yeet itself is GPLv3: a distributed modification of the toolchain must ship its source
under the GPLv3. The demos under `demos/` and the examples in `app_kit/` are additionally
offered under the MIT license so they can be copied into your own programs freely.
