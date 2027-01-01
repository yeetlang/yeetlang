# Alice.Native — the native test wad

A wad that ships a native module, `Alice.Native.Tally` (`extern/`), next to
Yeet source that uses it (`src/Summer.yeet`). It is the third-party fixture for:

- `test_wad_native.py` (Codegen-compile phase), which copies it into a project's
  `vendor/local/Alice/Native/` and builds and runs a program against it, and
  checks and tests it as a project of its own (`Summer` uses `Tally`; imports
  step 3-10);
- the native wad contract tools (`transpiler/tools/check_*.py`,
  `gen_native_smoke.py`), which `build-platform` runs over the stdlib,
  every platform module (`platform/modules/*/extern`, Serial first) and this wad (imports step 3-3); `test_contract_compile.py`
  checks that it passes T3 (headers) and T5 (smoke program).

It follows the native wad contract under third-party names (imports step
3-4): every name comes from the module's path, `Alice.Native.Tally` — the
namespace `::Alice::Native::Tally`, the C prefix `alice_native_tally_`, the
files and library `alice_native_tally` — and the manifest declares `contract`.
Its generated interface, `extern/interfaces/Alice.Native.yeeti`, lists the
module's Yeet surface (imports step 3-13): after changing the manifest, write it
again with `yeet wad interface` here, or the gate fails (T2, `R4.yeeti`).
Its `Counter` is a handle (contract R5) that needs no hardware: a counter on the
heap, with `[Counter live]` counting the ones not yet released, so the tests
can watch R5's behaviour (`test_wad_native.py`, and T5's checks).
