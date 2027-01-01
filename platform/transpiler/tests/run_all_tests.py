#!/usr/bin/env python3
"""
run_all_tests.py — Unified Yeet test runner  (v0.82)

Runs the transpiler test suites and prints a unified summary.
Exit code 0 = all passed, 1 = any failure.

    python3 run_all_tests.py            # sequential (default — profiling baseline)
    python3 run_all_tests.py -p         # parallel across all detected processors
    python3 run_all_tests.py -j 4       # parallel, 4 suites at a time
    python3 run_all_tests.py -v         # verbose (show failures in detail)
    python3 run_all_tests.py -x         # fail-fast: stop at the first failing suite
    python3 run_all_tests.py codegen    # run only test_codegen.py

Parallelism (opt-in)
--------------------
Every suite here is a self-contained subprocess: pure Yeet->C++ / analysis, no
C++ compilation, no bound ports, and each writes only into its own unique
tempfile.mkdtemp()/TemporaryDirectory(). They therefore run concurrently with no
shared mutable state. The one process-global mutation in the set (an os.chdir in
test_unused_imports) is safe only because each suite is an *isolated process* —
so the pool launches subprocesses, never threads sharing one interpreter.

Parallelism is **opt-in**. By default the runner is sequential (one suite at a
time) — identical to the pre-parallel behaviour — so a sequential-vs-parallel
A/B is a clean comparison. Turn it on with any of:
    -p / --parallel          use all detected processors (os.cpu_count())
    -j N / --jobs N / -jN    use N suites in flight
    YEET_JOBS=N              same, via the environment (N, or "auto" for cpu_count)
Precedence: an explicit -j/--jobs wins over YEET_JOBS, which wins over -p; so
-j1 forces sequential even with -p. The degree is clamped to [1, suites selected].

Because suites run concurrently, each suite's output is **buffered and emitted as
a single atomic write when that suite finishes** — so each process's output stays
contiguous and never interleaves with another's (interleaved live streams are
unreadable). The ##YEETTEST summary marker is still sniffed out of each child and
hidden.
Under -x, the first failure stops *new* suites from being scheduled; suites
already in flight are allowed to finish and are reported.

These are the transpiler-layer suites — pure Yeet->C++, no C++ compilation. The
suites that reach the C++ compiler (test_modules, test_codegen's compile-only
cases, test_payload_validation, test_wad_native, test_module_names,
test_contract_compile and test_wad_check) run in build-platform's separate
Codegen-compile phase; the app-style functional tests that compile *and run*
whole programs live in run_tests.py and run as the last test phase; test_sdk_app
and test_contract_sdk run after the SDK install.

Suites (representative):
  test_codegen.py       — codegen unit tests (Yeet->C++ mappings)
  test_cpp_analysis.py  — C++ structural/pattern analysis
  test_quality.py       — memory / concurrency / best-practice checks
"""

import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
from _report import parse_summary


# ── argv parsing ─────────────────────────────────────────────────────────────
# Done by hand (not argparse) to keep the original ad-hoc flag surface while
# adding -j/--jobs without the jobs value being mistaken for a name filter.
def _parse_argv(argv):
    verbose = False
    fail_fast = False
    parallel = False
    jobs_arg = None
    filters = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ("-v", "--verbose"):
            verbose = True
        elif a in ("-x", "--fail-fast"):
            fail_fast = True
        elif a in ("-p", "--parallel"):
            parallel = True
        elif a in ("-j", "--jobs"):
            i += 1
            jobs_arg = argv[i] if i < len(argv) else None
        elif a.startswith("--jobs="):
            jobs_arg = a.split("=", 1)[1]
        elif a.startswith("-j") and len(a) > 2:
            jobs_arg = a[2:]
        elif a.startswith("-"):
            pass  # unknown flag — ignore for back-compat
        else:
            filters.append(a)
        i += 1
    return verbose, fail_fast, parallel, jobs_arg, filters


