#!/usr/bin/env python3
"""Scorecard engine — the platform profiling suite.

Pure Python: nothing here compiles, runs valgrind or times anything. Pins:
  * statistics: median / p95 / MAD; the two-point slope cancels a program's start-up cost
    (the 16.10-vs-14.02 instr/iter artefact of dividing one run by its iteration count);
  * the regression decision: an exact metric moves beyond epsilon → regressed / improved;
    a wall-clock median inside the baseline's noise band → ok; a noisy side → never a verdict;
  * the harness invariant: a workload that prints the wrong answer voids the whole run,
    while a workload that merely cannot run is recorded as skipped and the sweep goes on;
  * the workload set (D8): unique names, a rationale each, fixtures present with their
    iteration placeholder, closed-form checksums equal to the loops they stand for;
  * selection: a workload's comparison target comes with it; slow ones only when asked;
  * a scaled-input workload (the native products) takes its per-unit cost from two input
    sizes, and the frozen transpile corpus still has the shape the adapters pin;
  * workloads run under a fixed runtime hash seed, without which a program that uses a Map
    does not execute the same number of instructions twice;
  * the summary report: the verdict first, regressions and missed targets called out, one
    line per workload, colour only when asked for; values in the units a person would say;
  * a standing target (raw scalars at C++ parity) is flagged whatever the baseline says;
  * runs are recorded per platform version, a release measured in several partial runs reads
    as one, and one release can be scored against another;
  * codegen bytes are counted after the version stamp and the checkout path are removed;
  * baselines: exact ones are written only by promote, instruction counts are keyed by
    toolchain (another toolchain sees none), machine-independent ones are shared; wall
    baselines and history live on the user's disk; the report scores a run against them.
"""
import argparse
import json
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..")))
sys.path.insert(0, HERE)
from transpiler.bench import baseline, cli, fingerprint, registry, report, runner, stats   # noqa: E402
from transpiler.bench.workloads import (arithmetic, codegen_output, collections as coll,   # noqa: E402
                                        strings, transpile)
from _report import Reporter                                                  # noqa: E402

R = Reporter("Scorecard engine      (profiling suite: statistics, verdicts, baselines, workload set)")


# ── statistics ───────────────────────────────────────────────────────────────

def test_distribution_summary():
    xs = [5.0, 1.0, 3.0, 2.0, 4.0]
    assert stats.median(xs) == 3.0 and stats.median([1.0, 2.0, 3.0, 4.0]) == 2.5
    assert stats.percentile(xs, 95) == 5.0 and stats.percentile(xs, 50) == 3.0
    assert stats.mad(xs) == 1.0
    assert stats.mad([10.0, 10.0, 10.0, 10.0, 500.0]) == 0.0          # one blip does not move it
    s = stats.summarize(xs)
    assert (s["n"], s["median"], s["min"], s["p95"]) == (5, 3.0, 1.0, 5.0) and s["raw"] == xs
    assert abs(s["cv"] - stats.MAD_TO_SIGMA / 3.0) < 1e-12


def test_slope_cancels_startup_cost():
    # measured on 0.100.891: the scalar loop at 10⁶ iterations collected 16,098,978 instructions
    n, c1 = 1_000_000, 16_098_978
    c2 = c1 + 14 * n
    assert c1 / n > 16.0                              # one run / n: start-up folded in
    assert stats.slope(c1, c2, n) == 14.0             # two runs: the loop alone
    assert stats.fixed_cost(c1, c2) == 2_098_978      # what was cancelled


def test_exact_decision():
    assert stats.decide_exact(14.0, None) == (stats.NEW, None)
    assert stats.decide_exact(14.0, 14.0)[0] == stats.OK
    assert stats.decide_exact(14.05, 14.0)[0] == stats.OK              # +0.36%, inside 0.5%
    v, d = stats.decide_exact(15.0, 14.0)
    assert v == stats.REGRESSED and abs(d - 7.142857) < 1e-4
    assert stats.decide_exact(13.0, 14.0)[0] == stats.IMPROVED
    assert stats.decide_exact(14.05, 14.0, epsilon_pct=0.1)[0] == stats.REGRESSED


def test_wall_decision():
    quiet = stats.summarize([100.0, 101.0, 99.0, 100.5, 99.5])
    assert stats.decide_wall(quiet, None)[0] == stats.NEW
    assert stats.decide_wall(stats.summarize([102.0, 103.0, 101.0, 102.5, 101.5]), quiet)[0] == stats.OK
    assert stats.decide_wall(stats.summarize([120.0, 121.0, 119.0, 120.5, 119.5]), quiet)[0] == stats.REGRESSED
    assert stats.decide_wall(stats.summarize([80.0, 81.0, 79.0, 80.5, 79.5]), quiet)[0] == stats.IMPROVED
    noisy = stats.summarize([100.0, 140.0, 70.0, 125.0, 60.0])
    assert noisy["cv"] > stats.NOISY_CV
    assert stats.decide_wall(noisy, quiet)[0] == stats.NOISY           # a noisy run is never a verdict
    assert stats.decide_wall(stats.summarize([150.0, 151.0, 149.0]), noisy)[0] == stats.NOISY
    assert stats.decide_wall(noisy, None)[0] == stats.NOISY


def test_a_small_timing_move_with_unchanged_code_is_drift():
    c = stats.corroborate
    assert c(stats.REGRESSED, +5.3, stats.OK) == stats.DRIFT            # set_contains, : 61.72 instr both times
    assert c(stats.IMPROVED, -10.7, stats.OK) == stats.DRIFT
    assert c(stats.REGRESSED, +30.0, stats.OK) == stats.REGRESSED       # large: time can move without the count moving
    assert c(stats.IMPROVED, -99.4, stats.OK) == stats.IMPROVED
    assert c(stats.REGRESSED, +5.3, stats.REGRESSED) == stats.REGRESSED  # the count moved too: corroborated
    assert c(stats.REGRESSED, +5.3, None) == stats.REGRESSED            # nothing exact to consult (concurrency)
    assert c(stats.REGRESSED, +5.3, stats.NEW) == stats.REGRESSED       # no exact baseline: nothing to consult either
    assert c(stats.OK, +1.0, stats.OK) == stats.OK and c(stats.NOISY, +9.0, stats.OK) == stats.NOISY
    _sandbox()
    quiet = lambda v: [v, v * 1.002, v * 0.998, v * 1.001, v * 0.999]    # noqa: E731
    base = _run([_res("collections.set", "icount", 61.72, "instr/iter"), _res("collections.set", "wall", None, "ns/iter", raw=quiet(19.6)),
                 _res("strings.copy", "icount", 102.0, "instr/iter"), _res("strings.copy", "wall", None, "ns/iter", raw=quiet(40.0)),
                 _res("concurrency.hop", "wall", None, "ns/iter", raw=quiet(10000.0))])
    exact, wall = baseline.as_baselines(base)
    cur = _run([_res("collections.set", "icount", 61.72, "instr/iter"), _res("collections.set", "wall", None, "ns/iter", raw=quiet(20.7)),
                _res("strings.copy", "icount", 102.0, "instr/iter"), _res("strings.copy", "wall", None, "ns/iter", raw=quiet(52.0)),
                _res("concurrency.hop", "wall", None, "ns/iter", raw=quiet(10700.0))])
    rows = report.build_rows(cur, exact, wall)
    verdicts = {(r["workload"], r["mode"]): r["verdict"] for r in rows}
    assert verdicts[("collections.set", "wall")] == stats.DRIFT           # +5.6%, same instructions
    assert verdicts[("strings.copy", "wall")] == stats.REGRESSED          # +30%, same instructions: still called
    assert verdicts[("concurrency.hop", "wall")] == stats.REGRESSED       # +7%, no exact metric: the timing stands
    text = report.render_summary(cur, rows)
    assert "✗ 2 regressed" in text and " · 1 drifted" in text
    look = text[text.index("NEEDS A LOOK"):text.index("concurrency ")]
    assert "collections.set" not in look and "strings.copy" in look       # drift is counted, not listed as a problem
    assert "+5.6% ~" in text and "~ drift: time moved, code did not" in text      # a mark in the cell, the word in the legend


def test_index_uses_exact_metrics_only():
    rows = [{"mode": "icount", "category": "arithmetic", "value": 10.0, "baseline": 20.0},
            {"mode": "det", "category": "codegen", "value": 20.0, "baseline": 10.0},
            {"mode": "wall", "category": "arithmetic", "value": 1.0, "baseline": 100.0},
            {"mode": "icount", "category": "arithmetic", "value": 5.0, "baseline": None}]
    assert abs(stats.weighted_index(rows, {}) - 100.0) < 1e-9          # 2× faster and 2× bigger cancel
    assert stats.weighted_index(rows, {"codegen": 0}) > 199.9          # the visible weights decide
    assert stats.weighted_index([], {}) is None


# ── the runner's invariants ──────────────────────────────────────────────────

