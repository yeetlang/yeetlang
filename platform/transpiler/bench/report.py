# SPDX-License-Identifier: GPL-3.0-or-later
"""L4 — the scorecard.

One row per (workload, mode): the value, its baseline, the delta and a verdict.

Two renderings of the same rows:
    render_summary   the default — the verdict first, then what needs a look, then one line
                     per workload with its exact cost and its time side by side, in colour
    render_text      `--full` — every row and every number, for when the summary is not enough

The single index is optional, off by default, and always printed beside the table.
"""
import json

from . import baseline, stats


def build_rows(run, exact=None, wall=None):
    """Score a run against the baselines for its toolchain and machine."""
    exact = baseline.load_exact(run["toolchain"]["key"]) if exact is None else exact
    wall = baseline.load_wall(run["machine"]["key"]) if wall is None else wall
    rows = []
    for r in run["results"]:
        row = {"workload": r["workload"], "category": r["category"], "mode": r["mode"],
               "value": r.get("value"), "unit": r.get("unit"), "baseline": None, "delta_pct": None,
               "verdict": None, "ratios": r.get("ratios") or {}, "deltas": r.get("deltas") or {},
               "checksum": r.get("checksum"), "versus": r.get("versus") or {},
               "skipped": r.get("skipped"), "cv": None, "note": r.get("note"),
               "short_run_ms": r.get("short_run_ms"), "remeasured": False,
               "targets": r.get("targets") or {}, "baseline_version": None}
        row["over_target"] = sorted(label for label, limit in row["targets"].items()
                                    if row["ratios"].get(label, 0) > limit)
        if r.get("value") is None:
            row["verdict"] = "skipped"
        elif r["mode"] == "wall":
            dist = r["distribution"]
            row["cv"] = dist["cv"]
            base = wall.get(r["workload"])
            if base and base.get("rev", 1) != r.get("rev", 1):
                base = None                    # measured another way: not a baseline for this number
                row["remeasured"] = True       # A11: counted once under RESULT, not repeated per row
            bdist = base["distribution"] if base and base.get("unit") == r["unit"] else None
            row["baseline"] = bdist["median"] if bdist else None
            row["baseline_version"] = base.get("platform_version") if bdist else None
            row["verdict"], row["delta_pct"] = stats.decide_wall(dist, bdist)
        else:
            base = exact.get((r["workload"], r["mode"]))
            if base and base.get("rev", 1) != r.get("rev", 1):
                base = None
                row["remeasured"] = True       # A11
            if base and base.get("unit") == r["unit"]:
                row["baseline"] = base["value"]
                row["baseline_version"] = base.get("platform_version")
                row["verdict"], row["delta_pct"] = stats.decide_exact(
                    r["value"], base["value"], base.get("epsilon_pct", stats.EPSILON_PCT))
            else:
                row["verdict"] = stats.NEW
                if r["mode"] == "icount" and base is None and not row["remeasured"]:
                    others = baseline.other_toolchains(r["workload"])
                    if others:
                        row["note"] = "; ".join(x for x in (row["note"], "baselines exist for: "
                                                            + ", ".join(sorted(others))) if x)
        rows.append(row)
    exact_verdict = {r["workload"]: r["verdict"] for r in rows if r["mode"] != "wall"}
    for r in rows:
        if r["mode"] == "wall":                # a timing is read against the same workload's exact metric
            r["verdict"] = stats.corroborate(r["verdict"], r["delta_pct"], exact_verdict.get(r["workload"]))
    return rows


def _num(v, unit):
    if v is None:
        return "—"
    if unit == "bytes":
        return f"{int(v):,}"
    if unit == "instr/iter":
        return f"{v:,.2f}"
    if unit == "s":
        return f"{v:.3f}"
    return f"{v:,.3f}" if v < 100 else f"{v:,.1f}"


SAME_WITHIN = 0.05     # a twin within 5% either way is neither a win nor a loss: it is shown uncoloured


def _speedup(x):
    """How many times faster Yeet is than a twin: `27×`, `2.8×`, `0.59×` (below 1 is slower)."""
    return f"{x:,.0f}×" if x >= 10 else f"{x:.1f}×" if x >= 2 else f"{x:.2f}×"


