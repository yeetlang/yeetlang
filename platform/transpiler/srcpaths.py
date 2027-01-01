"""srcpaths.py — how a source path is written into what a build produces.

Output determinism (C06.1): the same project built at `/home/alice/proj` and at
`/home/bob/work/proj` must produce byte-identical generated C++ and a
byte-identical binary. So no output may carry the absolute location of the
project, of the toolchain, or of the directory the build was started from. This
module is the one place that decides what a path looks like in an output, and
how to get back from that spelling to the file on this machine. Rust's
`--remap-path-prefix` and Go's `-trimpath` are the same idea.

Three spellings of one file:

  real    /home/alice/proj/src/Worker.yeet — where it is on this machine. Never
          written to an output.
  shown   src/Worker.yeet — project-root-relative, `/`-separated. What generated
          C++ comments (`// yeetfile:`), crash frames and the signal installer
          carry, in every build mode.
  debug   /yeet-project/src/Worker.yeet — what `#line` directives, and so the
          binary's debug info, carry. A debugger wants an absolute path it can
          map; a relative one would be resolved against the compiler's working
          directory, which is not the project root. The debugger maps the fixed
          prefix back to the real root (see source_map()).

Where a file is decides its spelling:

  under an explicit remap FROM   TO + the rest (`--remap-path-prefix FROM=TO`);
                                 the longest FROM wins, and it wins over the rest
  under the project root         relative to it
  under the platform (toolchain) `yeet-platform/…` (Testing.yeet under `yeet test`)
  anywhere else                  relative to the nearest ancestor holding a
                                 yeet.json, else the bare file name. Such a file
                                 cannot be relocated, so its debug spelling stays
                                 its real path.

One SourcePaths serves one build. The driver installs it with set_current(); with
none installed, current() is a root-less instance whose shown() is the "anywhere
else" rule — exactly what a bare CppCodeGen (the unit tests) has always done.
"""

import os

PROJECT_PREFIX = "/yeet-project"       # the project root, in debug info
PLATFORM_PREFIX = "/yeet-platform"     # the toolchain (platform tree or SDK), in debug info
BUILD_PREFIX = "/yeet-build"           # where the generated C++ was compiled, in debug info
PLATFORM_SHOWN = "yeet-platform"       # a platform file, in comments and frames


class RemapError(ValueError):
    """A `--remap-path-prefix` value that is not FROM=TO."""


def parse_remap(text: str):
    """`FROM=TO` → (absolute FROM, TO). TO may be empty: paths under FROM are then
    written relative to it (what `--path-root FROM` would mean)."""
    if "=" not in (text or ""):
        raise RemapError(f"--remap-path-prefix takes FROM=TO, got '{text}'")
    frm, to = text.split("=", 1)
    if not frm:
        raise RemapError(f"--remap-path-prefix needs a FROM directory before the '=', got '{text}'")
    return os.path.abspath(frm), to.replace("\\", "/").rstrip("/")


def _posix(p: str) -> str:
    return p.replace("\\", "/")


def _under(path: str, root: str):
    """`path` relative to `root`, `/`-separated — or None when it is not inside it."""
    if not root:
        return None
    try:
        rel = os.path.relpath(path, root)
    except ValueError:                      # another drive (Windows)
        return None
    if rel == os.pardir or rel.startswith(os.pardir + os.sep) or os.path.isabs(rel):
        return None
    return _posix(rel)


def _join(prefix: str, rel: str) -> str:
    if rel in ("", "."):
        return prefix or "."
    return f"{prefix}/{rel}" if prefix else rel