class _Fake(registry.Workload):
    def __init__(self, name, value=1.0, raises=None, compare=None, modes=("icount",), slow=False):
        self.name, self.category = name, name.split(".")[0]
        self.rationale, self.modes, self.compare, self.slow = "test", modes, compare or {}, slow
        self._value, self._raises = value, raises

    def measure(self, ctx, mode):
        if self._raises:
            raise self._raises
        return self.result(mode, self._value, "instr/iter")


def test_callgrind_output_and_fixture_substitution():
    err = "==12== Events    : Ir\n==12== Collected : 1402099289\n==12== \n==12== I   refs:      1,402,099,289\n"
    assert runner.parse_collected(err) == 1402099289
    try:
        runner.parse_collected("no such line")
        raise AssertionError("expected BenchError")
    except runner.BenchError:
        pass
    d = tempfile.mkdtemp()
    p = os.path.join(d, "f.yeet")
    with open(p, "w") as f:
        f.write("until (i >= @N@) { }")
    assert runner.substitute(p, 2_000_000) == "until (i >= 2000000) { }"
    with open(p, "w") as f:
        f.write("[c setMaxParallel:@P@]; until (i >= @N@) { }")
    assert runner.substitute(p, 5, {"@P@": 4}) == "[c setMaxParallel:4]; until (i >= 5) { }"
    try:
        runner.substitute(p, 5, {"@Q@": 1})
        raise AssertionError("expected BenchError for a placeholder the fixture lacks")
    except runner.BenchError:
        pass
    with open(p, "w") as f:
        f.write("no placeholder")
    try:
        runner.substitute(p, 1)
        raise AssertionError("expected BenchError")
    except runner.BenchError:
        pass


def test_checksum_mismatch_voids_the_run_but_a_failure_is_only_skipped():
    ctx = runner.Context(pin=False)
    try:
        ws = [_Fake("a.ok", 2.0), _Fake("a.cannot", raises=runner.Unavailable("valgrind is not installed")),
              _Fake("a.broken_build", raises=runner.BenchError("build failed: x\ndetails")), _Fake("a.last", 3.0)]
        run = runner.run_workloads(ctx, ws, ("icount",))
        got = {r["workload"]: r for r in run["results"]}
        assert got["a.ok"]["value"] == 2.0 and got["a.last"]["value"] == 3.0     # the sweep went on
        assert got["a.cannot"]["value"] is None and "valgrind" in got["a.cannot"]["skipped"]
        assert got["a.broken_build"]["skipped"] == "build failed: x" and "details" in got["a.broken_build"]["error"]
        assert run["schema"] == "scorecard/run/2" and run["build"]["version"]
        ws = [_Fake("a.ok", 2.0), _Fake("a.wrong", raises=runner.ChecksumMismatch("printed 54, expected 42"))]
        try:
            runner.run_workloads(ctx, ws, ("icount",))
            raise AssertionError("a wrong answer must abort the run")
        except runner.ChecksumMismatch:
            pass
    finally:
        ctx.cleanup()


def test_iter_workload_checker_rejects_a_wrong_answer():
    w = arithmetic.workloads()[0]
    check = w.checker(1_000_000)
    check("loop 42\n")
    for bad in ("loop 43\n", "42\n", "", "loop forty-two\n"):
        try:
            check(bad)
            raise AssertionError(f"accepted {bad!r}")
        except runner.ChecksumMismatch:
            pass
    fl = [x for x in arithmetic.workloads() if x.name == "arithmetic.scalar_float_loop"][0]
    fl.checker(1_000_000)("loop 0.0\n")                       # A2: batched, adds and subtract cancel
    fl.checker(1_000_000)("loop 0\n")                         # the C++ baseline's spelling of zero


def test_ratios_and_run_plan():
    ctx = runner.Context(pin=False)
    try:
        ws = [_Fake("a.yeet", 82.0, compare={"vs C++": "a.cpp"}), _Fake("a.cpp", 14.0)]
        run = runner.run_workloads(ctx, ws, ("icount",))
        assert abs(run["results"][0]["ratios"]["vs C++"] - 82.0 / 14.0) < 1e-12
        assert "ratios" not in run["results"][1]
        call = _Fake("n.call", 43.0)
        call.subtract = {"over empty loop": "n.empty"}                # a difference, not a ratio
        run = runner.run_workloads(ctx, [_Fake("n.empty", 7.0), call], ("icount",))
        assert run["results"][1]["deltas"] == {"over empty loop": 36.0} and "deltas" not in run["results"][0]
        rows = report.build_rows(run, exact={}, wall={})
        assert "over empty loop 36.00" in report.render_text(run, rows)
        assert ctx.wall_plan() == (runner.DEFAULT_WARMUP, runner.DEFAULT_REPEATS)
        assert ctx.wall_plan(0, 3) == (0, 3)                  # a workload's own plan …
    finally:
        ctx.cleanup()
    ctx = runner.Context(repeats=5, warmup=1, pin=False)
    try:
        assert ctx.wall_plan(0, 3) == (1, 5)                  # … which the command line overrides
    finally:
        ctx.cleanup()


# ── the workload set ─────────────────────────────────────────────────────────

def test_workload_set_is_well_formed():
    ws = registry.all_workloads()
    names = [w.name for w in ws]
    assert len(names) == len(set(names)) and len(ws) >= 10
    by = {w.name: w for w in ws}
    for w in ws:
        assert w.name.startswith(w.category + ".") and w.rationale and w.modes, w.name
        for other in (w.compare or {}).values():
            assert other in by, f"{w.name} compares against unknown {other}"
        if isinstance(w, registry.IterWorkload):
            assert os.path.exists(w.fixture), w.fixture
            with open(w.fixture) as f:
                assert runner.PLACEHOLDER in f.read(), w.fixture
    for w in codegen_output.workloads():
        assert os.path.exists(w.input), w.input
    assert {w.category for w in ws} == {"concurrency", "arithmetic", "collections", "strings", "memory",
                                        "native", "transpile", "codegen", "python", "cpp"}
    for w in ws:
        if w.category == "concurrency" and "copy" not in w.name:
            assert w.modes == ("wall",) and w.pin is False, w.name      # threads: never pinned, never counted
        for name in getattr(w, "defines", {}) or {}:
            with open(w.fixture) as f:
                assert name in f.read(), (w.name, name)
    for w in ws:
        for other in (w.subtract or {}).values():
            assert other in by, f"{w.name} subtracts unknown {other}"


def test_twins_are_tied_to_the_workloads_they_twin():
    ws = registry.all_workloads()
    by = {w.name: w for w in ws}
    py = [w for w in ws if w.category == "python"]
    cpp = [w for w in ws if w.category == "cpp"]
    assert len(py) >= 15 and all(w.lang == "py" and w.modes == ("wall",) for w in py)       # time only
    assert len(cpp) >= 12 and all(w.lang == "cpp" and w.modes == ("wall",) for w in cpp)
    named = set()
    for w in ws:
        for label, other in (getattr(w, "versus", None) or {}).items():
            assert other in by, (w.name, other)
            lang = report._language(label)
            assert lang in ("C++", "Python") and by[other].lang == {"C++": "cpp", "Python": "py"}[lang], (w.name, label)
            assert w.category not in ("python", "cpp") and "wall" in w.modes, w.name
            named.add(other)
            a, b = w, by[other]
            if isinstance(a, registry.IterWorkload) and isinstance(b, registry.IterWorkload):
                for n in (0, 1, 7, 1000):                              # one checksum function, every language
                    assert a.expected(n) == b.expected(n), (a.name, b.name, n)
                assert a.units_per_iter == b.units_per_iter, (a.name, b.name)
                assert a.pin == b.pin, (a.name, b.name)                # threads are never pinned, on either side
    assert {w.name for w in py + cpp} <= named                         # no twin without a workload to stand beside
    # every workload with a Python twin has a C++ one too, and the other way round: the section has no gaps
    for w in ws:
        langs = {report._language(label) for label in (getattr(w, "versus", None) or {})}
        assert langs in (set(), {"C++", "Python"}), (w.name, langs)
    for w in py + cpp:
        fixture = w.fixture if isinstance(w, registry.IterWorkload) else w._iter.fixture
        assert fixture.endswith(".py.in" if w.lang == "py" else ".cpp.in") and os.path.exists(fixture), fixture
    assert by["python.startup"].whole_run and not by["python.scalar_int_loop"].whole_run
    # asking for either language is asking for the whole comparison
    want = {w.name for w in ws if getattr(w, "versus", None)} | named
    for selector in ("python", "cpp"):
        got = {w.name for w in registry.select([selector])}
        assert want <= got, (selector, sorted(want - got))
    assert {w.name for w in registry.select(["python.startup"])} == {"python.startup", "cpp.startup", "native.startup"}


