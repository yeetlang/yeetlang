# Life — Conway's Life on a torus (the sixth demo-as-bug-finder: typed collections at volume)

The grid is a flat `Array#Int` (row-major). Every generation is ONE Coordinator of `Band` units,
each handed its rows plus the two wrapped halo rows as an `Array#Int` VALUE and returning its next
rows as text; the serialized `World` on main decodes the bands into the next grid and chains the
next generation from the continuation. `--verify` steps every generation three ways — the bands, a
serial dense step, and a sparse engine over a `Set#String` of live cells and a `Map#Int` of neighbour
counts — and compares them cell for cell. Backlog §3a's typed collections, at up to 4M cells a step.

```
cd demos/life
yeet run                                          # 128x128, an R-pentomino, 200 generations, 4 bands, paced at 20 generations/s
yeet run -- --fps 0                               # unpaced: the continuation chains the next generation (what --quiet does)
yeet run -- --pattern random --seed 7 --gens 100  # a 35% soup
yeet run -- --pattern gun --width 64 --height 48  # Gosper's gun
yeet run -- --verify --gens 50                    # every generation checked three ways
yeet run -- --width 2048 --height 2048 --bands 16 --gens 1 --quiet    # 4.2M cells a generation
YEET_LANES=2 yeet run                             # the bus Broker's lane is a worker lane: continuations run there
yeet test                                         # the rules (blinker, block on the torus corner, glider, bands == serial,
                                                  #   encode/decode, sparse == dense) and Band units on a real Coordinator
```

```
  LIFE   128x128 torus   gen 200 of 200   alive 120   checksum 1906992734   4 bands   4 ms/gen   998 ms
  cells stepped 3276k   band text decoded 3232 KB   done
  where the time goes (ms): slicing 60   bands (pool + join) 540   decoding 230   stats 150

  ................................................................................................
  ...
  LIFE OK   gen 200   alive 120   checksum 1906992734   998 ms
```

The HUD shows a 96x24 viewport centred on the grid (the patterns are seeded at its centre; the
view's origin is printed under it). Unless `--quiet` or `--fps 0`, a generation starts on the Ticker's
tick — 20 a second by default — so the run can be watched; the gate runs are unpaced.

The last line's population and checksum are deterministic for a pattern, a size and a seed, so the
gate pins them. On this box two compute threads take twice as long as one (a 2-vCPU container
sharing one core — plain pthreads show the same), so the band count does not shorten a generation here;
on an 8-core machine it should.

## What it exercises

| Feature | Where |
|---|---|
| `Array#Int` at volume: 16k–4M cells a step, `initWithType:count:value:`, `at:`/`set:to:`, `slice:length:`, `appendAll:`, `equals:` | `Rules`, `World` |
| `Set#String` / `Map#Int` at volume (~5k live cells, ~20k counted neighbours a generation), `Map#Int get:` as `Int?` with `?? 0` | `Sparse` |
| A Coordinator a generation, chained from the continuation through a serialized owner; bands returned as text and decoded on main | `World#startGen` / `genDone:` |
| An `Array#Int` VALUE as a unit field (its slice), `Bytes byteAt:` for a fast decode | `Band`, `Rules#decode:` |
| Three engines compared cell for cell every generation | `--verify` |

## What it found (2026-10-27) — see PLATFORM-BACKLOG §3l

1. **A ternary with string-literal branches lowered to bare `const char*`** — `[sb append:(alive ? "#" : ".")]`
   picked StringBuilder's `append(bool)` overload (a pointer converts to `bool` before it converts to
   `std::string`) and printed `true` per cell: the HUD and every band's result were `truetrue…`. Fixed:
   a string-literal branch is wrapped `::std::string(...)`, like a plain literal argument. Pinned.
2. **A `T?` value binding initialised from a Map `get:` was narrowed non-null** — `Int? c = [counts get:k]`
   treated the send's result as non-nullable (nullability of a send is "unknown" outside strict mode),
   so every read of `c` — even inside `c ?? 0` — emitted `(*c)`: a dereference of an EMPTY optional, UB,
   garbage counts, an empty next generation. Narrowing is a codegen decision, not a diagnostic, so it must
   be sound in every mode: a binding assigned a send/property is now narrowed only when that result is
   known non-nullable (`_rhs_proven_nonnull`), and Map `get:`/`remove:` are known `V?`. The two B.5 pins
   this changes were emit-only and asserted C++ that never compiled (`yeet_string_uppercased(v)` of an
   optional); they now guard first. Pinned.
3. Observation: `[text charAt:i]` allocates a one-character String per call (~95 ns a cell at volume);
   decoding 262 KB of band text per generation through it was the largest single cost. `Bytes byteAt:`
   is the fast path and the demo uses it; a `String byteAt:`/`codeAt:` returning Int would be the API fix.

Whole-program ThreadSanitizer: clean at `YEET_LANES=1/2/3` with `--verify` and at 256x256.
