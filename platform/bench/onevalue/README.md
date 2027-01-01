# Onevalue phase 0 — measure before deciding

Not shipped, not in the gate. Answers handoff §7 phase 0: the cost of one tagged `Value`
against today's four representations, as ratios, so D2 / D3 / D7 are decided from numbers.

    ./run.sh              # all four groups, project release flags (-O2, hardening, -fwrapv)
    ./run.sh fib lexer    # a subset

`value.h` is the §4 sketch made concrete enough to time: 16 bytes, Int/Float/Bool inline,
strings refcounted (non-atomic, D5) with an optional inline form for ≤14 bytes, null a tag,
checked `+ -` exactly as `yeet_int_add` does today. It is a benchmark fixture, not the
phase-1 type.

Every variant in a group computes the same checksum and the run aborts on a mismatch.

## Results —, g++ 13.3, x86-64, 2 cores, -O2

Best of N; ratios against today's representation. Two runs agreed on every ratio to ±0.1
while absolute times moved ~30% with box load.

### (a) fib(32), recursive Int arithmetic

| variant | ratio |
|---|---:|
| today: raw `int64_t`, checked `+ -` (B5) | 1.00× |
| raw, unchecked (pre-B5, scale only) | 0.51–0.56× |
| **`Value`: tag check + checked `+ -`** | **2.05×** |

### (b) lexer-shaped loop (`charAt:`, `== "\n"`, whitespace test, `substringFrom:to:`, counters), per MiB

| variant | ratio |
|---|---:|
| today: `std::string` by value (SSO), raw checked Ints | 1.00× |
| `Value` everywhere, heap-only strings (D3 as written) | 2.15–2.26× |
| **`Value` everywhere, inline small strings** | **1.34–1.40×** |
| raw Ints + `Value` heap-only strings | 2.11–2.13× |
| **raw Ints + `Value` inline-small strings** | **0.84×** |

### (c) one String argument passed by value to a callee, ns per call

| bytes | today `std::string` | `const&` | `Value` heap | `Value` inline |
|---:|---:|---:|---:|---:|
| 1 | 2.4 | 0.8 | 3.3 (1.35×) | 2.1 (0.89×) |
| 8 | 2.5 | 0.4 | 1.8 (0.71×) | 1.2 (0.47×) |
| 24 | 16.0 | 0.4 | 1.7 (0.11×) | — heap — |
| 64 | 15.4 | 0.4 | 1.8 (0.11×) | — heap — |
| 256 | 15.3 | 0.4 | 1.7 (0.11×) | — heap — |
| 4096 | 70.9 | 0.3 | 1.5 (0.02×) | — heap — |

### (d) sum of a 4M-element Int array, per element

| variant | ratio |
|---|---:|
| today `Array#Int`: `vector<int64_t>`, `at:` checked, checked `+` | 1.00× |
| today untyped `Array`: `vector<std::any>` + `any_cast` | 4.06–4.11× |
| `Value`: `vector<Value>`, `Value` accumulator | 5.7–7.6× |
| `Value`: `vector<Value>`, tag checked at `at:`, raw accumulator | 3.07–3.24× |

### (b′) added for phase 3 — pooled heap-only strings

| variant | ratio |
|---|---:|
| `Value` everywhere, pooled `std::string` blocks (thread-local freelist, no inline form) | 1.90× |
| raw Ints + `Value` pooled blocks | 1.59× |

A block holding a real `std::string` would let a `Value` convert to `const std::string&` by
reference for every native, with no inline form to special-case. Pooling removes the malloc
but not the gap: 1.9× against 1.36× for inline small strings. Phase 3 therefore keeps the
inline form and gives the heap block a `std::string` instead, promoting an inline string to
a block only when a native asks for a reference.

## What the numbers say

- **D3 — yes, with an amendment.** The handoff's heap-only refcounted String is 2.1–2.3× slower on
  the lexer loop, because `charAt:` makes a 1-byte String per character and a heap string
  allocates where `std::string`'s SSO does not. With ≤14-byte strings stored inline in the
  `Value`, the String change is neutral-to-faster on the lexer and 9–50× faster for every
  by-value pass of a string over 15 bytes. The heap string needs an inline small form.