def test_python_twin_runs_and_its_cost_is_the_difference_of_two_sizes():
    # the real interpreter on two real fixtures: the script is written, run isolated, and checked
    ctx = runner.Context()
    if True:
        by = {w.name: w for w in registry.all_workloads()}
        for name, n in (("python.scalar_int_loop", 1000), ("python.regex_short_call", 50), ("python.dict_get", 200)):
            w = by[name]
            cmd = w.command(ctx, n)
            assert cmd[0] == fingerprint.python_exe() and cmd[1] == "-I" and cmd[2].endswith(".py"), cmd
            runner._checked(cmd, runner.run_env(), w.checker(n), 60)        # raises on a wrong checksum
        try:
            runner._checked(by["python.scalar_int_loop"].command(ctx, 1000), runner.run_env(),
                            by["python.scalar_int_loop"].checker(999), 60)
            raise AssertionError("a wrong checksum must void the run")
        except runner.ChecksumMismatch:
            pass
    # the arithmetic: 12 ms of start-up in both runs, 40 ns an iteration
    w = registry.PyWorkload("python.t", "python/scalar_int_loop.py.in", "test", lambda n: n, 1_000_000, parse=int)
    seen = []

    def fake_wall(ctx, cmd, check, env=None, pin=True, warmup=None, repeats=None, exact_plan=False, **k):
        seen.append((cmd[-1], warmup, repeats, exact_plan))
        return [0.012 + 40e-9 * (2_000_000 if cmd[-1] == "2n" else 1_000_000)]
    real_w, real_c = runner.measure_wall, w.command
    runner.measure_wall, w.command = fake_wall, lambda ctx, n: ["py", "2n" if n == 2_000_000 else "n"]
    try:
        r = w.measure(runner.Context(), "wall")
    finally:
        runner.measure_wall, w.command = real_w, real_c
    assert r["unit"] == "ns/iter" and abs(r["value"] - 40.0) < 1e-6, r["value"]      # start-up cancelled
    assert r["distribution"]["n"] == 5 and "short_run_ms" not in r
    # one warm-up pair then five measured pairs, the two sizes turn and turn about, one run each
    assert seen == [("n", 0, 1, True), ("2n", 0, 1, True)] * 6, seen
    assert "rev" not in r                                              # a twin was always measured this way
    v = fingerprint.python()
    assert v["exe"] == fingerprint.python_exe() and v["version"].split()[0] in ("CPython", "PyPy"), v


def test_a_program_start_is_timed_from_close_by_and_a_short_run_is_flagged():
    # the start-up timer: real processes, checked once and then timed by the helper
    ctx = runner.Context()
    try:
        checks = []
        secs = runner.measure_spawn(ctx, ["/bin/sh", "-c", "echo loop 7"], lambda out: checks.append(out.strip()),
                                    warmup=1, repeats=4)
        assert checks == ["loop 7"] and len(secs) == 4 and all(0 < s < 1.0 for s in secs), (checks, secs)
        try:
            runner.measure_spawn(ctx, ["/bin/sh", "-c", "exit 3"], lambda out: None, warmup=0, repeats=1)
            raise AssertionError("a failing program must not be timed")
        except runner.BenchError:
            pass
    finally:
        ctx.cleanup()
    # a whole-run workload goes to that timer; an ordinary one is the slope of two sizes, and
    # says when even the smaller run was too short to trust
    calls = []

    def spawn(ctx, cmd, check, **k):
        calls.append("spawn")
        return [0.0012] * 3

    def wall(per_n):
        def timer(ctx, cmd, check, **k):
            calls.append("wall")
            return [0.011 + per_n * (2 if cmd[0] == "2000" else 1)]
        return timer
    start = registry.IterWorkload("native.s", "native/startup.yeet.in", "test", lambda n: n, parse=int, wall_n=1,
                                  modes=("wall",), whole_run=True)
    loop = registry.IterWorkload("a.l", "arithmetic/scalar_int_loop.yeet.in", "test", lambda n: n, parse=int, wall_n=1000)
    real = runner.measure_wall, runner.measure_spawn
    runner.measure_wall, runner.measure_spawn = wall(0.003), spawn
    start.command = loop.command = lambda ctx, n: [str(n)]
    try:
        a, b = start.measure(None, "wall"), loop.measure(runner.Context(), "wall")
        runner.measure_wall = wall(0.5)
        c = loop.measure(runner.Context(), "wall")
    finally:
        runner.measure_wall, runner.measure_spawn = real
    assert calls == ["spawn"] + ["wall"] * 32                                 # 8 pairs each: 1 warm-up + 7
    assert abs(a["value"] - 1.2e6) < 1 and "short_run_ms" not in a            # 1.2 ms per start: that IS the measurement
    assert abs(b["value"] - 3000.0) < 1e-6 and abs(c["value"] - 500000.0) < 1e-3   # the 11 ms fixed cost is in neither
    assert abs(b["short_run_ms"] - 14.0) < 1e-9 and "short_run_ms" not in c   # a 14 ms run is over before the machine settles
    rows = [dict(b, baseline=None, delta_pct=None, verdict=stats.NEW, ratios={}, deltas={}, cv=0.0, skipped=None,
                 note=None, targets={}, over_target=[], baseline_version=None, versus={})]
    assert "short run (14 ms)" in report._remarks(None, rows[0], report.Paint(False))
    # noise is judged against the SIZE of the median: a difference that came out negative is noisy, not quiet
    assert stats.summarize([-1.0, 2.0, -3.0, 4.0, -2.0])["cv"] > stats.NOISY_CV
    assert stats.summarize([0.0, 0.0, 0.0])["cv"] == 0.0 and stats.summarize([-1.0, 0.0, 1.0])["cv"] == 1e9
    json.loads(json.dumps(stats.summarize([-1.0, 0.0, 1.0]), allow_nan=False))        # and stays valid JSON


def test_a_number_measured_another_way_is_not_a_baseline():
    class W(_Fake):
        revisions = {"wall": 2}
    w = W("s.scan", modes=("wall",))
    assert w.result("wall", 2.0, "ns/iter")["rev"] == 2 and "rev" not in w.result("icount", 2.0, "instr/iter")
    assert "rev" not in _Fake("s.plain").result("wall", 2.0, "ns/iter")           # the first way needs no mark
    dist = lambda v: {"median": v, "cv": 0.0, "mad": 0.0, "raw": [v], "n": 1}     # noqa: E731
    run = {"build": {"version": "2.0", "commit": None}, "machine": {"cpu": "c", "cores": 2, "key": "m"},
           "toolchain": {"gxx": "13", "key": "t"}, "timestamp": "2026-12-11T00:00:00Z",
           "results": [dict(w.result("wall", 2.0, "ns/iter"), distribution=dist(2.0)),
                       dict(_Fake("s.plain").result("wall", 5.0, "ns/iter"), distribution=dist(5.0))]}
    old = {"s.scan": {"unit": "ns/iter", "distribution": dist(50.0), "platform_version": "1.0"},     # taken the old way
           "s.plain": {"unit": "ns/iter", "distribution": dist(5.0), "platform_version": "1.0"}}
    rows = {r["workload"]: r for r in report.build_rows(run, exact={}, wall=old)}
    assert rows["s.scan"]["verdict"] == stats.NEW and rows["s.scan"]["baseline"] is None     # not "-96% better"
    assert rows["s.scan"]["remeasured"] and not rows["s.plain"]["remeasured"]   # A11: flagged, counted once under RESULT
    # and the RESULT footer says it once, with the count, rather than on every affected row
    result_text = "\n".join(report._section_result(run, list(rows.values()), report.Paint(False), None))
    assert "1 measured differently since the baseline" in result_text
    assert rows["s.plain"]["verdict"] == stats.OK
    # a baseline set from this run remembers the way, and then compares
    with tempfile.TemporaryDirectory() as d:
        real = os.environ.get("XDG_CONFIG_HOME")
        os.environ["XDG_CONFIG_HOME"] = d
        try:
            assert sorted(baseline.set_wall(run, [])) == ["s.plain", "s.scan"]
            stored = baseline.load_wall("m")
            assert stored["s.scan"]["rev"] == 2 and stored["s.plain"]["rev"] == 1
            again = {r["workload"]: r for r in report.build_rows(run, exact={})}
            assert again["s.scan"]["verdict"] == stats.OK and again["s.scan"]["baseline"] == 2.0
        finally:
            if real is None:
                del os.environ["XDG_CONFIG_HOME"]
            else:
                os.environ["XDG_CONFIG_HOME"] = real
    # the same between two recorded releases
    exact, wall = baseline.as_baselines(dict(run, results=[dict(run["results"][0], rev=1)]))
    assert report.build_rows(run, exact, wall)[0]["verdict"] == stats.NEW
    # every workload whose timing method changed in the audit of says so
    by = {x.name: x for x in registry.all_workloads()}
    for name in ("strings.regex_scan_miss", "collections.array_foreach", "native.startup", "cpp.startup",
                 "python.startup"):
        assert (by[name].revisions or {}).get("wall") == 2, name
    # the Float loop and its C++ baseline were rewritten to batch the accumulator,
    # so their wall revision moved to 3 — a figure from before is not comparable.
    for name in ("arithmetic.scalar_float_loop", "arithmetic.scalar_float_loop_cpp"):
        assert (by[name].revisions or {}).get("wall") == 3, name
    # and every Yeet and C++ timing became a slope of two sizes : none of them is
    # comparable with a figure from before, while the Python twins, memory sizes and exact costs are
    for x in by.values():
        r = x.result("wall", 1.0, "ns/iter")
        if isinstance(x, registry.PyWorkload) and not x.whole_run:
            assert "rev" not in r, x.name
        elif isinstance(x, (registry.IterWorkload, registry.ScaledWorkload)):
            assert r.get("rev", 1) >= 2, x.name
        # icount is deterministic, so it is almost never revisioned; the exceptions changed their
        # exact-count method on purpose (transpile.ownership; A7's DataTree median-over-seeds).
        assert "rev" not in x.result("icount", 1.0, "instr/iter") or \
            x.name in ("transpile.ownership", "memory.datatree_read", "memory.datatree_copy"), x.name
    # A2: one batch's checksum is exact in a double, and the batch divides every n the Float loop
    # is timed at (icount n/2n, wall n/2n), so the per-iteration slope is clean.
    assert arithmetic.float_loop_acc(0) < 2 ** 52
    _fl = by["arithmetic.scalar_float_loop"]
    assert _fl.wall_n % arithmetic._FLOAT_BATCH == 0 and _fl.icount_n % arithmetic._FLOAT_BATCH == 0
    assert by["arithmetic.scalar_float_loop"].wall_n == by["arithmetic.scalar_float_loop_cpp"].wall_n
    for name in ("native.startup", "cpp.startup", "python.startup"):
        assert by[name].whole_run, name