def _speedup_cell(x, paint):
    """The same, coloured: green when Yeet is ahead, yellow when behind, dim within 5%."""
    text = _speedup(x)
    if abs(x - 1.0) <= SAME_WITHIN:
        return paint.dim(text)
    return paint.green(text) if x > 1 else paint.yellow(text)


_LANGUAGES = ("C++", "Python")      # column order: the fast end of the scale, then the easy end


def _language(label):
    """The language a twin's label belongs to: `Python sum()` → Python, `C++ threads` → C++."""
    return next((lang for lang in _LANGUAGES if label.startswith(lang)), label.split()[0])


def _variant(label):
    """What distinguishes a twin from the plain one in its language: `Python sum()` → `sum()`."""
    return label[len(_language(label)):].strip()


def _twins(row):
    """A row's twins by language: {language: [(variant, their value, speed-up), …]}, the plain
    twin (or the shortest-named) first."""
    out = {}
    for label, v in sorted((row.get("versus") or {}).items(), key=lambda kv: (len(kv[0]), kv[0])):
        out.setdefault(_language(label), []).append((_variant(label), v["other_value"], v["times"]))
    return out


def _notes(row):
    parts = [f"{label} {_ratio(ratio)}" for label, ratio in sorted(row["ratios"].items())]
    parts += [f"vs {label} {_speedup(v['times'])}" for label, v in sorted((row.get("versus") or {}).items())]
    parts += [f"{label} {_num(abs(d), row['unit']) if d >= 0 else '-' + _num(abs(d), row['unit'])}"
              for label, d in sorted(row["deltas"].items())]
    if row["cv"] is not None:
        parts.append(f"cv {row['cv'] * 100:.1f}%")
    if row["skipped"]:
        parts.append(row["skipped"])
    if row["note"]:
        parts.append(row["note"])
    return "; ".join(parts)


def render_text(run, rows, index=None):
    b, m, t = run["build"], run["machine"], run["toolchain"]
    out = [f"Scorecard — platform {b['version']}" + (f" ({b['commit']})" if b.get("commit") else ""),
           f"  machine    {m['cpu']}, {m['cores']} cores, {m['arch']}",
           f"  toolchain  g++ {t['gxx']}, {t['libc']}" + ("" if t.get("valgrind") else "  (no valgrind: icount skipped)"),
           f"  flags      {run['flags']}"]
    if run.get("env"):
        out.append("  env        " + " ".join(f"{k}={v}" for k, v in sorted(run["env"].items())))
    if run.get("loaded"):
        out.append(f"  ! load average {run['load1']:.2f} when the run started: wall-clock numbers are suspect")
    head = ("workload", "mode", "value", "unit", "baseline", "delta", "verdict", "notes")
    table = []
    last_cat = None
    for r in rows:
        if r["category"] != last_cat:
            table.append(None)
            last_cat = r["category"]
        delta = "—" if r["delta_pct"] is None else f"{r['delta_pct']:+.2f}%"
        table.append((r["workload"], r["mode"], _num(r["value"], r["unit"]), r["unit"] or "",
                      _num(r["baseline"], r["unit"]), delta, r["verdict"] or "", _notes(r)))
    widths = [max(len(head[i]), *(len(row[i]) for row in table if row)) for i in range(len(head) - 1)]
    right = {2, 4, 5}

    def fmt(row):
        cells = [row[i].rjust(widths[i]) if i in right else row[i].ljust(widths[i]) for i in range(len(widths))]
        return ("  " + "  ".join(cells) + "  " + row[-1]).rstrip()

    out += ["", fmt(head), "  " + "  ".join("-" * w for w in widths)]
    first = True
    for row in table:
        if row is None:
            if not first:
                out.append("")
            first = False
            continue
        out.append(fmt(row))
    counts = {}
    for r in rows:
        counts[r["verdict"]] = counts.get(r["verdict"], 0) + 1
    out += ["", "  " + ", ".join(f"{n} {v}" for v, n in sorted(counts.items()))]
    if index is not None:
        out.append(f"  index {index:.1f}  (100 = at baseline; exact metrics only; weights in platform/bench/scorecard/index.json)")
    if any(r["verdict"] == stats.NEW for r in rows):
        out.append("  'new' = no baseline yet: `yeetp bench baseline --promote … --rationale …` (exact) or `--set` (wall)")
    return "\n".join(out)


# ── the summary: what a person reads ─────────────────────────────────────────