VERBOSE, FAIL_FAST, _PARALLEL, _JOBS_ARG, FILTERS = _parse_argv(sys.argv[1:])


def _resolve_jobs(jobs_arg, parallel_flag):
    """Degree of parallelism. Parallel is opt-in: sequential (1) unless asked.

    Precedence: explicit -j/--jobs  >  YEET_JOBS env  >  -p/--parallel  >  1.
    An explicit value of "auto" (or "", 0) means os.cpu_count().
    """
    val = jobs_arg if jobs_arg is not None else os.environ.get("YEET_JOBS")
    if val is None:
        return (os.cpu_count() or 1) if parallel_flag else 1
    if str(val).strip().lower() in ("", "0", "auto", "max", "all", "cpu"):
        return os.cpu_count() or 1
    try:
        n = int(val)
    except ValueError:
        return os.cpu_count() or 1
    return max(1, n)


# This runner is the pure-transpiler layer: every suite here transpiles or
# analyses in-process, none reaches the C++ compiler. The compile-based suites
# (test_modules, test_codegen's compile cases) and the app-style functional
# tests that compile *and run* programs are no longer here — they run as their
# own later build-platform phases, so this suite stays fast and homogeneous.
SUITES = [
    ("test_regression.py",          "Regression tests      (modularization + codegen guards)"),
    ("test_stdlib_headers.py",      "Stdlib headers        (no #include inside a Yeet namespace)"),
    ("test_spdx.py",                "SPDX headers          (every shipped runtime source carries the license line)"),
    ("test_no_stdlib_shadowing.py", "Stdlib shadowing      (no toolchain .py named after a Python stdlib module)"),
    ("test_ui_emit_smoke.py",       "UI emit contract      (UI ships via static header, no inline emit)"),
    ("test_module_functionality.py","Module functionality  (extracted-module API correctness)"),
    ("test_functional.py",          "Functional unit tests (live codegen paths)"),
    ("test_named_imports.py",       "Named imports         (1b-1: `import Path: Name, …;` parses, maps, emits the same)"),
    ("test_resolver.py",            "Resolver              (1b-3a: modules, src/, includes, wads)"),
    ("test_bindings.py",            "Bindings              (1b-3b: per-file names, aliases, collisions)"),
    ("test_receivers.py",           "Receivers             (2-2: receiver types, member attribution)"),
    ("test_extensions.py",          "Extension imports     (2-3, 3-7b: `Type+`, D10 extension visibility and clashes)"),
    ("test_unused_imports.py",      "Unused imports        (2-4: D12, error in release builds)"),
    ("test_regex_lint.py",          "Regex lint            (matches: patterns that are quadratic on long input)"),
    ("test_qualify.py",             "Module names          (3-6c, 3-7: Yeet-declared types and extensions carry their module)"),
    ("test_migrate.py",             "Migrate               (1c, 3-8a: `yeet migrate` renames, handlePacket, named imports)"),
    ("test_field_names.py",         "Field names           (P3b: wad.dependencies, build.dependencies, contract 1.1 spellings)"),
    ("test_import_check.py",        "Import check          (1b-2: registry from manifests, validation, link order)"),
    ("test_registry_invariants.py", "Registry invariants   (ownership / routing / prelude / R0)"),
    ("test_module_data.py",         "Module data           (3-2: headers, variants, link sets from manifests)"),
    ("test_contract_tools.py",      "Contract tools        (3-3, 3-8c: T1 manifest schema, T2 names and files, the gate)"),
    ("test_symres.py",              "symres checker        (type-ref collection + stdlib ownership)"),
    ("test_driver.py",              "Driver                (namespaces / scaffolding / SDK / native stages)"),
    ("test_gate_sdk.py",            "Gate SDK              (W2/W3: scratch SDK built once, phases and `yeet test` link it; reuse, fallbacks)"),
    ("test_gate_phases.py",         "Platform build and test  (scopes, --from / --only, the scratch area, the result record)"),
    ("test_platform_install.py",    "Platform install  (install / history / rollback: refusals, the swap, versions, snapshots)"),
    ("test_bench_fixtures.py",      "Bench fixtures  (every scorecard workload checks clean with its placeholders filled)"),
    ("test_version_range.py",       "Platform ranges  (a module's yeet.json \"platform\": the CLI's rules, the pre-flight)"),
    ("test_module_selection.py",    "Module selection      (platform/modules.local.json: present, selected, validation)"),
    ("test_module_commands.py",     "Module commands       (yeet-platform modules / deps: show, change, packages)"),
    ("test_no_module_scans.py",     "No module scans       (platform_dirs is the one list of platform modules, §3.10)"),
    ("test_requires_display.py",    "requiresDisplay       (the one skip a Yeet test has, §6)"),
    ("test_parse_messages_c2.py",   "C2 parse messages     (five misleading parse paths, both parsers)"),
    ("test_platform_properties_c1.py", "C1 platform properties (a dot read names a manifest property, or check refuses it)"),
    ("test_check_json_t4.py",       "check --json          (T4: one JSON object for every outcome, warnings included)"),
    ("test_collection_covariance_l4.py", "L4 covariance         (Set/Map like Array; closure bindings checked; nested names)"),
    ("test_typeref_l3.py",          "L3 TypeRef            (a class name is a TypeRef; TypeRef is not declarable)"),
    ("test_version_stamp_r1.py",    "R1 version stamping   (build: X.Y.Z.N; release and the platform build: X.Y.Z)"),
    ("test_dot_queries_l2.py",      "L2 dot queries        (a method is sent; a dot reads a property; yeet migrate)"),
    ("test_vim_check.py",           "Vim check             (T4: the Vim plugin lists check --json's errors and warnings)"),
    ("test_bandolier.py",          "Bandolier registry    (manifest routing / return / type / property lookups)"),
    ("test_receiver_form.py",       "Receiver form         (A2: one `.`/`->` decision for sends and dot access)"),
    ("test_return_safety.py",       "Return safety         (A9/D2: declared return types, every path returns, void returns nothing)"),
    ("parser/run_parser_tests.py",  "Parser goldens        (AST serialisation of every fixture == committed golden; node coverage)"),
    ("gen_manifest/test_gen_manifest_self.py", "Manifest generator    (marks → manifest over the fixtures and real modules; every refusal shape exits 2)"),
    ("test_codegen.py",             "Codegen unit tests    (Yeet→C++ semantic mapping)"),
    ("test_no_cxx_leak.py",         "No C++ leak           (invalid programs fail in Yeet terms, before g++)"),
    ("test_docs_sync.py",           "Docs sync             (language reference == implementation)"),
    ("test_nullcoal.py",            "Null-coalescing       (?? lowers to yeet_or)"),
    ("test_handoff_20261207.py",    "Handoff 2026-12-07    (narrowing, reserved words, null spelling, dot form, lints)"),
    ("test_audit_20261216.py",      "Audit 2026-12-16      (closure bodies, macro names, type-as-value, null properties, test runner)"),
    ("test_unknown_selector.py",    "Unknown selectors     (N-3: a method that does not exist is a Yeet error)"),
    ("test_resolve_names.py",       "Name resolution       (a name is a value or a type by lookup, not by its case)"),
    ("test_retired_optional.py",    "Retired optional      (postfix ?. retired; parser rejects, migrate rewrites)"),
    ("test_send_to_optional.py",    "Send to optional      (B-1: message / dot on an unguarded optional is a Yeet error)"),
    ("test_strict_catch.py",        "Strict catch          (C05.1: an empty catch is a Yeet error; YEET_STRICT_CATCH=0 opts out)"),
    ("test_output_determinism.py",  "Output determinism    (C06.1: generated C++ is the same wherever the project is built)"),
    ("test_assign_types.py",        "Assign types          (§2a: a provably unrelated assignment is a Yeet error; unsure stays silent)"),
    ("test_value_param_mutation.py","Value-param mutation   (R4: a mutating send to a value-typed parameter is a Yeet error)"),
    ("test_capture_alias.py",       "Capture alias         (S3′: `self as app` is a shared owner; alias bindings scoped to the body)"),
    ("test_callback_objects.py",    "Callback objects      (closures as objects, Phase 1: a ControlBus closure is a ClosurePacketHandler subclass)"),
    ("test_error_paths.py",         "Error paths           (§9a/§2b: a panel names the file relative to the project root)"),
    ("test_line_directives.py",     "Line directives       (debugger D1: `// yeet:N` markers become real #line in a debug build)"),
    ("test_debug_sigtrap_classify.py", "Debug SIGTRAP classify (handoff 2026-12-19: bare SIGTRAP on a verified breakpoint line is the breakpoint hit)"),
    ("test_eventloop_main.py",      "Event-loop main       (ASYNC-1 generated-main drain)"),
    ("test_closure_lane.py",        "Closure lane          (B.1: lane: replaces async in closure_args)"),
    ("test_lanes.py",               "Homelane lanes        (bundles 2–4: capture check on lane kinds, the synchronous cross-lane call, H6, crossing set)"),
    ("test_warnings.py",            "Build warnings        (bundle 4b: empty closure body, Subscription handles)"),
    ("test_warn_style.py",          "Idiom warnings        (Y-STYLE-1: redundant boolean comparison)"),
    ("test_async_routing.py",       "Async routing         (ASYNC-1 readiness handler routing)"),
    ("test_random_routing.py",      "Random routing        (Crypto.Random selectors + inference)"),
    ("test_multiclass_warning.py",  "Multiclass warning    (one-class-per-file warning + exemptions)"),
    ("test_payload_assets.py",      "Payload assets        (asset-walk traversal guard)"),
    ("test_udp_socket.py",          "UDP sockets (NET-2)   (UDPSocket/Datagram routing + value props)"),
    ("test_fs1_binary_io.py",       "FS-1 binary file I/O  (binary File surface routing)"),
    ("test_typed_collections.py",   "Typed collections     (Array#T concrete containers, cast-free)"),
    ("test_arc_element_type.py",    "ARC element-type      (typed-collection element capture)"),
    ("test_arc_cycles.py",          "ARC cycle detection   (SCC transitive cycles, Gap A)"),
    ("test_arc_collection.py",      "ARC collection ARC    (collection-asymmetry precision, Gap B)"),
    ("test_arc_report.py",          "ARC cycle reporting   (aggregated report + CI flags, Gap C)"),
    ("test_ownership_diff.py",      "Ownership backends    (native vs Python differential, mismatch=0)"),
    ("test_ownership_analysis.py",  "Ownership analysis    (§4.1/§4.6: pure module, hand-built graphs)"),
    ("test_lexer_ascii.py",         "Lexer ASCII classes   (§2.1/§2.4: non-ASCII in code position, byte-for-byte, fuzz)"),
    ("test_parser_native_reconstruct.py", "Parser reconstruct   (§3.2/§3.1: _reconstruct_ast allowlist, direct-parse clean raise)"),
    ("test_native_timeout.py",      "Native timeouts       (§1.1: a hung native binary falls back, never hangs)"),
    ("test_native_divergence_signal.py", "Native divergence sig (§1.2: opt-in lexer/parser audit signal)"),
    ("test_t1_value_crossings.py",   "T1 value crossings    (five unchecked in-body crossings are Yeet errors)"),
    ("test_value_report.py",        "Value report          (--value-report: boxed declared scalars, D2)"),
    ("test_raw_scalars.py",         "Raw scalars           (tranche 1 / 2a: eligible Int locals as int64_t)"),
    ("test_bench.py",               "Scorecard engine      (profiling suite: statistics, verdicts, baselines, workload set)"),
    ("test_param_move.py",          "Parameter moves       (a stored String parameter is moved at its last use)"),
    ("test_cpp_analysis.py",        "C++ analysis          (structural / pattern checks)"),
    ("test_quality.py",             "Quality analysis      (memory / concurrency / practices)"),
]


