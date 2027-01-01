"""
frontend_bins.py — where the transpiler finds its native front-ends (yeet-platform commands
spec, Tools).

The lexer, parser and ownership checker each have a native build (from yeet_lexer/,
yeet_parser/, yeet_ownership/) and a Python twin that always matches the source. A native
binary is used only when it is known to match the source it was built from:

  1. YEET_LEXER_BIN / YEET_PARSER_BIN / YEET_OWNERSHIP_BIN, when set: that path, as given
     (a path that is not a file means "use Python").
  2. The active SDK's bin/<binary> (the configured sdk_dir, else ~/.config/yeet/sdk), when the
     fingerprint recorded beside it (<binary>.source) is the fingerprint of its source in this
     tree now. `yeet-platform build tools` writes the record; `install` copies both.
  3. Otherwise none: the Python front-end.

Nothing builds a front-end in the tree any more, and nothing rebuilds one before a test run:
a binary older than its source is simply not used, so that run uses the Python front-end.
"""

import hashlib
import os
from pathlib import Path

_HERE = Path(__file__).resolve().parent

# name -> (source directory under transpiler/, binary name, override variable)
FRONTENDS = {
    "lexer":     ("yeet_lexer",     "lexer_app",     "YEET_LEXER_BIN"),
    "parser":    ("yeet_parser",    "parser_app",    "YEET_PARSER_BIN"),
    "ownership": ("yeet_ownership", "ownership_app", "YEET_OWNERSHIP_BIN"),
}
SOURCE_SUFFIX = ".source"
_EXCLUDE_DIRS = {"__pycache__", "build", "tests", "interfaces", ".git"}
_SOURCE_EXTS = {".yeet", ".json"}
_cache = {}


def source_fingerprint(name: str) -> str:
    """md5 over the front-end's own sources (its .yeet and .json files, by relative path):
    what a native binary of it must have been built from to be used."""
    if name in _cache:
        return _cache[name]
    src = _HERE / FRONTENDS[name][0]
    h = hashlib.md5(name.encode("utf-8") + b"\0")
    files = []
    for dirpath, dirnames, filenames in os.walk(src):
        dirnames[:] = sorted(d for d in dirnames if d not in _EXCLUDE_DIRS)
        for fname in filenames:
            if os.path.splitext(fname)[1].lower() in _SOURCE_EXTS:
                full = os.path.join(dirpath, fname)
                files.append((os.path.relpath(full, src).replace(os.sep, "/"), full))
    for rel, full in sorted(files):
        h.update(rel.encode("utf-8") + b"\0")
        try:
            with open(full, "rb") as f:
                h.update(f.read())
        except OSError:
            continue
    _cache[name] = h.hexdigest()
    return _cache[name]


def active_sdk_dir() -> str:
    xdg = os.environ.get("XDG_CONFIG_HOME", "")
    base = os.path.join(xdg if xdg else os.path.join(os.path.expanduser("~"), ".config"), "yeet")
    try:
        with open(os.path.join(base, "config")) as f:
            for line in f:
                if line.startswith("sdk_dir="):
                    value = line[len("sdk_dir="):].strip()
                    if value:
                        return value
    except OSError:
        pass
    return os.path.join(base, "sdk")


def is_current(binary, name: str) -> bool:
    """Does the record beside `binary` say it was built from this tree's source of `name`?"""
    try:
        with open(str(binary) + SOURCE_SUFFIX) as f:
            return f.read().strip() == source_fingerprint(name)
    except OSError:
        return False


def native_bin(name: str):
    """The native front-end binary to use for `name`, or None (use Python)."""
    _sub, binary, var = FRONTENDS[name]
    override = os.environ.get(var)
    if override:
        p = Path(override)
        return p if p.is_file() and os.access(p, os.X_OK) else None
    p = Path(active_sdk_dir()) / "bin" / binary
    if p.is_file() and os.access(p, os.X_OK) and is_current(p, name):
        return p
    return None


def write_record(binary, name: str) -> None:
    """Record, beside a freshly built binary, the source fingerprint it was built from."""
    with open(str(binary) + SOURCE_SUFFIX, "w") as f:
        f.write(source_fingerprint(name) + "\n")