class Paint:
    """ANSI colour, or nothing at all when it is switched off."""

    def __init__(self, on):
        self.on = on

    def _wrap(self, code, text):
        return f"\x1b[{code}m{text}\x1b[0m" if self.on else text

    def red(self, t): return self._wrap("31;1", t)        # noqa: E704
    def green(self, t): return self._wrap("32", t)        # noqa: E704
    def yellow(self, t): return self._wrap("33", t)       # noqa: E704
    def dim(self, t): return self._wrap("2", t)           # noqa: E704
    def bold(self, t): return self._wrap("1", t)          # noqa: E704


def human(v, unit):
    """A value in the unit a person would say it in: 10.2 µs, 71.5M instr, 36.2 MB."""
    if v is None or unit is None:
        return "—"
    if abs(v) < 0.005:
        v = 0.0                      # never "-0.00"
    if unit == "bytes":
        return f"{int(v):,} bytes"
    if unit == "KB":
        return f"{v / 1024:.1f} MB"
    if unit == "s":
        return f"{v:.2f} s"
    kind, _, per = unit.partition("/")
    per = "" if per in ("", "iter") else "/" + per
    if kind == "instr":
        if abs(v) >= 1e6:
            return f"{v / 1e6:.1f}M instr{per}"
        return (f"{v:,.0f}" if abs(v) >= 1000 else f"{v:.2f}") + f" instr{per}"
    if kind == "ns":
        for limit, scale, name in ((1e3, 1.0, "ns"), (1e6, 1e3, "µs"), (1e9, 1e6, "ms")):
            if abs(v) < limit:
                x = v / scale
                return (f"{x:.2f}" if abs(x) < 10 else f"{x:.1f}" if abs(x) < 100 else f"{x:.0f}") + f" {name}{per}"
        return f"{v / 1e9:.2f} s{per}"
    return f"{v:,.3f} {unit}"


def _ratio(x):
    if x >= 100:
        return f"{x:,.0f}×"
    return f"{x:.2f}×" if x >= 0.01 else f"{x:.2g}×"


def _change(row, paint):
    """The change cell: how this value moved against its baseline. A mark and a colour say
    what kind of move it is — ✗ worse, ✓ better, ~ drift, ? too noisy to judge, = unchanged,
    `new` no baseline — so the cell stays one short token and still reads without colour."""
    if row is None:
        return ""
    v, d = row["verdict"], row["delta_pct"]
    pct = "" if d is None else f"{d:+.1f}%"
    if v == stats.REGRESSED:
        return paint.red(f"{pct} ✗")
    if v == stats.IMPROVED:
        return paint.green(f"{pct} ✓")
    if v == stats.OK:
        return paint.dim("=" if d is not None and abs(d) < 0.05 else pct)
    if v == stats.NOISY:
        return paint.yellow(f"{pct} ?".strip())
    if v == stats.DRIFT:
        return paint.yellow(f"{pct} ~")
    if v == stats.NEW:
        return paint.dim("new")
    return paint.dim(v or "")


def _pairs(rows):
    """Rows grouped per workload, in order: (workload, category, exact row, time row)."""
    order, by = [], {}
    for r in rows:
        if r["workload"] not in by:
            by[r["workload"]] = {"exact": None, "time": None, "category": r["category"]}
            order.append(r["workload"])
        by[r["workload"]]["time" if r["mode"] == "wall" else "exact"] = r
    # a category's workloads stay together even when the rows arrive out of order (a release
    # record gathers several runs, and a workload added later is appended to it)
    first = {}
    for w in order:
        first.setdefault(by[w]["category"], len(first))
    order.sort(key=lambda w: first[by[w]["category"]])       # stable: order within a category is kept
    return [(w, by[w]["category"], by[w]["exact"], by[w]["time"]) for w in order]