def suite_matches(name):
    if not FILTERS:
        return True
    stem = name.replace(".py", "").replace("test_", "").replace("run_", "")
    return any(f.lower() in stem.lower() or f.lower() in name.lower() for f in FILTERS)


def run_suite(script, description):
    """Run one suite as an isolated subprocess, fully capturing its output.

    Returns (script, description, ok, elapsed, summary, body) where `summary` is
    (passed, failed, skipped, title) or None and `body` is the child's combined
    stdout/stderr with the ##YEETTEST marker line removed.
    """
    path = os.path.join(SCRIPT_DIR, script)
    args = [sys.executable, "-u", path]
    if VERBOSE:
        args.append("-v")

    # FORCE_COLOR keeps the child's colour through the pipe (honoured unless
    # NO_COLOR is set); the ##YEETTEST marker is sniffed out below. test_codegen
    # has both emit (t()) and compile (tc()) cases — pin it to emit here; its
    # compile cases and test_modules run in build-platform's Codegen-compile phase.
    env = dict(os.environ)
    env.setdefault("FORCE_COLOR", "1")
    env["PYTHONUNBUFFERED"] = "1"
    env.setdefault("YEET_CODEGEN_CATEGORY", "emit")

    start = time.time()
    proc = subprocess.run(
        args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, env=env,
    )
    elapsed = time.time() - start

    body_lines = []
    marker_line = None
    for line in (proc.stdout or "").splitlines():
        if line.startswith("##YEETTEST"):
            marker_line = line
            continue
        body_lines.append(line)

    summary = parse_summary(marker_line or "")
    return (script, description, proc.returncode == 0, elapsed, summary,
            "\n".join(body_lines))