def test_versus_is_times_faster_and_twins_travel_together():
    a, twin, other = _Fake("x.work"), _Fake("python.work"), _Fake("x.other")
    a.versus = {"Python": "python.work"}
    results = [{"workload": "x.work", "category": "x", "mode": "wall", "value": 5.0, "unit": "ns/iter"},
               {"workload": "x.work", "category": "x", "mode": "icount", "value": 14.0, "unit": "instr/iter"},
               {"workload": "python.work", "category": "python", "mode": "wall", "value": 60.0, "unit": "ns/iter"}]
    a.modes, twin.modes = ("icount", "wall"), ("wall",)
    runner._attach_ratios([a, twin], results)
    assert results[0]["versus"] == {"Python": {"times": 12.0, "other": "python.work", "other_value": 60.0}}
    assert "versus" not in results[1] and "versus" not in results[2]             # by time only, one direction
    sel = lambda *s: [w.name for w in registry.select(list(s), workloads=[a, other, twin])]   # noqa: E731
    assert sel("python") == ["x.work", "python.work"]                             # the twin brings its workload
    assert sel("x.work") == ["x.work", "python.work"]                             # and the workload its twin
    assert sel("x.other") == ["x.other"]
    # how it reads: a number — how many times faster Yeet is — coloured, never a sentence
    assert [report._speedup(x) for x in (182.4, 12.0, 3.14, 1.004, 0.59, 0.13)] == ["182×", "12×", "3.1×", "1.00×", "0.59×", "0.13×"]
    P = report.Paint(True)
    assert report._speedup_cell(12.0, P) == P.green("12×") and report._speedup_cell(0.59, P) == P.yellow("0.59×")
    assert report._speedup_cell(1.04, P) == P.dim("1.04×") and report._speedup_cell(0.96, P) == P.dim("0.96×")   # within 5%: no colour
    assert (report._language("Python sum()"), report._variant("Python sum()")) == ("Python", "sum()")
    assert (report._language("C++ threads"), report._variant("C++")) == ("C++", "")
    run = {"build": {"version": "1.0", "commit": None}, "machine": {"cpu": "c", "cores": 2, "key": "m"},
           "toolchain": {"gxx": "13", "key": "t"}, "timestamp": "t", "python": {"version": "CPython 3.12.3"},
           "results": [dict(r, distribution={"median": r["value"], "cv": 0.0, "mad": 0.0, "raw": [r["value"]], "n": 1})
                       if r["mode"] == "wall" else r for r in results]}
    text = report.render_summary(run, report.build_rows(run, exact={}, wall={}))
    lines = text.splitlines()
    k = next(i for i, l in enumerate(lines) if l.startswith("YEET BESIDE PYTHON"))
    assert "× = how many times faster Yeet is" in lines[k] and "(CPython 3.12.3)" in lines[k], lines[k]
    assert lines[k + 1].split() == ["Yeet", "Python", "×"], lines[k + 1]                        # the languages are column heads
    assert lines[k + 2].split() == ["x.work", "5.00", "ns", "60.0", "ns", "12×"], lines[k + 2]  # …not words in every row
    row = next(l for l in lines if l.strip().startswith("work "))
    assert row.split()[-1] == "12×" and "Python" not in row and "faster" not in row, row
    head = next(l for l in lines if l.startswith("x ") and "change" in l)
    assert head.split()[-2:] == ["vs", "Python"], head
    plain = dict(run, results=[r for r in run["results"] if r["workload"] != "x.work" or r["mode"] != "wall"])
    quiet = report.render_summary(plain, report.build_rows(plain, exact={}, wall={}))
    assert "YEET BESIDE" not in quiet and "vs Python" not in quiet and "vs …" not in quiet
    # with a C++ twin as well: one column pair per language, C++ first; a second twin gets its own line
    three = dict(run, results=[dict(r) for r in run["results"]])
    three["results"][0]["versus"] = {"Python": {"times": 12.0, "other": "python.work", "other_value": 60.0},
                                     "Python sum()": {"times": 4.0, "other": "python.sum", "other_value": 20.0},
                                     "C++": {"times": 0.98, "other": "cpp.work", "other_value": 4.9}}
    rows3 = report.build_rows(three, exact={}, wall={})
    l3 = report.render_summary(three, rows3).splitlines()
    k = next(i for i, l in enumerate(l3) if l.startswith("YEET BESIDE C++ AND PYTHON"))
    assert "(g++ 13; CPython 3.12.3)" in l3[k], l3[k]
    assert l3[k + 1].split() == ["Yeet", "C++", "×", "Python", "×"], l3[k + 1]
    assert l3[k + 2].split() == ["x.work", "5.00", "ns", "4.90", "ns", "0.98×", "60.0", "ns", "12×"], l3[k + 2]
    assert l3[k + 3].split() == ["sum()", "20.0", "ns", "4.0×"], l3[k + 3]
    assert l3[k + 3].rindex("×") == l3[k + 2].rindex("×")                                       # under Python's column
    row = next(l for l in l3 if l.strip().startswith("work "))
    assert row.split()[-2:] == ["0.98×", "12×"], row                                            # the plain twin of each
    # the section alone, and as a table for other tools
    assert report.render_summary(three, rows3, sections=["beside"]).splitlines()[0].startswith("YEET BESIDE C++ AND PYTHON")
    tsv = [l.split("\t") for l in report.render_tsv(three, rows3, "beside").splitlines()]
    assert tsv[0] == ["workload", "variant", "unit", "yeet", "cpp", "vs_cpp", "python", "vs_python"]
    assert tsv[1] == ["x.work", "", "ns/iter", "5.0", "4.9", "0.98", "60.0", "12.0"], tsv[1]
    assert tsv[2] == ["x.work", "sum()", "ns/iter", "", "", "", "20.0", "4.0"], tsv[2]
    w = [l.split("\t") for l in report.render_tsv(three, rows3, "workloads").splitlines()]
    rec = dict(zip(w[0], next(r for r in w if r[0] == "x.work")))
    assert (rec["vs_cpp"], rec["vs_python"], rec["time"], rec["exact"]) == ("0.98", "12.0", "5.0", "14.0"), rec
    # a category's rows stay together when a late addition arrives after another category
    late = dict(run, results=run["results"] + [
        {"workload": "python.other", "category": "python", "mode": "wall", "value": 1.0, "unit": "ns/iter",
         "distribution": {"median": 1.0, "cv": 0.0, "mad": 0.0, "raw": [1.0], "n": 1}},
        {"workload": "x.late", "category": "x", "mode": "icount", "value": 3.0, "unit": "instr/iter"}])
    heads = [l.split()[0] for l in report.render_summary(late, report.build_rows(late, exact={}, wall={})).splitlines()
             if l and not l.startswith(" ") and "exact cost" in l and "change" in l and "✗" not in l]
    assert heads == ["x", "python"], heads


