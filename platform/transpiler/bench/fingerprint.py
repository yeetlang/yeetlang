# SPDX-License-Identifier: GPL-3.0-or-later
"""What a number was measured on.

Three fingerprints, each keying a different store:

    machine    {arch, cpu, cores}             keys the per-machine wall-clock baselines
    toolchain  {arch, g++, libc}              keys the checked-in instruction-count baselines
    build      {platform version, commit}     names the build a run scored

Instruction counts are deterministic for one binary, but the binary depends on the compiler
and the C library (and glibc picks string routines per CPU), so an icount baseline is only
comparable under the same toolchain. That is why the toolchain is a key and not a note.
"""
import os
import platform
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TRANSPILER_DIR = os.path.dirname(HERE)
PLATFORM_DIR = os.path.dirname(TRANSPILER_DIR)
REPO_DIR = os.path.dirname(PLATFORM_DIR)


def _out(cmd):
    """First line of a command's stdout, or '' when it cannot be run."""
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=20)
        return (r.stdout or "").strip().splitlines()[0].strip() if r.returncode == 0 and r.stdout.strip() else ""
    except (OSError, subprocess.SubprocessError):
        return ""


def _slug(s):
    return re.sub(r"[^A-Za-z0-9.]+", "-", s).strip("-").lower()


def cpu_model():
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                if line.lower().startswith(("model name", "hardware", "cpu model")):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or "unknown"


def machine():
    m = {"arch": platform.machine(), "cpu": cpu_model(), "cores": os.cpu_count() or 1}
    m["key"] = _slug(f"{m['arch']}-{m['cpu']}-{m['cores']}c")
    return m


def toolchain():
    gxx = _out(["g++", "-dumpfullversion"]) or "unknown"
    lib, ver = platform.libc_ver()
    libc = f"{lib or 'libc'}{ver}" if (lib or ver) else "unknown"
    vg = _out(["valgrind", "--version"])
    t = {"arch": platform.machine(), "gxx": gxx, "libc": libc, "valgrind": vg or None}
    t["key"] = _slug(f"{t['arch']}-gcc{gxx}-{libc}")
    return t


def build():
    version = ""
    try:
        with open(os.path.join(PLATFORM_DIR, "version.txt")) as f:
            version = f.read().strip()
    except OSError:
        pass
    commit = _out(["git", "-C", REPO_DIR, "rev-parse", "--short", "HEAD"]) or None
    return {"version": version or "unknown", "commit": commit}


def python_exe():
    """The interpreter the Python twins run under: the one running the Scorecard, unless
    YEET_BENCH_PYTHON names another."""
    return os.environ.get("YEET_BENCH_PYTHON") or sys.executable


def python():
    """What that interpreter is, for the run record: the twins' numbers belong to it."""
    exe = python_exe()
    desc = _out([exe, "-I", "-c",
                 "import platform, sys\n"
                 "gil = getattr(sys, '_is_gil_enabled', lambda: True)()\n"
                 "print(platform.python_implementation(), platform.python_version()"
                 " + ('' if gil else ' free-threaded'))"])
    return {"exe": exe, "version": desc or "unknown"}


def release_flags():
    """The exact flag set `yeetc build --release` compiles with; C++ baselines use the same."""
    try:
        from transpiler.codegen_core import HARDEN_COMPILE_FLAGS, HARDEN_COMPILE_FLAGS_RELEASE
    except ImportError:
        from codegen_core import HARDEN_COMPILE_FLAGS, HARDEN_COMPILE_FLAGS_RELEASE
    return ["-std=c++17", "-fwrapv"] + list(HARDEN_COMPILE_FLAGS) + ["-O2"] + list(HARDEN_COMPILE_FLAGS_RELEASE)


def link_flags():
    try:
        from transpiler.codegen_core import HARDEN_LINK_FLAGS
    except ImportError:
        from codegen_core import HARDEN_LINK_FLAGS
    return list(HARDEN_LINK_FLAGS)


# Runtime knobs a caller may set to shape a run; passed through to the workload and recorded.
RUNTIME_KNOBS = ("YEET_LANES", "YEET_SPIN_US", "YEET_LANE_STATS", "YEET_HASH_SEED")

# The runtime keys its Map/Set string hash with a per-process random seed (HashDoS hardening),
# so a program that uses a Map executes a slightly different number of instructions on every
# run (the native lexer: ±1%). A fixed seed makes the count repeat exactly. It is one sample
# of the seed, held constant so that builds are compared like for like.
DEFAULT_HASH_SEED = "1"


def knobs():
    out = {k: os.environ[k] for k in RUNTIME_KNOBS if k in os.environ}
    out.setdefault("YEET_HASH_SEED", DEFAULT_HASH_SEED)
    return out