def print_block(script, description, ok, elapsed, summary, body):
    """Print one suite's result as a single self-contained group.

    The whole block is assembled and emitted with ONE sys.stdout.write() call so
    a suite's output is always contiguous and can never be interleaved with
    another suite's, independent of how many threads are in flight. (Child output
    is captured whole by the worker — nothing is streamed to the terminal — so
    the block below is the suite's complete output.)
    """
    if summary:
        p, f, s, _ = summary
        tally = f"{p} passed, {f} failed" + (f", {s} skipped" if s else "")
    else:
        tally = "no per-test totals"
    status = "PASSED" if ok else "FAILED"
    mark = "✓" if ok else "✗"

    lines = [f"\n  ┌─ {description}", f"  │  {script}", "  │"]
    if body.strip():
        lines.append(body)
    lines.append(f"  └─ {mark} {status}  ({tally};  {elapsed:.1f}s)")

    sys.stdout.write("\n".join(lines) + "\n")
    sys.stdout.flush()


# ── Select suites ──────────────────────────────────────────────────────────────
to_run = []
for script, description in SUITES:
    if not suite_matches(script):
        continue
    if not os.path.exists(os.path.join(SCRIPT_DIR, script)):
        print(f"\n  ⚠ {script} not found — skipping")
        continue
    to_run.append((script, description))

