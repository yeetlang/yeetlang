# SPDX-License-Identifier: GPL-3.0-or-later
"""L1 — build a workload, verify its checksum, measure it.

Two measurements of the same binary:

    wall     seconds over warm-up + N repeats; the full distribution is kept. Describes this
             machine. Noisy by nature (±30% on a shared box), so it is banded, never trusted bare.
    icount   instructions under callgrind. Identical run to run for one binary, so it resolves
             changes wall-clock cannot. Per-iteration costs come from two runs (n and 2n), which
             cancels the program's fixed start-up cost — see stats.slope.

The harness invariant: every run's output is checked, and a mismatch aborts. A faster number
from a broken workload is never reported.

Builds are standalone (`YEET_NO_SDK=1`), so a score does not depend on which SDK happens to be
installed, and they are rebuilt on every invocation, so a score is never a stale binary's.
"""
import concurrent.futures
import functools
import threading
import datetime
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

from . import fingerprint, stats

YEETC = os.path.join(fingerprint.TRANSPILER_DIR, "yeetc.py")
PLACEHOLDER = "@N@"
_COLLECTED = re.compile(r"Collected\s*:\s*(\d+)")

DEFAULT_WARMUP = 2
DEFAULT_REPEATS = 11       # odd, so the median is a sample


class BenchError(Exception):
    """A workload could not be built or run."""


class ChecksumMismatch(BenchError):
    """A workload ran and printed the wrong answer. Aborts the whole run."""


class Unavailable(BenchError):
    """A measurement mode cannot run on this machine (e.g. no valgrind). Skipped, reported."""


class Context:
    """One invocation's settings, scratch directory and build cache."""

    def __init__(self, repeats=None, warmup=None, pin=True, log=None, cache=True):
        self.repeats = repeats
        self.warmup = warmup
        self.log = log or (lambda msg: None)
        self.workdir = tempfile.mkdtemp(prefix="yeet-scorecard-")
        self._built = {}
        self._lock, self._locks = threading.Lock(), {}      # builds may run side by side: see prebuild
        self.pin_prefix = _pin_prefix() if pin else []
        # A9: a persistent build cache between runs. A key captures everything that determines the
        # binary's bytes (see _cache_key), so a hit is bit-identical to a fresh build and changes no
        # measured number — it only skips recompiling. `_cache_base` is the environment part of the
        # key, computed once (it shells out to g++) and reused for every build of this run.
        self.use_cache = cache
        self._cache_base = None

    def cleanup(self):
        shutil.rmtree(self.workdir, ignore_errors=True)

    def wall_plan(self, warmup=None, repeats=None):
        """(warm-up, repeats): the command line wins, then the workload's own, then the default."""
        w = self.warmup if self.warmup is not None else (DEFAULT_WARMUP if warmup is None else warmup)
        n = self.repeats if self.repeats is not None else (DEFAULT_REPEATS if repeats is None else repeats)
        return max(0, w), max(1, n)


def _cpu_capacity(cpu):
    """The kernel's capacity for a logical CPU (bigger = faster core), or -1 when it is not
    published (the uniform-core case, where every CPU reads the same)."""
    try:
        with open(f"/sys/devices/system/cpu/cpu{cpu}/cpu_capacity") as f:
            return int(f.read().strip())
    except (OSError, ValueError):
        return -1


def _pin_cpu(allowed=None, capacity_of=None):
    """A4: the processor to pin single-threaded work to — the highest-*capacity* CPU we are
    allowed, so a hybrid (big.LITTLE) machine does not land its timings on a slow core. Ties —
    every core the same, the usual case — go to the highest-numbered, which is exactly what the
    suite pinned to before capacity was consulted, so a uniform machine's numbers do not move.
    Returns None when affinity is unavailable."""
    if allowed is None:
        if not hasattr(os, "sched_getaffinity"):
            return None
        allowed = os.sched_getaffinity(0)
    allowed = sorted(allowed)
    if not allowed:
        return None
    cap = capacity_of or _cpu_capacity
    return max(allowed, key=lambda c: (cap(c), c))


def _pin_prefix():
    """`taskset -c <cpu>` when pinning works here, else nothing. Single-threaded workloads only."""
    if not shutil.which("taskset") or not hasattr(os, "sched_getaffinity"):
        return []
    chosen = _pin_cpu()
    if chosen is None:
        return []
    cpu = str(chosen)
    try:
        ok = subprocess.run(["taskset", "-c", cpu, "true"], capture_output=True, timeout=10).returncode == 0
    except (OSError, subprocess.SubprocessError):
        ok = False
    return ["taskset", "-c", cpu] if ok else []