def test_transpile_corpus_and_generated_inputs():
    with open(transpile.CORPUS, encoding="utf-8") as f:
        text = f.read()
    assert text.endswith("\n") and text.count("\n") == transpile.CORPUS_LINES     # so k copies are k × the lines
    d = transpile.ownership_digest(3).splitlines()
    assert len(d) == 3 * 4 * 3 and d[0] == "C\tG0_0" and d[1] == "P\tG0_0\tnext\tG0_1\t\t0\t0"
    assert d[2] == "P\tG0_0\titems\tArray\tG0_2\t0\t1" and d[-1].startswith("P\tG2_3\titems\tArray\tG2_1")
    lex = transpile.Lexer().checker(2)
    good = "T\tIDENT\t1\t1\tx\n" * (2 * (transpile.CORPUS_TOKENS - 1)) + f"T\tEOF\t{2 * transpile.CORPUS_LINES + 1}\t1\t\n"
    lex(good)
    for bad in (good.replace("T\tIDENT", "E\tBAD", 1), good[: len(good) // 2], ""):
        try:
            lex(bad)
            raise AssertionError("accepted a short or erroring token stream")
        except runner.ChecksumMismatch:
            pass
    own = transpile.Ownership().checker(1)
    g = transpile.Ownership.groups
    own(json.dumps({"ownership": {str(i): "weak" for i in range(g)}, "ref_edges": [0] * (8 * g), "unresolved": []}))
    try:
        own(json.dumps({"ownership": {}, "ref_edges": [], "unresolved": []}))
        raise AssertionError("accepted an empty analysis")
    except runner.ChecksumMismatch:
        pass


def test_scaled_workload_takes_its_cost_from_two_sizes():
    class W(registry.ScaledWorkload):
        name, category, rationale, unit, wall_k = "t.scaled", "t", "test", "line", 4
        def binary(self, ctx): return "/bin/true"                      # noqa: E704
        def argv(self, ctx, k): return [f"x{k}"]                       # noqa: E704
        def units(self): return 1000                                   # noqa: E704
        def checker(self, k): return lambda out: None                  # noqa: E704
    counts = {"x1": 2_000_000 + 1000 * 80, "x2": 2_000_000 + 2000 * 80}
    real_i, real_w = runner.measure_icount, runner.measure_wall
    runner.measure_icount = lambda ctx, cmd, check, **k: counts[cmd[-1]]
    # 11 ms of fixed cost in every run, 1 µs a line: 4 000 lines at k=4, 8 000 at k=8
    runner.measure_wall = lambda ctx, cmd, check, **k: [0.011 + {"x4": 0.004, "x8": 0.008}[cmd[-1]]]
    try:
        r = W().measure(None, "icount")
        assert (r["value"], r["unit"], r["detail"]["fixed_instr"]) == (80.0, "instr/line", 2_000_000)
        r = W().measure(runner.Context(), "wall")
        assert r["unit"] == "ns/line" and abs(r["value"] - 1000.0) < 1e-6 and r["note"] == "1,000,000 lines/s"
        assert r["rev"] == 2 and r["short_run_ms"] == 15.0          # the fixed cost is gone; the run was a short one
    finally:
        runner.measure_icount, runner.measure_wall = real_i, real_w


def test_iter_workload_options_reach_the_runner():
    seen = {}

    def fake_wall(ctx, cmd, check, env=None, pin=True, **k):
        seen.update(env=env, pin=pin)
        return [0.011 + (1.6 if cmd[0] == "20000" else 0.8)]
    w = registry.IterWorkload("c.contend", "concurrency/contention.yeet.in", "test", lambda n: 4 * n, parse=int,
                              wall_n=10_000, modes=("wall",), pin=False, units_per_iter=4,
                              env={"YEET_SPIN_US": "50"})
    real_w, real_b = runner.measure_wall, w.build
    runner.measure_wall, w.build = fake_wall, lambda ctx, n: str(n)
    try:
        r = w.measure(runner.Context(), "wall")
    finally:
        runner.measure_wall = real_w
    assert seen == {"env": {"YEET_SPIN_US": "50"}, "pin": False}
    assert abs(r["value"] - 0.8 / (10_000 * 4) * 1e9) < 1e-6 and r["unit"] == "ns/iter"   # per hop, not per round
    assert r["distribution"]["n"] == 7 and r["rev"] == 2 and "short_run_ms" not in r         # the slope of 2n and n
    assert w.modes == ("wall",)
    rows = [{"ratios": {"break-even reads": 0.00064}, "deltas": {}, "cv": None, "skipped": None, "note": None, "unit": "ns/iter"}]
    assert report._notes(rows[0]) == "break-even reads 0.00064×"                          # small ratios keep their digits


def test_programs_are_built_side_by_side_before_anything_is_measured():
    import threading
    import time
    w = registry.IterWorkload("a.l", "arithmetic/scalar_int_loop.yeet.in", "test", lambda n: n, parse=int,
                              icount_n=100, wall_n=1000)
    twin = registry.IterWorkload("a.l2", "arithmetic/scalar_int_loop.yeet.in", "test", lambda n: n, parse=int,
                                 icount_n=100, wall_n=1000)                  # the same four programs
    rss = registry.RssWorkload("m.r", "memory/rss_floor.yeet.in", "test", lambda n: n, 1)
    start = registry.IterWorkload("n.s", "native/startup.yeet.in", "test", lambda n: n, parse=int, wall_n=1,
                                  modes=("wall",), whole_run=True)
    built, running, most, order, lock = [], [0], [0], [], threading.Lock()

    @runner._one_at_a_time
    def build_yeet(ctx, fixture, n, build_env=None, defines=None):
        key = (os.path.basename(fixture), n)
        if key in ctx._built:
            return ctx._built[key]
        with lock:
            running[0] += 1
            most[0] = max(most[0], running[0])
        time.sleep(0.05)
        with lock:
            running[0] -= 1
            built.append(key)
        if "startup" in fixture:
            raise runner.BenchError("build failed: startup")
        ctx._built[key] = "/bin/true"
        return "/bin/true"
    real = runner.build_yeet, runner.have_valgrind, runner.measure_icount, runner.measure_wall, runner.measure_rss
    runner.build_yeet, runner.have_valgrind = build_yeet, lambda: True
    runner.measure_icount = lambda ctx, cmd, check, **k: order.append("measure") or 1000
    runner.measure_wall = lambda ctx, cmd, check, **k: order.append("measure") or [1.0]
    runner.measure_rss = lambda ctx, cmd, check, **k: order.append("measure") or [1000.0]
    ctx = runner.Context()
    try:
        seen = []
        run = runner.run_workloads(ctx, [w, twin, rss, start], ("icount", "wall"), jobs=4,
                                   on_build=lambda done, total, jobs: seen.append((done, total, jobs)) or order.append("build"))
    finally:
        runner.build_yeet, runner.have_valgrind, runner.measure_icount, runner.measure_wall, runner.measure_rss = real
        ctx.cleanup()
    f = "scalar_int_loop.yeet.in"
    # each program once, though two workloads asked for it; the failed one was asked for again by its measurement
    assert sorted(built) == sorted([(f, 100), (f, 200), (f, 1000), (f, 2000), ("rss_floor.yeet.in", 1)]
                                   + [("startup.yeet.in", 1)] * 2), built
    assert most[0] > 1                                                   # side by side
    assert order[:10] == ["build"] * 10 and "build" not in order[10:]    # all of it before the first measurement
    assert seen[-1] == (10, 10, 4)
    skipped = [r for r in run["results"] if r["value"] is None]
    assert [r["workload"] for r in skipped] == ["n.s"] and "build failed" in skipped[0]["skipped"]
    assert 1 <= runner.default_jobs() <= 8


def test_runs_use_a_fixed_hash_seed():
    saved = os.environ.pop("YEET_HASH_SEED", None)
    try:
        assert runner.run_env()["YEET_HASH_SEED"] == fingerprint.DEFAULT_HASH_SEED
        assert fingerprint.knobs()["YEET_HASH_SEED"] == fingerprint.DEFAULT_HASH_SEED   # and it is recorded
        os.environ["YEET_HASH_SEED"] = "7"
        assert runner.run_env()["YEET_HASH_SEED"] == "7"                               # the caller may choose another
        assert set(runner.run_env({"X": "1"})) >= {"PATH", "HOME", "LANG", "LC_ALL", "YEET_HASH_SEED", "X"}
    finally:
        os.environ.pop("YEET_HASH_SEED", None)
        if saved is not None:
            os.environ["YEET_HASH_SEED"] = saved


def test_closed_form_checksums_match_the_loops():
    for n in (0, 1, 2, 7, 1000, 12345):
        s = 0
        for i in range(n):
            s = (s + i * 7) % 1000003
        assert arithmetic.int_loop_sum(n) == s, n
        text = arithmetic._TEXT
        assert arithmetic.char_loop_hits(n) == sum(1 for i in range(n) if text[i % len(text)] == "o"), n
    assert arithmetic.int_loop_sum(100_000_000) == 316050      # the ONEVALUE checksum, `loop 316050`
    # A2: the float loop adds one batch then subtracts that batch's sum, so the checksum is 0 at
    # every n, and the subtracted constant is exactly one batch's sum (keeping acc exact).
    assert arithmetic.float_loop_acc(1_000_000) == arithmetic.float_loop_acc(300_000_000) == 0.0
    assert sum(i * 0.5 for i in range(arithmetic._FLOAT_BATCH)) == 249999750000.0
    for n in (0, 1, 9, 10, 11, 99, 100, 101, 1234):
        assert strings.interpolation_total(n) == sum(len(f"{i}-{i}") for i in range(n)), n
    for n in (0, 1, 63, 64, 65, 200, 2047, 2048, 2049, 5000):
        assert coll.cyclic_sum(n, 64) == sum(i % 64 for i in range(n)), n
        assert coll.cyclic_sum(n, 1024) == sum(i % 1024 for i in range(n)), n
        assert coll.set_hits(n) == sum(1 for i in range(n) if (i % 2048) % 2 == 0), n
        vals = list(range(64))
        for i in range(n):
            vals[i % 64] = i
        assert coll.map_set_total(n) == sum(vals), n


def test_selection():
    ws = [_Fake("a.one", compare={"vs": "b.base"}), _Fake("a.two"), _Fake("b.base"), _Fake("b.slow", slow=True)]
    sel = lambda *s, **k: [w.name for w in registry.select(list(s), workloads=ws, **k)]   # noqa: E731
    assert sel() == ["a.one", "a.two", "b.base"]                         # slow left out
    assert sel(slow=True) == ["a.one", "a.two", "b.base", "b.slow"]
    assert sel("a") == ["a.one", "a.two", "b.base"]                      # the comparison target comes along
    assert sel("a.two") == ["a.two"]
    assert sel("b.slow") == ["b.slow"]                                   # named outright
    assert sel("b") == ["b.base"]
    sub = _Fake("c.call")
    sub.subtract = {"over": "a.two"}
    assert [w.name for w in registry.select(["c"], workloads=ws + [sub])] == ["a.two", "c.call"]   # so does a subtrahend
    try:
        sel("nope")
        raise AssertionError("expected KeyError")
    except KeyError:
        pass


def test_codegen_bytes_ignore_version_stamp_and_checkout_path():
    def emitted(root, version):
        return (f"// Generated by the Yeet Transpiler v{version}\n#include <x>\n"
                f"// yeetfile:{root}/cli/main.yeet\nint main() {{}}\n// yeetfile:{root}/cli/src/A.yeet\n")
    a = codegen_output.normalize(emitted("/home/a/yeet", "0.100.891"), "/home/a/yeet")
    b = codegen_output.normalize(emitted("/srv/build/checkout-17", "0.101.2"), "/srv/build/checkout-17/")
    assert a == b
    assert "// yeetfile:cli/main.yeet" in a and "v<version>" in a and "0.100" not in a


# ── baselines and the report ─────────────────────────────────────────────────

def _run(results, toolchain="x86-64-gcc13.3.0-glibc2.39", machine="box-a"):
    return {"schema": "scorecard/run/2", "timestamp": "2026-12-09T00:00:00Z",
            "build": {"version": "0.100.891", "commit": None},
            "machine": {"arch": "x86_64", "cpu": "cpu", "cores": 2, "key": machine},
            "toolchain": {"arch": "x86_64", "gxx": "13.3.0", "libc": "glibc2.39", "valgrind": "v", "key": toolchain},
            "env": {}, "flags": "-O2", "pinned": False, "load1": 0.1, "loaded": False, "results": results}


def _res(name, mode, value, unit, raw=None):
    r = {"workload": name, "category": name.split(".")[0], "mode": mode, "value": value, "unit": unit}
    if raw:
        r["distribution"] = stats.summarize(raw)
        r["value"] = r["distribution"]["median"]
    return r


def _sandbox():
    d = tempfile.mkdtemp()
    baseline.BASELINES_DIR = os.path.join(d, "tree", "baselines")
    baseline.INDEX_FILE = os.path.join(d, "tree", "index.json")
    os.environ["XDG_CONFIG_HOME"] = os.path.join(d, "xdg")
    return d


def test_promote_is_the_only_writer_and_icount_is_keyed_by_toolchain():
    _sandbox()
    run = _run([_res("arithmetic.loop", "icount", 14.0, "instr/iter"), _res("codegen.cli", "det", 495178, "bytes"),
                _res("arithmetic.loop", "wall", None, "ns/iter", raw=[3.0, 3.1, 2.9])])
    assert baseline.load_exact(run["toolchain"]["key"]) == {}
    rows = report.build_rows(run)
    assert [r["verdict"] for r in rows] == [stats.NEW, stats.NEW, stats.NEW]
    assert baseline.load_exact(run["toolchain"]["key"]) == {}            # scoring wrote nothing
    changes = baseline.promote(run, ["arithmetic"], "initial", "tester")
    assert changes == [("arithmetic.loop", "icount", None, 14.0)]        # only what was named; never wall
    changes = baseline.promote(run, [], "initial", "tester")
    assert ("codegen.cli", "det", None, 495178) in changes and ("arithmetic.loop", "icount", 14.0, 14.0) in changes
    entry = baseline.load_exact(run["toolchain"]["key"])[("arithmetic.loop", "icount")]
    assert entry["rationale"] == "initial" and entry["set_by"] == "tester" and entry["platform_version"] == "0.100.891"
    other = baseline.load_exact("x86-64-gcc14.2.0-glibc2.40")
    assert ("arithmetic.loop", "icount") not in other                    # another compiler: not comparable
    assert other[("codegen.cli", "det")]["value"] == 495178              # bytes do not depend on g++
    rows = report.build_rows(_run([_res("arithmetic.loop", "icount", 14.0, "instr/iter")], toolchain="x86-64-gcc14.2.0-glibc2.40"))
    assert rows[0]["verdict"] == stats.NEW and "x86-64-gcc13.3.0-glibc2.39" in rows[0]["note"]


def test_report_scores_a_run_against_the_baselines():
    _sandbox()
    base = _run([_res("arithmetic.loop", "icount", 14.0, "instr/iter"), _res("codegen.cli", "det", 1000, "bytes"),
                 _res("arithmetic.loop", "wall", None, "ns/iter", raw=[3.0, 3.02, 2.98, 3.01, 2.99])])
    baseline.promote(base, [], "initial", "tester")
    assert baseline.set_wall(base, []) == ["arithmetic.loop"]
    cur = _run([_res("arithmetic.loop", "icount", 16.0, "instr/iter"), _res("codegen.cli", "det", 900, "bytes"),
                _res("arithmetic.loop", "wall", None, "ns/iter", raw=[3.01, 3.03, 2.99, 3.0, 3.02]),
                {"workload": "arithmetic.gone", "category": "arithmetic", "mode": "icount", "value": None,
                 "unit": None, "skipped": "valgrind is not installed"}])
    rows = report.build_rows(cur)
    assert [r["verdict"] for r in rows] == [stats.REGRESSED, stats.IMPROVED, stats.OK, "skipped"]
    assert abs(rows[0]["delta_pct"] - 14.2857) < 1e-3 and rows[0]["baseline"] == 14.0
    text = report.render_text(cur, rows, stats.weighted_index(rows, baseline.index_weights()))
    for needle in ("platform 0.100.891", "arithmetic.loop", "regressed", "improved", "+14.29%", "-10.00%",
                   "valgrind is not installed", "index "):
        assert needle in text, needle
    doc = json.loads(report.to_json(cur, rows, 97.5))
    assert doc["index"] == 97.5 and doc["rows"][0]["verdict"] == "regressed"
    other_machine = report.build_rows(_run(cur["results"][:3], machine="box-b"))
    assert other_machine[2]["verdict"] == stats.NEW                      # wall baselines are per machine
    assert other_machine[0]["verdict"] == stats.REGRESSED                # exact ones are not


def test_history_and_last_run():
    _sandbox()
    assert baseline.load_last_run() is None
    run = _run([_res("arithmetic.loop", "icount", 14.0, "instr/iter"),
                {"workload": "arithmetic.gone", "category": "arithmetic", "mode": "icount", "value": None, "unit": None}])
    baseline.save_last_run(run)
    baseline.append_history(run)
    run2 = _run([_res("arithmetic.loop", "icount", 15.0, "instr/iter")])
    run2["build"]["version"] = "0.100.892"
    baseline.append_history(run2)
    assert baseline.load_last_run()["results"][0]["value"] == 14.0
    hist = baseline.read_history("box-a", "arithmetic.loop")
    assert [(h["version"], h["value"]) for h in hist] == [("0.100.891", 14.0), ("0.100.892", 15.0)]
    assert baseline.read_history("box-a", "arithmetic.gone") == []       # a skipped result leaves no point
    assert baseline.read_history("box-b", "arithmetic.loop") == []


def test_values_read_the_way_a_person_says_them():
    h = report.human
    assert [h(10205.1, "ns/iter"), h(3.379, "ns/iter"), h(1.02e7, "ns/iter"), h(2.4e9, "ns/iter")] == \
        ["10.2 µs", "3.38 ns", "10.2 ms", "2.40 s"]
    assert [h(14.0001, "instr/iter"), h(83418.9, "instr/line"), h(7.15e7, "instr/iter")] == \
        ["14.00 instr", "83,419 instr/line", "71.5M instr"]
    assert [h(495178, "bytes"), h(36188, "KB"), h(2.139, "s"), h(185600, "ns/class")] == \
        ["495,178 bytes", "35.3 MB", "2.14 s", "186 µs/class"]
    assert h(-0.003, "ns/iter") == "0.00 ns" and h(None, "ns/iter") == "—"
    assert report._visible("\x1b[31;1mred\x1b[0m!") == 4
    assert [report._ratio(x) for x in (8867.56, 2.2449, 0.43, 0.00064)] == ["8,868×", "2.24×", "0.43×", "0.00064×"]
    only_time = _run([_res("concurrency.hop", "wall", None, "ns/iter", raw=[10.0, 10.1, 9.9])])
    head = report.render_summary(only_time, report.build_rows(only_time, exact={}, wall={})).splitlines()[1:3]
    assert head[0].startswith("Compared with  time:") and head[1] == ""            # no 'exact' line when nothing exact ran


def test_a_standing_target_is_flagged_whatever_the_baseline_says():
    ctx = runner.Context(pin=False)
    try:
        yeet = _Fake("a.float", 2.5, compare={"vs C++": "a.float_cpp"})
        yeet.targets = {"vs C++": 1.25}
        fine = _Fake("a.int", 1.0, compare={"vs C++": "a.float_cpp"})
        fine.targets = {"vs C++": 1.25}
        run = runner.run_workloads(ctx, [yeet, fine, _Fake("a.float_cpp", 1.0)], ("icount",))
    finally:
        ctx.cleanup()
    assert run["results"][0]["targets"] == {"vs C++": 1.25}
    same = {("a.float", "icount"): {"value": 2.5, "unit": "instr/iter"},          # baseline agrees: no regression
            ("a.int", "icount"): {"value": 1.0, "unit": "instr/iter"}}
    rows = report.build_rows(run, exact=same, wall={})
    assert rows[0]["verdict"] == stats.OK and rows[0]["over_target"] == ["vs C++"]
    assert rows[1]["over_target"] == [] and rows[2]["over_target"] == []
    text = report.render_summary(run, rows)
    assert "1 over target" in text and "! a.float  instructions 2.50× of C++, target ≤ 1.25×" in text
    assert [w.targets for w in arithmetic.workloads() if w.targets] == [{"vs C++": 1.25}] * 3


def test_summary_puts_the_verdict_and_the_problems_first():
    _sandbox()
    base = _run([_res("arithmetic.loop", "icount", 14.0, "instr/iter"), _res("codegen.cli", "det", 1000, "bytes"),
                 _res("arithmetic.loop", "wall", None, "ns/iter", raw=[3.0, 3.02, 2.98, 3.01, 2.99]),
                 _res("strings.copy", "wall", None, "ns/iter", raw=[40.0, 40.2, 39.8, 40.1, 39.9])])
    baseline.promote(base, [], "initial", "tester")
    baseline.set_wall(base, [])
    cur = _run([_res("arithmetic.loop", "icount", 16.0, "instr/iter"), _res("codegen.cli", "det", 900, "bytes"),
                _res("arithmetic.loop", "wall", None, "ns/iter", raw=[3.01, 3.03, 2.99, 3.0, 3.02]),
                _res("strings.copy", "wall", None, "ns/iter", raw=[52.0, 52.2, 51.8, 52.1, 51.9]),
                _res("memory.rss", "wall", None, "KB", raw=[3584.0, 3584.0, 3584.0])])
    rows = report.build_rows(cur)
    plain = report.render_summary(cur, rows)
    assert "\x1b" not in plain                                           # colour is opt-in
    lines = plain.splitlines()
    assert lines[1] == "Compared with  exact: platform 0.100.891" and lines[2].endswith("time:  platform 0.100.891")
    assert lines[4] == "RESULT  ✗ 2 regressed · 1 improved · 1 unchanged · 1 new"
    look = lines[lines.index("NEEDS A LOOK") + 1:][:3]
    assert look == ["  ✗ arithmetic.loop  instructions 14.00 instr → 16.00 instr  (+14.3%)",
                    "  ✗ strings.copy  time 40.0 ns → 52.0 ns  (+30.0%)",
                    "  ✓ codegen.cli  size 1,000 bytes → 900 bytes  (-10.0%)"]      # regressions before improvements
    row = [l for l in lines if l.startswith("  loop ")][0].split()
    assert row == ["loop", "16.00", "instr", "+14.3%", "✗", "3.01", "ns", "+0.3%"]       # one line: exact and time
    assert any(l.split()[:4] == ["rss", "3.5", "MB", "new"] for l in lines)
    assert "change      ✗ worse   ✓ better" in plain                         # the marks are explained once, at the foot
    # one section at a time, and no legend with it
    only = report.render_summary(cur, rows, sections=["changes"])
    assert only.splitlines()[0] == "NEEDS A LOOK" and "RESULT" not in only and "exact cost  " not in only
    assert report.render_summary(cur, rows, sections=["result"]).splitlines()[-1].startswith("RESULT  ✗ 2 regressed")
    two = report.render_summary(cur, rows, sections=["result", "workloads"])
    assert "RESULT" in two and "NEEDS A LOOK" not in two and "\n  loop " in two
    # tab-separated: a header row, raw numbers, one record per line
    tsv = [l.split("\t") for l in report.render_tsv(cur, rows, "workloads").splitlines()]
    assert tsv[0][:8] == ["workload", "category", "exact", "exact_unit", "exact_baseline", "exact_change_pct",
                          "exact_verdict", "time"] and tsv[0][-3:] == ["vs_cpp", "vs_python", "notes"]
    assert all(len(r) == len(tsv[0]) for r in tsv) and len(tsv) == 1 + len({r["workload"] for r in rows})
    rec = dict(zip(tsv[0], next(r for r in tsv if r[0] == "arithmetic.loop")))
    assert (rec["exact"], rec["exact_unit"], rec["exact_baseline"], rec["exact_verdict"]) == ("16.0", "instr/iter", "14.0", stats.REGRESSED)
    assert abs(float(rec["exact_change_pct"]) - 14.285714) < 1e-5 and rec["time_unit"] == "ns/iter" and rec["vs_cpp"] == ""
    ch = [l.split("\t") for l in report.render_tsv(cur, rows, "changes").splitlines()]
    assert ch[0] == ["workload", "metric", "verdict", "baseline", "value", "unit", "change_pct", "ratio", "target"]
    assert ch[1][:3] == ["arithmetic.loop", "instructions", stats.REGRESSED] and len(ch) == 4
    res = [l.split("\t") for l in report.render_tsv(cur, rows, "result").splitlines()]
    assert len(res) == 2 and dict(zip(res[0], res[1]))["regressed"] == "2" and dict(zip(res[0], res[1]))["new"] == "1"
    assert report.render_tsv(cur, rows, "beside").splitlines() == ["workload\tvariant\tunit\tyeet\tcpp\tvs_cpp\tpython\tvs_python"]
    try:
        report.render_tsv(cur, rows, "nope")
        raise AssertionError("expected KeyError")
    except KeyError:
        pass
    coloured = report.render_summary(cur, rows, report.Paint(True))
    assert "\x1b[31;1m" in coloured and "\x1b[32m" in coloured          # red for worse, green for better
    assert [report._visible(a) for a in coloured.splitlines()] == [len(b) for b in lines]   # colour moves no column
    quiet = _run([_res("arithmetic.loop", "icount", 14.0, "instr/iter")])
    text = report.render_summary(quiet, report.build_rows(quiet))
    assert "RESULT  ✓ nothing regressed · 1 unchanged" in text and "NEEDS A LOOK" not in text


def test_releases_are_recorded_and_compared():
    _sandbox()
    def release(version, stamp, results):                                  # noqa: E306
        r = _run(results)
        r["build"]["version"], r["timestamp"] = version, stamp
        return r
    old_a = release("0.100.893", "2026-12-08T10:00:00Z", [_res("arithmetic.loop", "icount", 14.0, "instr/iter")])
    old_b = release("0.100.893", "2026-12-08T11:00:00Z",
                    [_res("strings.copy", "wall", None, "ns/iter", raw=[40.0, 40.2, 39.8, 40.1, 39.9]),
                     {"workload": "x.gone", "category": "x", "mode": "icount", "value": None, "unit": None}])
    new = release("0.100.895", "2026-12-09T10:00:00Z",
                  [_res("arithmetic.loop", "icount", 16.0, "instr/iter"),
                   _res("strings.copy", "wall", None, "ns/iter", raw=[40.1, 40.3, 39.9, 40.2, 40.0]),
                   _res("codegen.cli", "det", 900, "bytes")])
    for r in (old_a, old_b, new):
        baseline.save_run(r)
    assert [(v, runs, n) for v, runs, n, _ in baseline.recorded_versions("box-a")] == \
        [("0.100.893", 2, 2), ("0.100.895", 1, 3)]
    assert baseline.recorded_versions("box-b") == []
    merged = baseline.version_run("box-a", "0.100.893")                    # two partial runs read as one release
    assert sorted((r["workload"], r["mode"]) for r in merged["results"]) == \
        [("arithmetic.loop", "icount"), ("strings.copy", "wall")]
    assert baseline.version_run("box-a", "9.9.9") is None
    exact, wall = baseline.as_baselines(merged)
    rows = report.build_rows(baseline.version_run("box-a", "0.100.895"), exact, wall)
    assert [(r["workload"], r["verdict"]) for r in rows] == \
        [("arithmetic.loop", stats.REGRESSED), ("strings.copy", stats.OK), ("codegen.cli", stats.NEW)]
    assert rows[0]["baseline_version"] == "0.100.893"
    assert baseline._version_key("0.100.9") < baseline._version_key("0.100.10")    # numeric, not alphabetical
    baseline.save_last_run(release("0.100.896", "2026-12-10T10:00:00Z", [_res("arithmetic.loop", "icount", 16.0, "instr/iter")]))
    assert [v for v, _, _, _ in baseline.recorded_versions("box-a")][-1] == "0.100.896"   # an unrecorded last run is adopted


def test_cli_parses():
    ap = argparse.ArgumentParser()
    cli.add_parser(ap.add_subparsers(dest="command"))
    a = ap.parse_args(["bench", "run", "arithmetic", "codegen.cli", "--mode", "icount", "--repeats", "5"])
    assert (a.bench_command, a.selectors, a.mode, a.repeats) == ("run", ["arithmetic", "codegen.cli"], "icount", 5)
    a = ap.parse_args(["bench", "baseline", "--promote", "arithmetic", "--rationale", "why"])
    assert a.promote and not a.set and a.rationale == "why"
    a = ap.parse_args(["bench", "compare", "0.100.893", "0.100.895", "--no-color"])
    assert (a.bench_command, a.old, a.new, a.no_color, a.full) == ("compare", "0.100.893", "0.100.895", True, False)
    a = ap.parse_args(["bench", "run", "--full", "--verbose"])
    assert a.full and a.verbose and not a.json and not a.tsv and a.section is None
    a = ap.parse_args(["bench", "report", "--tsv", "--section", "beside"])
    assert a.tsv and a.section == ["beside"]
    a = ap.parse_args(["bench", "compare", "--section", "result", "--section", "changes"])
    assert a.section == ["result", "changes"]
    assert cli.main(ap.parse_args(["bench"])) == 1                       # no subcommand: usage, not a crash


def test_build_cache_keys_by_content_and_round_trips():
    # A9: the key captures everything that decides the binary, so a hit is bit-identical to a fresh
    # build. Same inputs -> same key; a change to source, kind, build env, or the environment base
    # (toolchain / platform version / flags) -> a different key.
    ctx = runner.Context(cache=True)
    try:
        ctx._cache_base = "gcc13|v1|flags|link"          # pin the environment part so the test is hermetic
        k = lambda kind, src, extra="": runner._cache_key(ctx, kind, src, extra)   # noqa: E731
        base = k("yeet", "loop 1000")
        assert base == k("yeet", "loop 1000")            # stable
        assert base != k("yeet", "loop 2000")            # a source (fixture/n/defines) change busts it
        assert base != k("cpp",  "loop 1000")            # a build-kind change busts it
        assert base != k("yeet", "loop 1000", "env")     # a build-env change busts it
        ctx._cache_base = "gcc14|v1|flags|link"
        assert base != k("yeet", "loop 1000")            # a toolchain / version / flags change busts it
        ctx._cache_base = "gcc13|v1|flags|link"
        with tempfile.TemporaryDirectory() as d:
            real = os.environ.get("XDG_CACHE_HOME")
            os.environ["XDG_CACHE_HOME"] = d
            try:
                binsrc = os.path.join(d, "fakebin")
                with open(binsrc, "w") as f:
                    f.write("#!/bin/sh\necho hi\n")
                os.chmod(binsrc, 0o755)
                assert runner._cache_get(ctx, base) is None                  # empty cache: a miss
                runner._cache_put(ctx, base, binsrc)
                got = runner._cache_get(ctx, base)
                assert got and open(got).read() == "#!/bin/sh\necho hi\n"     # a hit returns the stored binary
                assert runner._cache_get(ctx, k("yeet", "different")) is None # a different key still misses
                ctx.use_cache = False
                assert runner._cache_get(ctx, base) is None                  # disabled: never a hit
            finally:
                if real is None:
                    os.environ.pop("XDG_CACHE_HOME", None)
                else:
                    os.environ["XDG_CACHE_HOME"] = real
    finally:
        ctx.cleanup()


def test_seed_sweep_reports_the_median():
    # A7. A workload with seeds is measured once per seed and the middle sample is reported, with
    # every seed's value kept in the detail — so a bucket-layout-sensitive figure is debiased.
    w = registry.IterWorkload("memory.datatree_read", "memory/datatree_read.yeet.in", "probe",
                              lambda n: 0, parse=int, seeds=("1", "7", "19", "43", "101"))
    vals = {"1": 10.0, "7": 30.0, "19": 20.0, "43": 50.0, "101": 40.0}        # median 30.0 (seed 7)
    w._measure_once = lambda ctx, mode, env: {"value": vals[env["YEET_HASH_SEED"]], "detail": {}}
    r = w.measure(None, "icount")
    assert r["value"] == 30.0 and r["detail"]["seed"] == "7"
    assert r["detail"]["seeds"] == vals and "median of 5 hash seeds" in r["note"]


def test_default_jobs_is_bounded_by_memory():
    # A8. Ample memory: one per core, capped at 8 (unchanged from before).
    assert runner.default_jobs(cpus=8, mem_mb=16000) == 8
    assert runner.default_jobs(cpus=16, mem_mb=100000) == 8
    # Constrained memory: fewer builds at once so prebuild cannot OOM (~0.75 GB a build).
    assert runner.default_jobs(cpus=8, mem_mb=4096) == 5      # 4096 // 768 = 5
    assert runner.default_jobs(cpus=2, mem_mb=1000) == 1      # memory, not cores, is the limit
    assert runner.default_jobs(cpus=8, mem_mb=200) == 1       # never below 1
    # Falling back to this machine's real memory still gives a sane, core-bounded answer.
    assert 1 <= runner.default_jobs(cpus=4) <= 4


def test_pin_cpu_prefers_capacity_then_highest_number():
    # A4. Uniform cores (no capacity published): the highest-numbered, as before capacity was read.
    assert runner._pin_cpu(allowed={0, 1, 2, 3}, capacity_of=lambda c: -1) == 3
    # Hybrid: a fast core wins even when it is lower-numbered; among equals, the highest number.
    cap = lambda c: 1024 if c in (0, 1) else 512     # noqa: E731
    assert runner._pin_cpu(allowed={0, 1, 2, 3}, capacity_of=cap) == 1
    # Only slow cores allowed: the highest-numbered slow core.
    assert runner._pin_cpu(allowed={2, 3}, capacity_of=cap) == 3
    assert runner._pin_cpu(allowed=set()) is None


if __name__ == "__main__":
    for fn in (test_distribution_summary,
               test_build_cache_keys_by_content_and_round_trips,
               test_pin_cpu_prefers_capacity_then_highest_number,
               test_default_jobs_is_bounded_by_memory,
               test_seed_sweep_reports_the_median,
               test_slope_cancels_startup_cost,
               test_exact_decision,
               test_wall_decision,
               test_a_small_timing_move_with_unchanged_code_is_drift,
               test_index_uses_exact_metrics_only,
               test_callgrind_output_and_fixture_substitution,
               test_checksum_mismatch_voids_the_run_but_a_failure_is_only_skipped,
               test_iter_workload_checker_rejects_a_wrong_answer,
               test_ratios_and_run_plan,
               test_workload_set_is_well_formed,
               test_twins_are_tied_to_the_workloads_they_twin,
               test_python_twin_runs_and_its_cost_is_the_difference_of_two_sizes,
               test_a_program_start_is_timed_from_close_by_and_a_short_run_is_flagged,
               test_a_number_measured_another_way_is_not_a_baseline,
               test_versus_is_times_faster_and_twins_travel_together,
               test_transpile_corpus_and_generated_inputs,
               test_scaled_workload_takes_its_cost_from_two_sizes,
               test_iter_workload_options_reach_the_runner,
               test_programs_are_built_side_by_side_before_anything_is_measured, test_runs_use_a_fixed_hash_seed,
               test_closed_form_checksums_match_the_loops,
               test_selection,
               test_codegen_bytes_ignore_version_stamp_and_checkout_path,
               test_promote_is_the_only_writer_and_icount_is_keyed_by_toolchain,
               test_report_scores_a_run_against_the_baselines,
               test_history_and_last_run,
               test_values_read_the_way_a_person_says_them,
               test_a_standing_target_is_flagged_whatever_the_baseline_says,
               test_summary_puts_the_verdict_and_the_problems_first,
               test_releases_are_recorded_and_compared,
               test_cli_parses):
        R.run(fn.__name__, fn)
    sys.exit(R.finish())