def _remarks(exact, time, paint):
    """The notes for one workload: its ratios against other Yeet workloads (by time when
    there is one, else by instruction count), any standing target it misses, and its rate.
    Its twins in other languages are not here: they have columns of their own."""
    src = time if time is not None and (time["ratios"] or time["deltas"] or time["note"]
                                        or time.get("short_run_ms")) else exact
    if src is None:
        return ""
    has_twin = {lang for r in (time, exact) if r is not None for lang in _twins(r)}
    parts = []
    for label, x in sorted(src["ratios"].items()):
        text = f"{label} {_ratio(x)}"
        if label in src["over_target"]:
            text = paint.red(f"{text} (target ≤ {_ratio(src['targets'][label])})")
        elif label.startswith("vs ") and label[3:] in has_twin:
            continue                      # `vs C++` against the checked baseline: the column says it
        parts.append(text)
    parts += [f"{label} {human(d, src['unit'])}" for label, d in sorted(src["deltas"].items())]
    if src["note"]:
        parts.append(src["note"])
    if time is not None and time.get("short_run_ms"):
        # the profiler doubting itself: this timing includes a real share of start-up
        parts.append(paint.yellow(f"short run ({time['short_run_ms']:.0f} ms)"))
    for r in (exact, time):
        if r is not None and r["skipped"]:
            parts.append(paint.yellow(r["skipped"]))
    return "; ".join(parts)


def _visible(text):
    """Length of a string as printed (colour codes take no room)."""
    out, i = 0, 0
    while i < len(text):
        if text[i] == "\x1b":
            i = text.index("m", i) + 1
            continue
        out, i = out + 1, i + 1
    return out


def _pad(text, width, right=False):
    gap = " " * max(0, width - _visible(text))
    return gap + text if right else text + gap


def _against(rows, mode_is_wall, none_text):
    versions = sorted({r["baseline_version"] for r in rows
                       if (r["mode"] == "wall") == mode_is_wall and r["baseline"] is not None
                       and r["baseline_version"]}, key=baseline._version_key)
    have = any((r["mode"] == "wall") == mode_is_wall and r["baseline"] is not None for r in rows)
    if not have:
        return none_text
    return "platform " + ", ".join(versions) if versions else "a baseline of unrecorded version"


SECTIONS = ("result", "changes", "beside", "workloads")


def _counts(rows):
    count = lambda v: sum(1 for r in rows if r["verdict"] == v)             # noqa: E731
    return {"regressed": count(stats.REGRESSED), "improved": count(stats.IMPROVED),
            "over_target": len({r["workload"] for r in rows if r["over_target"]}),
            "unchanged": count(stats.OK), "drifted": count(stats.DRIFT), "noisy": count(stats.NOISY),
            "new": count(stats.NEW), "skipped": count("skipped")}


def _compared_with(rows, against):
    """What the run was scored against: [(what, text), …]."""
    if against:
        return [("", against)]
    out = []
    if any(r["mode"] != "wall" for r in rows):          # only name a reference for what was measured
        out.append(("exact", _against(rows, False, "nothing — no baseline for this toolchain "
                                      "(`bench baseline --promote --all --rationale …`)")))
    if any(r["mode"] == "wall" for r in rows):
        out.append(("time", _against(rows, True, "nothing yet on this machine — "
                                     "`bench baseline --set` makes this run the reference")))
    return out


def _section_result(run, rows, paint, against):
    b, m, t = run["build"], run["machine"], run["toolchain"]
    out = [paint.bold(f"Scorecard · platform {b['version']}" + (f" ({b['commit']})" if b.get("commit") else ""))
           + paint.dim(f" · {m['cpu']}, {m['cores']} cores · g++ {t['gxx']}")]
    for k, (what, text) in enumerate(_compared_with(rows, against)):
        out.append(("Compared with  " if k == 0 else "               ") + (f"{what + ':':<7}" if what else "") + text)
    if run.get("loaded"):
        out.append(paint.yellow(f"! the machine was busy when this started (load {run['load1']:.2f}): "
                                "timings are suspect"))
    c = _counts(rows)
    bits = [paint.red(f"✗ {c['regressed']} regressed") if c["regressed"] else paint.green("✓ nothing regressed")]
    if c["improved"]:
        bits.append(paint.green(f"{c['improved']} improved"))
    if c["over_target"]:
        bits.append(paint.red(f"{c['over_target']} over target"))
    bits.append(f"{c['unchanged']} unchanged")
    for key, label in (("drifted", "drifted"), ("noisy", "too noisy to judge"), ("new", "new"), ("skipped", "skipped")):
        if c[key]:
            bits.append(paint.dim(f"{c[key]} {label}") if key == "new" else paint.yellow(f"{c[key]} {label}"))
    tail = out + ["", paint.bold("RESULT  ") + " · ".join(bits)]
    # A11: the rev-mismatch note said once here with a count, not repeated on every affected row.
    remeasured = sum(1 for r in rows if r.get("remeasured"))
    if remeasured:
        tail.append(paint.dim(f"        {remeasured} measured differently since the baseline "
                              "(the workload's size, fixture or timer changed; re-baseline to score them)"))
    return tail


