<!--
SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
-->
# Scorecard — the platform profiling suite

Scores a platform build on a machine: numbers and trends, never pass/fail. It is not a gate
phase and never fails a build. Design and rationale: `platform/docs/.md`.

All eight categories are built: **concurrency**, **arithmetic**, **collections**, **strings**,
**memory**, **native** (the native boundary), **transpile** and **codegen**.

## Needs

`g++`, `python3`, and `valgrind` for instruction counts (without it those rows are skipped).
No SDK: workloads are built standalone.

## Use

    python3 platform/transpiler/yeetp.py bench run                   # everything, ~26 minutes
    python3 platform/transpiler/yeetp.py bench run --mode icount     # exact numbers only, ~8 minutes
    python3 platform/transpiler/yeetp.py bench run arithmetic        # one category
    python3 platform/transpiler/yeetp.py bench run python            # Yeet beside C++ and Python, ~5 minutes
    python3 platform/transpiler/yeetp.py bench compare               # this release against the previous one
    python3 platform/transpiler/yeetp.py bench versions              # releases recorded on this machine
    python3 platform/transpiler/yeetp.py bench report                # the last run again
    python3 platform/transpiler/yeetp.py bench trend arithmetic.scalar_int_loop
    python3 platform/transpiler/yeetp.py bench list                  # what there is, and why

Add `--full` for every number, `--json` for tools, `--verbose` to watch each build.

## One section at a time, and for other tools

The summary has four sections, and `--section` prints just one (repeat it for more). It works
on `run`, `report` and `compare`:

| section | what it holds |
|---|---|
| `result` | what was measured, against what, and the one-line verdict |
| `changes` | what needs a look: regressions, misses of a standing target, improvements |
| `beside` | Yeet next to C++ and Python |
| `workloads` | one line per workload |

    yeet-platform bench report --section beside              # just the language comparison
    yeet-platform bench compare --section result --section changes

`--tsv` prints one section as tab-separated values: a header row, one record per line, numbers
unrounded with their unit in a column of its own, no colour. Without `--section` it is the
`workloads` table.

    yeet-platform bench report --tsv > workloads.tsv
    yeet-platform bench report --tsv --section beside > beside.tsv
    yeet-platform bench compare --tsv --section changes

| section | columns |
|---|---|
| `workloads` | `workload category exact exact_unit exact_baseline exact_change_pct exact_verdict time time_unit time_baseline time_change_pct time_verdict time_cv_pct vs_cpp vs_python notes` |
| `beside` | `workload variant unit yeet cpp vs_cpp python vs_python` |
| `changes` | `workload metric verdict baseline value unit change_pct ratio target` |
| `result` | `platform commit timestamp cpu cores compiler python compared_with compared_exact compared_time regressed improved over_target unchanged drifted noisy new skipped` |

`vs_cpp` and `vs_python` are the same speed-ups the terminal shows (above 1 Yeet is faster).
An empty field means "not applicable". Progress and notices go to stderr, so redirecting
stdout gives a clean file. `--json` remains the complete record.

## Yeet beside C++ and Python

`yeet-platform bench run python` (or `… run cpp`) runs every workload that has twins in the
other two languages, and the twins, and prints them side by side (about five minutes):

```
YEET BESIDE C++ AND PYTHON   × = how many times faster Yeet is   (g++ 13.3.0; CPython 3.13.18)
                                       Yeet        C++      ×      Python      ×
  concurrency.scaling_p8 (threads)  1.65 ns    1.60 ns  0.97×     44.0 ns    27×
    processes                                                     21.4 ns    13×
  arithmetic.scalar_int_loop        3.16 ns    3.18 ns  1.01×     40.8 ns    13×
  collections.array_foreach          422 ns     277 ns  0.66×     16.1 µs    38×
    sum()                                                         4.62 µs    11×
  collections.map_string_get        14.7 ns    8.60 ns  0.59×     45.8 ns   3.1×
  strings.regex_scan_miss           60.1 µs    2.27 ms    38×     59.3 µs  0.99×
```

