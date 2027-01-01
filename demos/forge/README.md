# Forge — a build pipeline (the fifth demo-as-bug-finder)

A fake project (modules of source files, grouped into link targets) goes through five stages, each
ONE Coordinator whose units are registered from the previous stage's result VALUES, chained stage to
stage from the continuations through a serialized `Pipeline` on main:

```
lex (one unit per source file) → compile (one per module, FAIL-FAST) → link (one per target)
   → test (one per target, under a DEADLINE; failures retried once) → package (one unit: the JSON manifest)
```

The manifest is what the NEXT build reads: a unit whose input hash matches the recorded one, with its
artifact still on disk, returns the recorded value with a `cached:` prefix and touches nothing. Every
unit does real file I/O from a pool thread (`File readAll:`, `write:toFileAtomically:`, `createDirectory:`
racing its siblings for the same directory).

```
cd demos/forge
yeet run                                      # a clean build: 8 modules x 3 files -> 2 targets, in a fresh temp dir —
                                              #   paced to watch (each unit lingers 100 ms, 3 at a time; the HUD counts units)
yeet run -- --pace 0                          # flat out (~30 ms; what --quiet and the gate do)
yeet run -- --out /tmp/forge                  # ...into a directory; run it AGAIN and everything is cached
yeet run -- --out /tmp/forge --touch m3       # edit one module: its lex, compile and link redo, the rest is cached
yeet run -- --break m5                        # a compile error: fail-fast drops the compiles still queued, the build stops
yeet run -- --flaky t1                        # one test fails on its first attempt; the retry stage passes it
yeet run -- --hang t0 --test-deadline 500     # one test outlives the stage deadline: TIMED OUT, the build stops
yeet run -- --modules 200 --files 8 --targets 10 --jobs 3     # 1810 units, three at a time (~1.2 s clean, all cached in ~1.8 s — see finding 2)
YEET_LANES=2 yeet run                         # the bus Broker's lane is a worker lane: continuations run there
yeet test                                     # the rules (pure) and the units against real Coordinators on a real tree
```

```
  FORGE   8 modules x 3 files -> 2 targets   jobs 3   incremental over 34 recorded artifacts
  stage: compile   5 / 8 units started   1130 ms

  lex       24 units     1 ran    23 cached     0 failed     0 dropped       3 ms
  compile    8 units     1 ran     7 cached     0 failed     0 dropped       2 ms
  link       2 units     1 ran     1 cached     0 failed     0 dropped       1 ms
  test       2 units     2 ran     0 cached     0 failed     0 dropped       0 ms
  package    1 units     1 ran     0 cached     0 failed     0 dropped       1 ms

  BUILD OK  (6 ran, 31 cached, 0 retried, 9 ms)
```

A unit's value is a wire string the next stage registers from — `tok:<mod>/<file>:<hash>:<tokens>`,
`obj:<mod>:<hash>:<symbols>`, `bin:<target>:<hash>:<bytes>`, `pass:<target>:<checks>` — or that value
behind `cached:`. A failed unit is a thrown exception (the compiler's "error: …", a test's assertion),
recorded as the unit's error AND routed to the bus's fault handler. The exit code is 0 either way
(`--strict` exits 1 on BUILD FAILED) so the gate can run the failing shapes.

## What it exercises

| Feature | Where |
|---|---|
| **Coordinators chained stage to stage**, each registered from the previous result set, five (six with a retry) deep, across lanes | `Pipeline` — every `…Done:` is a void send from the continuation on the Broker's lane |
| **`setFailFast:`** on a stage whose failure should stop the rest: the queued units are DROPPED and reported as "not attempted" | `compile`, `--break`; `--jobs 1` drops everything after the failure |
| **`executeWithTimeout:then:`** as a stage deadline; a unit that outlives it sees `isCancelled` | `test`, `--hang` |
| **A retry stage built from the failures** of the previous result set, with the attempt counted on a shared `BrokerCounter` | `retry:`, `--flaky` |
| `setMaxParallel:` as `--jobs` | `newStage:` |
| Units doing concurrent file I/O from the pool: atomic writes, idempotent directory creation by racing siblings, reads of artifacts another unit wrote moments ago | every unit |
| A JSON manifest written by one unit and read back by the next build (Data's `DataTree`/`JSON`) | `PackageUnit`, `Pipeline#loadPrevious` |
| A `Map#String` of 1800 records as a VALUE field, copied into 1600 units | `previous` in every unit — see finding 2 |

## What it found (2026-10-27) — see PLATFORM-BACKLOG §3k

The first demo whose stress found **no defect** in the Coordinator, the Broker, the lanes, the OS
module or codegen: every shape above compiled first time and ran as designed at `YEET_LANES=1/2/3`,
up to 1810 units a build, ThreadSanitizer clean for every flag. Two observations for the owner:

1. ~~**`String lines` yields a trailing empty line for a final newline**~~ **— FIXED 2026-10-29.**
   Core's `lines` now drops a trailing empty element from a final newline and strips `\r` on `\r\n`
   (matching Rust/Java/Python), so `"a\nb\n"` → `["a","b"]`. `WorkspaceTests` now pins the new
   behaviour (7 lines, no phantom 8th); the Lex unit still skips empties defensively.
2. **A shared read-only table costs O(units × table) under §4.8** ("a unit's fields are values only"):
   the incremental build copies the 1810-record `Map#String` into each of its 1600 lex units, and the
   all-cached lex stage (1045 ms) is SLOWER than the clean one that hashes and writes every file (567 ms).
   A design question, not a bug: should a unit be allowed one immutable shared input (a frozen value, or
   a `serialized` object read through sends)? Today the answer is "copy it" or "pass a key".

Whole-program ThreadSanitizer: clean at `YEET_LANES=1/2/3` for the clean, incremental, touched,
broken (`--jobs 2`), flaky and hanging runs.
