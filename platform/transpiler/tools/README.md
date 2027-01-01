# check_stdlib_drift.py — Phase-0 stdlib routing drift guard

Static seam check between the two stdlib routing stores:
- declarative **manifests** (`stdlib/manifests/*.manifest.json`)
- hardcoded **codegen** dispatch (`transpiler/codegen_{messages,expressions,stdlib}.py`)

It implements checks **#1 (overlap)** and **#2 (dead-code)** from the migration
handoff. Check #3 (routed-but-doesn't-compile) needs a compiler and is not done here.

## Usage
```sh
cd platform
python3 transpiler/tools/check_stdlib_drift.py .          # human report; exit 1 if overlaps
python3 transpiler/tools/check_stdlib_drift.py . --json    # machine-readable (gen_yeeti/CI)
python3 transpiler/tools/check_stdlib_drift.py . --type File   # one type's detail
python3 transpiler/tools/check_stdlib_drift.py . --allow tools/drift_allowlist.txt
```
Accepts either the repo root or `platform/` as the path argument.

## Wiring into the platform build / CI
Run it as a gate; non-zero exit = unallowlisted overlap present:
```sh
python3 transpiler/tools/check_stdlib_drift.py "$PLATFORM_DIR" --allow transpiler/tools/drift_allowlist.txt
```
Allowlist format: one `Type.selector` per line; `#` comments allowed.

## Reading the output
- **HAZARD** — selector in BOTH stores. Manifest wins at dispatch, so the codegen
  branch is dead. Phase 1 = delete those branches.
- **codegen-resident per type** — `overlap (dead) + codegen-only`. A type is done
  when this hits 0. **Counts are a lower bound** — see LIMITATIONS in the script
  docstring; trust a `0` only when nothing from that type's area is UNATTRIBUTED.
- **UNATTRIBUTED** — selector literals with no single type guard in scope, grouped
  by source function for triage. Not credited to any type.

Verified against the current tree: all 22 SPLIT types are detected with no missed
overlaps, and manifest-clean == the 5 fully-migrated types
(AES, Crypto, EventLoop, Random, UDPSocket).

# receiver_report.py — receiver-type resolution report (imports design, step 2-2)

Builds every program under the given paths the way the toolchain builds them
(per project: `yeet test`'s `*Tests.yeet` together, each target or entry, every
other file outside `src/` alone; any other directory: each file alone), runs the
receiver pass (`transpiler/receivers.py`) on each build, and reports how many
message sends and dot accesses it resolves, by kind, with the most common
unresolved ones.

## Usage
```sh
python3 platform/transpiler/tools/receiver_report.py                  # the repo's programs
python3 platform/transpiler/tools/receiver_report.py demos --oracle   # also compare with codegen
python3 platform/transpiler/tools/receiver_report.py --list "receiver type unknown"
```
`--oracle` runs codegen on each build and compares, send by send, the receiver
type the pass found with the one codegen's own inference gives when it emits
that send, and checks that every extension call codegen emits is attributed to
that extension. Exit status 1 on a disagreement or a missed extension call.
`--list REASON` prints every unresolved send with that reason (or `all`).

## Reading the output
- **agree / pass stronger / pass weaker / disagree** — for instance sends:
  stronger means the pass typed a receiver codegen doesn't (a `match` binding,
  an extension's or enum method's declared result, a typed collection's
  element); weaker and disagree should be 0 (`test_receivers.py` checks it).
- **ext calls / ext missed / ext pass only** — extension calls codegen emits,
  those the pass attributes elsewhere (must be 0), and those only the pass sees.
- **not emitted** — sends codegen never generates (e.g. a class shadowing a
  prelude type).

# The native wad contract tools (imports step 3-3)