JOBS = max(1, min(_resolve_jobs(_JOBS_ARG, _PARALLEL), len(to_run) or 1))
_order = {script: i for i, (script, _) in enumerate(SUITES)}  # stable report order

WIDTH = 72
print()
print("=" * WIDTH)
print("  Yeet Test Suite  (v0.82)")
cores = os.cpu_count() or 1
if JOBS > 1:
    print(f"  Parallel: {JOBS} job(s) in flight across {cores} core(s) detected"
          + ("  [fail-fast]" if FAIL_FAST else ""))
else:
    print(f"  Sequential: 1 suite at a time ({cores} core(s) detected; "
          f"-p or -j N to parallelize)"
          + ("  [fail-fast]" if FAIL_FAST else ""))
print("=" * WIDTH)

results = []          # (script, ok, elapsed, summary)
not_run_on_failfast = 0
total_start = time.time()

with ThreadPoolExecutor(max_workers=JOBS) as ex:
    fut_to_suite = {ex.submit(run_suite, s, d): (s, d) for (s, d) in to_run}
    stopped = False
    for fut in as_completed(fut_to_suite):
        if fut.cancelled():
            continue
        script, description, ok, elapsed, summary, body = fut.result()
        print_block(script, description, ok, elapsed, summary, body)
        results.append((script, ok, elapsed, summary))

        if FAIL_FAST and not ok and not stopped:
            stopped = True
            for f2 in fut_to_suite:
                if not f2.done() and f2.cancel():
                    not_run_on_failfast += 1
            print(f"\n  ⏹ --fail-fast: {script} failed; stopped scheduling new "
                  f"suites ({not_run_on_failfast} not run, in-flight allowed to finish).")