Each `×` is how many times faster Yeet is than the twin to its left: `13×` is thirteen times
faster, `0.59×` is 0.59 of the twin's speed — slower. Green is ahead, yellow is behind, and a
figure within 5% of 1 is left uncoloured. For the memory rows it is how many times smaller.
An indented line is a second twin in a language: Python's built-in `sum()`, or processes
instead of threads.

**What the twins are.** Ordinary programs in each language, written the way its own
programmers would write them, printing the same checksum as the Yeet workload. A Python
twin's time has the interpreter's start-up taken out (it is measured at two sizes); start-up
and memory have rows of their own. The compiler and the interpreter are named in the heading —
set `YEET_BENCH_PYTHON` to compare against another Python.

**What the C++ column is, and is not.** A C++ twin uses the C++ *standard library* —
`std::vector`, `std::unordered_map`, `std::string`, `std::regex`, `std::make_unique`,
`std::thread` — built with the flags a Yeet release build uses, and with none of Yeet's
protections: no overflow checks, no bounds checks, no keyed hash. So the column answers "Yeet
against what C++ gives you out of the box", in both directions:

- Where Yeet is behind (`0.59×` on a Map lookup), the difference is what the language does
  for the programmer — here a flood-resistant hash — plus whatever the runtime still leaves
  on the table.
- Where Yeet is **ahead** of C++, it is ahead of that library, not of the language: Yeet
  compiles to C++, so nothing it does is out of C++'s reach. The regex rows are the case in
  point. `std::regex` is a slow implementation with no literal search; Yeet's engine jumps to
  the next possible match with `memchr`, so a scan for an absent pattern is tens of times
  faster. A C++ programmer using RE2, or a plain `memchr` loop, would match it.

Design, rules and first numbers: `platform/docs/.md` §17.

## Reading the output

The top three things answer "is anything wrong":

    Compared with  exact: platform 0.100.891
                   time:  platform 0.100.895
    RESULT  ✗ 2 regressed · 1 improved · 1 over target · 80 unchanged
    NEEDS A LOOK
      ✗ strings.copy_256  time 31.1 ns → 40.5 ns  (+30.0%)
      ! arithmetic.scalar_float_loop  time 2.24× of C++, target ≤ 1.25×
      ✓ collections.map_string_get  instructions 375.51 instr → 300.41 instr  (-20.0%)

Red is worse, green is better, and if `RESULT` says nothing regressed and there is no
`NEEDS A LOOK`, nothing moved. Below that is one line per workload (the changes here are
made up, to show each mark):

    collections              exact cost  change      time  change  vs C++  vs Python
      array_append          11.92 instr  =        12.9 ns  +0.2%    0.94×       4.0×
      array_foreach         9,222 instr  -35.7% ✓  616 ns  -89.2% ✓ 0.59×        58×
      map_string_get       242.89 instr  =        31.2 ns  +7.2% ~  0.69×       2.8×
      set_contains          61.72 instr  =        19.5 ns  +3.8% ?

A `change` cell is a percentage and, when it means something, a mark and a colour:

| mark | colour | meaning |
|---|---|---|
| `✗` | red | worse than the reference |
| `✓` | green | better |
| `~` | yellow | drift: the time moved a little, the exact cost did not (see below) |
| `?` | yellow | too noisy to judge |
| `=` or a bare percentage | dim | unchanged, within tolerance |
| `new` | dim | no baseline yet |

`vs C++` and `vs Python` are how many times faster Yeet is than the same work in that
language (see "Yeet beside C++ and Python" above); they appear only for workloads that have
twins.

**Each workload has up to two measurements.**

| column | what it is | how to trust it |
|---|---|---|
| **exact cost** | instructions executed per iteration, counted under valgrind — or, for the codegen category, bytes of generated C++ | identical on every run. A change beyond 0.5% means the generated code or the runtime changed. This is the regression alarm. |
| **time** | wall-clock per iteration on this machine (memory rows: peak MB) | describes this machine. Compared only with this machine's own earlier runs, and only outside the noise. |