- **D2 — the doc's criterion ("drop if within ~2× on the lexer/parser loops") is met:** all-`Value`
  is 1.35–1.4× on the lexer-shaped loop; `fib` sits at 2.05×, on the line. Keeping raw Int
  locals is worth a further 1.65× on that loop (0.84× vs 1.4×). Lean drop, as the handoff
  does; the real lexer in phase 3 is the confirming measurement.
- **D7 — specialise typed primitive collections.** `Array#Int` as `vector<Value>` is 3–7× slower
  than `vector<int64_t>`: twice the bytes per element plus a tag check. That is a larger gap
  than the scalar one and in the shape of loop that dominates data work. Untyped `Array` as
  `vector<Value>` is still faster than today's `vector<std::any>` (3.1× vs 4.1×).

## Caveats

- Microbenchmark on a 2-core shared box; ratios held across runs, absolutes did not.
- `fib` and the loop are hand-written C++ in the shape codegen emits, not transpiled output.
  Phase 3 (the native lexer on `Value` strings) is the first measurement on real generated code.
- Today's whitespace test is `std::string::find(std::string)`, the `Value` one is `memchr` on a byte;
  that favours `Value` slightly in (b) and is part of why the hybrid row is under 1.0×.
- Not measured: atomic refcounts (D5 is resolved by Homelane), `Float`, `Map`/`Set`, object dispatch.

## Scalar loop — added

`scalar/` is a different kind of fixture from the groups above: the **real toolchain**
against a C++ baseline, not the `value.h` sketch. D2 ("no raw path for Int/Float/Bool")
was decided from (a) and (b), which are call- and string-shaped; nobody had measured a
pure-scalar loop, and the audit's number for one was outside the ~2× budget.

    scalar/run.sh      # needs the SDK built; builds release, debug and the C++ baseline

`scalar/b_loop.yeet` is the auditor's file verbatim: `sum = (sum + i*7) % 1000003` over
10⁸ iterations. `scalar/b_loop_baseline.cpp` is the same loop in C++ with the same checked
arithmetic (`__builtin_*_overflow`), so the only difference is the carrier of `sum` and
`i`: `int64_t` there, `::Yeet::Core::Value` here. All three binaries must print the same
checksum (`loop 316050`).

### Results —, g++ 13.3, x86-64, 2 cores, best of 3

| build | time | ratio |
|---|---:|---:|
| C++ `-O2`, checked `int64_t` | 0.430 s | 1.00× |
| Yeet release (`-O2`) | 1.769 s | **4.11×** |
| Yeet debug (`yeet build` default, no `-O`) | 22.48 s | 52×  |

The auditor measured 4.5× / ~50× on their box. The checked arithmetic is **not** the gap —
the baseline has it too. The gap is the boxing: tag check and unbox before each op,
re-tag after (`sum = yeet_int_remainder(yeet_int_add(sum, yeet_int_mul(i, 7)), 1000003)`
on two `Value`s). Where the time goes inside that is the next measurement; see the audit
report §2 for the agreed path (profile the `Value` scalar hot path first; one
representation stays).

### Profile —, callgrind on a 10⁶-iteration copy of the same loop

| | instructions / iteration |
|---|---:|
| C++ baseline (`base_small`) | **14** |
| Yeet release, total | **241** |
| — inlined in `App_meta::main` | 141 |
| — `Yeet::Core::operator+(Value const&, Value const&)`, 2 calls × 37 | 74 |
| — `yeet_int_mul(long, long)`, 1 call × 24 | 24 |

17× the instructions for 4.1× the time (superscalar hides most of the moves). Reading the
disassembly (`objdump -d -C build/b_loop_small`):

- **`operator+` is not inlined and its Int path pays for its cold paths.** The source is
  right — Int fast path first under `__builtin_expect`, then Float, `concat`, `arith_error`
  — but those cold paths live in the same function body, so at `-O2` the inliner rejects the
  whole thing and the Int path inherits the frame the cold paths need: six callee-saved
  pushes, a 232-byte stack frame, stack-protector canary set-up and check. The actual add is
  ten instructions (two tag loads, two compares, two loads, `add`, `jo`, two stores) inside
  a 37-instruction function.
- **`Value::release_()` is outlined** (an `.isra.0` clone, 13 call sites in `main`) even
  though it is a two-instruction tag test with `release_slow_` already `noinline`; every
  temporary `Value` in the expression pays a call to find out it holds an Int.