# ── Summary ─────────────────────────────────────────────────────────────────────
# Report in stable SUITE order regardless of completion order.
results.sort(key=lambda r: _order.get(r[0], 1 << 30))

print()
print("=" * WIDTH)
total_elapsed = time.time() - total_start
n_pass = sum(1 for _, ok, _, _ in results if ok)
n_fail = sum(1 for _, ok, _, _ in results if not ok)
n_skip = len([s for s, _ in SUITES if not suite_matches(s)])

# Real per-test totals, aggregated from each suite's summary marker.
tp = sum(s[0] for *_, s in results if s)
tf = sum(s[1] for *_, s in results if s)
ts = sum(s[2] for *_, s in results if s)
no_marker = [script for script, _, _, s in results if not s]

suite_line = f"  Suites: {len(results)}   passed: {n_pass}   failed: {n_fail}"
if n_skip:
    suite_line += f"   skipped: {n_skip}"
if not_run_on_failfast:
    suite_line += f"   not-run: {not_run_on_failfast}"
print(suite_line)

test_line = f"  Tests:  {tp + tf + ts}   passed: {tp}   failed: {tf}"
if ts:
    test_line += f"   skipped: {ts}"
test_line += f"   ({total_elapsed:.1f}s total)"
print(test_line)

# Mode / achieved overlap — printed here (not just at the top) so the run is
# self-describing once the 42 suite blocks have scrolled the header away.
# "overlap" is (sum of per-suite wall time) / (total wall time): how much work
# the run overlapped. It is NOT a speedup-vs-sequential figure — oversubscribing
# (more workers than cores) inflates it because each suite runs slower under
# contention, so compare wall times across runs to judge speed, not this number.
suite_time = sum(e for _, _, e, _ in results)
overlap = (suite_time / total_elapsed) if total_elapsed > 0 else 1.0
if JOBS > 1:
    mode = f"parallel — {JOBS} worker(s) across {cores} core(s) detected"
else:
    mode = (f"sequential — 1 worker ({cores} core(s) detected; "
            f"-p or -j N to parallelize)")
print(f"  Mode:   {mode}")
print(f"  Work:   {suite_time:.1f}s of suite-time in {total_elapsed:.1f}s wall  "
      f"({overlap:.1f}x overlap)")

if no_marker:
    print(f"  (no per-test totals reported by: {', '.join(no_marker)})")

if n_fail:
    print()
    print("  Failed suites:")
    for script, ok, _, summary in results:
        if not ok:
            detail = f"  ({summary[1]} failed)" if summary else ""
            print(f"    ✗ {script}{detail}")
    print()

print("=" * WIDTH)
print()

sys.exit(0 if n_fail == 0 else 1)