def run_env(extra=None):
    """The environment a workload runs in: minimal and fixed, plus the recorded runtime knobs.
    A fixed environment keeps instruction counts identical across shells and users."""
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": os.environ.get("HOME", "/"),
           "LANG": "C", "LC_ALL": "C"}
    env.update(fingerprint.knobs())
    env.update(extra or {})
    return env


def substitute(fixture, n, defines=None):
    """A fixture's source with its iteration count (and any other named placeholders, such
    as @P@) filled in."""
    with open(fixture) as f:
        text = f.read()
    if PLACEHOLDER not in text:
        raise BenchError(f"{fixture}: no {PLACEHOLDER} placeholder")
    for name, value in (defines or {}).items():
        if name not in text:
            raise BenchError(f"{fixture}: no {name} placeholder")
        text = text.replace(name, str(value))
    return text.replace(PLACEHOLDER, str(int(n)))


def _tail(text, lines=15):
    text = re.sub(r"\x1b\[[0-9;]*m", "", text or "").replace("\r", "\n")
    kept = [l for l in text.splitlines() if l.strip() and "Compiling" not in l]
    return "\n".join(kept[-lines:])


def _one_at_a_time(build):
    """Two requests for the same build wait for one build; different builds run side by side."""
    @functools.wraps(build)
    def guarded(ctx, *args, **kw):
        key = (build.__name__, repr(args), repr(sorted(kw.items())))
        with ctx._lock:
            lock = ctx._locks.setdefault(key, threading.Lock())
        with lock:
            return build(ctx, *args, **kw)
    return guarded


def _build_dir(ctx, fixture, n, tag):
    stem = os.path.basename(fixture).split(".")[0]      # scalar_int_loop.yeet.in → scalar_int_loop
    h = hashlib.sha256(f"{fixture}|{n}|{tag}".encode()).hexdigest()[:10]
    d = os.path.join(ctx.workdir, f"{stem}-{h}")
    os.makedirs(d, exist_ok=True)
    return d, stem


# ── A9: the between-run build cache ──────────────────────────────────────────────────────────
# Content-addressed: the key hashes the FULLY SUBSTITUTED source (so the fixture's text, n and
# any defines are all in it) together with everything else that decides the compiled bytes — the
# build kind, the toolchain, the platform version (the transpiler emits different C++ per version)
# and the exact release/link flags. A hit therefore yields a binary identical to a fresh build, so
# no measured number changes; a miss only means a rebuild. Over-keying (e.g. a C++ twin keyed by
# platform version it does not depend on) only costs a safe extra rebuild; under-keying would serve
# a stale binary, so the key errs toward more misses. Writes are temp-then-rename, so a half-written
# entry is never visible to a concurrent run. A cache that cannot be read or written is not an
# error — the build just happens as before.
def _cache_root():
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    return os.path.join(base, "yeet", "scorecard", "build")


def _cache_base_tag(ctx):
    if ctx._cache_base is None:
        tc = fingerprint.toolchain()
        ctx._cache_base = "\0".join([tc.get("key", "?"), fingerprint.build().get("version", "?"),
                                     " ".join(fingerprint.release_flags()),
                                     " ".join(fingerprint.link_flags())])
    return ctx._cache_base


def _cache_key(ctx, kind, source_text, extra=""):
    h = hashlib.sha256()
    for part in (_cache_base_tag(ctx), kind, extra):
        h.update(part.encode("utf-8")); h.update(b"\0")
    h.update(source_text.encode("utf-8", "surrogateescape"))
    return h.hexdigest()


def _cache_get(ctx, key):
    if not ctx.use_cache:
        return None
    p = os.path.join(_cache_root(), key, "bin")
    return p if os.path.exists(p) else None


def _cache_put(ctx, key, binary):
    if not ctx.use_cache:
        return
    d = os.path.join(_cache_root(), key)
    try:
        os.makedirs(d, exist_ok=True)
        tmp = os.path.join(d, f".bin.{os.getpid()}.{threading.get_ident()}")
        shutil.copy2(binary, tmp)
        os.chmod(tmp, 0o755)
        os.replace(tmp, os.path.join(d, "bin"))      # atomic: a reader sees the whole binary or none
    except OSError:
        pass