class SourcePaths:
    def __init__(self, project_root: str = None, platform_dir: str = None, remaps=()):
        self.project_root = os.path.abspath(project_root) if project_root else None
        self.platform_dir = os.path.abspath(platform_dir) if platform_dir else None
        # Longest FROM first, so the most specific remap wins.
        self.remaps = sorted(((os.path.abspath(f), t) for f, t in (remaps or ())),
                             key=lambda ft: -len(ft[0]))
        self._shown = {}          # real → shown
        self._real = {}           # shown → real (the first file to claim a spelling keeps it)

    # ── real → shown ────────────────────────────────────────────────────────
    def shown(self, path) -> str:
        """The spelling of `path` in generated comments, frames and messages."""
        if not path:
            return path or ""
        path = str(path)
        hit = self._shown.get(path)
        if hit is not None:
            return hit
        try:
            out = self._compute_shown(path)
        except Exception:
            out = os.path.basename(path)
        self._shown[path] = out
        self._real.setdefault(out, os.path.abspath(path))
        return out

    def _compute_shown(self, path: str) -> str:
        ap = os.path.abspath(path)
        for frm, to in self.remaps:
            rel = _under(ap, frm)
            if rel is not None:
                return _join(to, rel)
        rel = _under(ap, self.project_root)
        if rel is not None:
            return rel
        rel = _under(ap, self.platform_dir)
        if rel is not None:
            return _join(PLATFORM_SHOWN, rel)
        # Outside everything this build knows: relative to the nearest project
        #else just the name — never the absolute path.
        d = os.path.dirname(ap)
        while True:
            if os.path.exists(os.path.join(d, "yeet.json")):
                return _posix(os.path.relpath(ap, d))
            parent = os.path.dirname(d)
            if parent == d:
                return os.path.basename(ap)
            d = parent

    # ── shown / debug → real ────────────────────────────────────────────────
    def real(self, spelled) -> str:
        """The file on this machine that `spelled` (a shown or debug spelling, or a
        real path) names. A spelling this build did not produce and cannot place
        is returned as given."""
        if not spelled:
            return spelled or ""
        spelled = str(spelled)
        hit = self._real.get(spelled)
        if hit is not None:
            return hit
        s = _posix(spelled)
        for prefix, root in ((PROJECT_PREFIX, self.project_root), (PLATFORM_PREFIX, self.platform_dir),
                             (PLATFORM_SHOWN, self.platform_dir)):
            if root and s.startswith(prefix + "/"):
                return os.path.join(root, *s[len(prefix) + 1:].split("/"))
        for frm, to in self.remaps:
            if to and (s == to or s.startswith(to + "/")):
                return os.path.join(frm, *[p for p in s[len(to):].split("/") if p])
        if os.path.isabs(spelled):
            return spelled
        for frm, to in self.remaps:
            if not to:
                cand = os.path.join(frm, *s.split("/"))
                if os.path.exists(cand):
                    return cand
        if self.project_root:
            return os.path.join(self.project_root, *s.split("/"))
        return spelled

    # ── real / shown → debug ────────────────────────────────────────────────
    def debug(self, path) -> str:
        """The spelling of `path` (a real path or a shown spelling) in a `#line`
        directive: absolute, and the same wherever the project and toolchain are."""
        if not path:
            return path or ""
        ap = os.path.abspath(self.real(path))
        for frm, to in self.remaps:
            rel = _under(ap, frm)
            if rel is not None:
                out = _join(to, rel)
                return out if out.startswith("/") else _join(PROJECT_PREFIX, out)
        rel = _under(ap, self.project_root)
        if rel is not None:
            return _join(PROJECT_PREFIX, rel)
        rel = _under(ap, self.platform_dir)
        if rel is not None:
            return _join(PLATFORM_PREFIX, rel)
        return _posix(ap)

    # ── what the compiler and the debugger are told ─────────────────────────
    def prefix_maps(self, extra=(), exact=()):
        """[(real directory, replacement)] for the C++ compiler's debug info and
        `__FILE__`: the project root, the platform, and the caller's `extra`
        directories (a build directory, an SDK) and `exact` names. Shortest FROM first — GCC tries the
        LAST option first, so the most specific directory wins."""
        pairs = {}
        if self.platform_dir:
            pairs[self.platform_dir] = PLATFORM_PREFIX
        if self.project_root:
            pairs[self.project_root] = PROJECT_PREFIX
        for frm, to in self.remaps:
            pairs[frm] = to if to.startswith("/") else _join(PROJECT_PREFIX, to)
        for frm, to in extra or ():
            if frm:
                pairs[os.path.abspath(frm)] = to
        # The compiler may know a directory by its resolved name (a symlinked
        # /tmp, a linked checkout): map that spelling the same way.
        for frm, to in list(pairs.items()):
            try:
                resolved = os.path.realpath(frm)
            except OSError:
                continue
            pairs.setdefault(resolved, to)
        # `exact` pairs name one thing only (a file, a private link to the working
        # directory): they are never widened to what they resolve to.
        for frm, to in exact or ():
            if frm:
                pairs[frm] = to
        return sorted(pairs.items(), key=lambda ft: (len(ft[0]), ft[0]))

    def source_map(self):
        """[[prefix in the debug info, directory on this machine]] — what a debugger
        needs to open the sources and to bind a breakpoint given by real path."""
        out = []
        if self.project_root:
            out.append([PROJECT_PREFIX, self.project_root])
        if self.platform_dir:
            out.append([PLATFORM_PREFIX, self.platform_dir])
        return out


_current = None
_default = SourcePaths()


def set_current(paths):
    """Install the SourcePaths of the build this process is running (None: none)."""
    global _current
    _current = paths


def current() -> SourcePaths:
    return _current if _current is not None else _default


def gxx_prefix_flags(pairs):
    """Compiler flags for prefix_maps() pairs: debug info and `__FILE__` both."""
    flags = []
    for frm, to in pairs:
        flags.append(f"-fdebug-prefix-map={frm}={to}")
        flags.append(f"-fmacro-prefix-map={frm}={to}")
    return flags
