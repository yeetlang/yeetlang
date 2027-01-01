# SPDX-License-Identifier: GPL-3.0-or-later
"""L5 — `yeetp bench …`. yeetp.py holds only the thin `cmd_bench`.

    yeetp bench run [SELECTOR…] [--mode M]        measure, score against the baselines, record
    yeetp bench report                            the last run, scored again
    yeetp bench compare [OLD] [NEW]               one recorded release against another
    yeetp bench versions                          the releases recorded on this machine
    yeetp bench baseline --set [SELECTOR…]        make the last run this machine's time baseline
    yeetp bench baseline --promote SELECTOR… --rationale TEXT     update in-tree exact baselines
    yeetp bench trend WORKLOAD [--mode M]         this machine's history of one workload
    yeetp bench list                              the fixed workload set

A SELECTOR is a category (`arithmetic`) or a workload (`arithmetic.scalar_int_loop`).
`python` or `cpp` is the whole comparison: every workload that has twins in those languages, and the twins.

The default output is the summary, in four sections: `result` (the verdict), `changes` (what
needs a look), `beside` (Yeet next to C++ and Python) and `workloads` (one line each).
`--section NAME` prints one of them (repeat it for more); `--tsv` prints one section as
tab-separated values with a header row, for other tools. `--full` prints every number;
`--json` is the whole scorecard for tools.

Report-only: a regression is printed, never an exit code. The exit code is non-zero only when
the suite itself could not do its job — an unknown selector, or a workload that printed the
wrong answer (exit 2), which voids the run.
"""
import getpass
import json
import os
import sys

from . import baseline, fingerprint, registry, report, runner, stats

_MODES = {"icount": ("icount", "det"), "wall": ("wall",), "both": ("icount", "det", "wall")}


def _add_output_flags(p):
    p.add_argument("--full", action="store_true", help="every row and every number, instead of the summary")
    p.add_argument("--json", action="store_true", help="the scorecard as JSON")
    p.add_argument("--section", action="append", choices=report.SECTIONS, default=None, metavar="NAME",
                   help="only this part of the summary: result (the verdict), changes (what needs a look), "
                        "beside (Yeet next to C++ and Python) or workloads (one line each); may be repeated")
    p.add_argument("--tsv", action="store_true",
                   help="one section as tab-separated values with a header row, raw numbers, no colour "
                        "(the section named by --section; workloads if none is named)")
    p.add_argument("--no-color", action="store_true", help="no colour (also off when piped, or with NO_COLOR set)")
    p.add_argument("--index", action="store_true", help="also print the weighted index (D3; off by default)")


def add_parser(sub):
    p = sub.add_parser("bench", help="Scorecard: score this build on this machine (report-only, never gates)")
    bsub = p.add_subparsers(dest="bench_command")

    bsub.add_parser("list", help="The fixed workload set, with what each one is for")

    r = bsub.add_parser("run", help="Measure workloads and print the scorecard")
    r.add_argument("selectors", nargs="*", help="categories or workloads (default: all)")
    r.add_argument("--mode", choices=sorted(_MODES), default="both",
                   help="icount = the exact metrics (instruction counts, bytes); wall = timings; default both")
    r.add_argument("--repeats", type=int, default=None, help="measured wall-clock runs per workload")
    r.add_argument("--warmup", type=int, default=None, help="discarded wall-clock runs per workload")
    r.add_argument("--slow", action="store_true", help="include the slow workloads (full compiles)")
    r.add_argument("--no-pin", action="store_true", help="do not pin workloads to one core")
    r.add_argument("--no-cache", action="store_true",
                   help="do not reuse (or write) the between-run build cache; recompile every program")
    r.add_argument("--jobs", type=int, default=None, metavar="N",
                   help="programs to build side by side before measuring (default: processors - 1, at most 8)")
    r.add_argument("--no-history", action="store_true", help="do not record this run")
    r.add_argument("--verbose", action="store_true", help="show every build and every result as it happens")
    r.add_argument("--out", default=None, metavar="FILE", help="also write the full run document (raw samples) here")
    _add_output_flags(r)

    rep = bsub.add_parser("report", help="Score the last run against the current baselines")
    _add_output_flags(rep)

    c = bsub.add_parser("compare", help="Compare two recorded releases on this machine")
    c.add_argument("old", nargs="?", default=None, help="platform version to compare against (default: the one before NEW)")
    c.add_argument("new", nargs="?", default=None, help="platform version to score (default: the last run's)")
    _add_output_flags(c)

    bsub.add_parser("versions", help="The platform versions recorded on this machine")

    b = bsub.add_parser("baseline", help="Update a baseline from the last run (always a deliberate act)")
    g = b.add_mutually_exclusive_group(required=True)
    g.add_argument("--promote", action="store_true",
                   help="write the last run's exact results into the in-tree baselines (commit the diff)")
    g.add_argument("--set", action="store_true",
                   help="make the last run's timings this machine's baseline (kept on your own disk)")
    b.add_argument("selectors", nargs="*", help="categories or workloads (--promote needs at least one, or --all)")
    b.add_argument("--all", action="store_true", help="with --promote: every exact result of the last run")
    b.add_argument("--rationale", default=None, help="with --promote: why this baseline moves (required)")

    t = bsub.add_parser("trend", help="This machine's history of one workload")
    t.add_argument("workload")
    t.add_argument("--mode", choices=registry.MODES, default=None)
    return p


