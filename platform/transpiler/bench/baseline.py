# SPDX-License-Identifier: GPL-3.0-or-later
"""L3 — the baseline stores and the run history.

    exact baselines, in the tree, changed only by a deliberate commit:
        platform/bench/scorecard/baselines/icount/<toolchain>.json   instruction counts
        platform/bench/scorecard/baselines/det.json                  machine-independent exact metrics

    wall-clock baselines, per machine, on the user's own disk:
        ~/.config/yeet/scorecard/wall/<machine>.json

    history, per machine, appended by every run — the trend line:
        ~/.config/yeet/scorecard/history/<machine>.jsonl
        ~/.config/yeet/scorecard/last-run.json

A baseline is never updated by a run. `baseline --promote` and `baseline --set` copy numbers
from the last run, so the number committed is the number that was looked at.
"""
import datetime
import json
import os

from . import fingerprint, stats

SCORECARD_DIR = os.path.join(fingerprint.PLATFORM_DIR, "bench", "scorecard")
BASELINES_DIR = os.path.join(SCORECARD_DIR, "baselines")
INDEX_FILE = os.path.join(SCORECARD_DIR, "index.json")


def user_dir():
    xdg = os.environ.get("XDG_CONFIG_HOME", "")
    base = xdg if xdg else os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "yeet", "scorecard")


def icount_path(toolchain_key):
    return os.path.join(BASELINES_DIR, "icount", toolchain_key + ".json")


def det_path():
    return os.path.join(BASELINES_DIR, "det.json")


def wall_path(machine_key):
    return os.path.join(user_dir(), "wall", machine_key + ".json")


def history_path(machine_key):
    return os.path.join(user_dir(), "history", machine_key + ".jsonl")


def last_run_path():
    return os.path.join(user_dir(), "last-run.json")


def _read(path, default):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def _write(path, doc):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(doc, f, indent=2, sort_keys=True)
        f.write("\n")
    os.replace(tmp, path)


def _now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _exact_path(mode, toolchain_key):
    return icount_path(toolchain_key) if mode == "icount" else det_path()


def load_exact(toolchain_key):
    """{(workload, mode): entry} for the exact metrics comparable on this toolchain."""
    out = {}
    for mode in ("icount", "det"):
        doc = _read(_exact_path(mode, toolchain_key), {})
        for name, entry in (doc.get("workloads") or {}).items():
            out[(name, mode)] = entry
    return out


def load_wall(machine_key):
    """{workload: entry} — this machine's wall-clock baselines."""
    return _read(wall_path(machine_key), {}).get("workloads") or {}


def other_toolchains(workload):
    """Toolchains that do hold an icount baseline for a workload — orientation when this one does not."""
    d = os.path.join(BASELINES_DIR, "icount")
    found = {}
    try:
        names = sorted(os.listdir(d))
    except OSError:
        return found
    for fn in names:
        if fn.endswith(".json"):
            entry = (_read(os.path.join(d, fn), {}).get("workloads") or {}).get(workload)
            if entry:
                found[fn[:-5]] = entry.get("value")
    return found


def promote(run, names, rationale, set_by):
    """Write the last run's exact results for the named workloads (or categories) into the
    in-tree baselines. → [(workload, mode, old value, new value)]. Nothing here is automatic:
    the caller names what moves and says why, and the change is a diff to commit."""
    tkey = run["toolchain"]["key"]
    changes = []
    docs = {}
    for r in run["results"]:
        if r["mode"] not in ("icount", "det") or r.get("value") is None:
            continue
        if names and r["workload"] not in names and r["category"] not in names:
            continue
        path = _exact_path(r["mode"], tkey)
        if path not in docs:
            docs[path] = _read(path, {})
            docs[path].setdefault("schema", "scorecard/baseline-exact/2")
            docs[path].setdefault("workloads", {})
            if r["mode"] == "icount":
                docs[path]["toolchain"] = {k: run["toolchain"][k] for k in ("arch", "gxx", "libc", "key")}
        table = docs[path]["workloads"]
        old = (table.get(r["workload"]) or {}).get("value")
        table[r["workload"]] = {
            "value": r["value"], "unit": r["unit"], "epsilon_pct": stats.EPSILON_PCT,
            "checksum": r.get("checksum"), "platform_version": run["build"]["version"],
            "commit": run["build"].get("commit"), "set_by": set_by, "set_at": _now(),
            "rationale": rationale,
        }
        if r.get("rev", 1) != 1:
            table[r["workload"]]["rev"] = r["rev"]
        changes.append((r["workload"], r["mode"], old, r["value"]))
    for path, doc in docs.items():
        _write(path, doc)
    return changes


def set_wall(run, names):
    """Make the last run's wall-clock results this machine's baseline. → workloads written."""
    path = wall_path(run["machine"]["key"])
    doc = _read(path, {})
    doc["schema"] = "scorecard/baseline-wall/2"
    doc["machine"] = run["machine"]
    table = doc.setdefault("workloads", {})
    written = []
    for r in run["results"]:
        if r["mode"] != "wall" or r.get("value") is None:
            continue
        if names and r["workload"] not in names and r["category"] not in names:
            continue
        table[r["workload"]] = {"unit": r["unit"], "distribution": r["distribution"],
                                "platform_version": run["build"]["version"], "set_at": _now(),
                                "env": run.get("env") or {}, "rev": r.get("rev", 1)}
        written.append(r["workload"])
    if written:
        _write(path, doc)
    return written