- **`yeet_int_mul(int64_t, int64_t)`** (`yeet_core.h:1972`) is `inline` but also outlined.
- The 141 instructions in `main` itself are `Value` temporaries being constructed, copied
  and destroyed around the three operators, plus the `until` test on a `Value`.

What this says: the fast path exists; the cold paths are stopping it from inlining. The
usual remedy is mechanical — keep the operator as an `always_inline` two-tag test that
returns on the Int case and tail-calls a `noinline, cold` `add_slow_(a, x)` for everything
else (the pattern `release_` / `release_slow_` already uses), and the same for `* - / %`,
the comparisons and the arithmetic helpers. That removes the frame, the canary and the call
from the hot path without touching semantics or representation; the remaining cost is the
genuine tag test and re-tag per op. Expect the ratio to land near the 1.5–2× phase 0
measured, not at 1×: the tag test is real work. Measure here after each change.

### Hot-path —, same box, same fixture

Two header-only changes in `Yeet.Core`, no semantics or representation change:

1. `yeet_core_value.h`: `+ - * / %` on two Values are each an `always_inline` two-tag test
   that returns on Int/Int and tail-calls a `noinline, cold` `*_slow_` (Float / concat /
   type error) — the `release_` / `release_slow_` split. `release_()` itself marked
   `always_inline`. `yeet_core.h`: the checked helpers' throw moved to a cold
   `yeet_int_overflow_`, helpers `always_inline`.
2. `yeet_core_value.h`: `Value ⊕ int64_t` / `int64_t ⊕ Value` fast overloads of the five
   `yeet_int_*` names, so a literal beside a Value (`i * 7`, `sum % 1000003`, `i + 1`) is not
   boxed into a temporary Value, copied and released every iteration.

| build | before | after 1 | after 1+2 |
|---|---:|---:|---:|
| Yeet release / C++ | 4.11× | 3.99× | **2.53×** |
| Yeet debug / C++ | 52× | 42× | **17×** |
| instructions per iteration (callgrind, release) | 241 | 142 | — |

Yeet.Core `yeet test`: all 315 pass, `testB5IntOverflowThrows` included. (The Catch2 C++
suite was not run on this box — no Catch2 — and should be run by the gate.)

**What is left in the 2.5×.** After the loop body has no calls; what remains is
that every `Value` is spilled to the stack and every copy or destruction of one does a
16-byte store/reload, a tag extract (`shr $0x38`) and the `hasHeap_` retain/release test
(`and ~2; cmp $5`) — about ten such sequences per iteration before change 2, fewer after.
That is the refcounted tagged union's non-trivial copy/destroy keeping GCC from holding
Values in registers, and it is the design-level cost D2 accepted. The remaining knobs are
in codegen rather than the header: emit `sum = …` as a move (steal, no retain), keep an
Int-typed loop counter's increment from round-tripping through a temporary, and — the
longer path the audit report §2 lays out — carry provably-scalar slots raw. Measure here
after each.

### Hot-path —, same box; metric switched to callgrind

Wall-clock on this 2-core box swings 0.93–1.08 s run to run for the same binary, too
noisy to resolve a pass-2 change. Callgrind's instruction count on the 10⁶ build is
deterministic and is the metric from here; wall-clock is still printed by `run.sh`.

| state | instructions / iteration | calls in the loop body |
|---|---:|---|
| original | 241 | `operator+` ×2, `yeet_int_mul` |
| | 142 | none |
| **** | **84** | none |
| C++ baseline | 14 | none |

**Kept.** The four ordering operators `< > <= >=` split exactly like the arithmetic ones
(always-inline Int/Int test, one cold `*_slow_` per operator, NaN semantics preserved —
each operator still spells its own float compare), plus `Value ⊕ int64_t` overloads for
them and for `==`/`!=`. The loop test `i >= 100000000` was boxing the literal into a
temporary every iteration and running the Float/String/error paths inline.

**Tried and reverted — both regressed, both deterministic, do not repeat:**
- `copy_bits` as two explicit 8-byte word copies instead of one 16-byte `memcpy`:
  2.53× → 3.79×. GCC's single SSE move is the better lowering; splitting it added
  loads/stores without freeing a register.