def _err(msg):
    print(msg, file=sys.stderr)


def _paint(args):
    on = sys.stdout.isatty() and not getattr(args, "no_color", False) and not os.environ.get("NO_COLOR")
    return report.Paint(on)


def _show(args, run, rows, against=None):
    idx = stats.weighted_index(rows, baseline.index_weights()) if getattr(args, "index", False) else None
    sections = getattr(args, "section", None)
    if getattr(args, "json", False):
        print(report.to_json(run, rows, idx))
    elif getattr(args, "tsv", False):
        print(report.render_tsv(run, rows, sections[0] if sections else "workloads", against))
    elif getattr(args, "full", False):
        print(report.render_text(run, rows, idx))
    else:
        print(report.render_summary(run, rows, _paint(args), idx, against, sections))


def _cmd_list(args):
    last = None
    for w in registry.all_workloads():
        if w.category != last:
            print(("" if last is None else "\n") + w.category)
            last = w.category
        tags = ",".join(w.modes) + (" slow" if w.slow else "")
        print(f"  {w.name:<38} [{tags}]")
        print(f"      {w.rationale}")
    return 0


class _Progress:
    """What the run says while it works. On a terminal: one line, rewritten in place. Piped:
    one line per finished measurement. --verbose: every build as well. The programs are all
    built first (runner.prebuild), so the count of measurements then moves at a steady pace."""

    def __init__(self, total, verbose):
        self.total, self.done, self.verbose = total, 0, verbose
        self.live = sys.stderr.isatty() and not verbose

    def log(self, msg):
        if self.verbose:
            _err(f"  · {msg}")

    def building(self, done, total, jobs):
        if self.live:
            sys.stderr.write(f"\r\x1b[K  building {done}/{total} programs ({jobs} at a time)…")
            sys.stderr.flush()
        elif done == total:
            _err(f"  built {total} programs ({jobs} at a time)")

    def start(self, w, mode):
        if self.live:
            kind = "time" if mode == "wall" else "exact"
            sys.stderr.write(f"\r\x1b[K  [{self.done + 1}/{self.total}] {w.name} ({kind})…")
            sys.stderr.flush()

    def finish(self, res):
        self.done += 1
        if not self.live:
            v = "skipped" if res.get("value") is None else report.human(res["value"], res["unit"])
            _err(f"  [{self.done}/{self.total}] {res['workload']} [{res['mode']}] {v}")

    def close(self):
        if self.live:
            sys.stderr.write("\r\x1b[K")
            sys.stderr.flush()


def _cmd_run(args):
    try:
        workloads = registry.select(args.selectors, slow=args.slow)
    except KeyError as e:
        _err(f"no such category or workload: {e.args[0]}  (see `yeetp bench list`)")
        return 1
    modes = _MODES[args.mode]
    if "icount" in modes and not runner.have_valgrind():
        _err("note: valgrind is not installed — instruction counts are skipped")
    progress = _Progress(sum(1 for w in workloads for m in w.modes if m in modes), args.verbose)
    ctx = runner.Context(repeats=args.repeats, warmup=args.warmup, pin=not args.no_pin, log=progress.log,
                         cache=not args.no_cache)
    try:
        run = runner.run_workloads(ctx, workloads, modes, on_result=progress.finish, on_start=progress.start,
                                   jobs=args.jobs, on_build=progress.building)
    except runner.ChecksumMismatch as e:
        progress.close()
        _err(f"\nCHECKSUM MISMATCH — the run is void, nothing was recorded.\n  {e}")
        return 2
    finally:
        ctx.cleanup()
    progress.close()
    for r in run["results"]:
        if r.get("error"):
            _err(f"\n{r['workload']} [{r['mode']}] failed:\n{r['error']}")
    if not args.no_history:
        baseline.save_last_run(run)
        baseline.save_run(run)
        baseline.append_history(run)
    if args.out:
        with open(args.out, "w") as f:
            json.dump(run, f, indent=2, sort_keys=True)
            f.write("\n")
    _show(args, run, report.build_rows(run))
    if not args.no_history and not args.json and not args.tsv and not args.section:
        version = run["build"]["version"]
        earlier = [v for v, _, _, _ in baseline.recorded_versions(run["machine"]["key"])
                   if baseline._version_key(v) < baseline._version_key(version)]
        if earlier:
            print(f"\nRecorded as platform {version}. `yeetp bench compare` shows what moved since {earlier[-1]}.")
        else:
            print(f"\nRecorded as platform {version}. After the next release's run, `yeetp bench compare` "
                  "shows what moved.")
    return 0