def save_last_run(run):
    _write(last_run_path(), run)


def load_last_run():
    return _read(last_run_path(), None)


def append_history(run):
    """One line per result: enough to draw a trend without the raw samples."""
    path = history_path(run["machine"]["key"])
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "a") as f:
        for r in run["results"]:
            if r.get("value") is None:
                continue
            line = {"t": run["timestamp"], "version": run["build"]["version"], "commit": run["build"].get("commit"),
                    "toolchain": run["toolchain"]["key"], "workload": r["workload"], "mode": r["mode"],
                    "value": r["value"], "unit": r["unit"]}
            if r.get("distribution"):
                line["cv"] = r["distribution"]["cv"]
            if run.get("env"):
                line["env"] = run["env"]
            f.write(json.dumps(line, sort_keys=True) + "\n")


def read_history(machine_key, workload, mode=None):
    out = []
    try:
        with open(history_path(machine_key)) as f:
            for line in f:
                try:
                    rec = json.loads(line)
                except ValueError:
                    continue
                if rec.get("workload") == workload and (mode is None or rec.get("mode") == mode):
                    out.append(rec)
    except OSError:
        pass
    return out


# ── recorded runs: what `bench compare` reads ────────────────────────────────

def runs_dir(machine_key):
    return os.path.join(user_dir(), "runs", machine_key)


def save_run(run):
    """Keep the whole run (raw samples included) under its platform version, so one release
    can later be compared with another on this machine."""
    stamp = run["timestamp"].replace(":", "").replace("-", "")
    _write(os.path.join(runs_dir(run["machine"]["key"]), f"{run['build']['version']}__{stamp}.json"), run)


def _version_key(v):
    return tuple(int(p) if p.isdigit() else -1 for p in str(v).split("."))


def _recorded(machine_key):
    """Every recorded run on this machine, oldest first. A run made before runs were kept
    (only last-run.json exists) is adopted the first time this is asked."""
    last = load_last_run()
    if last and last.get("machine", {}).get("key") == machine_key:
        stamp = last["timestamp"].replace(":", "").replace("-", "")
        if not os.path.exists(os.path.join(runs_dir(machine_key), f"{last['build']['version']}__{stamp}.json")):
            save_run(last)
    out = []
    try:
        names = sorted(os.listdir(runs_dir(machine_key)))
    except OSError:
        names = []
    for fn in names:
        doc = _read(os.path.join(runs_dir(machine_key), fn), None) if fn.endswith(".json") else None
        if doc and doc.get("results") is not None:
            out.append(doc)
    out.sort(key=lambda d: d.get("timestamp", ""))
    return out


def recorded_versions(machine_key):
    """[(version, runs, results, last timestamp)] for this machine, lowest version first."""
    by = {}
    for doc in _recorded(machine_key):
        v = doc["build"]["version"]
        e = by.setdefault(v, {"runs": 0, "keys": set(), "last": ""})
        e["runs"] += 1
        e["keys"].update((r["workload"], r["mode"]) for r in doc["results"] if r.get("value") is not None)
        e["last"] = max(e["last"], doc.get("timestamp", ""))
    return [(v, by[v]["runs"], len(by[v]["keys"]), by[v]["last"]) for v in sorted(by, key=_version_key)]


def version_run(machine_key, version):
    """Everything recorded for one platform version on this machine, as one run: the newest
    result of each (workload, mode), so a release measured in several partial runs is whole."""
    merged, envelope = {}, None
    for doc in _recorded(machine_key):
        if doc["build"]["version"] != version:
            continue
        envelope = doc
        for r in doc["results"]:
            if r.get("value") is not None:
                merged[(r["workload"], r["mode"])] = r
    if envelope is None:
        return None
    out = {k: v for k, v in envelope.items() if k != "results"}
    out["results"] = list(merged.values())
    return out


def as_baselines(run):
    """A recorded run in the shape build_rows takes baselines in: (exact, wall)."""
    exact, wall = {}, {}
    for r in run["results"]:
        if r.get("value") is None:
            continue
        if r["mode"] == "wall":
            wall[r["workload"]] = {"unit": r["unit"], "distribution": r["distribution"],
                                   "platform_version": run["build"]["version"], "rev": r.get("rev", 1)}
        else:
            exact[(r["workload"], r["mode"])] = {"value": r["value"], "unit": r["unit"],
                                                 "epsilon_pct": stats.EPSILON_PCT,
                                                 "platform_version": run["build"]["version"], "rev": r.get("rev", 1)}
    return exact, wall


def index_weights():
    """The visible weights table for the optional index (D3). Missing category = weight 1."""
    return _read(INDEX_FILE, {}).get("weights") or {}