def _attention(rows):
    """What moved or misses a target: [(rank, kind, row, label)], worst first."""
    out = []
    for r in rows:
        if r["verdict"] in (stats.REGRESSED, stats.IMPROVED):
            out.append((0 if r["verdict"] == stats.REGRESSED else 2, r["verdict"], r, None))
        for label in r["over_target"]:
            out.append((1, "over target", r, label))
    return sorted(out, key=lambda x: x[0])


def _metric(r):
    return "time" if r["mode"] == "wall" else ("size" if r["unit"] == "bytes" else "instructions")


def _section_changes(rows, paint):
    lines = []
    for _, kind, r, label in _attention(rows):
        if kind == "over target":
            lines.append(paint.red(f"  ! {r['workload']}  {_metric(r)} {_ratio(r['ratios'][label])} "
                                   f"{label.replace('vs ', 'of ')}, target ≤ {_ratio(r['targets'][label])}"))
        else:
            line = (f"{r['workload']}  {_metric(r)} {human(r['baseline'], r['unit'])} → {human(r['value'], r['unit'])}"
                    f"  ({r['delta_pct']:+.1f}%)")
            lines.append(paint.red("  ✗ " + line) if kind == stats.REGRESSED else paint.green("  ✓ " + line))
    return [paint.bold("NEEDS A LOOK")] + lines if lines else []


def _beside(rows):
    """The comparison with other languages as data: (languages, entries); an entry is
    (workload, unit, Yeet's value, {language: [(variant, their value, speed-up), …]})."""
    entries, langs = [], []
    for r in rows:
        twins = _twins(r)
        if twins:
            entries.append((r["workload"], r["unit"], r["value"], twins))
            langs += [lang for lang in twins if lang not in langs]
    langs.sort(key=lambda lang: (_LANGUAGES.index(lang) if lang in _LANGUAGES else len(_LANGUAGES), lang))
    return langs, entries


def _section_beside(run, rows, paint):
    """Each Yeet workload that has twins in other languages, beside them: Yeet's time, then
    for each language the twin's time and × — how many times faster Yeet is (below 1 it is
    slower) — green ahead, yellow behind, plain within 5%. Wins and losses alike, in workload
    order. A second twin in a language (`sum()`, `processes`) takes a line of its own."""
    langs, entries = _beside(rows)
    if not entries:
        return []
    table = []                     # (name, yeet, {lang: (value, ×)})
    for name, unit, value, twins in entries:
        firsts = {twins[lang][0][0] for lang in twins}
        shared = firsts.pop() if len(firsts) == 1 else ""           # `threads`, when every plain twin is one
        for line in range(max(len(v) for v in twins.values())):
            cells, variants = {}, []
            for lang in langs:
                if line < len(twins.get(lang, ())):
                    variant, theirs, times = twins[lang][line]
                    cells[lang] = (human(theirs, unit), _speedup_cell(times, paint))
                    if variant and variant not in variants:
                        variants.append(variant)
            if line == 0:
                table.append((name + (f" ({shared})" if shared else ""), human(value, unit), cells))
            else:
                table.append((paint.dim("  " + ", ".join(variants)), "", cells))
    w0 = max(_visible(t[0]) for t in table)
    w1 = max([len("Yeet")] + [_visible(t[1]) for t in table])
    wl = {lang: (max([len(lang)] + [_visible(t[2][lang][0]) for t in table if lang in t[2]]),
                 max([1] + [_visible(t[2][lang][1]) for t in table if lang in t[2]])) for lang in langs}
    t = run.get("toolchain") or {}
    py = (run.get("python") or {}).get("version")
    tools = [x for x in (f"g++ {t['gxx']}" if "C++" in langs and t.get("gxx") else None,
                         py if "Python" in langs else None) if x]
    out = [paint.bold("YEET BESIDE " + " AND ".join(lang.upper() for lang in langs))
           + paint.dim("   × = how many times faster Yeet is" + (f"   ({'; '.join(tools)})" if tools else "")),
           paint.dim("  " + "  ".join([_pad("", w0), _pad("Yeet", w1, True)]
                                      + ["  " + _pad(lang, wl[lang][0], True) + "  " + _pad("×", wl[lang][1], True)
                                         for lang in langs]))]
    for name, mine, cells in table:
        parts = [_pad(name, w0), _pad(mine, w1, True)]
        for lang in langs:
            theirs, times = cells.get(lang, ("", ""))
            parts.append("  " + _pad(theirs, wl[lang][0], True) + "  " + _pad(times, wl[lang][1], True))
        out.append(("  " + "  ".join(parts)).rstrip())
    return out