- `Value::from(int64_t)` via a tagged constructor instead of default-construct-then-set:
  ~25 % slower. GCC already dead-stores the original pattern; the alternative changed
  inlining decisions for the worse.

**What is left in 84 vs 14.** All inline now; the gap is the `Value` temporaries being
materialised in memory because the type has a non-trivial destructor (the x86-64 ABI
passes/returns such types by invisible reference, and after inlining GCC still does not
scalarise the 16-byte union across the three temporaries), plus a tag test per operand.
No header tweak reaches that; it is the carrier itself, which is what representation
selection is for. The codegen-side items set out to do
— move-assign for `sum = …`, the counter increment — were already the case: the RHS is a
prvalue so `operator=(Value&&)` is selected, and the counter uses the pass-1 overload.

### — : eligible Int locals carried raw

The carrier change the design note asked for, in its first slice (locals only, Int only):
`scalar_escape.analyse_before_body` decides per method, and codegen declares an eligible
Int local or `repeat` index as `int64_t`, with every right-hand side through
`yeet_arg_int` (identity on an int64_t, unbox on a Value) so the raw checked helpers bind
by overload resolution. Kill switch `YEET_RAW_SCALARS=0` (byte-identical to the pristine
transpiler on the CLI's 7101 lines).

| state | instructions / iteration | release wall clock vs C++ | debug |
|---|---:|---:|---:|
| audit (v0.100.704) | 241 | 4.1–4.5× | 50–52× |
| (operators inline) | 142 | ~2.5× | 17× |
| (comparisons inline) | 84 | ~2.5–3× | 15× |
| **session 2a (raw Int locals)** | **16** | **0.85–1.2× (noise band)** | **2.2–2.3×** |
| C++ baseline | 14 | 1× | — |

`b_loop`'s `sum` and `i` are `int64_t`; the loop body is the three checked helpers on
raw operands and nothing else. The two remaining instructions over C++ are the
`_yeet_line` bookkeeping stores. Debug at 2.2× is the no-`-O` build of the same code.
Correctness: Core 317 (incl. `testRawIntLocalsKeepSemantics` and the B5 overflow test
on a now-raw local), Data 79, OS 91, Stream 10, EventLoop 3, `test_codegen` 305 with
compilation, `test_raw_scalars` 5; on/off differences on the CLI confined to the carrier
(75 lines, 0 beyond). Next: Float/Bool locals (2b), parameters via the wrapper/`_impl`
seam (2c), then returns and properties (tranche 2).

### — : Float and Bool locals carried raw

Same seams, two more carriers (`double` via `yeet_arg_float`, `bool` via `yeet_arg_bool`).
`b_loop` is pure Int, so 2b cannot move it — it was re-measured to prove it did not move,
this time on the full 10⁸-iteration loop instead of the 10⁶ copy, under callgrind, with
the C++ baseline built the same way:

| state | instructions / iteration (10⁸ loop) |
|---|---:|
| **session 2b (raw Int/Float/Bool locals)** | **14.02** |
| C++ baseline, same flags | 14.00 |

(The 2a figure of 16 was the 10⁶ copy; on the full loop the two `_yeet_line` stores are
hoisted and the Yeet and C++ bodies are instruction-identical.) Checksums agree. No Float
benchmark fixture exists yet; if one is wanted, the shape to measure is a `Float acc` over
a `repeat` with `acc = acc + i * 0.5` — codegen emits it as a `double` with no Value in the
body (pinned in `test_raw_scalars.test_float_and_bool_locals_are_raw`).

### — : parameters rebound raw

Parameters keep their `Value` signature and are rebound raw at the top of the body. A
call-per-iteration variant of the same loop — `sum = [Acc step:sum with:i]` with
`+ (Int) step:(Int)sum with:(Int)i` — on 10⁸ iterations, release, callgrind, this box:

| state | instructions / iteration |
|---|---:|
| `YEET_RAW_SCALARS=0` (every slot a Value) | 133.0 |
| **locals + parameters raw (2a–2c)** | **15.0** |

`step:` inlines; with its parameters raw the Value construct at the call and the unbox
inside it fold away, leaving the same body `b_loop` has plus one store. The fixture is
not shipped (`b_loop.yeet` stays the canonical one); the shape above reproduces it.