T1–T5 of the native wad contract (`docs/yeet_native_wad_contract.md` §3;
for wad authors, `docs/yeet_native_modules_guide.md`).
Each takes extern directories or wads (default: `platform/stdlib`,
every platform module's `extern/` under `platform/modules/`, the legacy `platform/extern` while it holds manifests, and the native test wad `transpiler/tests/native_wad`; the hosted directories come from `transpiler/platform_dirs.py`),
prints its findings grouped by rule (`--verbose` lists them all, `--json` for
machines) and exits 1 when it has any. `native_contract.py` holds what they
share: the module model (a manifest and the R1 names its path gives), the C++
name scanner, and the report.

| Tool | Checks |
|---|---|
| `check_manifest_schema.py` (T1) | every manifest against `platform/schemas/manifest.schema.json` (R4), and its `contract` version (R6): a 1.0 manifest is reported with each of its abbreviated `build` fields and the 1.1 name (`deps` → `dependencies`, `sys_libs` → `system_libraries`, …; `yeet migrate` rewrites it; `transpiler/field_names.py`) |
| `check_native_names.py` (T2) | R0: each export is a same-named C++ type in the module's files, routing only for exports (or `internal`), and no other module a build can load (the stdlib's, `platform/extern`'s, `Yeet.Testing`'s, the others checked) exports it too (`R0.unique`, imports step 3-11); R1: `module` = path, segments, file and library names; R4: `types` and templates written in full in the module's namespace, Core's or std's; every file named and present; `interfaces/*.yeet` against the routing; the generated interface, `interfaces/<Namespace>.yeeti` (`extern.yeeti` for `platform/extern`), present and matching the manifests (`R4.yeeti`, imports step 3-13; the stdlib's `stdlib.yeeti` is `verify_yeeti.py`'s); R5: a handle's `release` is in the `abi`; R6: every `build.dependencies` entry resolves — the platform's, the wad's own, or a module of a wad in `yeet.json`'s `wad.dependencies` (`R6.dependencies`) — and a hosted module depends on Core, Foundation and (an optional module) its own package only, with no `wad` section on a platform module (`R6.platform`, platform modules design v0.1 §3.3) |
| `check_header_isolation.py` (T3) | each header a manifest names compiles alone after Core's (R3), leaves no macro without the module's prefix (R3), no `value`-form type is a pointer (R5), and after the module's main header Core's `Value` is still the boundary it declares — 16 bytes, `yeet_arg_int/float/bool` returning `int64_t/double/bool`, `yeet_arg_string` binding to `const std::string&`, every raw primitive boxing (`R8.value_abi`, Onevalue phase 6) |
| `check_symbols.py` (T4) | the strong symbols the module's objects define: its C prefix or its namespace (R1, R2). Reads `<sdk>/lib/lib<lib>.a` with `--sdk`; compiles a wad's sources |
| `gen_native_smoke.py` (T5) | a smoke program per module: every export as a parameter type, every routed selector and property sent once (when the manifest types its parameters); compiled, and linked against the SDK with `--sdk`. A failure is reported against its selector. A mutating send to one of codegen's value types, which it passes as a const reference, is retried on a local copy (`Set#Int c = r; [c removeAll];`, imports step 3-8b). With `--sdk` it also runs R5's behaviour check for each handle type a class method opens without arguments: closed twice, then each other selector must throw `HandleClosedException` or return (imports step 3-4). A wad no build can load (an export another module exports too) is `T5.module` (imports step 3-11). Each result is bound into the route's declared `returns` (`Int v = [r count];`), so a declared return the C++ cannot produce is `T5.compile` (Onevalue phase 6; the four primitives are one `Value`, so only an object-vs-primitive or void-vs-value lie is caught, and a smoke method with an `Array` parameter is a template g++ only parses) |
| `check_manifest_regen.py` (O6) | a module whose stub says `"generated": true` has a committed manifest equal to what `gen_manifest.py` regenerates from its marked header (drift guarantee; needs `clang++`, skips without it) |
| `check_app_kit_gate.py` (K1) | `app_kit/` is a fresh, self-consistent `gen_app_kit.py` build (platform runs only) |
| `check_nullability_docs.py` (N1) | every selector's and property's description agrees with its derived return nullability (null-safety A): a `T?` return says when it is nil ("…, or nil when …"), a non-optional return never claims a nil result. Pure Python over the committed manifests; platform runs only |
| `check_boundary_decl.py` (B1) | every argument-taking native route declares its `param_types` (`undeclared`): the value boundary is generated from them (`yeet_arg_int`, `yeet_arg_string` as a view, `yeet_arg_opt_*`, chosen by the declared type, never by overload resolution). A closure, type-argument, `as_string`/`as_double` or spread slot counts as declared; `null` declares an opaque slot. Pure Python over the manifests (Onevalue phase 6; contract R8) |
| `contract_report.py` | runs T1–T5, O6, L1, K1, N1, F1, H6 and B1 and prints a summary; exits 0 (a report) unless `--strict`, which makes it the gate: it exits 1 if a tool finds anything or fails to run |

```sh
cd platform
python3 transpiler/tools/contract_report.py --strict --sdk ~/.config/yeet/sdk   # the contract phase's gate
python3 transpiler/tools/contract_report.py --sdk ~/.config/yeet/sdk            # the same, as a report
python3 transpiler/tools/check_native_names.py path/to/wad --verbose
python3 transpiler/tools/gen_native_smoke.py --module Yeet.Foundation.OS --keep /tmp/smoke
```

The gates block since imports step 3-8c (a report only from 3-3).
`yeet-platform test all` runs `contract_report.py --strict` in its last phase,
`contract`, against the scratch SDK laid out as installed, and fails if it finds
anything (`yeet-platform test all --only contract` reruns it alone). `yeet wad check [dir]`
(T6; the CLI hands it to `yeetc.py wad check`) runs it on a wad's (or an
app's) native modules, against the installed SDK if there is one, and passes a
project without any; T5 builds each such module in a project that holds a copy
of its `extern/` as its own (imports step 3-10). `yeet publish` requires it,
and bundles the wad's `extern/`. `yeet wad interface [dir]` (`yeetc.py wad
interface`) writes the generated interface T2 checks, from the manifests, with
`transpiler/wad_interface.py`; for a platform module, `yeet wad interface` in its directory; for the legacy `platform/extern`, run `python3
transpiler/wad_interface.py extern` from `platform/`. Tests:
`test_contract_tools.py` (T1, T2, and the gate's exit status),
`test_contract_compile.py` (T3–T5), `test_wad_check.py` (T6, `yeet wad
interface` and publish), `test_contract_sdk.py` (T5's link mode, T4's SDK
libraries, T6 against the SDK, an app's own module).