@_one_at_a_time
def build_yeet(ctx, fixture, n, build_env=None, defines=None):
    """Transpile and compile a .yeet fixture at n iterations, release, standalone. → binary path."""
    tag = "yeet|" + repr(sorted((build_env or {}).items())) + repr(sorted((defines or {}).items()))
    key = (fixture, n, tag)
    if key in ctx._built:
        return ctx._built[key]
    stem = os.path.basename(fixture).split(".")[0]
    source_text = substitute(fixture, n, defines)
    ck = _cache_key(ctx, "yeet", source_text, repr(sorted((build_env or {}).items())))
    cached = _cache_get(ctx, ck)
    if cached:
        ctx.log(f"cache {stem} (n={n})")
        ctx._built[key] = cached
        return cached
    d, _ = _build_dir(ctx, fixture, n, tag)
    src = os.path.join(d, stem + ".yeet")
    with open(src, "w") as f:
        f.write(source_text)
    binary = os.path.join(d, stem)
    env = dict(os.environ)
    env.update({"YEET_NO_SDK": "1", "NO_COLOR": "1"})
    env.update(build_env or {})
    ctx.log(f"build {stem} (n={n}{', ' + ' '.join(f'{k}={v}' for k, v in sorted(build_env.items())) if build_env else ''})")
    r = subprocess.run([sys.executable, YEETC, "build", "--headless", "--release", src, "-o", binary],
                       cwd=d, env=env, capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(binary):
        raise BenchError(f"build failed: {os.path.basename(fixture)}\n{_tail(r.stdout + r.stderr)}")
    _cache_put(ctx, ck, binary)
    ctx._built[key] = binary
    return binary


@_one_at_a_time
def build_py(ctx, fixture, n, defines=None):
    """Write a Python twin at n iterations. → the command that runs it (nothing is compiled).
    `-I` runs the interpreter isolated from the user's environment and site directory, so the
    same script runs the same way for everyone."""
    key = (fixture, n, "py" + repr(sorted((defines or {}).items())))
    if key in ctx._built:
        return ctx._built[key]
    d, stem = _build_dir(ctx, fixture, n, key[2])
    src = os.path.join(d, stem + ".py")
    with open(src, "w") as f:
        f.write(substitute(fixture, n, defines))
    ctx._built[key] = [fingerprint.python_exe(), "-I", src]
    return ctx._built[key]


@_one_at_a_time
def build_cpp(ctx, fixture, n):
    """Compile a raw C++ baseline fixture with the release flag set a Yeet build uses."""
    key = (fixture, n, "cpp")
    if key in ctx._built:
        return ctx._built[key]
    stem = os.path.basename(fixture).split(".")[0]
    source_text = substitute(fixture, n)
    ck = _cache_key(ctx, "cpp", source_text)
    cached = _cache_get(ctx, ck)
    if cached:
        ctx.log(f"cache {stem} (C++, n={n})")
        ctx._built[key] = cached
        return cached
    d, _ = _build_dir(ctx, fixture, n, "cpp")
    src = os.path.join(d, stem + ".cpp")
    with open(src, "w") as f:
        f.write(source_text)
    binary = os.path.join(d, stem)
    ctx.log(f"build {stem} (C++, n={n})")
    r = subprocess.run(["g++"] + fingerprint.release_flags() + ["-o", binary, src] + fingerprint.link_flags(),
                       cwd=d, capture_output=True, text=True)
    if r.returncode != 0:
        raise BenchError(f"build failed: {os.path.basename(fixture)}\n{_tail(r.stderr)}")
    _cache_put(ctx, ck, binary)
    ctx._built[key] = binary
    return binary


@_one_at_a_time
def build_project(ctx, entry):
    """Build a program that lives in the tree (a native product), release, standalone, into
    the scratch directory. → binary path. Nothing is written beside the sources."""
    key = (entry, "project")
    if key in ctx._built:
        return ctx._built[key]
    stem = os.path.splitext(os.path.basename(entry))[0]
    binary = os.path.join(ctx.workdir, "product-" + stem)
    env = dict(os.environ)
    env.update({"YEET_NO_SDK": "1", "NO_COLOR": "1"})
    ctx.log(f"build {stem} (product)")
    r = subprocess.run([sys.executable, YEETC, "build", "--headless", "--release", os.path.basename(entry),
                        "-o", binary], cwd=os.path.dirname(entry), env=env, capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(binary):
        raise BenchError(f"build failed: {os.path.basename(entry)}\n{_tail(r.stdout + r.stderr)}")
    ctx._built[key] = binary
    return binary


def _checked(cmd, env, check, timeout):
    """Run once; return (seconds, stderr). `check(stdout)` raises ChecksumMismatch on a wrong answer."""
    t0 = time.perf_counter()
    try:
        r = subprocess.run(cmd, env=env, capture_output=True, timeout=timeout,
                           encoding="utf-8", errors="surrogateescape")   # a workload may print raw bytes
    except subprocess.TimeoutExpired:
        raise BenchError(f"timed out after {timeout}s: {' '.join(cmd)}")
    dt = time.perf_counter() - t0
    if r.returncode != 0:
        raise BenchError(f"exit {r.returncode}: {' '.join(cmd)}\n{_tail(r.stderr)}")
    check(r.stdout)
    return dt, r.stderr


def measure_wall(ctx, cmd, check, env=None, warmup=None, repeats=None, pin=True, timeout=600, exact_plan=False):
    """Warm-up runs (discarded) then N measured runs. → list of seconds, one per measured run.
    `exact_plan` takes warmup and repeats as given, for a caller that has already resolved the
    plan and is interleaving runs itself."""
    w, n = (warmup, repeats) if exact_plan else ctx.wall_plan(warmup, repeats)
    full = (ctx.pin_prefix if pin else []) + list(cmd)
    e = run_env(env)
    for _ in range(w):
        _checked(full, e, check, timeout)
    return [_checked(full, e, check, timeout)[0] for _ in range(n)]


MIN_RUN_S = 0.05        # a timed run shorter than this is over before the machine has settled: flagged

_SPAWN_PROBE_SRC = r"""
// Scorecard helper: time a whole process, start to exit, from as close as possible.
//   argv: <out file> <cpu to pin to, or -1> <warm-up runs> <measured runs> <program> [args…]
// Each run is fork + exec + wait, timed with the monotonic clock around exactly that, with
// the child's stdout sent to /dev/null. Writes one line of nanoseconds per measured run.
// Exists because timing a process from Python adds the cost of Python's own process launch
// and pipes — and of `taskset`, a second exec — which is about a millisecond: nothing next
// to a loop that runs for a second, and most of the answer for a program that only starts.
#define _GNU_SOURCE
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
int main(int argc, char** argv) {
    if (argc < 6) return 2;
    const int cpu = std::atoi(argv[2]), warm = std::atoi(argv[3]), runs = std::atoi(argv[4]);
    FILE* f = std::fopen(argv[1], "w");
    if (!f) return 2;
    for (int i = 0; i < warm + runs; ++i) {
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        pid_t pid = fork();
        if (pid < 0) return 2;
        if (pid == 0) {
            if (cpu >= 0) { cpu_set_t set; CPU_ZERO(&set); CPU_SET(cpu, &set); sched_setaffinity(0, sizeof set, &set); }
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) { dup2(fd, 1); close(fd); }
            execv(argv[5], argv + 5);
            _exit(127);
        }
        int status = 0; struct rusage ru;
        if (wait4(pid, &status, 0, &ru) < 0) return 2;
        clock_gettime(CLOCK_MONOTONIC, &b);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 3;
        if (i >= warm) std::fprintf(f, "%lld\n", (long long)(b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
    }
    std::fclose(f);
    return 0;
}
"""


def _probe(ctx, name, source):
    key = (name,)
    if key not in ctx._built:
        src = os.path.join(ctx.workdir, name + ".cpp")
        binary = os.path.join(ctx.workdir, name)
        with open(src, "w") as f:
            f.write(source)
        r = subprocess.run(["g++", "-O1", "-o", binary, src], capture_output=True, text=True)
        if r.returncode != 0:
            raise BenchError(f"could not build the {name} helper\n{_tail(r.stderr)}")
        ctx._built[key] = binary
    return ctx._built[key]


def measure_spawn(ctx, cmd, check, env=None, warmup=None, repeats=None, pin=True, timeout=600):
    """Whole-process time, start to exit, of N runs → list of seconds. The answer is checked
    once, the ordinary way; the timed runs are made by a small helper (see _SPAWN_PROBE_SRC
    for why), pinned inside the child rather than through `taskset`."""
    w, n = ctx.wall_plan(warmup, repeats)
    e = run_env(env)
    _checked(list(cmd), e, check, timeout)
    out = os.path.join(ctx.workdir, "spawn.out")
    cpu = ctx.pin_prefix[-1] if (pin and ctx.pin_prefix) else "-1"
    r = subprocess.run([_probe(ctx, "spawn_probe", _SPAWN_PROBE_SRC), out, cpu, str(w), str(n)] + list(cmd),
                       env=e, capture_output=True, text=True, timeout=timeout)
    if r.returncode != 0:
        raise BenchError(f"exit {r.returncode} from the start-up timer: {' '.join(cmd)}\n{_tail(r.stderr)}")
    with open(out) as f:
        return [int(line) / 1e9 for line in f if line.strip()]


_RSS_PROBE_SRC = r"""
// Scorecard helper: run argv[2..] as a child and write its peak resident set size (KB) to
// the file argv[1]. Exists because a child's ru_maxrss starts from the memory image of the
// process that forked it: measured straight from Python, every program "peaks" at Python's
// own ~28 MB. This process is a few hundred KB, so the child's own peak is what is recorded.
#include <cstdio>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int argc, char** argv) {
    if (argc < 3) return 2;
    pid_t pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) { execv(argv[2], argv + 2); _exit(127); }
    int status = 0; struct rusage ru;
    if (wait4(pid, &status, 0, &ru) < 0) return 2;
    FILE* f = std::fopen(argv[1], "w");
    if (!f) return 2;
    std::fprintf(f, "%ld\n", (long)ru.ru_maxrss);
    std::fclose(f);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}
"""


def _rss_probe(ctx):
    return _probe(ctx, "rss_probe", _RSS_PROBE_SRC)


def measure_rss(ctx, cmd, check, env=None, repeats=None, timeout=600):
    """Peak resident memory of each of N runs, in KB, taken by a small probe process (see
    _RSS_PROBE_SRC for why not directly)."""
    _, n = ctx.wall_plan(0, repeats)
    probe = _rss_probe(ctx)
    report = os.path.join(ctx.workdir, "rss.out")
    out = []
    for _ in range(n):
        _checked([probe, report] + list(cmd), run_env(env), check, timeout)
        with open(report) as f:
            out.append(float(f.read().strip()))
    return out


def have_valgrind():
    return shutil.which("valgrind") is not None


def measure_icount(ctx, cmd, check, env=None, timeout=1800):
    """Instructions executed by one run, under callgrind. Deterministic for one binary."""
    if not have_valgrind():
        raise Unavailable("valgrind is not installed; instruction counts need callgrind")
    full = ["valgrind", "--tool=callgrind", "--callgrind-out-file=/dev/null"] + list(cmd)
    _, err = _checked(full, run_env(env), check, timeout)
    return parse_collected(err)


def parse_collected(callgrind_stderr):
    m = _COLLECTED.search(callgrind_stderr or "")
    if not m:
        raise BenchError("callgrind printed no 'Collected' line")
    return int(m.group(1))


def load1():
    try:
        return os.getloadavg()[0]
    except (OSError, AttributeError):
        return None


# A8: a release build's peak resident memory, measured — a g++ compile of a fixture peaks around
# 233 MB (platform 0.100.905, g++ 13.3.0; the fixtures are tiny, so the cost is the prelude header).
# The budget adds headroom for the transpiler step and the larger codegen programs, and bounds how
# many builds share a memory-constrained machine so prebuild cannot drive it into swap or the OOM
# killer.
_BUILD_PEAK_MB = 768


def _mem_available_mb():
    """MemAvailable from /proc/meminfo in MB, or None where it cannot be read."""
    try:
        with open("/proc/meminfo") as f:
            for line in f:
                if line.startswith("MemAvailable:"):
                    return int(line.split()[1]) // 1024
    except (OSError, ValueError, IndexError):
        pass
    return None


def default_jobs(cpus=None, mem_mb=None):
    """Builds to run side by side: one per processor, at most 8, and no more than memory allows
    (about 0.75 GB a build — see _BUILD_PEAK_MB). Nothing is measured meanwhile, so this trades
    only build time, never a number. Arguments are for tests; both default to this machine."""
    cpus = max(1, (cpus if cpus is not None else os.cpu_count()) or 1)
    cap = min(8, cpus)
    mem = mem_mb if mem_mb is not None else _mem_available_mb()
    if mem is not None:
        cap = max(1, min(cap, mem // _BUILD_PEAK_MB))
    return cap


def prebuild(ctx, workloads, modes, jobs=None, on_build=None):
    """Build every program the run will need, several at a time, before anything is measured.
    → how many were built.

    Compiling is most of a run's duration and none of what it measures: a timing needs two
    programs (n and 2n) and an instruction count two more. Built one after another as they
    were needed, that was most of half an hour; built side by side first, it is minutes on a
    machine with cores to spare — and nothing is compiling while something is being timed.
    A build that fails here is not reported here: the measurement asks for it again, fails
    the same way, and is recorded as skipped with the reason."""
    todo = [b for w in workloads for b in getattr(w, "builds", lambda ctx, modes: [])(ctx, modes)]
    if not todo:
        return 0
    jobs = jobs or default_jobs()
    ctx.log(f"building {len(todo)} programs, {jobs} at a time")
    done, tally = [0], threading.Lock()

    def one(build):
        try:
            build()
        except BenchError:
            pass
        with tally:
            done[0] += 1
            if on_build:
                on_build(done[0], len(todo), jobs)
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        list(pool.map(one, todo))
    return len(todo)


def run_workloads(ctx, workloads, modes, on_result=None, on_start=None, jobs=None, on_build=None):
    """Measure each workload in each of its modes that was asked for. → the run document.

    A ChecksumMismatch propagates: the run is void. Any other failure of one measurement is
    recorded as a skipped result with its reason, and the sweep carries on."""
    started = load1()
    prebuild(ctx, workloads, modes, jobs, on_build)
    results = []
    for w in workloads:
        for mode in w.modes:
            if mode not in modes:
                continue
            if on_start:
                on_start(w, mode)
            try:
                res = w.measure(ctx, mode)
            except ChecksumMismatch:
                raise
            except BenchError as e:
                res = {"workload": w.name, "category": w.category, "mode": mode, "value": None,
                       "unit": None, "skipped": str(e).splitlines()[0] if not isinstance(e, Unavailable) else str(e),
                       "error": None if isinstance(e, Unavailable) else str(e)}
            results.append(res)
            if on_result:
                on_result(res)
    _attach_ratios(workloads, results)
    cores = os.cpu_count() or 1
    return {
        "schema": "scorecard/run/2",
        "timestamp": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "build": fingerprint.build(),
        "machine": fingerprint.machine(),
        "toolchain": fingerprint.toolchain(),
        "env": fingerprint.knobs(),
        "python": fingerprint.python() if any(getattr(w, "lang", "") == "py" for w in workloads) else None,
        "flags": " ".join(fingerprint.release_flags()),
        "pinned": bool(ctx.pin_prefix),
        "load1": started,
        "loaded": bool(started is not None and started > 0.5 * cores),
        "results": results,
    }


def _attach_ratios(workloads, results):
    """A workload may name others it is read against. `compare` gives a ratio (this result
    over that one: `vs C++`, `Value vs raw`), a number that travels between machines.
    `subtract` gives a difference (this result minus that one: a call's cost over the loop
    that carries it). Both are within one mode. `versus` is for a twin in another language:
    how many times LONGER the twin takes (that result over this one, by time only), so a
    number above 1 reads "times faster than"."""
    by = {(r["workload"], r["mode"]): r for r in results}
    for w in workloads:
        for mode in w.modes:
            a = by.get((w.name, mode))
            if not a or a.get("value") is None:
                continue
            for label, other in (w.compare or {}).items():
                b = by.get((other, mode))
                if b and b.get("value") and a.get("unit") == b.get("unit"):
                    a.setdefault("ratios", {})[label] = a["value"] / b["value"]
                    limit = (getattr(w, "targets", None) or {}).get(label)
                    if limit is not None:
                        a.setdefault("targets", {})[label] = limit
            for label, other in (getattr(w, "subtract", None) or {}).items():
                b = by.get((other, mode))
                if b and b.get("value") is not None and a.get("unit") == b.get("unit"):
                    a.setdefault("deltas", {})[label] = a["value"] - b["value"]
            for label, other in (getattr(w, "versus", None) or {}).items():
                b = by.get((other, mode))
                if mode == "wall" and b and b.get("value") and a["value"] > 0 and b["value"] > 0 \
                        and a.get("unit") == b.get("unit"):
                    a.setdefault("versus", {})[label] = {"times": b["value"] / a["value"], "other": other,
                                                         "other_value": b["value"]}
