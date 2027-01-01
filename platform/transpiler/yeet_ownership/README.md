# yeet_ownership — native ARC ownership analysis

A Yeet-native port of `CppCodeGen._analyse_ownership` (in `codegen.py`): the
strong/weak inference, Tarjan SCC retain-cycle detection, and the tiered
resolution rules that decide which properties become `weak_ptr` in generated C++.
This is the same native-first-with-Python-fallback pattern used by the lexer and
parser.

## How it plugs in

`codegen.py` dispatches ownership analysis through a bridge:

* Python extracts the inputs the algorithm consumes from the AST
  (`_collect_ownership_inputs`: the per-class property list + explicit
  `weak{}`/`strong{}` annotations) and writes them as a tab-separated **digest**.
* The native binary reads the digest, runs the algorithm, and prints a JSON
  record of decisions back.
* Python reads the JSON into `_ownership`, `_ownership_reasons`,
  `_ownership_notes`, `_unresolved_cycles`, and `_ref_edges`, then emits the
  notes/warnings to stderr (identical to the pure-Python path).

Native is the source of truth. A missing binary silently uses Python; a native
malfunction (crash / unusable output) falls back to Python so the build still
completes, but the run is flagged to exit non-zero (via
`native_divergence._flag_native_divergence`; opt out with `YEET_PARSER_STRICT=0`).
Override the binary path with `YEET_OWNERSHIP_BIN`.

## Bridge contract

Digest in (tab-separated; names are identifiers, so no tabs/newlines in fields):

```
C\t<Class>                                              # one per class, decl order
P\t<Class>\t<prop>\t<type>\t<elem>\t<isConst 0|1>\t<isColl 0|1>
X\t<key>\t<weak|strong>                                 # explicit annotations
```

JSON out:

```
{ "ownership": {key: "weak"|"strong"},
  "reasons":   {key: str},
  "notes":     [str],
  "unresolved":[{"nodes":[str], "label":str}],
  "ref_edges": [{"key","src","dst","prop","kind","is_const":bool}] }
```

## Build

```
cd platform/transpiler/yeet_ownership
python3 ../yeetc.py build ownership_app.yeet -o ownership_app
```

The compiled `ownership_app` binary is intentionally not checked in.
The transpiler uses the native ownership checker only from the active SDK — `<sdk>/bin/ownership_app`,
which `yeet-platform build tools:ownership` builds in the scratch area and `install` copies —
and only when the record beside it (`ownership_app.source`) says it was built from this
folder's source as it is now; otherwise it uses the Python ownership checker, which always matches
(`frontend_bins.py`). A binary built here by hand is not picked up: point
`YEET_OWNERSHIP_BIN` at it to use it.

## Test

`tests/ownership/diff_ownership.py` runs the analysis on every repo `.yeet` file
with both backends (identical inputs) and asserts the decisions, reasons, notes,
and unresolved cycles match. The ARC suites (`tests/test_arc_cycles.py`,
`tests/test_arc_collection.py`) exercise the bridge end-to-end and pass with the
native binary present.

## Files

* `ownership_app.yeet` — entry shim (`include App;`)
* `App.yeet` — reads the digest, drives `Own`, writes JSON (incl. a `Json` quoter)
* `Own.yeet` — the analyzer: types, edge graph, Tarjan SCC, tier rules

## Own tests

`tests/*Tests.yeet` are this tool's own YeetTest suites: the ownership rules (tiers, explicit annotations, unresolved cycles) and the JSON record.
Run them with `yeet test` in this folder (or `python3 ../yeetc.py test`). The
platform build runs them on every gated build, in its `tools` phase
(`yeet-platform test tools:ownership`), whether or not the binary is
rebuilt — a build product without a test project fails that phase.