Concurrency workloads have only a time (threads do not execute the same instructions twice);
memory-size rows have only a size.

**What "good" or "bad" means.** There are two kinds of judgement, and only two:

1. **Did it change?** Every number is compared with a reference: the baseline, or another
   release (`bench compare`): unchanged, better, worse, drift, noisy or new.
   **Drift** (`~`) means the time moved a little (under 15%) while the exact cost did not move at
   all. The same instructions ran, so it is the machine — a different session, heat, other
   work — and not the build. It is counted in `RESULT` but not listed under `NEEDS A LOOK`.
   A workload with no exact cost (concurrency, memory size) cannot be checked this way, so its
   timing verdict stands.
2. **Does it meet a standing target?** Only where there is an outside yardstick. Today that
   is the arithmetic category, which carries C++ baselines built with the same flags: raw
   scalar loops are expected within 1.25× of C++, and are flagged when they are not —
   whatever the baseline says.

Everything else is **not** measured against C++. A Map lookup or a hop has no neutral
"correct" cost, so those are judged only by whether they moved. The ratios in the notes
column (`vs typed 2.96×`, `break-even reads 0.43×`, `vs 1 at a time 0.14×`) are there to be
read, not judged.

## Tracking releases

Every run is recorded under its platform version. So the routine is:

    # on each release
    python3 platform/transpiler/yeetp.py bench run
    python3 platform/transpiler/yeetp.py bench compare

`compare` with no arguments scores the release you just ran against the newest earlier
release recorded on this machine. Name versions to pick others: `bench compare 0.100.891 0.100.895`.
A release measured in several partial runs is read as one.

## Baselines

A run never changes a baseline. Both commands below copy from the **last run**.

    # exact baselines — files in this directory; review and commit the diff
    python3 platform/transpiler/yeetp.py bench baseline --promote arithmetic --rationale "why it moved"
    python3 platform/transpiler/yeetp.py bench baseline --promote --all --rationale "…"

    # wall-clock baseline — this machine only, on your own disk
    python3 platform/transpiler/yeetp.py bench baseline --set

| file | holds |
|---|---|
| `baselines/icount/<toolchain>.json` | instruction counts. Keyed by `{arch, g++, libc}`: counts are only comparable under the same toolchain. On another toolchain the rows read `new` until you promote there. |
| `baselines/det.json` | exact metrics that do not depend on the machine (generated bytes). |
| `~/.config/yeet/scorecard/wall/<machine>.json` | this machine's wall-clock baseline. |
| `~/.config/yeet/scorecard/history/<machine>.jsonl` | every run, one line per result — the trend. |

The committed baselines were measured at platform 0.100.891 with g++ 13.3.0 and glibc 2.39.

## Adding a workload

A workload is a fixture plus a few lines in `platform/transpiler/bench/workloads/<category>.py`;
the engine does not change. It needs a one-line rationale naming the category metric it serves
(D8) — without one the registry refuses it.

A loop fixture (`workloads/<category>/*.yeet.in` or `*.cpp.in`) takes its iteration count as
`@N@` and prints `loop <checksum>`. Its adapter supplies the closed form of that checksum, so the
harness can build it at any n and verify every run; a wrong answer voids the whole run. Per-
iteration instruction counts come from two builds, at n and 2n, which cancels start-up cost.

A workload that runs a program over an input (the native lexer, parser and ownership analyzer)
is a `ScaledWorkload`: it is counted on the input and on the input doubled.

A workload may name another to be read against: `compare` prints a ratio (`vs C++ 1.00×`),
`subtract` a difference (`over empty loop 36.00`). The other workload is run along with it.

Peak memory (`RssWorkload`, unit KB) is scored like wall-clock: per machine, banded.