def _section_workloads(rows, paint):
    """One line per workload, by category: exact cost and its change, time and its change,
    how many times faster than each other language, then anything else worth a note."""
    pairs = _pairs(rows)
    langs = _beside(rows)[0]
    table = []
    for w, cat, e, x in pairs:
        twins = _twins(next((r for r in (x, e) if r is not None and r.get("versus")), {}))
        table.append((w.split(".", 1)[1] if "." in w else w, cat,
                      human(e["value"], e["unit"]) if e is not None and e["value"] is not None else "",
                      _change(e, paint) if e is not None else "",
                      human(x["value"], x["unit"]) if x is not None and x["value"] is not None else "",
                      _change(x, paint) if x is not None else "",
                      [_speedup_cell(twins[lang][0][2], paint) if lang in twins else "" for lang in langs],
                      _remarks(e, x, paint)))
    heads = ["workload", "exact cost", "change", "time", "change"]
    widths = [max([len(h)] + [_visible(row[i]) for row in table]) for h, i in zip(heads, (0, 2, 3, 4, 5))]
    lw = [max([len("vs " + lang)] + [_visible(row[6][k]) for row in table]) for k, lang in enumerate(langs)]
    out, last = [], None
    for name, cat, ev, ec, tv, tc, vs, notes in table:
        if cat != last:
            twinned = any(any(row[6]) for row in table if row[1] == cat)     # no empty columns' headings
            out += ([""] if out else []) + [paint.bold(_pad(cat, widths[0] + 2)) + "  " + paint.dim("  ".join(
                [_pad("exact cost", widths[1], True), _pad("change", widths[2]),
                 _pad("time", widths[3], True), _pad("change", widths[4])]
                + ([_pad("vs " + lang, lw[k], True) for k, lang in enumerate(langs)] if twinned else [])))]
            last = cat
        cells = [_pad(name, widths[0]), _pad(ev, widths[1], True), _pad(ec, widths[2]),
                 _pad(tv, widths[3], True), _pad(tc, widths[4])] + [_pad(v, lw[k], True) for k, v in enumerate(vs)]
        out.append(("  " + "  ".join(cells) + "  " + notes).rstrip())
    return out


def _legend(rows, paint):
    out = [paint.dim("exact cost  instructions per iteration, or bytes of generated C++: the same on any machine with this compiler"),
           paint.dim("time        measured on this machine; comparable only with this machine's earlier runs"),
           paint.dim("change      ✗ worse   ✓ better   ~ drift: time moved, code did not   ? too noisy to judge   = same   new: no baseline")]
    if _beside(rows)[1]:
        out.append(paint.dim("vs …        how many times faster (for memory: smaller) Yeet is than the same work in that language; below 1× it is slower"))
    out.append(paint.dim("more        --full every number · --section NAME one part · --tsv tab-separated · `bench compare` two releases"))
    return out


def render_summary(run, rows, paint=None, index=None, against=None, sections=None):
    """The scorecard as a person reads it, in four sections: `result` (what was measured,
    against what, and the verdict), `changes` (what needs a look), `beside` (Yeet next to
    C++ and Python) and `workloads` (one line per workload). `sections` picks some of them;
    the default is all four and a legend.

    `against` names what the run was compared with when that is a recorded release (bench
    compare); otherwise the baselines' own versions are named."""
    paint = paint or Paint(False)
    want = list(sections) if sections else list(SECTIONS)
    blocks = []
    if "result" in want:
        blocks.append(_section_result(run, rows, paint, against))
    if "changes" in want:
        blocks.append(_section_changes(rows, paint))
    if "beside" in want:
        blocks.append(_section_beside(run, rows, paint))
    if "workloads" in want:
        body = _section_workloads(rows, paint)
        if index is not None:
            body += ["", f"index {index:.1f}  (100 = at baseline; exact metrics only)"]
        blocks.append(body)
    if not sections:
        blocks.append(_legend(rows, paint))
    return "\n\n".join("\n".join(b) for b in blocks if b)


