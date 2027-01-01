# repros

Findings are written up in `ADVERSARIAL-AUDIT--.md` at the repo root.
All single files build with `YEET_NO_SDK=1 python3 platform/transpiler/yeetc.py build <file>`
unless a row says otherwise. Results are from platform v0.100.781, g++ 13.3.

| file | finding | how to run | what you see |
|---|---|---|---|
| `scalar_sibling_scope.yeet` | P2-1 | build, run; again with `YEET_RAW_SCALARS=0` | default: `y=9007199254740992.0  y+2=9007199254740994  y%10=2`; with `=0`: `…993 …995 3` |
| `scalar_sibling_scope_accumulator.yeet` | P2-1 | same | default: `36028797018963968.0`; with `=0`: `36028797018963972` |
| `unhomed_offload_race.yeet` | P2-2 | build, run 3×; `YEET_TSAN=1` build for the race report | `double free or corruption`, SIGABRT; TSan: 9 data races |
| `list_teardown_segv.yeet` | P2-3 | build or release | prints `built`, then SIGSEGV (400,000 nodes; debug fails from 20,000, release from 200,000) |
| `enum_method_self.yeet` | P2-4 | build | g++ errors: `'penny' is not a member of 'En::Coin'`, `conversion from 'En::Coin*'` |
| `wad_src_redirect/run.sh` | P2-5 | `TRANSPILER_DIR=…/platform/transpiler ./run.sh` | prints `666` (unhashed `lib/`), then `777` (a file outside `vendor/`) |
| `wad_src_redirect/run_cli.sh` | P2-5 | `YEET=…/yeet TRANSPILER_DIR=…/platform/transpiler ./run_cli.sh` | after `wad load`: edit `lib/` → builds, prints `666`; edit `src/` → `content hash mismatch` |
| `ext_float_return.yeet` | P2-6 | build, run | `ext (Float) half on 5 -> 2 … [7 asF] / 2 -> 3` beside the method's `2.0` and `3.5` |
| `nil_send_release.yeet` | P2-7 | `yeetc.py release`, run `release/nil_send_release` | `method on nil that never touches self: 7`, then SIGSEGV reported at line 0 |
| `bench_cliffs.yeet` | P2-9, P2-15 | release | `map set 1M: ~1090 ms`, `return 1M-array property x2000: ~1260 ms`, `200 forEach over 1M: ~1650 ms` |
| `throw_non_exception.yeet` | P2-10 | build, run | `Unhandled unknown exception`, SIGABRT |
| `precedence.yeet` | P2-11 | build | `cannot assign 'Int' to 'r', which is 'Bool'` |
| `leaked_cpp_errors/*.yeet` | P2-12 | build each | a raw g++ message instead of a Yeet diagnostic |
| `slice_clamp_inconsistency.yeet` | P2-14 | build, run | Bytes `b1`–`b4` return data where Array `s1`–`s4` throw |
| `silent_numeric_edges.yeet` | P2-14 | build, run | `clamp inverted 10`, `rand 10`, `toFloat nan inf 8.0`, `fromAscii 1 1 1` |
| `check_accepts_undeclared.yeet` | P2-17 | `yeetc.py check`, then `build` | check: `✓ … OK`; build: `'totl' was not declared in this scope` |
| `frontend_deep_not.yeet` | P2-18 | `yeetc.py check` | Python traceback, `RecursionError: maximum recursion depth exceeded` |
| `binary_tree_cycle_warning.yeet` | P2-19 | build | `warning: 1 potential retain cycle … mutual reference between 'T.l' and 'T.r'` |

P2-1 also has three standing repros in the gate: `platform/transpiler/tests/scalar_diff/sibling_retype_*.yeet`,
listed in `scalar_diff/known_failures.txt` until the fix lands.

P2-2 and P2-3 have standing repros too: `platform/transpiler/tests/hostile_shapes/` (`chain_teardown`,
`chain_adopted_across_lanes`, `nested_offload_shared_object`), listed in its `known_failures.txt`.