Concurrency workloads are wall-clock only and are never pinned to one core. They have no
in-tree baseline: run them on your machine and `baseline --set`. A fixture may take a second
placeholder (`@P@`, the Coordinator's `setMaxParallel:`), passed as `defines`.

Every workload runs with `YEET_HASH_SEED=1`. The runtime otherwise picks a random Map hash seed
per process, and instruction counts then differ from run to run.

## How a time is taken

Every per-iteration time, in every language, is a **difference**: the program is run at n
iterations and at 2n, turn and turn about, and the time per iteration is (t₂ₙ − tₙ) ÷ n, the
median over seven such pairs. A single run divided by its size is not used, because a run
carries a fixed cost that is not the loop: the harness launching it (about 1.5 ms), the
program starting (1–10 ms by language), and more that is not explained (a processor still
coming up to speed is the guess). Measured on a 7-instruction loop: 0.42 ns an iteration
from one 10⁸ run, 0.30 ns from the difference of two — 11 ms of fixed cost in each run.
Instruction counts are taken the same way, and for the same reason.

Three things are not differences, because they are not per-iteration costs:

- **start-up** (`native.startup` and its twins) is the whole process, timed by a small C
  helper that forks, execs and waits with the clock around exactly that — from Python the
  launch itself would be most of the answer;
- **memory** rows are the peak resident size of one run, taken by a helper for the same reason;
- **codegen** times are whole transpiler runs.

**A run builds first, then measures.** Each timing needs two programs and each instruction
count two more, and compiling them is about three quarters of a run's duration. They are all
built before anything is measured, one per processor at a time (at most 8, and no more than
memory allows — about 0.75 GB a build, so a memory-constrained machine builds fewer at once;
`--jobs N` to choose), so the wait is at the start — `building 37/160 programs…` — and nothing
is compiling while something is being timed.

**Builds are cached between runs.** A compiled program is kept under
`~/.cache/yeet/scorecard/build` (or `$XDG_CACHE_HOME`), keyed by a hash of its substituted
source (so the fixture's text, its size and any defines), the compiler flags, the toolchain and
the platform version — everything that decides the binary's bytes. A later run that would build
the same program reuses the cached one instead (shown as `cache <name>` in `--verbose` output),
which cuts most of a repeat run's duration. Because the key pins every input, a cached binary is
identical to a freshly built one, so no measured number changes; a changed fixture, flag,
toolchain or platform version simply misses and rebuilds. `--no-cache` neither reads nor writes
the cache and recompiles everything.

A row marked `short run (N ms)` is the profiler doubting itself: even the smaller of the two
runs ended before the machine had settled, so the figure deserves less trust. The fix is a
larger size in the workload's definition.

**When how a workload is measured changes** — its size, its fixture, its timer — its
`revisions` entry is bumped (`registry.Workload`). A baseline taken the old way is then not
used: the row reads `new`, instead of reporting a change that is only a change of ruler, and the
RESULT line says once — with a count — how many were measured differently since the baseline,
rather than repeating the note on every affected row. Run `bench baseline --set` (or `--promote`)
to adopt the new figure.

## What the numbers cannot tell you

- **"Exact" is exact per compiler, and very nearly per machine.** The C library picks some
  routines by processor, so two machines with the same compiler have differed by a few
  hundredths of a percent on one workload (the lexer: 80,795 against 80,825). Everything
  else has matched to the last digit.
- **Times belong to the machine.** They are compared only with the same machine's earlier
  runs, and a laptop moves a few percent between sessions (that is what `~` drift is).
- **Pinned runs use the highest-capacity processor they are allowed.** On a machine with fast
  and slow cores the kernel's capacity figures pick a fast one; where every core is the same (the
  usual case) it is the highest-numbered. All single-threaded timings are that one core's, so they
  are consistent with each other but not with an unpinned run.
- **A twin measures a language's standard library, as its programmers ordinarily use it** —
  not the best that language can do (see "Yeet beside C++ and Python").
- **The thresholds are starting values** (next section), and so is the standing 1.25× target.

## Wall-clock thresholds are provisional

`stats.py` calls a run noisy above 10% variation and a regression outside 3 robust standard
deviations (never under 5%). Those are starting values, not calibrated ones; they are to be
replaced with widths measured over several sessions on the canonical machines (design M2).