def _last_run():
    run = baseline.load_last_run()
    if run is None:
        _err("no run recorded yet — `yeetp bench run` first")
    return run


def _cmd_report(args):
    run = _last_run()
    if run is None:
        return 1
    _show(args, run, report.build_rows(run))
    return 0


def _cmd_versions(args):
    mkey = fingerprint.machine()["key"]
    recorded = baseline.recorded_versions(mkey)
    if not recorded:
        _err("no runs recorded on this machine yet — `yeetp bench run` first")
        return 1
    print(f"{'platform':<14} {'runs':>4} {'results':>8}  last run")
    for version, runs, results, last in recorded:
        print(f"{version:<14} {runs:>4} {results:>8}  {last}")
    return 0


def _cmd_compare(args):
    mkey = fingerprint.machine()["key"]
    versions = [v for v, _, _, _ in baseline.recorded_versions(mkey)]
    if not versions:
        _err("no runs recorded on this machine yet — `yeetp bench run` first")
        return 1
    old, new = args.old, args.new
    if new is None:
        last = baseline.load_last_run()
        new = last["build"]["version"] if last and last["build"]["version"] in versions else versions[-1]
    if old is None:
        earlier = [v for v in versions if baseline._version_key(v) < baseline._version_key(new)]
        if not earlier:
            _err(f"only platform {new} is recorded on this machine — nothing earlier to compare with.\n"
                 "Run `yeetp bench run` on another release (see `yeetp bench versions`).")
            return 1
        old = earlier[-1]
    if old == new:
        _err(f"both sides are platform {new} — name two different versions (see `yeetp bench versions`)")
        return 1
    for v in (old, new):
        if v not in versions:
            _err(f"platform {v} is not recorded on this machine (recorded: {', '.join(versions)})")
            return 1
    new_run, old_run = baseline.version_run(mkey, new), baseline.version_run(mkey, old)
    exact, wall = baseline.as_baselines(old_run)
    _show(args, new_run, report.build_rows(new_run, exact, wall),
          against=f"platform {old}, recorded on this machine ({old_run['timestamp'][:10]})")
    return 0


def _cmd_baseline(args):
    run = _last_run()
    if run is None:
        return 1
    names = list(args.selectors)
    if args.set:
        written = baseline.set_wall(run, names)
        if not written:
            _err("the last run holds no timings for that selection — `yeetp bench run --mode wall` first")
            return 1
        print(f"time baseline set for {len(written)} workload(s) on this machine, from platform "
              f"{run['build']['version']}")
        print(f"  {baseline.wall_path(run['machine']['key'])}")
        return 0
    if not names and not args.all:
        _err("--promote needs the workloads or categories to promote, or --all")
        return 1
    if not args.rationale:
        _err("--promote needs --rationale: a baseline moves for a stated reason")
        return 1
    changes = baseline.promote(run, [] if args.all else names, args.rationale, getpass.getuser())
    if not changes:
        _err("the last run holds no exact results for that selection — `yeetp bench run --mode icount` first")
        return 1
    print(f"promoted {len(changes)} baseline(s) from the run of {run['timestamp']} "
          f"(platform {run['build']['version']}, {run['toolchain']['key']}):")
    for name, mode, old, new in changes:
        was = "new" if old is None else f"{old:.6g}"
        d = "" if old in (None, 0) else f"  ({(new - old) / old * 100:+.2f}%)"
        print(f"  {name} [{mode}]  {was} → {new:.6g}{d}")
    print(f"rationale: {args.rationale}")
    print("These are in-tree files under platform/bench/scorecard/baselines/ — review and commit the diff.")
    return 0


def _cmd_trend(args):
    recs = baseline.read_history(fingerprint.machine()["key"], args.workload, args.mode)
    if not recs:
        _err(f"no history for {args.workload} on this machine")
        return 1
    first = {}
    print(f"{'when':<21} {'version':<12} {'mode':<7} {'value':>18}  {'vs first':>9}")
    for r in recs:
        base = first.setdefault(r["mode"], r["value"])
        vs = f"{(r['value'] - base) / base * 100:+.2f}%" if base else "—"
        print(f"{r['t']:<21} {r['version']:<12} {r['mode']:<7} {report.human(r['value'], r['unit']):>18}  {vs:>9}")
    return 0


def main(args):
    cmd = getattr(args, "bench_command", None)
    handlers = {"list": _cmd_list, "run": _cmd_run, "report": _cmd_report, "compare": _cmd_compare,
                "versions": _cmd_versions, "baseline": _cmd_baseline, "trend": _cmd_trend}
    if getattr(args, "tsv", False) and len(getattr(args, "section", None) or []) > 1:
        _err("--tsv writes one table: name one --section (result, changes, beside or workloads)")
        return 1
    if cmd not in handlers:
        _err("usage: yeetp bench {run,report,compare,versions,baseline,trend,list} …  (-h for details)")
        return 1
    return handlers[cmd](args)
