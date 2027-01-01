# Yeet Debugger — Design

**An API-first debugger: DAP is the public contract, and the engine behind it is `lldb`,
made Yeet-aware by `#line` directives in debug builds.** Every front end — the `yeet debug`
terminal client, an editor, any third-party tool — is a client of the same Debug Adapter
Protocol surface, so the engine can change without touching a client.

## 0. What the debugger does

`yeet debug [target]` builds a debug binary and debugs it at the Yeet level: breakpoints by
`.yeet` file and line, stepping, the Yeet call stack, and locals shown as Yeet values. It is
driven two ways over one engine:

- **Terminal client** (`yeet debug`): an interactive REPL (`debug_repl.py`). Breakpoints,
  stepping, backtrace, and printing locals and expressions as Yeet values.
- **Editor / DAP server** (`yeet debug --dap`): the same session exposed as a Debug Adapter
  Protocol server on stdin/stdout (`debug_server.py`), which the `editors/` integrations and
  any DAP-speaking editor drive.

Both sit on a shared session (`debug_session.py`) over `lldb-dap`, whose debug build carries
`#line` directives (§5) that make lldb resolve generated C++ back to `.yeet` files.

### 0.1 Capabilities

- **Breakpoints** (`-b` / REPL): `FILE:LINE`, bare `LINE`, or `Class::selector`, each
  optionally with `if CONDITION`, a hit count, or a log message (`debug_conditions.py`).
- **Execution:** continue, step over / in / out, pause.
- **Inspection:** the Yeet call stack; locals and `print <expr>` rendered as Yeet values —
  `debug_values.py` maps the lowered C++ (an `Int` is an `int64_t`, a `String` local is the
  runtime string type) back to Yeet types, so the user sees Yeet, not the generated C++.
- **Batch / scripting:** `-x <cmd>` runs a debugger command before the first prompt (e.g.
  `-x run -x bt`); `--batch` exits after the `-b`/`-x` commands instead of prompting.
- **UI programs:** `--headless` debugs a UI program against the offscreen Blend2D window.
- **DAP tracing:** `--trace-dap` prints the protocol messages exchanged with the engine.

## 3. Runtime foundations

### 3.1 The runtime tracks Yeet-level execution
In `platform/modules/Yeet.Core/extern/yeet_core.h`:
- `thread_local std::vector<_YeetFrame> _yeet_call_stack` — the live Yeet call stack of
  `{method, file, line}`; the frame also carries the receiver for homed classes.
- `struct _YeetFrameGuard` — RAII: pushes on entry, pops on exit (even via exception).
- `thread_local int64_t _yeet_line; thread_local const char* _yeet_file;` — the current Yeet
  location.
- `_yeet_print_native_trace()` — native backtrace via `backtrace_symbols_fd` (malloc-free,
  signal-safe).
- `_yeet_print_readable_stack()` — the Yeet call stack, most-recent-first, for direct runs.
- `_yeet_crash_structured` (from `YEET_CRASH_STRUCTURED`) — when set, crash handlers emit a
  machine-readable `YEET_CRASH` / `YEET_STACK` / `YEET_NATIVE` block that `yeet run` parses
  into a clean panel showing the offending Yeet source line.

So post-mortem at the Yeet level is available independently of the debugger engine — it works
in release too, with or without `#line`. Guards and line stores are omitted in release unless
`--traces` is passed.

### 3.2 Codegen carries Yeet source positions
Every `ast_nodes.ASTNode` has `line`/`col`. Codegen emits the frame guard with the real source
file and entry line, and (in debug builds) the `#line` directives of §5 from the same data.

## 4. The public API — DAP

### 4.1 The contract
DAP is the stable surface every client targets:
- **Launch/attach:** start a Yeet debug build under the engine.
- **Breakpoints:** `setBreakpoints` keyed by `.yeet` source + line.
- **Execution:** `continue`, `next`, `stepIn`, `stepOut`, `pause`.
- **Inspection:** `stackTrace`, `scopes`, `variables`, `evaluate`.
- **Events:** `stopped` (breakpoint/step/exception), `output`, `terminated`.

Because clients bind only to DAP, the engine underneath can change without touching a client.

### 4.2 Clients
- `yeet debug` — the terminal REPL client (`debug_repl.py`).
- `yeet debug --dap` — the DAP server (`debug_server.py`) that the `editors/` integrations
  (Sublime, vim, xed) and any third-party DAP tool drive.

### 4.3 Licensing
- **DAP** — MIT (Microsoft): implemented and spoken with no royalty or trademark constraints.
- **Engine** — `lldb` is Apache-2.0 with LLVM exceptions (permissive, shipped and linked
  freely). `gdb` is GPLv3; it is deliberately **not** used, to keep the toolchain permissive.

## 5. The engine — `#line` + `lldb`

### 5.1 `#line` in debug builds
A pass over the generated C++ (`platform/transpiler/line_directives.py`) turns per-statement
markers into `#line <yeet-line> "<yeet-source-path>"`, so lldb and compiler diagnostics report
`.yeet` locations rather than generated-C++ ones. Mechanics:
- **Granularity:** per statement; every C++ line of a statement carries that statement's Yeet
  line, and injected glue (frame guards, ARC calls, metaclasses, the generated `main`) is reset
  to the generated file at its real line, so a breakpoint never lands in glue attributed to a
  Yeet line.
- **Path form:** paths are rewritten to fixed, position-independent prefixes
  (`/yeet-project/…`, `/yeet-platform/…`, `/yeet-build/…`) and the compile step maps the real
  directories to the same prefixes (`-fdebug-prefix-map`, `-fmacro-prefix-map`), so a debug
  binary's bytes don't depend on where the project was checked out. A debugger client supplies
  the reverse source map, so a binary built on one machine debugs against sources on another.
- **Columns:** `#line` carries none, so `-gno-column-info` is added when directives are on
  (a C++ column is meaningless in the `.yeet` file).
- **Opt-out:** `YEET_NO_LINE_DIRECTIVES=1` gives exactly the pre-directive build.
- The pass is contained to the compile step; with the flag off (`emit`, `check`, release,
  direct `generate()` callers) codegen output is byte-identical to before.

### 5.2 `-g` in the debug build
Debug builds compile with `-g -rdynamic`. With `#line` + `-g`, lldb resolves source lines to
`.yeet` files, and compiler errors (`translate_compile_errors`) name the Yeet file and line.

## 6. Scope

The debugger operates at Yeet source granularity through lldb. Introspection that is specific
to the Yeet runtime and has no DAP model — ARC/refcount inspection, heap census by class,
non-stop event streams on the frame guard, data watchpoints on a Yeet field, catch-by-Yeet-type
— is not part of the current surface. Power tools that need to go below DAP can script lldb's
SB API directly against the same runtime structures (`_yeet_call_stack`, the frame guard).