# ── tab-separated: one section, one table, a header row, raw numbers ────────────

def _cell(v):
    if v is None:
        return ""
    if isinstance(v, float):
        return repr(round(v, 6)) if abs(v) < 1e15 else repr(v)
    return str(v).replace("\t", " ").replace("\n", " ")


def render_tsv(run, rows, section="workloads", against=None):
    """One section as a tab-separated table for other tools: a header row, then one record
    per line; numbers unrounded and unformatted, each beside the unit it is in, no colour.
    A speed-up (`vs_cpp`, `vs_python`) is how many times faster Yeet is; below 1 it is slower."""
    if section not in SECTIONS:
        raise KeyError(section)
    if section == "result":
        b, m, t = run["build"], run["machine"], run["toolchain"]
        c = _counts(rows)
        compared = dict(_compared_with(rows, against))
        head = ["platform", "commit", "timestamp", "cpu", "cores", "compiler", "python", "compared_with",
                "compared_exact", "compared_time"] + list(c)
        table = [[b["version"], b.get("commit"), run.get("timestamp"), m["cpu"], m["cores"], "g++ " + str(t["gxx"]),
                  (run.get("python") or {}).get("version"), compared.get(""), compared.get("exact"),
                  compared.get("time")] + list(c.values())]
    elif section == "changes":
        head = ["workload", "metric", "verdict", "baseline", "value", "unit", "change_pct", "ratio", "target"]
        table = []
        for _, kind, r, label in _attention(rows):
            if kind == "over target":
                table.append([r["workload"], _metric(r), "over target " + label, None, r["value"], r["unit"], None,
                              r["ratios"][label], r["targets"][label]])
            else:
                table.append([r["workload"], _metric(r), kind, r["baseline"], r["value"], r["unit"], r["delta_pct"],
                              None, None])
    elif section == "beside":
        head = ["workload", "variant", "unit", "yeet", "cpp", "vs_cpp", "python", "vs_python"]
        table = []
        for name, unit, value, twins in _beside(rows)[1]:
            for line in range(max(len(v) for v in twins.values())):
                rec, variants = [name, "", unit, value if line == 0 else None], []
                for lang in _LANGUAGES:
                    if line < len(twins.get(lang, ())):
                        variant, theirs, times = twins[lang][line]
                        rec += [theirs, times]
                        if variant and variant not in variants:
                            variants.append(variant)
                    else:
                        rec += [None, None]
                rec[1] = ", ".join(variants)
                table.append(rec)
    else:
        head = ["workload", "category", "exact", "exact_unit", "exact_baseline", "exact_change_pct", "exact_verdict",
                "time", "time_unit", "time_baseline", "time_change_pct", "time_verdict", "time_cv_pct",
                "vs_cpp", "vs_python", "notes"]
        table = []
        for w, cat, e, x in _pairs(rows):
            twins = _twins(next((r for r in (x, e) if r is not None and r.get("versus")), {}))
            rec = [w, cat]
            for r in (e, x):
                rec += [None] * 5 if r is None else [r["value"], r["unit"], r["baseline"], r["delta_pct"], r["verdict"]]
            rec.append(None if x is None or x["cv"] is None else x["cv"] * 100)
            rec += [twins[lang][0][2] if lang in twins else None for lang in _LANGUAGES]
            rec.append(_remarks(e, x, Paint(False)))
            table.append(rec)
    return "\n".join("\t".join(_cell(v) for v in rec) for rec in [head] + table)


def to_json(run, rows, index=None):
    doc = {"schema": "scorecard/report/2", "build": run["build"], "machine": run["machine"],
           "toolchain": run["toolchain"], "env": run.get("env") or {}, "timestamp": run["timestamp"],
           "python": run.get("python"),
           "rows": [{k: r[k] for k in ("workload", "category", "mode", "value", "unit", "baseline",
                                        "delta_pct", "verdict", "ratios", "deltas", "cv", "checksum", "skipped",
                                        "targets", "over_target", "baseline_version", "versus", "short_run_ms")}
                    for r in rows]}
    if index is not None:
        doc["index"] = index
    return json.dumps(doc, indent=2, sort_keys=True)
