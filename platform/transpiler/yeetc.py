#!/usr/bin/env python3
"""
yeetc — The Yeet Language Transpiler

Usage:
    python3 yeetc.py <input.yeet> [-o output.cpp]
    python3 yeetc.py <input.yeet> --run
    python3 yeetc.py <input.yeet> --tokens
    python3 yeetc.py <input.yeet> --ast
"""

import sys
import os
import re
import time
import argparse
import subprocess
import tempfile
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from transpiler.lexer import Lexer, LexerError
from transpiler.parser import Parser, ParseError, echo_token as _echo_token
from transpiler.codegen import CppCodeGen, CodeGenError
from transpiler.ast_nodes import Program
from transpiler import field_names, line_directives, modpaths, platform_dirs, qualify, srcpaths
from transpiler.codegen_core import HARDEN_COMPILE_FLAGS, HARDEN_COMPILE_FLAGS_RELEASE, HARDEN_LINK_FLAGS

# ─────────────────────────────────────────────────────────────────────────────
# Terminal colours
# ─────────────────────────────────────────────────────────────────────────────

def _supports_colour():
    # Respect NO_COLOR convention (https://no-color.org) — always honoured.
    if os.environ.get('NO_COLOR'):
        return False
    # Respect FORCE_COLOR convention — useful in CI or when stderr is piped.
    if os.environ.get('FORCE_COLOR'):
        return True
    # Direct terminal invocation — the normal case.
    if hasattr(sys.stderr, 'isatty') and sys.stderr.isatty():
        return True
    # When yeetc is invoked as a subprocess by the yeet binary, stderr is a
    # pipe and isatty() returns False even though output ultimately reaches a
    # terminal. TERM is inherited through subprocess chains — if it's set and
    # non-trivial the user is in a colour-capable session.
    term = os.environ.get('TERM', '')
    return bool(term) and term not in ('dumb', 'unknown')

USE_COLOUR = _supports_colour()

def _animate_spinner():
    """Whether to draw the in-place (carriage-return) spinner.

    This is deliberately stricter than _supports_colour(): the spinner overwrites a
    single line with '\\r', which only works on a real interactive terminal. When yeetc
    runs as a subprocess of the gate its stderr is a pipe — and with several builds in
    parallel those pipes are muxed line by line — so a redraw can't overwrite anything
    and every frame lands as its own line. In that case we fall back to one static line.
    Colour (USE_COLOUR) is unaffected; only the animation is gated here.
    """
    if os.environ.get('NO_COLOR') or os.environ.get('YEET_NO_SPINNER'):
        return False
    return hasattr(sys.stderr, 'isatty') and sys.stderr.isatty()

def _c(code, text):
    return f"\033[{code}m{text}\033[0m" if USE_COLOUR else text

def red(t):     return _c("1;31", t)
def yellow(t):  return _c("1;33", t)
def cyan(t):    return _c("1;36", t)
def bold(t):    return _c("1", t)
def dim(t):     return _c("2", t)
def green(t):   return _c("1;32", t)

def _curl_link_flag():
    """Return the right linker flag to link libcurl, without slow recursive glob."""
    import shutil, glob as _glob
    # Best case: curl-config or the .so symlink exist (full dev package installed)
    if shutil.which("curl-config"):
        return "-lcurl"
    # Check common non-recursive paths for the unversioned symlink
    common = [
        "/usr/lib/libcurl.so",
        "/usr/lib/x86_64-linux-gnu/libcurl.so",
        "/usr/lib/aarch64-linux-gnu/libcurl.so",
        "/usr/local/lib/libcurl.so",
    ]
    for p in common:
        if os.path.exists(p):
            return "-lcurl"
    # Fall back to versioned .so — check specific dirs, no recursive walk
    dirs = ["/usr/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
            "/usr/lib", "/usr/local/lib"]
    for d in dirs:
        hits = _glob.glob(f"{d}/libcurl.so.[0-9]*")
        if hits:
            return sorted(hits)[-1]   # highest version
    return "-lcurl"  # let the linker give the error

def _run_with_spinner(cmd, message, env=None):
    """Run a subprocess, showing a spinner + elapsed time on stderr. Returns (result, elapsed)."""
    import threading, time, itertools
    result_box = [None]
    start = time.time()

    def worker():
        result_box[0] = subprocess.run(cmd, capture_output=True, text=True, env=env)

    t = threading.Thread(target=worker, daemon=True)
    t.start()

    frames = ["⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"]
    spinner = itertools.cycle(frames)
    if not _animate_spinner():
        # Not a real terminal (e.g. a gate subprocess with piped stderr): print the
        # message once instead of animating, so parallel builds don't spam frame-per-line.
        sys.stderr.write(message + "\n")
        sys.stderr.flush()
        t.join()
        elapsed = time.time() - start
        return result_box[0], elapsed

    while t.is_alive():
        elapsed = time.time() - start
        frame = next(spinner)
        sys.stderr.write(f"\r{frame} {message[2:]}  {elapsed:.1f}s ")
        sys.stderr.flush()
        time.sleep(0.1)

    elapsed = time.time() - start
    sys.stderr.write(f"\r{' ' * (len(message) + 12)}\r")
    sys.stderr.flush()
    return result_box[0], elapsed


# ─────────────────────────────────────────────────────────────────────────────
# Config — ~/.config/yeet/config  (XDG-style, respects XDG_CONFIG_HOME)
# ─────────────────────────────────────────────────────────────────────────────

def _yeet_config_dir() -> str:
    xdg = os.environ.get("XDG_CONFIG_HOME", "")
    base = xdg if xdg else os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "yeet")


def _sdk_has_libs(sdk_dir: str) -> bool:
    """Whether `sdk_dir` holds a built SDK: at least one library in its lib/."""
    import glob
    return bool(sdk_dir) and os.path.isdir(os.path.join(sdk_dir, "lib")) \
        and bool(glob.glob(os.path.join(sdk_dir, "lib", "*.a")))


def _load_sdk_path() -> str | None:
    """Return the SDK to link programs against, or None to build monolithically
    (compile the stdlib sources into the program).

    Resolution order:
      1. YEET_SDK_OVERRIDE=<dir> — use that SDK, built or not: a built one is
         returned, an unbuilt one yields None (never the installed SDK). The
         build-platform gate sets it to the scratch SDK it builds from the
         sources under test, so its phases link those sources instead of
         recompiling them per program (COMPILE_REUSE W2). It wins over
         YEET_NO_SDK, whose purpose — don't link the *installed* SDK — the
         scratch SDK already serves, and over the config file.
      2. YEET_NO_SDK=1 — None (monolithic against the current platform-module
         sources); what the gate sets when it has no scratch SDK.
      3. ~/.config/yeet/config's sdk_dir, if that directory holds at least one
         built library (.a) — so a partially-configured SDK doesn't break the
         monolithic fallback.
    """
    override = os.environ.get("YEET_SDK_OVERRIDE", "").strip()
    if override:
        return override if _sdk_has_libs(override) else None
    if os.environ.get("YEET_NO_SDK") == "1":
        return None
    config_path = os.path.join(_yeet_config_dir(), "config")
    if not os.path.exists(config_path):
        return None
    with open(config_path, 'r') as f:
        for line in f:
            if line.startswith("sdk_dir="):
                path = line[len("sdk_dir="):].strip()
                if not path:
                    return None
                # Verify the SDK is actually built — must have at least one .a
                lib_dir = os.path.join(path, "lib")
                if os.path.isdir(lib_dir):
                    import glob
                    if glob.glob(os.path.join(lib_dir, "*.a")):
                        return path
                return None
    return None


def _resolve_refs(data: dict) -> dict:
    """Resolve %field% references in yeet.json values.

    Only top-level scalar fields are eligible as reference sources.
    Any string value anywhere in the dict (including nested dicts) that
    contains %fieldname% has it replaced with the top-level scalar value
    for that field.  References to unknown fields are left as-is.

    Example:
        { "version": "1.2.0", "build": { "VERSION": "%version%" } }
        → { "version": "1.2.0", "build": { "VERSION": "1.2.0" } }
    """
    import re as _re

    # Build lookup from top-level scalar fields only
    scalars = {k: str(v) for k, v in data.items()
               if isinstance(v, (str, int, float, bool)) and not k.startswith('_')}

    def _resolve(value):
        if not isinstance(value, str):
            return value
        def _replace(m):
            key = m.group(1)
            return scalars.get(key, m.group(0))  # leave unknown refs as-is
        return _re.sub(r'%(\w+)%', _replace, value)

    def _walk(node):
        if isinstance(node, dict):
            return {k: _walk(v) for k, v in node.items()}
        if isinstance(node, list):
            return [_walk(i) for i in node]
        return _resolve(node)

    return _walk(data)


def _load_project(start_dir: str = '.') -> dict:
    """Find and parse yeet.json, searching upward from start_dir.

    Returns a dict with project config, or defaults if no file found.
    Always returns a valid dict — missing fields get sensible defaults.
    """
    import json as _json

    defaults = {
        'name':         os.path.basename(os.path.abspath(start_dir)),
        'namespace':    '',
        'version':      '0.1.0',
        'src':          'src',
        'tests':        'tests',
        'entry':        None,
        # the wads the project depends on live under "wad": {"dependencies": {…}}
        # (field_names; design v0.1 step P3b) — read by the CLI's wad commands
        '_project_root': os.path.abspath(start_dir),
        '_project_file': None,
    }

    # Search upward for yeet.json
    search = os.path.abspath(start_dir)
    for _ in range(8):  # limit upward search depth
        candidate = os.path.join(search, 'yeet.json')
        if os.path.exists(candidate):
            try:
                with open(candidate) as f:
                    data = _json.load(f)
            except Exception as e:
                print(dim(f"  Warning: could not parse {candidate}: {e}"),
                      file=sys.stderr)
                break
            # A top-level `dependencies` is the old spelling of `wad.dependencies`
            # (a hard rename, design v0.1 step P3b): refused with the pointer.
            legacy = field_names.project_pointer(data, os.path.relpath(candidate))
            if legacy:
                print(red(f"\n  Error: {legacy}\n"), file=sys.stderr)
                sys.exit(1)
            result = dict(defaults)
            result.update(_resolve_refs(data))
            result['_project_root'] = search
            result['_project_file'] = candidate
            return result
        parent = os.path.dirname(search)
        if parent == search:
            break
        search = parent

    return defaults


# ─────────────────────────────────────────────────────────────────────────────
# Package manager
# ─────────────────────────────────────────────────────────────────────────────

_LOCK_FILE    = "yeet.lock"
_PROJECT_FILE = "yeet.json"

# The one reserved package author: `Yeet.` namespaces belong to first-party
# code (Yeet.Core, Yeet.Foundation.*). Replaces the old hand-kept list of stdlib
# module names, which drifted from the manifests.
_RESERVED_AUTHOR = 'Yeet'


def _validate_namespace(namespace: str):
    if '.' not in namespace:
        print(red(f"\n  Error: '{namespace}' needs a dot-separator (e.g. Alice.Charts).\n"
                  f"  Bare names are reserved for Yeet stdlib modules.\n"), file=sys.stderr)
        sys.exit(1)
    bad = modpaths.bad_segments(namespace)
    if bad:
        print(red(f"\n  Error: '{namespace}': '{bad[0]}' is not a capitalised identifier.\n"
                  f"  Every segment of a wad namespace is one (e.g. Alice.Charts): it is also\n"
                  f"  the wad's C++ namespace.\n"), file=sys.stderr)
        sys.exit(1)
    top = namespace.split('.')[0]
    if top == _RESERVED_AUTHOR:
        print(red(f"\n  Error: '{top}.' namespaces are reserved for first-party Yeet packages.\n"),
              file=sys.stderr)
        sys.exit(1)


# `yeet publish` moved into the CLI (cli/src/CmdPublish.yeet) and now means
# "publish this project to a git repository", interactively. The old
# tarball-bundling publish was retired along with the package-registry design
# it belonged to — imports target a git repo + commit, so there is nothing for
# a tarball to feed — and the driver no longer has a publish subcommand.


# ─────────────────────────────────────────────────────────────────────────────
# Pretty error printer
# ─────────────────────────────────────────────────────────────────────────────

def white(t):    return _c("97", t)

# ── Source snippet renderer ────────────────────────────────────────────────────

def _source_snippet(source_lines, line, col, context=2, token_len=1, severity="error"):
    """
    Render a source snippet with:
      - dim context lines above/below
      - bold highlighted error line
      - squiggly ^^^ underline under the token
      - adaptive gutter width
    """
    out = []
    total = len(source_lines)
    start = max(1, line - context)
    end   = min(total, line + context)
    width = len(str(end))
    sep   = dim("│")
    underline_fn = red if severity == "error" else yellow

    for ln in range(start, end + 1):
        src = source_lines[ln - 1].rstrip('\n')
        gutter_num = f"{ln:>{width}}"

        if ln == line:
            gutter = bold(cyan(gutter_num)) + " " + sep + " "
            out.append(gutter + bold(src))
            col_idx   = max(0, col - 1)
            span      = max(1, min(token_len, max(1, len(src) - col_idx)))
            spaces    = " " * (len(gutter_num) + 1 + 2 + col_idx)
            out.append(spaces + underline_fn("^" * span))
        else:
            gutter = dim(gutter_num) + " " + sep + " "
            out.append(dim(gutter + src))

    return out


# ── Error banner ───────────────────────────────────────────────────────────────

# The project root the current command is working in (set by the build / check /
# emit drivers once _load_project has found yeet.json). Error panels show file
# paths relative to it, so two same-named files in different folders can be told
# apart wherever the build was launched (diagnostics handoff §9a / §2b).
_DISPLAY_ROOT = None


def _display_path(filename):
    """How an error panel names a file: relative to the project root when the file
    is under it, else relative to the cwd when that is a plain descent, else as
    given. Never just the basename — `UITree.yeet` cannot say which UITree.yeet."""
    if not filename or not os.path.isabs(filename):
        return filename or ""
    root = _DISPLAY_ROOT
    if root:
        try:
            rel = os.path.relpath(filename, root)
            if not rel.startswith(".."):
                return rel
        except ValueError:
            pass
    try:
        rel = os.path.relpath(filename)
        if not rel.startswith(".."):
            return rel
    except ValueError:
        pass
    return filename


def _error_banner(kind, filename, line, col, index=None, total=None):
    badge_map = {
        "error":         red("error"),
        "warning":       yellow("warning"),
        "compile error": red("compile error"),
        "runtime error": red("runtime error"),
        "lexer error":   red("lexer error"),
        "parse error":   red("parse error"),
    }
    badge    = badge_map.get(kind.lower(), red(kind))
    loc_part = bold(_display_path(filename))
    if line:
        loc_part += dim(f"  line {line}")
        if col and col > 1:
            loc_part += dim(f", col {col}")
    counter  = dim(f"  ({index} of {total})") if (index and total and total > 1) else ""
    bar      = dim("─" * 2)
    return f"\n  {dim('╭')}{bar} {badge}  {loc_part}{counter}  {bar}{dim('╮')}"


def _error_footer():
    return dim("  ╰" + "─" * 50 + "╯")


# ── Main pretty error printer ──────────────────────────────────────────────────

# ── `check --json` ─────────────────────────────────────────────────────────
# While `check --json` runs, every diagnostic is recorded here instead of printed: print_error's
# panels, the build's warnings, and the codegen's warnings and notes (CppCodeGen.diagnostic_sink
# is the same list). cmd_check turns the list into the JSON on stdout. None otherwise.
_DIAG_SINK = None
_ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")


def _diag_file(filename):
    """An absolute path for a diagnostic's file: a panel names a file relative to the project
    root (or the cwd), so resolve it against those."""
    if not filename:
        return ""
    if os.path.isabs(filename):
        return filename
    for base in ([_DISPLAY_ROOT] if _DISPLAY_ROOT else []) + [os.getcwd()]:
        cand = os.path.join(base, filename)
        if os.path.exists(cand):
            return os.path.abspath(cand)
    return os.path.abspath(filename)


def _diag_record(severity, kind, filename, line, col, message, hint=None, note=None):
    """Record one diagnostic in the `check --json` sink. True when recorded (the caller then
    prints nothing), False when no sink is active."""
    if _DIAG_SINK is None:
        return False
    clean = lambda t: _ANSI_RE.sub("", str(t or "")).strip()
    _DIAG_SINK.append({
        "severity": severity, "kind": kind, "file": _diag_file(filename),
        "line": int(line) if line else 1, "col": int(col) if col else 1,
        "message": clean(message), "hint": clean(hint), "note": clean(note),
    })
    return True


def print_error(kind, filename, source, line, col, message,
                hint=None, note=None, token_len=1,
                index=None, total=None, severity="error"):
    """Print a beautiful, source-annotated error to stderr."""
    _k = kind.lower().replace(" error", "").strip() or "error"
    if _diag_record(severity, "build" if _k == "error" else _k, filename, line, col, message,
                    hint=hint, note=note):
        return
    source_lines = source.splitlines(keepends=True)

    print(_error_banner(kind, filename, line, col, index, total), file=sys.stderr)
    print(file=sys.stderr)

    for snippet_line in _source_snippet(source_lines, line, col,
                                        context=2, token_len=token_len,
                                        severity=severity):
        print("    " + snippet_line, file=sys.stderr)

    print(file=sys.stderr)

    icon = red("  ✖") if severity == "error" else yellow("  ⚠")
    print(f"{icon}  {bold(message)}", file=sys.stderr)

    if hint:
        print(f"  {cyan('→')}  {hint}", file=sys.stderr)
    if note:
        print(f"  {dim('ℹ')}  {dim(note)}", file=sys.stderr)

    print(file=sys.stderr)
    print(_error_footer(), file=sys.stderr)
    print(file=sys.stderr)


def print_runtime_error(message, detail=None, yeet_source=None,
                        yeet_filename=None, yeet_line=None):
    """Print a clean runtime crash error, with optional source snippet."""
    print(_error_banner("runtime error", yeet_filename or "<program>",
                        yeet_line, None), file=sys.stderr)
    print(file=sys.stderr)

    if yeet_source and yeet_line:
        source_lines = yeet_source.splitlines(keepends=True)
        for snippet_line in _source_snippet(source_lines, yeet_line, 1,
                                            context=2, severity="error"):
            print("    " + snippet_line, file=sys.stderr)
        print(file=sys.stderr)

    print(f"  {red('✖')}  {bold(message)}", file=sys.stderr)
    if detail:
        print(f"  {cyan('→')}  {detail}", file=sys.stderr)
    print(file=sys.stderr)
    print(_error_footer(), file=sys.stderr)
    print(file=sys.stderr)


# ── Error message hints ────────────────────────────────────────────────────────

PARSE_HINTS = [
    (r"Expected SEMICOLON",
        "Did you forget a semicolon at the end of the previous statement?"),
    (r"Expected RBRACKET",
        "Did you forget to close a message send with ']'?"),
    (r"Expected LBRACE",
        "Expected an opening '{' here."),
    (r"Expected RBRACE",
        "Did you forget to close a block with '}'?"),
    (r"Expected LPAREN",
        "Expected '(' — check your method signature or condition."),
    (r"Expected RPAREN",
        "Did you forget to close a '(' parenthesis?"),
    (r"Unexpected token in expression",
        "This doesn't look like the start of an expression. Check for a missing operator or typo."),
    (r"Expected top-level declaration",
        "Only class, enum, protocol, extend, and import are allowed at the top level. Did you forget to wrap your code in a class?"),
    (r"struct",
        "Yeet doesn't have structs — use a class instead."),
    (r"finally",
        "Yeet doesn't have 'finally' — use guard cleanup blocks or ARC for resource management."),
    (r"Expected COLON",
        "Missing ':' — message keyword arguments use the form 'keyword:(Type)name'."),
    (r"Expected (a type name|a class name|an enum name|a protocol name|an exception type)",
        "A type is named here: a class, an enum or a protocol (for example Int, String, Animal)."),
    (r"Expected a namespace name",
        "An import names a namespace and then the types it uses from it: import Yeet.Graphics.UI: Window;"),
    (r"Expected IDENTIFIER",
        "Expected a variable or parameter name here."),
    (r"Expected IN",
        "for-in loops use the form: for item in collection { ... }"),
    (r"Expected RPAREN.*condition",
        "Did you forget to close the condition with ')'?"),
    (r"catch",
        "catch clauses use message-send style: catch:(ExceptionType)e { ... }"),
    (r"Expected LANGLE",
        "Protocol conformance uses angle brackets: class Foo <MyProtocol> { ... }"),
]

def _parse_error_text(e, source):
    """The message and hint for a ParseError, as (message, hint).

    a reserved word used as a name —
    `String until = "x";` — was reported as "Expected SEMICOLON (got until 'until')"
    with the hint "Did you forget a semicolon at the end of the previous
    statement?". The caret was on the right token; the words were about a
    different problem. When the parser wanted a name (or, after a type, the
    statement's end) and found a keyword, say that instead. This sits in the
    driver so the Python and the native parser report it alike.
    """
    tok = getattr(e, 'token', None)
    msg = e.raw_message
    hint = get_parse_hint(e.raw_message)
    if not tok:
        return msg, hint
    word = tok.value if isinstance(tok.value, str) else ""
    if word and word in _reserved_words() and tok.type.name not in ("IDENTIFIER", "STRING"):
        wants_name = msg.startswith("Expected IDENTIFIER")
        if msg.startswith("Expected SEMICOLON"):
            # `Type <keyword>`: the text before the keyword on its line ends in a type.
            lines = (source or "").splitlines()
            before = lines[tok.line - 1][:max(tok.col - 1, 0)] if 0 < tok.line <= len(lines) else ""
            wants_name = re.search(r"(?:^|[\s(,])[A-Za-z_][A-Za-z0-9_.]*(?:#[A-Za-z0-9_.#]+)?\??\s+$", before) is not None
        if wants_name:
            return (f"'{word}' is a reserved word and cannot be used as a name",
                    f"'{word}' is part of the language. Choose another name, for example '{word}Value'.")
    # `if (a and b)`: the word operators of other languages are plain identifiers here.
    # (The hint table used to say the opposite — "Yeet uses 'and' and 'or' instead of
    # '&&' and '||'" — which was never true of this grammar.)
    if tok.type.name == "IDENTIFIER" and word in ("and", "or", "not"):
        hint = ("Yeet writes the logical operators as symbols: "
                + {"and": "'&&' for and", "or": "'||' for or", "not": "'!' for not"}[word] + ".")
    # `counts[w] = 1` — a '[' straight after a name or ')' is a subscript,
    # which Yeet does not have; the parser's "Expected SEMICOLON" and the blanket semicolon
    # hint pointed at the wrong problem.
    if tok.type.name == "LBRACKET":
        lines = (source or "").splitlines()
        before = lines[tok.line - 1][:max(tok.col - 1, 0)] if 0 < tok.line <= len(lines) else ""
        if re.search(r"(?:[A-Za-z0-9_]|\))$", before):
            hint = ("Yeet has no subscript: use [m get:k] / [m set:k to:v] for a Map, "
                    "[xs at:i] / [xs set:i to:v] for an Array")
    got = f"got {tok.type.name.lower().replace('_', ' ')}"
    if tok.value and tok.value not in (tok.type.name,):
        got += f" '{_echo_token(tok.value)}'"
    return f"{msg} ({got})", hint


_RESERVED_WORDS = None

def _reserved_words():
    global _RESERVED_WORDS
    if _RESERVED_WORDS is None:
        try:
            from transpiler.lexer import load_lexer_config
            _RESERVED_WORDS = frozenset(load_lexer_config()["keywords"])
        except Exception:
            _RESERVED_WORDS = frozenset()
    return _RESERVED_WORDS


def get_parse_hint(message):
    for pattern, hint in PARSE_HINTS:
        if re.search(pattern, message, re.IGNORECASE):
            return hint
    return None


# ── Source map: C++ line → Yeet line via // yeet:N markers ────────────────────

YEET_MARKER = re.compile(r'//\s*yeet:(\d+)')

def _build_cpp_to_yeet_map(cpp_source):
    """Build a per-line map: cpp_line_index (0-based) → nearest yeet line above."""
    lines = cpp_source.splitlines()
    result = []
    current = None
    for line in lines:
        m = YEET_MARKER.search(line)
        if m:
            current = int(m.group(1))
        result.append(current)
    return result

YEETFILE_MARKER = re.compile(r'//\s*yeetfile:(.+)')

def _build_cpp_to_file_map(cpp_source):
    """Build a per-line map: cpp_line_index (0-based) → nearest source file above.

    Parallels _build_cpp_to_yeet_map. In a combined build (e.g. `yeet test`
    merges many files into one C++ translation unit) the codegen emits
    `// yeetfile:PATH` at each declaration boundary, so a compile error can be
    attributed to the file its offending class came from rather than always the
    first file. Entries before the first marker are None (caller then falls back
    to the default filename).
    """
    lines = cpp_source.splitlines()
    result = []
    current = None
    for line in lines:
        m = YEETFILE_MARKER.search(line)
        if m:
            current = m.group(1).strip()
        result.append(current)
    return result

def cpp_line_to_yeet_line(cpp_source, cpp_line_number, cpp_to_yeet_map=None):
    """
    Map a 1-based C++ line number to the nearest Yeet line number.
    Scans backward first (normal case), then forward as fallback.
    """
    if cpp_to_yeet_map is None:
        cpp_to_yeet_map = _build_cpp_to_yeet_map(cpp_source)
    idx = min(cpp_line_number - 1, len(cpp_to_yeet_map) - 1)
    for i in range(idx, -1, -1):
        if cpp_to_yeet_map[i] is not None:
            return cpp_to_yeet_map[i]
    for i in range(idx + 1, len(cpp_to_yeet_map)):
        if cpp_to_yeet_map[i] is not None:
            return cpp_to_yeet_map[i]
    return None


# ── C++ type noise cleaner ────────────────────────────────────────────────────

CPP_TYPE_SUBS = [
    (r'std::__cxx11::basic_string<char>',           'String'),
    (r'std::basic_string<char>',                    'String'),
    (r"'std::__cxx11::basic_string<char>'",     "'String'"),
    (r"'std::basic_string<char>'",               "'String'"),
    (r"'std::string'",                           "'String'"),
    (r'\bstd::string\b',                            'String'),
    (r'Yeet::Core::Value',                          'Value'),
    (r'\bint64_t\b',                                'Int'),
    (r'\blong int\b',                               'Int'),
    (r'\bdouble\b',                                 'Float'),
    # The collection and pointer templates nest (Set of shared_ptr of Dog), so they are
    # rewritten by _rewrite_templates, which balances the angle brackets; the `[^>]+`
    # patterns that stood here left a stray `>` behind: 'Set>'.
    (None,                                          None),
    (r'static_cast<[^>]+>\(([^)]+)\)',              r'\1'),
    (r"'const class ([^']+)'",                      r"'\1'"),
    (r"'class ([^']+)'",                            r"'\1'"),
    (r"'struct ([^']+)'",                           r"'\1'"),
    (r'\bconst\s+',                                 ''),
    (r'\bYeetDate\b',                               'Date'),
    (r'\bYeetFile\b',                               'File'),
]

def translate_cpp_type(msg):
    """Clean C++ type noise from a g++ error message."""
    msg = msg.replace('\u2018', "'").replace('\u2019', "'")
    msg = msg.replace('\u201c', '"').replace('\u201d', '"')
    # Strip {aka 'TypeName'} / {aka "TypeName"} suffixes
    msg = re.sub(r"\s*\{aka '[^']*'\}", '', msg)
    msg = re.sub(r'\s*\{aka "[^"]*"\}', '', msg)
    # Strip the modules' namespaces from all type names before other substitutions:
    # a module's namespace is its path (Yeet::Core::, Yeet::Foundation::OS::;
    # imports step 3-5), so a name reads as the Yeet program wrote it. The
    # program's own types are in ::app (an app or script), a wad's path, or
    # ::Yeet::Testing (imports D13, step 3-6c).
    msg = re.sub(r'(?:::)?\bYeet::(?:Core|Testing|[A-Z][A-Za-z0-9]*::[A-Z][A-Za-z0-9]*)::', '', msg)
    msg = re.sub(r'(?:::)?\bapp::(?=[A-Z])', '', msg)
    msg = re.sub(r'(?<![\w:])(?:::)?[A-Z][A-Za-z0-9]*(?:::[A-Z][A-Za-z0-9]*)+::(?=[A-Z])', '', msg)
    # Strip 'did you mean X?' when X is a C++ internal name (contains underscores).
    # g++ suggestions based on C++ member names are always misleading to Yeet users.
    msg = re.sub(r";\s*did you mean '([^']+)'\?",
                 lambda m: "" if '_' in m.group(1) else f"; did you mean '{m.group(1)}'?",
                 msg)
    for pattern, repl in CPP_TYPE_SUBS:
        msg = _rewrite_templates(msg) if pattern is None else re.sub(pattern, repl, msg)
    return msg


_TEMPLATE_RE = re.compile(r'(?<![\w:])(?:::)?(std::vector|std::shared_ptr|std::optional|YeetMap|YeetSet)\s*<')
_TEMPLATE_DROP = ("std::allocator<", "std::hash<", "std::equal_to<", "YeetSeededHash<")


def _split_top(inner):
    """Split a template's argument text at its top-level commas."""
    args, depth, cur = [], 0, ""
    for c in inner:
        if c == "<":
            depth += 1
        elif c == ">":
            depth -= 1
        if c == "," and depth == 0:
            args.append(cur.strip())
            cur = ""
        else:
            cur += c
    if cur.strip():
        args.append(cur.strip())
    return args


def _rewrite_templates(msg):
    """Rewrite the collection and pointer templates in a g++ message into Yeet's spellings,
    balancing the angle brackets so nesting comes out whole: YeetSet<shared_ptr<Dog>> is
    `Set#Dog`, vector<Value> is `Array`, optional<T> is `T?`. Default arguments g++ prints
    (std::allocator<…>) are dropped. Text whose brackets do not balance is left as it is."""
    out, i = [], 0
    while True:
        m = _TEMPLATE_RE.search(msg, i)
        if not m:
            out.append(msg[i:])
            return "".join(out)
        depth, k = 1, m.end()
        while k < len(msg) and depth:
            if msg[k] == "<":
                depth += 1
            elif msg[k] == ">":
                depth -= 1
            elif msg[k] in "'\n":
                break
            k += 1
        if depth:
            out.append(msg[i:m.end()])
            i = m.end()
            continue
        args = [_rewrite_templates(a) for a in _split_top(msg[m.end():k - 1])
                if not a.startswith(_TEMPLATE_DROP)]
        name, first = m.group(1), (args[0] if args else "")
        if name == "std::vector":
            text = "Array" if first in ("", "Value") else f"Array#{first}"
        elif name == "std::shared_ptr":
            text = first
        elif name == "std::optional":
            text = f"{first}?"
        elif name == "YeetMap":
            text = f"Map#{args[1]}" if len(args) > 1 and args[1] != "Value" else "Map"
        else:
            text = "Set" if first in ("", "Value") else f"Set#{first}"
        out.append(msg[i:m.start()] + text)
        i = k


# ── Compile-error hint table ──────────────────────────────────────────────────

COMPILE_HINTS = [
    (r"has no member named '([^']+)'",
        lambda m: f"'{m.group(1)}' is not a method or property on this type. Check the spelling or the receiver type."),
    (r"'([^']+)' is not a member of '([^']+)'",
        lambda m: f"'{m.group(1)}' is not a recognised constructor or class method on '{m.group(2)}'. Check the spelling — it may be missing from the codegen routing."),
    (r"no matching function for call to '([^']+)'",
        lambda m: f"Argument types don't match what '{m.group(1)}' expects. Check the types being passed."),
    (r"no matching function for call",
        lambda m: "Argument types don't match what this method expects. Check the types being passed."),
    (r"is not captured",
        lambda m: "This variable is used inside a closure but wasn't captured. Add it to the capture list: with:<varName>"),
    (r"cannot convert '([^']+)' to '([^']+)'",
        lambda m: f"Type mismatch: got '{translate_cpp_type(m.group(1))}', expected '{translate_cpp_type(m.group(2))}'."),
    (r"cannot initialize a variable of type '([^']+)' with an rvalue of type '([^']+)'",
        lambda m: f"Type mismatch: can't assign '{translate_cpp_type(m.group(2))}' to '{translate_cpp_type(m.group(1))}'."),
    (r"discards qualifiers",
        lambda m: "You're sending a mutating message to a read-only value. If it's a method "
                  "parameter (value types pass by const reference), bind it to a local copy "
                  "first and change that, or pass a class instance when the caller must see the change."),
    (r"was not declared in this scope",
        lambda m: "This name isn't defined here. Check for a typo or a missing declaration."),
    (r"expected (primary-expression|unqualified-id)",
        lambda m: "Something is missing before this point — check for a missing value or closing bracket."),
    (r"use of deleted function",
        lambda m: "This type can't be copied or moved in this context. This may be a compiler bug — please report it."),
    (r"'([^']+)' is not a (class|struct|union)",
        lambda m: f"'{m.group(1)}' is not a type. Did you mean to use it as a value?"),
    (r"non-void function does not return a value|control reaches end of non-void",
        lambda m: "This method promises to return a value but some code paths don't return anything."),
    (r"redefinition of '([^']+)'",
        lambda m: f"'{m.group(1)}' is defined more than once. Check for duplicate declarations."),
    (r"invalid operands to binary expression",
        lambda m: "These two types can't be used with this operator. Check that both sides are the same type."),
    (r"member access into incomplete type '([^']+)'",
        lambda m: f"'{m.group(1)}' is used before it's fully defined. Check the order of your class declarations."),
    (r"no match for 'operator\+'.*Array",
        lambda m: "Type mismatch: join: expects an Array of Strings, but got a plain String — or concat: got an Array instead of a String."),
    (r"no match for 'operator\+'",
        lambda m: "These two values can't be concatenated. Check that both sides are Strings."),
    (r"bad.any.cast|bad_any_cast",
        lambda m: "A typed array element couldn't be cast. Make sure the array was declared with [Array initWithType:Foo]."),
    (r"passing '.*' as 'this'.*discards qualifiers",
        lambda m: "You're mutating a read-only array. If it arrived as a parameter (value types "
                  "pass by const reference), bind it to a local copy first ('Array mine = items;') "
                  "and change that, or pass a class instance when the caller must see the change."),
]

def get_compile_hint(message):
    for pattern, hint_fn in COMPILE_HINTS:
        m = re.search(pattern, message)
        if m:
            return hint_fn(m) if callable(hint_fn) else hint_fn
    return None


# ── Compile error translator ──────────────────────────────────────────────────

# Audit follow-up: this used to match `.cpp` files
# only, so a diagnostic g++ placed in a HEADER — a template in yeet_core.h failing for the
# Yeet code that instantiated it — was dropped on the floor. When the same build also
# carried an ordinary warning in main.cpp, the translator reported "something shown" and
# the raw stderr was suppressed too: `yeet test` exited 1 with nothing printed. Any file
# matches now; a header-located error is attributed to the Yeet line that instantiated it
# (g++'s "required from here" breadcrumb) when there is one, and named by file:line when
# there is not. The translator also reports whether it displayed an ERROR, not merely a
# warning, so a failed build whose errors it could not place still prints g++'s own output.
GXX_ERROR = re.compile(r'^(.+?):(\d+):(\d+):\s*(fatal error|error|note|warning):\s*(.+)$')
GXX_REQUIRED_FROM = re.compile(r'^(.+?):(\d+):(\d+):\s+required from here')

# a system header a native module needs and this machine lacks. It is
# not an error in the program — until now it was shown as a "compile error" panel pointing
# at whichever Yeet line the include chain happened to map to ("curl/curl.h: No such file
# or directory" under `ConsoleStream o = [Console stdout];`).
_MISSING_HEADER = re.compile(r'fatal error:\s*(\S+?):\s*No such file or directory')
_HEADER_PACKAGES = (
    ("curl/", "libcurl4-openssl-dev"), ("sqlite3", "libsqlite3-dev"), ("openssl/", "libssl-dev"),
    ("xcb/xinput", "libxcb-xinput-dev"), ("xcb/", "libxcb1-dev"), ("xkbcommon/", "libxkbcommon-dev"),
    ("alsa/", "libasound2-dev"), ("dbus/", "libdbus-1-dev"), ("libusb", "libusb-1.0-0-dev"),
    ("argon2", "libargon2-dev"), ("blend2d", "Blend2D (built from source; see install_deps.sh)"),
)


def _report_missing_header(gxx_stderr) -> bool:
    """If the C++ build stopped on a missing system header, say so as what it is — a
    missing dependency of a module the program imports — and return True."""
    m = _MISSING_HEADER.search(gxx_stderr or "")
    if not m:
        return False
    header = m.group(1)
    if os.path.basename(header).startswith("yeet_"):
        return False                                    # one of the platform's own: a real build fault
    upto = gxx_stderr[:m.start()]
    chain = re.findall(r'(yeet_[a-z0-9_]+)\.(?:h|cpp)', upto)
    module = chain[-1] if chain else None
    package = next((pkg for key, pkg in _HEADER_PACKAGES if key in header), None)
    print(red(f"\n  ✖  a system library this program needs is not installed: the header <{header}> was not found"),
          file=sys.stderr)
    if module:
        print(f"     It is needed by the module whose native code is {module} — one the program imports,"
              f" directly or through another module.", file=sys.stderr)
    if package:
        print(cyan("  →  ") + f"install {package}"
              + (f"  (Debian/Ubuntu: sudo apt install {package})" if " " not in package else ""), file=sys.stderr)
    print(cyan("  →  ") + "run ./check_deps.sh at the repository root for the full list, or ./install_deps.sh\n",
          file=sys.stderr)
    return True


def translate_compile_errors(gxx_stderr, cpp_source, yeet_source, yeet_filename, source_map=None):
    """
    Parse g++ errors, map C++ lines → Yeet lines, clean type names, print pretty panels.
    Returns True if any errors were displayed.

    source_map (optional): {filename -> source text}. When provided, each error
    is attributed to the file its offending declaration came from — via the
    `// yeetfile:` markers the codegen emits at declaration boundaries — instead
    of the single yeet_filename. This is what lets `yeet test`, which merges many
    files into one translation unit, report the right file rather than always the
    first one. Any error with no file marker above it falls back to
    yeet_filename / yeet_source, so single-file builds are unaffected.

    Debugger D1: a debug build carries real `#line` directives, so g++ names the
    `.yeet` file and line itself for a diagnostic inside a statement; that location
    is used as given. A diagnostic in generated glue still names the generated
    `.cpp` at its real line and is mapped through the comment markers as before
    (cpp_source must be the text g++ compiled, directives included).
    """
    if _report_missing_header(gxx_stderr):
        return True
    cpp_to_yeet = _build_cpp_to_yeet_map(cpp_source)
    # Always map C++ lines back to their origin file via the `// yeetfile:`
    # markers. `yeet test` supplies an explicit source_map (its own file keys);
    # `yeet build`/`run` don't, so for a merged build (include'd files) read the
    # marker's file from disk and show it relative to CWD. Either way an error
    # lands on the file its code actually came from, not just the entry file.
    cpp_to_file = _build_cpp_to_file_map(cpp_source)
    _marker_src_cache = {}
    # (C06.1) a `// yeetfile:` marker and a `#line` name carry a path-independent
    # spelling of the file (`src/A.yeet`, `/yeet-project/src/A.yeet`), not where it
    # is on this machine: the build's SourcePaths turns either back into the file.
    _paths = _build_paths()
    _real = _paths.real if _paths is not None else (lambda p: p)
    _map_by_real = {os.path.abspath(_k): _k for _k in (source_map or {})}

    def _read_marker_source(path):
        if path not in _marker_src_cache:
            try:
                with open(_real(path), 'r', encoding='utf-8') as _fh:
                    _marker_src_cache[path] = _fh.read()
            except OSError:
                _marker_src_cache[path] = None
        return _marker_src_cache[path]

    def _map_key(path):
        """The source_map key for a marker / `#line` spelling, or None."""
        if not source_map:
            return None
        if path in source_map:
            return path
        return _map_by_real.get(os.path.abspath(_real(path)))

    def _shown(path):
        """How the file is named in the error box: project-relative under a build,
        cwd-relative otherwise."""
        if _paths is not None:
            return _paths.shown(_real(path))
        return os.path.relpath(path) if os.path.isabs(path) else path

    def _err_loc(cpp_lineno):
        """Resolve (display_filename, source_text) for an error at a C++ line."""
        if cpp_to_file:
            idx = min(cpp_lineno - 1, len(cpp_to_file) - 1)
            f = cpp_to_file[idx] if idx >= 0 else None
            if f:
                _k = _map_key(f)
                if _k is not None:
                    return _k, source_map[_k]
                txt = _read_marker_source(f)
                if txt is not None:
                    return _shown(f), txt
        return yeet_filename, yeet_source

    def _named_loc(path):
        """Resolve (display_filename, source_text) for a `.yeet` file g++ named itself
        (debugger D1: the `#line` directives carry its absolute path)."""
        _k = _map_key(path)
        if _k is not None:
            return _k, source_map[_k]
        txt = _read_marker_source(path)
        if txt is not None:
            return _shown(path), txt
        return yeet_filename, yeet_source

    # Each entry: (severity, cpp_lineno, cpp_col, yeet_lineno, message, named_file).
    # named_file is the `.yeet` path when g++ reported the Yeet location directly
    # (a `#line` region; yeet_lineno is then g++'s own line), None when the location
    # is a C++ line mapped through the comment markers.
    raw_errors = []
    # The most recent "required from here" breadcrumb in the program's own code: a
    # C++ line of the generated file, or (yeet_file, yeet_line) under `#line`.
    required_from = None
    for raw_line in gxx_stderr.splitlines():
        rf = GXX_REQUIRED_FROM.match(raw_line)
        if rf and rf.group(1).endswith('.cpp'):
            required_from = int(rf.group(2))
            continue
        if rf and rf.group(1).endswith('.yeet'):
            required_from = (rf.group(1), int(rf.group(2)))
            continue
        m = GXX_ERROR.match(raw_line)
        if not m:
            continue
        _file, cpp_lineno, cpp_col, severity, message = m.groups()
        if severity == 'fatal error':
            severity = 'error'
        message = translate_cpp_type(message)
        if _file.endswith('.yeet'):
            # (debugger D1) inside a `#line` region g++ reports the Yeet file and line.
            raw_errors.append((severity, 0, int(cpp_col), int(cpp_lineno), message, _file))
            if severity != 'note':
                required_from = None
        elif _file.endswith('.cpp'):
            yeet_lineno = cpp_line_to_yeet_line(cpp_source, int(cpp_lineno), cpp_to_yeet)
            raw_errors.append((severity, int(cpp_lineno), int(cpp_col), yeet_lineno, message, None))
            if severity != 'note':
                required_from = None
        else:
            # A diagnostic inside a header (the runtime, the SDK, a system header). Its
            # own line means nothing in Yeet terms; the Yeet line that instantiated it is
            # the "required from here" breadcrumb g++ printed just before, if any.
            where = f"{os.path.basename(_file)}:{cpp_lineno}"
            if isinstance(required_from, tuple):
                raw_errors.append((severity, 0, int(cpp_col), required_from[1],
                                   f"{message}  (in the runtime: {where})", required_from[0]))
            elif required_from is not None:
                yeet_lineno = cpp_line_to_yeet_line(cpp_source, required_from, cpp_to_yeet)
                raw_errors.append((severity, required_from, int(cpp_col), yeet_lineno,
                                   f"{message}  (in the runtime: {where})", None))
            else:
                raw_errors.append((severity, 0, int(cpp_col), None,
                                   f"{message}  (in the runtime: {where})", None))

    # Group: each error/warning followed by its note lines
    groups = []
    for entry in raw_errors:
        if entry[0] in ('error', 'warning'):
            groups.append((entry, []))
        elif entry[0] == 'note' and groups:
            groups[-1][1].append(entry[4])

    if not groups:
        return False
    shown_an_error = any(primary[0] == 'error' for primary, _n in groups)

    # Deduplicate on (file, yeet_line, short message)
    seen, to_show = set(), []
    for primary, notes in groups:
        severity, cpp_lineno, cpp_col, yeet_lineno, message, named_file = primary
        eff_filename, eff_source = _named_loc(named_file) if named_file else _err_loc(cpp_lineno)
        key = (eff_filename, yeet_lineno, message[:80])
        if key not in seen:
            seen.add(key)
            to_show.append((severity, yeet_lineno, message, notes, eff_filename, eff_source))

    total = len(to_show)

    for idx, (severity, yeet_lineno, message, notes, eff_filename, eff_source) in enumerate(to_show, start=1):
        hint = get_compile_hint(message)
        note_text = None
        for n in notes:
            n = translate_cpp_type(n)
            if len(n) < 200 and 'candidate' not in n \
                    and 'is not derived from' not in n \
                    and 'reverse_iterator' not in n \
                    and '_CharT' not in n \
                    and '__gnu' not in n \
                    and 'std::' not in n \
                    and 'lambda' not in n:
                note_text = n
                break

        if yeet_lineno:
            yeet_lines = eff_source.splitlines()
            src_line   = yeet_lines[yeet_lineno - 1] if yeet_lineno <= len(yeet_lines) else ""
            token_len  = max(1, len(src_line.strip()))
            print_error(
                "compile error" if severity == "error" else "warning",
                eff_filename, eff_source, yeet_lineno,
                col=1, message=message, hint=hint, note=note_text,
                token_len=token_len, index=idx, total=total, severity=severity,
            )
        else:
            print(file=sys.stderr)
            _lbl = red('compile error') if severity == 'error' else yellow('warning')
            _mark = red('✖') if severity == 'error' else yellow('⚠')
            print(f"  {dim('╭──')} {_lbl}  {dim('(no source location)')}  {dim('──╮')}", file=sys.stderr)
            print(f"  {_mark}  {bold(message)}", file=sys.stderr)
            if hint:
                print(f"  {cyan('→')}  {hint}", file=sys.stderr)
            print(_error_footer(), file=sys.stderr)
            print(file=sys.stderr)

    # True only when an ERROR was displayed: a build that failed while the translator
    # could show only warnings must still fall back to g++'s raw output (callers print
    # it when this is False), or the failure is invisible.
    return shown_an_error


# The runtime-crash translator (`translate_runtime_error`, the YEET_CRASH panel) left with
# `yeetc.py run`: a built binary is run by the yeet CLI, and the runtime prints
# its own human-readable crash report when YEET_CRASH_STRUCTURED is unset. The structured
# block is still emitted under that variable for a future Yeet-side panel.

def parse_file(filepath: str):
    # ADV-§2 Low: read as UTF-8 and surface a non-UTF-8 file (or pathologically
    # deep nesting) as a Yeet LexerError/ParseError — the import paths render those
    # in an error box — instead of a raw Python traceback.
    try:
        with open(filepath, 'r', encoding='utf-8') as f:
            source = f.read()
    except UnicodeDecodeError as e:
        raise LexerError(
            f"file is not valid UTF-8 — byte 0x{e.object[e.start]:02x} at offset {e.start}",
            1, 1)
    try:
        lexer = Lexer(source)
        tokens = lexer.tokenize()
        parser = Parser(tokens)
        return parser.parse(), source
    except RecursionError:
        raise ParseError("input is nested too deeply to parse")


def topo_sort_declarations(declarations):
    """Sort class/enum declarations so dependencies come before dependents.
    Uses Kahn's algorithm; cycles fall back to original order."""
    from transpiler.ast_nodes import ClassDecl, EnumDecl, PropertyDecl

    name_to_decl = {}
    for d in declarations:
        n = getattr(d, 'name', None)
        if n:
            name_to_decl[n] = d

    def _collect_type_names(node, acc, seen):
        """Recursively collect every class/enum name referenced anywhere in an
        AST subtree — TypeRefExpr names and any `.type_annotation` (param,
        local-var, return, property types). Methods are emitted inline, so a
        class whose body constructs or statically-calls another class (or holds
        a value of it) needs that class fully defined first; ordering only by
        fields/superclass misses those edges. Over-approximating is safe: extra
        edges only tighten ordering, and a genuine cycle falls back to original
        order via Kahn's algorithm below."""
        if node is None or id(node) in seen:
            return
        seen.add(id(node))
        if isinstance(node, (list, tuple)):
            for item in node:
                _collect_type_names(item, acc, seen)
            return
        nm = getattr(node, 'name', None)
        if type(node).__name__ == 'TypeRefExpr' and isinstance(nm, str):
            acc.add(nm)
        ta = getattr(node, 'type_annotation', None)
        if ta is not None and isinstance(getattr(ta, 'name', None), str):
            acc.add(ta.name)
        if hasattr(node, '__dict__'):
            for v in vars(node).values():
                if isinstance(v, (list, tuple)) or hasattr(v, '__dict__'):
                    _collect_type_names(v, acc, seen)

    def deps_of(d):
        result = set()
        if isinstance(d, ClassDecl):
            if d.superclass and d.superclass in name_to_decl:
                result.add(d.superclass)
            referenced = set()
            for member in d.members:
                if isinstance(member, PropertyDecl):
                    ta = getattr(member, 'type_annotation', None)
                    if ta and ta.name in name_to_decl:
                        result.add(ta.name)
                else:
                    # Method/init bodies, param + return types.
                    _collect_type_names(member, referenced, set())
            for nm in referenced:
                if nm in name_to_decl and nm != d.name:
                    result.add(nm)
        return result

    # Build edges: dep → n means dep must be emitted before n
    # in_degree[n] = number of dependencies n still needs before it can be emitted
    in_degree = {getattr(d, 'name', None): 0
                 for d in declarations if getattr(d, 'name', None)}
    # adj[dep] = set of classes that depend on dep (must come after dep)
    adj = {n: set() for n in in_degree}

    for d in declarations:
        n = getattr(d, 'name', None)
        if not n:
            continue
        for dep in deps_of(d):
            if dep in adj and dep != n:
                adj[dep].add(n)   # dep must come before n
                in_degree[n] += 1

    # Start with classes that have no unmet dependencies, in original order
    orig_order = {getattr(d, 'name', None): i for i, d in enumerate(declarations)}
    queue = sorted(
        [d for d in declarations
         if getattr(d, 'name', None) in in_degree
         and in_degree[getattr(d, 'name', None)] == 0],
        key=lambda d: orig_order.get(getattr(d, 'name', None), 0)
    )
    unnamed = [d for d in declarations if not getattr(d, 'name', None)]

    sorted_decls = []
    visited = set()
    while queue:
        d = queue.pop(0)
        n = getattr(d, 'name', None)
        if n in visited:
            continue
        visited.add(n)
        sorted_decls.append(d)
        for dep_name in sorted(adj.get(n, []), key=lambda x: orig_order.get(x, 0)):
            in_degree[dep_name] -= 1
            if in_degree[dep_name] == 0:
                dep_decl = name_to_decl.get(dep_name)
                if dep_decl:
                    queue.append(dep_decl)

    for d in declarations:
        n = getattr(d, 'name', None)
        if n and n not in visited:
            sorted_decls.append(d)

    return unnamed + sorted_decls


def _report_source_error(path, e):
    """Render a LexerError/ParseError against the file it actually occurred in —
    with the source line and caret — then exit. Included files are parsed one at
    a time, so this names the real file instead of a generic 'included file'."""
    try:
        with open(path, 'r') as f:
            src = f.read()
    except OSError:
        src = ""
    if isinstance(e, LexerError):
        print_error("Lexer error", path, src, e.line, e.col, e.raw_message)
    else:
        tok = getattr(e, 'token', None)
        line = tok.line if tok else 1
        col = tok.col if tok else 1
        msg, hint = _parse_error_text(e, src)
        print_error("Parse error", path, src, line, col, msg, hint=hint)
    sys.exit(1)


def _report_codegen_error(e, codegen, fallback_file=None, fallback_source=None):
    """Render a CodeGenError with source context, against the file the codegen was
    actually in (current_source_file) — so included/merged-file errors name the
    right file instead of the entry. Line-less errors fall back to the plain
    one-liner. Exits."""
    err_file = getattr(codegen, 'current_source_file', None) or fallback_file
    if _DIAG_SINK is not None and codegen is not None:
        try:                                    # `check --json`: the warnings found before the error
            codegen._print_warnings()
        except Exception:
            pass
    if getattr(e, 'line', None) and err_file:
        err_src = fallback_source
        try:
            with open(err_file, 'r') as _f:
                err_src = _f.read()
        except OSError:
            err_file, err_src = fallback_file, fallback_source
        if err_file and err_src is not None:
            # Show the path relative to the PROJECT ROOT, not the cwd: the build's
            # cwd is unstable (often the file's own folder, which collapses an
            # absolute path to a bare basename), so cwd-relative paths can't tell
            # two same-named files in different folders apart. Root-relative is
            # stable wherever the build is launched. Fall back to cwd-relative
            # only when there is no project context (a bare `yeet emit`/`check`).
            _root = getattr(codegen, 'build_project_root', '') or None
            if _root and os.path.isabs(err_file):
                disp = os.path.relpath(err_file, _root)
            elif os.path.isabs(err_file):
                disp = os.path.relpath(err_file)
            else:
                disp = err_file
            print_error("compile error", disp, err_src, e.line, e.col or 1,
                        e.raw_message, hint=getattr(e, 'hint', None))
            sys.exit(1)
    if not _diag_record("error", "compile", err_file or fallback_file, 1, 1,
                        getattr(e, 'raw_message', None) or str(e), hint=getattr(e, 'hint', None)):
        print(f"\n  {red('Code generation error:')} {bold(str(e))}\n", file=sys.stderr)
    sys.exit(1)


_REGISTRY = None


def _platform_registry():
    """The module registry for this platform tree (imports design D9; step 1b-2):
    built from the manifests present, once per process."""
    global _REGISTRY
    if _REGISTRY is None:
        from transpiler.registry import Registry
        try:
            _REGISTRY = Registry.for_platform(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        except ValueError as e:      # a hosted manifest provided twice, or with contract 1.0's names
            print(red(f"\n  Error: {e}\n"), file=sys.stderr)
            sys.exit(1)
    return _REGISTRY


def _module_key(path):
    """The key of the module at `path` ('Yeet.Graphics.UI') in this platform
    build — its path (imports step 3-5) — or None when the build has no such
    module. The driver names modules by path (imports design L2; step 3-2)."""
    return path if path in _platform_registry().by_path else None


def _module_cpp(path, variant=None):
    """The `cpp` block of the hosted manifest of the module at `path` — the
    stdlib's, or a platform module's under platform/modules/ — with the entries
    of its build variant `variant` (UI's 'headless': its own header, sources and
    library) applied when one is named. Searches every hosted extern directory,
    so it resolves wherever a module lives (platform modules design v0.1 P5)."""
    import json as _json, glob as _glob
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR as _plat
        from transpiler import platform_dirs as _pdirs
    except ImportError:
        from codegen_runtime import PLATFORM_DIR as _plat
        import platform_dirs as _pdirs
    for _d, _origin in _pdirs.platform_extern_dirs(_plat):
        for _mp in sorted(_glob.glob(os.path.join(_d, 'manifests', '*.manifest.json'))):
            with open(_mp, encoding='utf-8') as _f:
                _m = _json.load(_f)
            if modpaths.manifest_key(_m) == path:
                cpp = dict(_m.get('cpp') or {})
                if variant:
                    cpp.update((cpp.get('variants') or {}).get(variant) or {})
                return cpp
    return {}


def _module_header(path, variant=None):
    """The main header the manifest of the module at `path` names (cpp.header;
    the variant's when `variant` is named)."""
    return _module_cpp(path, variant).get('header')


def _module_lib(path, variant=None):
    """The library file the SDK build makes for the module at `path`
    (lib<cpp.lib>.a; the variant's when `variant` is named), or None."""
    lib = _module_cpp(path, variant).get('lib')
    return f"lib{lib}.a" if lib else None


def _imports_module(imported_modules, path):
    """Whether a program whose imports are `imported_modules` (module paths)
    imports the module at `path`."""
    return _module_key(path) is not None and path in imported_modules


def _sdk_for_program(sdk_dir, imported_modules, headless=False):
    """The SDK a program with these imports can be linked against: `sdk_dir`,
    or None (build monolithically) when the program imports UI and the SDK has
    no UI support — it was built on a machine without Blend2D. A headless
    program (`yeet test` with UI imported, `--headless`) links UI's headless
    variant instead, so it is that variant's header and library the SDK must
    hold (COMPILE_REUSE W3). The header alone doesn't tell: build-platform
    copies every manifest header into the SDK regardless, while the SDK's
    CMakeLists builds the Blend2D-linked libraries only when Blend2D is found;
    so the library is the signal."""
    if sdk_dir and _imports_module(imported_modules, "Yeet.Graphics.UI"):
        _variant = 'headless' if headless else None
        _what = 'headless UI' if headless else 'UI'
        _hdr = _module_header("Yeet.Graphics.UI", _variant)
        _ui_h = os.path.join(sdk_dir, 'include', 'yeet', _hdr) if _hdr else None
        _ui_lib = _module_lib("Yeet.Graphics.UI", _variant)
        _ui_a = os.path.join(sdk_dir, 'lib', _ui_lib) if _ui_lib else None
        if not _ui_h or not os.path.exists(_ui_h) or (_ui_a and not os.path.exists(_ui_a)):
            print(yellow(f'  ⚠ SDK missing {_what} support — using monolithic build'), file=sys.stderr)
            print(dim('    Run yeet-platform test all, then install, on a machine with blend2d to add UI.'), file=sys.stderr)
            return None
    # Any other platform module the program imports whose library the SDK lacks: the SDK
    # was built with a different module selection (module selection design §3.7), or
    # before the module existed. Built from source instead, as for UI above; never left
    # to fail at the link.
    if sdk_dir:
        _missing = []
        for _path in sorted(imported_modules or ()):
            if _path == "Yeet.Graphics.UI":
                continue                       # its variants are checked above
            _lib = _module_lib(_path)
            if _lib and not os.path.exists(os.path.join(sdk_dir, 'lib', _lib)):
                _missing.append(_path)
        if _missing:
            print(yellow(f"  ⚠ The SDK was built without {', '.join(_missing)} — using monolithic build"),
                  file=sys.stderr)
            print(dim('    Run yeet-platform test all, then install, to rebuild the SDK with the current module selection.'),
                  file=sys.stderr)
            return None
    return sdk_dir


def _imported_modules(imports):
    """The modules (paths) a program's imports name. Core isn't one of them:
    every program has it."""
    return {imp.module for imp in imports if imp.module and imp.module != modpaths.CORE}


def _print_import_issues(issues, fallback_file):
    for i, issue in enumerate(issues, 1):
        path = issue.file or fallback_file
        try:
            with open(path) as _f:
                src = _f.read()
        except OSError:
            src = ""
        disp = os.path.relpath(path) if os.path.isabs(path) else path
        print_error("import error", disp, src, issue.line, issue.col, issue.message,
                    hint=issue.hint, index=i if len(issues) > 1 else None,
                    total=len(issues) if len(issues) > 1 else None)


def _resolve_build(entries, project, preparsed=None, src_dir=None, testing=False, release=False):
    """Discover the whole build with the module resolver (imports design D1–D3,
    D8; step 1b-3a): the entry file(s), the project's src/ tree, every include,
    and each imported wad (once, with its own imports kept). Every file's
    imports are checked against the registry, then each file's name bindings
    are computed and import aliases rewritten to canonical names (step 1b-3b);
    all problems are printed before exiting. Finally every send's receiver is
    typed and the member it reaches recorded (step 2-2; fu.sends), and a send
    that reaches another module's extension must be imported (`Type+`, D10).
    An import entry a file doesn't use is an error when `release` (a release-
    mode build) and a warning otherwise (D12). Returns the resolver.Build."""
    global _DISPLAY_ROOT
    if project and project.get('_project_root'):
        _DISPLAY_ROOT = project['_project_root']
    from transpiler.resolver import Resolver, ResolveError
    from transpiler.import_check import check
    preparsed = {os.path.abspath(k): v for k, v in (preparsed or {}).items()}
    state = {'reg': _platform_registry()}
    issues = []

    def _parse(path):
        if os.path.abspath(path) in preparsed:
            return preparsed[os.path.abspath(path)]
        try:
            program, _ = parse_file(path)
        except (LexerError, ParseError) as e:
            _report_source_error(path, e)
        except OSError as e:
            print(red(f"\n  Error: cannot read {path}: {e}\n"), file=sys.stderr)
            sys.exit(1)
        return program

    def _discovered(build):
        # Native modules of the project's own extern/ (step 3-10) and of its
        # wads (L13) join this build's registry.
        try:
            state['reg'] = state['reg'].with_extern_dirs(build.wad_extern_dirs)
        except ValueError as e:
            print(red(f"\n  Error: {e}\n"), file=sys.stderr)
            sys.exit(1)
        # A namespace of the build must not be a native module's path too (M4,
        # M16: the registry's "provided twice", for a folder-derived namespace).
        state['build'] = build
        for ns in sorted(build.index):
            mod = state['reg'].by_path.get(ns)
            if mod is not None:
                unit = build.index[ns]
                where = unit.files[0].path if unit.files else (unit.package.project.get('_project_file') or unit.package.dir)
                src = ""
                try:
                    with open(where) as _f:
                        src = _f.read()
                except OSError:
                    pass
                what = "root namespace" if ns == unit.package.root else "namespace"
                print_error("error", _display_path(where), src, 1, 1,
                            f"{what} {ns} is also a native module of this build ({mod.origin}: "
                            f"{getattr(mod, 'manifest', None) or '?'})",
                            hint="a namespace is provided once: rename the package's root or the folder (M16)")
                sys.exit(1)

    def _check(fu):
        new_imports, found = check(fu.program.imports, state['reg'], index=state['build'].index)
        fu.program.imports = new_imports
        issues.extend(found)

    def _note(msg):
        print(dim(f"  Note: {msg}"), file=sys.stderr)

    if src_dir:
        project = dict(project, src=src_dir)
    try:
        build = Resolver(_parse, _check, note=_note, on_discovered=_discovered,
                         reserved=set(state['reg'].owner)).resolve(entries, project, testing=testing)
    except ResolveError as e:
        try:
            with open(e.path) as _f:
                src = _f.read()
        except OSError:
            src = ""
        disp = os.path.relpath(e.path) if os.path.isabs(e.path) else e.path
        print_error("error", disp, src, e.line or 1, e.col or 1, e.message, hint=e.hint)
        sys.exit(1)
    if issues:
        _print_import_issues(issues, entries[0])
        sys.exit(1)
    from transpiler.bindings import bind_build
    issues = bind_build(build, state['reg'], testing=testing)
    if issues:
        _print_import_issues(issues, entries[0])
        sys.exit(1)
    # Receiver types and the member each send reaches (step 2-2); a send that
    # reaches another module's extension needs `Type+` from it (D10, step 2-3).
    from transpiler.receivers import resolve_build as _resolve_receivers
    from transpiler.bindings import extension_issues, unused_imports
    _resolve_receivers(build, state['reg'], testing=testing)
    issues = extension_issues(build)
    if issues:
        _print_import_issues(issues, entries[0])
        sys.exit(1)
    # Unused import entries (D12): an error in a release-mode build, a warning
    # otherwise; one report per import statement, naming its unused entries.
    unused = unused_imports(build)
    if unused and release:
        _print_import_issues(unused, entries[0])
        sys.exit(1)
    warnings = list(getattr(build, 'warnings', []))
    warnings += [(i.file, i.line, f"{i.message} (an error in a release build)", i.hint) for i in unused]
    for _path, _line, _msg, _hint in warnings:
        if _diag_record("warning", "build", _path, _line, 1, _msg, hint=_hint):
            continue
        _end = "" if _hint.endswith(";") else "."
        print(f"  warning: {os.path.relpath(_path)}:{_line}: {_msg} — {_hint}{_end}", file=sys.stderr)
    return build


# ─────────────────────────────────────────────────────────────────────────────
# Compile helpers
# ─────────────────────────────────────────────────────────────────────────────

def _resolve_build_mode(args, default: str) -> str:
    """Resolve 'release' or 'debug' from --release/--debug flags, else default."""
    if getattr(args, 'release', False):
        return 'release'
    if getattr(args, 'debug', False):
        return 'debug'
    return default


# `--remap-path-prefix FROM=TO` pairs of this run (set by main(); output determinism, C06.1).
_PATH_REMAPS = []


def _platform_tree_dir():
    """The platform directory (the toolchain) — its location never reaches an output."""
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR as _pd
    except ImportError:
        _pd = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return _pd


def _install_source_paths(project_root):
    """Decide, for this build, how a source path is written into its outputs
    (srcpaths.py): relative to `project_root`, the platform as `yeet-platform/…`,
    plus any --remap-path-prefix. Nothing the build emits — the generated C++, a
    binary's frames or its debug info — then depends on where the project, the
    toolchain or the caller's working directory are (C06.1)."""
    paths = srcpaths.SourcePaths(project_root=project_root, platform_dir=_platform_tree_dir(),
                                 remaps=_PATH_REMAPS)
    srcpaths.set_current(paths)
    return paths


def _build_paths():
    """The SourcePaths installed for this build, or None (a caller with no build context)."""
    return srcpaths._current


def _prefix_map_pairs(extra=(), exact=()):
    """[(directory on this machine, its fixed replacement)] for the C++ compiler:
    the project root, the platform, and the caller's build directories."""
    paths = _build_paths() or srcpaths.SourcePaths(platform_dir=_platform_tree_dir())
    return paths.prefix_maps(extra=extra, exact=exact)


class _FixedCompileDir:
    """Compile with a working directory the debug info can name the same way everywhere.

    A compiler records the directory it was started in (DW_AT_comp_dir), so a debug
    binary built from `/home/alice/proj` differed from one built from
    `/home/bob/proj` — or from the same project with the build started one folder
    up. A prefix map on the caller's cwd is not safe: cwd may be an ancestor of the
    project or of the toolchain, and the map would then swallow THEIR paths under
    the build prefix. So the cwd is given a private name instead: a symlink to it
    in a fresh directory, handed to g++ as $PWD (GCC takes $PWD as its directory
    when it names the directory it is in). That name is a prefix of nothing else,
    and maps to /yeet-build. Relative arguments still resolve against the real cwd.
    Where a symlink cannot be made the cwd itself is mapped (the old risk, not a
    failure)."""

    def __enter__(self):
        self._dir, self.env, self.pair = None, None, (os.getcwd(), srcpaths.BUILD_PREFIX)
        try:
            self._dir = tempfile.mkdtemp(prefix='yeet_cwd_')
            link = os.path.join(self._dir, 'w')
            os.symlink(os.getcwd(), link)
            self.env = dict(os.environ, PWD=link)
            self.pair = (link, srcpaths.BUILD_PREFIX)
        except OSError:
            self.env = None
        return self

    def __exit__(self, *exc):
        if self._dir:
            import shutil as _sh
            _sh.rmtree(self._dir, ignore_errors=True)
        return False


def _line_directives_enabled() -> bool:
    """(debugger D1) `#line` directives are on for debug builds; YEET_NO_LINE_DIRECTIVES=1
    turns them off (the build is then exactly the pre-D1 one)."""
    return os.environ.get("YEET_NO_LINE_DIRECTIVES") != "1"


def _with_line_directives(cpp_text: str, generated_path: str, input_file: str, build_mode: str) -> str:
    """(debugger D1) The text to hand the C++ compiler: in a debug build whose codegen
    marked statement ends, the `// yeet:N` markers become real `#line` directives, so
    the compiler's debug info — and a native debugger — name `.yeet` files and lines.
    Any other text comes back unchanged."""
    if build_mode == 'release' or not line_directives.wants_directives(cpp_text):
        return cpp_text
    return line_directives.apply(cpp_text, generated_path, default_file=input_file, paths=_build_paths())


def _compile_monolithic(cpp_source: str, bin_path: str, imported_modules: set,
                        source: str, input_file: str, headless: bool = False,
                        build_mode: str = 'debug', source_map: dict = None,
                        unit_label: str = None, externals=None):
    """Compile the monolithic single-file C++ output with g++.

    This is the original build path — no SDK required. Used when no SDK is
    configured or as a fallback.  Exits on compile failure.

    When `headless` is True and the program imports UI, the generated code
    contains the Blend2D-only offscreen Window (renders to PNG, no window),
    so it links Blend2D but not XCB and needs no display to run.
    """
    import shutil
    # Display name for the compile banners. For a normal build this is the entry
    # file; for a synthesized unit (e.g. `yeet test` merges many co-equal files
    # into one binary) the caller passes an honest label like "test suite (N
    # tests)" so the banner doesn't imply only one file was compiled.
    _disp = unit_label if unit_label else os.path.basename(input_file)
    # Absolute, so the compiler is handed one spelling of it wherever the build was
    # started (its name in the debug info is then fixed by a prefix map; C06.1).
    cpp_path = os.path.abspath(bin_path) + "_src.cpp"
    # (debugger D1) from here on cpp_source is the text g++ sees, so the line numbers
    # in its diagnostics index the same text the error translator is given.
    _plain_cpp = cpp_source
    cpp_source = _with_line_directives(cpp_source, cpp_path, input_file, build_mode)
    _lined = cpp_source is not _plain_cpp
    with open(cpp_path, 'w') as f:
        f.write(cpp_source)

    extra_link_flags = []
    stdlib_cpp_files = []

    # Include the hosted modules' dirs so g++ finds their headers
    try:
        from transpiler.codegen_runtime import PLATFORM_DIR as _si
    except ImportError:
        try:
            from codegen_runtime import PLATFORM_DIR as _si
        except ImportError:
            _si = None

    if _si:
        import json as _json
        import glob as _glob
        try:
            from transpiler import platform_dirs as _pdirs
        except ImportError:
            import platform_dirs as _pdirs
        _platform_root = _si
        # Expose the vendored third-party headers (platform/vendor/stb), the
        # single-header libraries Bitmap's sources include (stb_image*; the
        # headless UI's PNGs go through Bitmap since imports step 3-8b).
        _vendor_stb = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'vendor', 'stb')
        extra_link_flags.append(f"-I{os.path.normpath(_vendor_stb)}")
        # Which .cpp files to compile comes from the manifests — the same source
        # of truth as the SDK/CMake build. The SDK flattens every hosted module's
        # sources into one src/; the monolithic build has no SDK, so it compiles
        # each module's sources from its OWN extern directory (the stdlib's, or a
        # platform module's under platform/modules/ — platform modules design
        # v0.1 §4.1, P5). Indexing every hosted directory, and recording which
        # one each module lives in, is what lets a hosted module's hosted
        # dependency (Render → Bitmap, WebSocket → Sockets) be found: its header,
        # its sources and its system libraries all come along. Core's sources are
        # always compiled; each imported module contributes its own cpp.sources
        # plus, transitively, those of every module named in its
        # build.dependencies (entries are cpp.lib names).
        _by_lib, _by_mod, _dir_of = {}, {}, {}
        for _pd, _porigin in _pdirs.platform_extern_dirs(_platform_root):
            for _mp in _glob.glob(os.path.join(_pd, 'manifests', '*.manifest.json')):
                try:
                    _md = _json.load(open(_mp, encoding='utf-8'))
                except Exception:
                    continue
                _k = modpaths.manifest_key(_md)
                _lib = _md.get('cpp', {}).get('lib')
                if _lib:
                    _by_lib[_lib] = _md
                if _k:
                    _by_mod[_k] = _md
                    _dir_of[_k] = _pd
        # -I every hosted extern directory: in the tree a module's header
        # includes another's by its R1 name (`yeet_graphics_bitmap.h`) across
        # directories, where the SDK keeps every header flat in include/yeet/.
        for _if in _pdirs.include_flags(_platform_root):
            if _if not in extra_link_flags:
                extra_link_flags.append(_if)

        def _sources_of(_md):
            # A module whose manifest says `inline` (UI) has its whole
            # implementation in its headers: the program includes them, and a
            # variant's `preamble`, if it has one, is emitted into the program
            # by codegen. None of its sources are compiled here,
            # and its system libraries are handled with the module's other flags
            # below; its dependencies still flow in transitively.
            if _md.get('cpp', {}).get('inline'):
                return []
            return list(_md.get('cpp', {}).get('sources', []))

        def _dir_src_pairs(_k, _md):
            # (extern dir, source) for each of module _k's sources — the dir it
            # lives in, so the right file is compiled wherever the module hosts.
            _d = _dir_of.get(_k, _si)
            return [(_d, _s) for _s in _sources_of(_md)]

        cpp_pairs = set(_dir_src_pairs(modpaths.CORE, _by_mod.get(modpaths.CORE) or {}))
        _sys_libs = set()   # PROC/NET etc.: link flags derived from manifest build.system_libraries
        for _mod in imported_modules:
            _md = _by_mod.get(_mod)
            if _md is None:
                continue
            _seen_dep, _stack = set(), [(_mod, _md)]
            while _stack:
                _name, _cur = _stack.pop()
                _pairs = _dir_src_pairs(_name, _cur)
                if _pairs:
                    cpp_pairs.update(_pairs)
                    # sys_libs flow with the .cpp that needs them (validated by
                    # modpaths.resolved_system_libraries).
                    _sys_libs.update(modpaths.resolved_system_libraries(_cur.get('build', {})))
                for _dep in _cur.get('build', {}).get('dependencies', []):
                    if _dep in _seen_dep:
                        continue
                    _seen_dep.add(_dep)
                    _dm = _by_lib.get(_dep)
                    if _dm is not None:
                        _stack.append((modpaths.manifest_key(_dm), _dm))

        for _d, _src in sorted(cpp_pairs):
            cpp_file = modpaths.confine_source(_d, _src)   # ADV-§6: no abs/.. escape
            if os.path.exists(cpp_file) and cpp_file not in stdlib_cpp_files:
                stdlib_cpp_files.append(cpp_file)
        # HTTP/SQLite keep their existing dedicated link handling below; skip them
        # here to avoid double/!= flags (curl via helper, etc.).
        for _lib in sorted(_sys_libs):
            _flag = f"-l{_lib}"
            if _lib not in ('curl', 'sqlite3') and _flag not in extra_link_flags:
                extra_link_flags.append(_flag)
        # … except that the dedicated handling keys on the program importing Net.HTTP
        # ITSELF. A module that depends on it (Yeet.Net.Observe posts through the HTTP
        # client) compiles HTTP's sources in just the same, so libcurl is linked
        # whenever the dependency walk above reached a module that names it.
        if 'curl' in _sys_libs and not _imports_module(imported_modules, "Yeet.Net.HTTP"):
            extra_link_flags.append(_curl_link_flag())
    # Native (extern) modules the program imports — a project's own extern/ and
    # vendored wads' extern/ folders (L13). Their shim headers live in their
    # extern dir; their sources are compiled in; their hosted deps (found in the
    # dir each lives in) and system libs come along. Platform modules are hosted
    # and handled above, not here.
    for _ext in (externals or []):
        if _ext.get('name') not in imported_modules:
            continue
        _edir = _ext.get('extern_dir') or ''
        if _edir and f"-I{_edir}" not in extra_link_flags:
            extra_link_flags.append(f"-I{_edir}")
        for _s in (_ext.get('sources') or []):
            _sp = modpaths.confine_source(_edir, _s) if _edir else _s   # ADV-§6: no abs/.. escape
            if _sp not in stdlib_cpp_files:
                stdlib_cpp_files.append(_sp)
        if _si:
            for _dep in (_ext.get('deps') or []):
                _dm = _by_lib.get(_dep)
                if _dm is not None:
                    _ddir = _dir_of.get(modpaths.manifest_key(_dm), _si)
                    for _src in _sources_of(_dm):
                        _cf = modpaths.confine_source(_ddir, _src)   # ADV-§6: no abs/.. escape
                        if os.path.exists(_cf) and _cf not in stdlib_cpp_files:
                            stdlib_cpp_files.append(_cf)
        for _lib in (_ext.get('sys_libs') or []):
            modpaths._check_system_lib(_lib)   # ADV-§6: no injected linker token
            if f"-l{_lib}" not in extra_link_flags:
                extra_link_flags.append(f"-l{_lib}")
    if _imports_module(imported_modules, "Yeet.Net.HTTP"):
        extra_link_flags.append(_curl_link_flag())
    if _imports_module(imported_modules, "Yeet.Database.SQLite"):
        extra_link_flags.append("-lsqlite3")
    if _imports_module(imported_modules, "Yeet.Graphics.UI"):
        # Check for required UI dependencies before attempting compile
        import glob as _ig
        _blend2d_h = (
            _ig.glob('/usr/local/include/blend2d/blend2d.h') +
            _ig.glob('/usr/include/blend2d/blend2d.h')
        )
        _xcb_h = _ig.glob('/usr/include/xcb/xcb.h')
        if not _blend2d_h:
            print(red('\n  Error: blend2d not found.'), file=sys.stderr)
            print(dim('  UI programs require blend2d: https://blend2d.com/download.html'), file=sys.stderr)
            print(dim('  Install to /usr/local/include/blend2d/ and /usr/local/lib/'), file=sys.stderr)
            sys.exit(1)
        if not _xcb_h:
            print(red('\n  Error: XCB not found.'), file=sys.stderr)
            print(dim('  UI programs require XCB: sudo apt install libxcb-dev'), file=sys.stderr)
            sys.exit(1)
        extra_link_flags.append("-I/usr/local/include/blend2d")
        extra_link_flags.append("-lblend2d")
        extra_link_flags.append("-lpthread")
        extra_link_flags.append("-lm")
        # A headless Window renders offscreen with Blend2D, and Bitmap encodes
        # its PNGs (imports step 3-8b; it had its own stb_image_write, whose
        # include path was added here): no XCB, no window, no display required.
        if not headless:
            extra_link_flags.append("-lxcb")
            # U-12: the window loads libxkbcommon with dlopen (the keyboard layout).
            # dlopen is in libc from glibc 2.34; before that it is in libdl.
            extra_link_flags.append("-ldl")
            # XInput2 → smooth trackpad scroll. The -DHAVE_XCB_XINPUT flag and the
            # -lxcb-xinput link are added only when the header is present, so the
            # feature and the library link are conditional here. NOTE: this does
            # NOT make windowed UI compile without the header — yeet_graphics_ui.h
            # includes <xcb/xinput.h> unconditionally, so libxcb-xinput-dev is a
            # hard compile-time requirement for windowed UI regardless of this
            # check. See the notice in yeet_graphics_ui.h. (install_deps.sh installs
            # it; check_deps.sh flags it.)
            xi_header = os.path.exists("/usr/include/xcb/xinput.h")
            if xi_header:
                extra_link_flags.append("-DHAVE_XCB_XINPUT")
                extra_link_flags.append("-lxcb-xinput")

    label = f"  Compiling {_disp}..."
    if build_mode == 'release':
        # release: optimise; drop -g/-rdynamic (smaller binary, no debug symbols).
        # FORTIFY needs optimisation, so it rides with -O2 only.
        mode_flags = ["-O2"] + HARDEN_COMPILE_FLAGS_RELEASE
    else:
        # debug: -g + -rdynamic keep debug info and export symbols to the dynamic
        # symbol table so the runtime's native backtrace (backtrace_symbols_fd)
        # resolves real function names instead of bare addresses.
        # YEET_DEBUG_BUILD tells the runtime this is a debug binary: the Homelane
        # re-entry detector (rt::LaneReentry) defaults to ON here and OFF in release;
        # YEET_LANE_REENTRY=0/1 in the environment still overrides either way
        #
        mode_flags = ["-g", "-rdynamic", "-DYEET_DEBUG_BUILD=1"]
    if _lined:
        # (debugger D1) under `#line` the line is a Yeet line but the column is still a
        # C++ column, which means nothing in the .yeet file: leave columns out of the
        # debug info so a debugger does not point a caret at one.
        mode_flags = mode_flags + ["-gno-column-info"]
    if os.environ.get("YEET_TSAN") == "1":
        # ThreadSanitizer lane (race hunt): replaces the mode flags; can't co-link with ASan.
        mode_flags = ["-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-O1"]
    elif os.environ.get("YEET_ASAN") == "1":
        mode_flags = mode_flags + ["-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    # (C06.1) nothing in the binary names where it was built: the generated file, the
    # compiler's directory, the project root and the platform each get a fixed name
    # in the debug info and in `__FILE__`.
    _fixed = _FixedCompileDir().__enter__()
    _det_flags = srcpaths.gxx_prefix_flags(_prefix_map_pairs(exact=[
        _fixed.pair,
        (os.path.abspath(cpp_path), f"{srcpaths.BUILD_PREFIX}/{os.path.basename(cpp_path)}")]))
    result, elapsed = _run_with_spinner(
        # ADV-§1/§2 (Int overflow semantics): -fwrapv defines signed integer
        # overflow as two's-complement wraparound (Java-style) instead of leaving
        # it undefined. Without it, -O2 may assume overflow never happens and
        # MISCOMPILE the very overflow checks that make Yeet Ints checked (and
        # `1 << 70` etc. would be UB). Yeet Ints are checked — `+ - *` throw on
        # overflow — and this flag only makes the generated checks well-defined; the
        # one place Ints actually wrap is an `unchecked { }` block. Zero runtime
        # cost; applies in every build mode.
        # explicit hardening (stack protector, PIE, RELRO/now, noexecstack) in
        # every build mode, so a shipped binary gets it regardless of the host gcc's defaults.
        ["g++", "-std=c++17", "-fwrapv"] + HARDEN_COMPILE_FLAGS + mode_flags + _det_flags
            + ["-o", bin_path, cpp_path] + stdlib_cpp_files + extra_link_flags + HARDEN_LINK_FLAGS,
        label, env=_fixed.env
    )
    _fixed.__exit__(None, None, None)
    try:
        os.unlink(cpp_path)
    except OSError:
        pass

    if result.returncode != 0:
        had_error = translate_compile_errors(result.stderr, cpp_source, source, input_file, source_map=source_map)
        if not had_error:
            print(result.stderr, file=sys.stderr)
        sys.exit(1)

    suffix = dim("  [headless]") if headless else ""
    print(green(f"  ✓ Compiled {_disp}") +
          dim(f"  {elapsed:.1f}s") + suffix, file=sys.stderr)


def _compile_sdk(codegen, bin_path: str, app_dir: str, sdk_dir: str,
                 cpp_source: str, source: str, input_file: str,
                 build_mode: str = 'debug', source_map: dict = None,
                 unit_label: str = None):
    """Compile via pre-built SDK: write slim main.cpp + CMakeLists.txt, run cmake.

    bin_path    — where the final binary should land
    app_dir     — temp directory to write main.cpp and CMakeLists.txt into
    sdk_dir     — path to the pre-built Yeet SDK
    cpp_source  — the monolithic C++ (used for error translation only)
    source_map  — {file: source} for a program merged from several files
                  (`yeet test`), so a compile error lands on its own file
    unit_label  — banner name for a synthesized unit ("test suite (N tests)")
                  in place of the entry file's name
    A headless program (codegen.headless) includes UI's headless header and
    links the variant's library (COMPILE_REUSE W3); the caller has checked
    the SDK holds it (_sdk_for_program). Exits on compile failure.
    """
    import shutil
    _disp = unit_label if unit_label else os.path.basename(input_file)
    _headless = bool(getattr(codegen, 'headless', False))

    # Generate slim main.cpp (user code only, includes SDK headers)
    main_path = os.path.join(app_dir, "main.cpp")
    # (debugger D1) main_cpp is the text g++ sees: `#line` directives included in debug.
    _plain_main = codegen.generate_app_main()
    main_cpp = _with_line_directives(_plain_main, main_path, input_file, build_mode)
    _lined = main_cpp is not _plain_main
    with open(main_path, 'w') as f:
        f.write(main_cpp)

    # Generate app CMakeLists.txt
    codegen.emit_app_cmake(app_dir, sdk_dir)

    # Override the executable output name to match bin_path
    app_name = os.path.basename(bin_path)
    cmake_path = os.path.join(app_dir, "CMakeLists.txt")
    cmake_content = open(cmake_path).read()
    # The generated cmake uses the app_dir basename — patch it to the desired name
    old_name = os.path.basename(app_dir.rstrip('/\\')) or 'yeet_app'
    cmake_content = cmake_content.replace(
        f"project({old_name} CXX)",
        f"project({app_name} CXX)"
    ).replace(
        f"add_executable({old_name} main.cpp)",
        f"add_executable({app_name} main.cpp)"
    ).replace(
        f"target_link_libraries({old_name} PRIVATE",
        f"target_link_libraries({app_name} PRIVATE"
    ).replace(
        # wad native shims (1b-3c): compiled into the app target
        f"target_sources({old_name} PRIVATE",
        f"target_sources({app_name} PRIVATE"
    ).replace(
        f"target_include_directories({old_name} PRIVATE",
        f"target_include_directories({app_name} PRIVATE"
    )
    # Direct the binary output to bin_path's directory
    bin_dir = os.path.dirname(os.path.abspath(bin_path))
    cmake_content = cmake_content.rstrip() + f"\nset_target_properties({app_name} PROPERTIES\n    RUNTIME_OUTPUT_DIRECTORY \"{bin_dir}\")\n"
    if build_mode != 'release':
        # Same define the direct g++ path passes in debug (see mode_flags): the runtime
        # turns the Homelane re-entry detector on by default in a debug build.
        cmake_content += f"target_compile_definitions({app_name} PRIVATE YEET_DEBUG_BUILD=1)\n"
    if _lined:
        # (debugger D1) no C++ columns against Yeet lines — see _compile_monolithic.
        cmake_content += f"target_compile_options({app_name} PRIVATE -gno-column-info)\n"
    # (C06.1) nothing in the binary names where it was built — see _compile_monolithic.
    # The build directory is a fresh temporary one, so everything under it (main.cpp,
    # cmake's own working directory) maps as one prefix.
    for _flag in srcpaths.gxx_prefix_flags(_prefix_map_pairs(extra=[
            (app_dir, srcpaths.BUILD_PREFIX), (sdk_dir, srcpaths.PLATFORM_PREFIX + "/sdk")])):
        _q = _flag.replace('\\', '\\\\').replace('"', '\\"')
        cmake_content += f'target_compile_options({app_name} PRIVATE "{_q}")\n'
    with open(cmake_path, 'w') as f:
        f.write(cmake_content)

    # cmake configure
    build_dir = os.path.join(app_dir, "build")
    os.makedirs(build_dir, exist_ok=True)
    cmake_btype = "Release" if build_mode == 'release' else "Debug"
    # Sanitizer lanes (design v0.1 §4.5). YEET_TSAN=1 builds the app under
    # ThreadSanitizer (for a race hunt like the lanestorm stress demo); YEET_ASAN=1
    # under Address/UB. TSAN wins if both are set (the two can't co-link). The
    # app's own TU carries the header-inline UI/widget code, so it is instrumented;
    # the prebuilt SDK .a's are not — matching how the module tsan tests are built.
    if os.environ.get("YEET_TSAN") == "1":
        _san_defs = ["-DCMAKE_CXX_FLAGS=-fsanitize=thread -fno-omit-frame-pointer -g -O1",
                     "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread"]
    elif os.environ.get("YEET_ASAN") == "1":
        _san_defs = ["-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer -g",
                     "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined"]
    else:
        _san_defs = []
    result, elapsed = _run_with_spinner(
        ["cmake", "-S", app_dir, "-B", build_dir, f"-DCMAKE_BUILD_TYPE={cmake_btype}"] + _san_defs,
        f"  Configuring {_disp} (cmake)..."
    )
    if result.returncode != 0:
        print(red("\n  cmake configure failed:"), file=sys.stderr)
        # Try to translate errors against the slim main.cpp
        had_error = translate_compile_errors(result.stderr, main_cpp, source, input_file,
                                             source_map=source_map)
        if not had_error:
            print(result.stderr, file=sys.stderr)
        sys.exit(1)
    print(green(f"  ✓ Configured {_disp}") +
          dim(f"  {elapsed:.1f}s"), file=sys.stderr)

    # cmake build
    cpu_count = os.cpu_count() or 4
    result, elapsed = _run_with_spinner(
        ["cmake", "--build", build_dir, "--", f"-j{cpu_count}"],
        f"  Compiling {_disp}..."
    )
    if result.returncode != 0:
        # Translate g++ errors (emitted to stderr by cmake --build) against slim main.cpp
        had_error = translate_compile_errors(result.stderr, main_cpp, source, input_file,
                                             source_map=source_map)
        if not had_error:
            print(result.stderr, file=sys.stderr)
        sys.exit(1)

    # Find the built binary anywhere under build_dir and copy it to bin_path.
    # More robust than RUNTIME_OUTPUT_DIRECTORY which can cause ENOTDIR errors.
    built = None
    for _root, _dirs, _files in os.walk(build_dir):
        for _fname in _files:
            if _fname == app_name:
                _cand = os.path.join(_root, _fname)
                if os.access(_cand, os.X_OK):
                    built = _cand
                    break
        if built:
            break
    if built:
        os.makedirs(os.path.dirname(os.path.abspath(bin_path)), exist_ok=True)
        shutil.copy2(built, bin_path)
        os.chmod(bin_path, 0o755)

    print(green(f"  ✓ Compiled {_disp}") +
          dim(f"  {elapsed:.1f}s") +
          dim(f"  [SDK]") + (dim("  [headless]") if _headless else ""), file=sys.stderr)


# ─────────────────────────────────────────────────────────────────────────────
# Main
# ─────────────────────────────────────────────────────────────────────────────

# ─────────────────────────────────────────────────────────────────────────────
# Shared pipeline helper
# ─────────────────────────────────────────────────────────────────────────────

def _parse_and_codegen(input_file: str, tokens_only=False, ast_only=False,
                       headless=False, cycle_report=False, strict_cycles=False, release=False,
                       value_report=False,
                       traces=False, explain_lanes=False, line_marks=False):
    """Lex, parse, resolve includes, and run codegen on a .yeet file.

    Returns (source, program, codegen, cpp_source, imported_modules).
    Prints errors and calls sys.exit(1) on failure.
    tokens_only / ast_only stop early and exit(0) after printing.
    release: the build is in release mode (unused imports are errors, D12).
    line_marks: the C++ is going to the compiler in a debug build, so mark
        each statement's end for `#line` placement (debugger D1; the compile
        step turns the marks into directives — see _with_line_directives).
    """
    try:
        with open(input_file, 'r', encoding='utf-8') as f:
            source = f.read()
    except FileNotFoundError:
        print(red(f"\n  Error: file not found: {input_file}\n"), file=sys.stderr)
        sys.exit(1)
    except UnicodeDecodeError as e:
        # ADV-§2 Low: a non-UTF-8 source byte used to crash with a Python
        # UnicodeDecodeError traceback. Report it as a Yeet diagnostic instead.
        print(red(f"\n  Error: {input_file} is not valid UTF-8 — "
                  f"byte 0x{e.object[e.start]:02x} at offset {e.start}\n"), file=sys.stderr)
        sys.exit(1)

    try:
        lexer = Lexer(source)
        tokens = lexer.tokenize()
    except RecursionError:
        # ADV-§2 Low: pathologically deep input used to crash with a Python
        # RecursionError traceback.
        print_error("Lexer error", input_file, source, 1, 1,
                    "input is nested too deeply to lex")
        sys.exit(1)
    except LexerError as e:
        print_error("Lexer error", input_file, source, e.line, e.col, e.raw_message)
        sys.exit(1)

    if tokens_only:
        for tok in tokens:
            print(tok)
        sys.exit(0)

    try:
        parser = Parser(tokens)
        program = parser.parse()
    except RecursionError:
        # ADV-§2 Low: deeply nested source used to crash with a Python traceback.
        print_error("Parse error", input_file, source, 1, 1,
                    "input is nested too deeply to parse")
        sys.exit(1)
    except ParseError as e:
        tok = e.token
        line = tok.line if tok else 1
        col  = tok.col  if tok else 1
        msg, hint = _parse_error_text(e, source)
        print_error("Parse error", input_file, source, line, col, msg, hint=hint)
        sys.exit(1)

    # ── Resolve the build: entry, src/, includes, wads (step 1b-3a) ────
    base_dir = os.path.dirname(os.path.abspath(input_file))
    global _DISPLAY_ROOT
    _DISPLAY_ROOT = _load_project(base_dir).get('_project_root') or _DISPLAY_ROOT
    _build = _resolve_build([input_file], _load_project(base_dir), preparsed={input_file: program},
                            release=release)
    program = _build.merged_program(topo_sort_declarations)
    _warn_multiclass_files(program, base_dir)

    if ast_only:
        print_ast(program)
        sys.exit(0)

    try:
        codegen = CppCodeGen()
        codegen.load_wad_externs(getattr(program, '_wad_extern_dirs', []))
        imported_modules = _imported_modules(program.imports)
        _decls = getattr(program, "declarations", [])
        def _any_conforms(marker):
            return any(getattr(d, "__class__", type(None)).__name__ == "ClassDecl"
                       and marker in getattr(d, "protocols", [])
                       for d in _decls)
        # A class declared `<Serializable>` gets a generated fromJSON() that uses
        # the data module's JSON parser; a `<Reflectable>` class inherits the
        # Reflect module's base + Mirror. Pull those modules in automatically.
        if _any_conforms("Serializable"):
            imported_modules.add(_module_key("Yeet.Foundation.Data"))
        if _any_conforms("Reflectable"):
            imported_modules.add(_module_key("Yeet.Foundation.Reflect"))
        codegen.imported_modules = imported_modules
        codegen.yeet_source_file = os.path.abspath(input_file)
        codegen.headless = headless
        codegen.value_report = value_report
        # Release builds reject a non-void method that can fall off the end
        # (A9); debug builds only warn. check_semantics reads this flag.
        codegen._release_build = release
        # ADV-§7: `--traces` keeps crash instrumentation even in a release build.
        codegen._force_traces = traces
        # (debugger D1) `#line` directives are a debug-build feature; release is untouched.
        codegen._line_directives = bool(line_marks) and not release and _line_directives_enabled()

        # ── Populate Payload stores from yeet.json + the assets/ folder ──────
        # Two separate stores (no shared keyspace):
        #   constants  ([Payload get:])  — inline string scalars in payload section
        #   assets     ([Payload file:]) — text files from the fixed assets/ dir
        project = _load_project(base_dir)
        # (C06.1) output paths are relative to the project root — a script's own folder.
        _install_source_paths((project or {}).get('_project_root') or base_dir)
        if project:
            payload_section = project.get('payload', {})
            proj_root = os.path.realpath(project.get('_project_root', base_dir))
            # Inline string constants -> constants store. ('assets' is no longer a
            # configurable key — the asset folder is the fixed location below.)
            for k, v in payload_section.items():
                if k != 'assets' and isinstance(v, str):
                    codegen.build_constants[k] = v
            # Embedded files -> assets store (canonical location: <project>/assets;
            # traversal-guarded — see _embed_payload_assets).
            _embed_payload_assets(codegen, proj_root)
            codegen.build_project_root = project.get('_project_root', base_dir)

        cpp_source = codegen.generate(program)
    except CodeGenError as e:
        _report_codegen_error(e, codegen, input_file, source)

    # ── ARC ownership auditing (Gap C) ───────────────────────────────
    # The aggregated unresolved-cycle report is printed by the analyzer itself.
    # These flags add the on-demand full graph dump and CI enforcement.
    if cycle_report:
        print(codegen.format_ownership_graph(), file=sys.stderr)
    # ── Onevalue D2 boxing audit ──
    if value_report:
        print(codegen.format_value_report(), file=sys.stderr)
    # ── Homelane: the crossing set and why ──
    if explain_lanes:
        print("\n" + codegen.explain_lanes(os.path.basename(input_file)) + "\n", file=sys.stderr)
    if strict_cycles and codegen._unresolved_cycles:
        n = len(codegen._unresolved_cycles)
        _msg = f"{n} unresolved retain cycle{'s' if n != 1 else ''} (--strict-cycles)"
        if not _diag_record("error", "ownership", input_file, 1, 1, _msg,
                            hint="annotate each cycle with 'weak { }', or drop --strict-cycles"):
            print(red(f"\n  error: {_msg}\n"), file=sys.stderr)
        sys.exit(1)

    return source, program, codegen, cpp_source, imported_modules


# ─────────────────────────────────────────────────────────────────────────────
# Subcommand implementations
# ─────────────────────────────────────────────────────────────────────────────

def _require_yeet_file(path):
    """Exit with a clear error if path doesn't look like a .yeet source file."""
    if path and not path.endswith('.yeet'):
        ext = os.path.splitext(path)[1] or '(no extension)'
        print(red(f"\n  Error: '{os.path.basename(path)}' is not a Yeet source file {dim(ext)}\n"
                  f"  Expected a file ending in .yeet\n"),
              file=sys.stderr)
        sys.exit(1)


# `run` is the yeet CLI's: it builds through `yeetc.py build`
# and executes the binary itself with inherited streams — the program gets the developer's
# terminal and Ctrl-C ends it cleanly, with no Python in between.


def _resolve_build_target(args):
    """Return (input_file, output_path) by resolving args against yeet.json.

    Rules:
      - If args.input ends with .yeet OR is an existing file path → explicit
        file mode: behave exactly as before, ignore yeet.json entirely.
      - Otherwise → project mode: load yeet.json and look up the target.
        args.input is treated as a target name (None = default '_' target).
      - args.output always overrides whatever yeet.json says.
    """
    raw = args.input  # may be None, a .yeet path, or a target name

    # ── Explicit file mode ────────────────────────────────────────────
    if raw and (raw.endswith('.yeet') or os.path.isfile(raw)):
        stem   = os.path.splitext(os.path.basename(raw))[0]
        output = args.output or os.path.join('.', stem)
        return raw, os.path.abspath(output)

    # ── Project mode ──────────────────────────────────────────────────
    project = _load_project('.')

    # --list: print available targets and exit
    if getattr(args, 'list', False):
        targets = project.get('targets', {})
        if not targets:
            # fall back to legacy 'entry' field
            entry = project.get('entry')
            if entry:
                print(green(f"  Default target: {entry}"), file=sys.stderr)
            else:
                print(red("  No targets defined in yeet.json"), file=sys.stderr)
        else:
            print(green("  Available targets:"), file=sys.stderr)
            for name, t in targets.items():
                marker = ' (default)' if name == '_' else ''
                print(f"    {name}{marker}  →  {t.get('input','?')} → {t.get('output','?')}",
                      file=sys.stderr)
        sys.exit(0)

    # Determine which target to use
    target_name = raw or '_'   # None means default
    targets = project.get('targets', {})

    if targets:
        if target_name not in targets:
            # Friendly error listing what's available
            available = ', '.join(targets.keys())
            print(red(f"\n  Error: target '{target_name}' not found in yeet.json."),
                  file=sys.stderr)
            print(dim(f"  Available targets: {available}"), file=sys.stderr)
            sys.exit(1)
        t = targets[target_name]
        input_file = t.get('input') or project.get('entry')
        output     = args.output or t.get('output')
    else:
        # Legacy: no 'targets' key — fall back to 'entry' field
        if target_name != '_':
            print(red(f"\n  Error: target '{target_name}' specified but yeet.json "                       "has no 'targets' defined."), file=sys.stderr)
            sys.exit(1)
        input_file = project.get('entry')
        output     = args.output

    if not input_file:
        print(red("\n  Error: no input file. Either specify a .yeet file, "                   "add 'entry' or 'targets' to yeet.json, or run 'yeet init'."),
              file=sys.stderr)
        sys.exit(1)

    # Resolve input relative to project root if not absolute
    proj_root = project.get('_project_root', '.')
    if not os.path.isabs(input_file):
        input_file = os.path.join(proj_root, input_file)

    if not output:
        stem   = os.path.splitext(os.path.basename(input_file))[0]
        output = os.path.join(proj_root, stem)
    elif not os.path.isabs(output):
        # Relative output from yeet.json is relative to project root, not cwd
        output = os.path.join(proj_root, output)

    return input_file, os.path.abspath(output)


def _do_build(input_file, bin_path, args, mode):
    """Transpile + compile ``input_file`` to ``bin_path`` in the given mode.

    Shared by `yeet build` (debug) and `yeet release` (optimised)."""
    headless = getattr(args, 'headless', False)
    print(dim(f"  Transpiling {os.path.basename(input_file)}..."), file=sys.stderr)
    t0 = time.time()
    source, program, codegen, cpp_source, imported_modules = _parse_and_codegen(
        input_file, headless=headless,
        cycle_report=getattr(args, 'cycle_report', False),
        value_report=getattr(args, 'value_report', False),
        strict_cycles=getattr(args, 'strict_cycles', False),
        explain_lanes=getattr(args, 'explain_lanes', False),
        release=(mode == 'release'),
        traces=getattr(args, 'traces', False),
        line_marks=(mode != 'release'))
    # a program is built into an executable, and an executable starts at
    # `+ main`. Without one the build used to end at the linker ("undefined reference
    # to `main'"); it ends here, in Yeet's terms.
    if "int main(int argc" not in cpp_source and not os.environ.get("YEET_N3_OFF"):
        print(red(f"\n  ✖  {os.path.basename(input_file)} has no entry point: no class declares `+ main`"),
              file=sys.stderr)
        print(dim("  →  add `+ (void) main { … }` to one class — the program starts there\n"), file=sys.stderr)
        sys.exit(1)
    print(green(f"  ✓ Transpiled {os.path.basename(input_file)}") +
          dim(f"  {time.time() - t0:.1f}s"), file=sys.stderr)
    # A --headless build (Blend2D-only Window, no window, no display) links the
    # SDK's headless UI library when the SDK holds one (COMPILE_REUSE W3) and
    # builds monolithically otherwise — as any UI program does against an SDK
    # built without Blend2D (_sdk_for_program).
    sdk_dir = _sdk_for_program(_load_sdk_path(), imported_modules, headless=headless)
    keep_tmp = getattr(args, 'keep_tmp', False)
    print(dim(f"  Build mode: {mode}"), file=sys.stderr)
    # Make sure the output directory exists (release builds target a subfolder).
    _out_dir = os.path.dirname(bin_path)
    if _out_dir:
        os.makedirs(_out_dir, exist_ok=True)
    if keep_tmp:
        import tempfile as _tf
        tmpdir = _tf.mkdtemp(prefix='yeet_build_')
        print(dim(f"  ── keeping build dir: {tmpdir}"), file=sys.stderr)
        try:
            if sdk_dir:
                _compile_sdk(codegen, bin_path, tmpdir, sdk_dir, cpp_source, source, input_file,
                             build_mode=mode)
            else:
                _compile_monolithic(cpp_source, bin_path, imported_modules, source,
                                    input_file, headless=headless, build_mode=mode,
                                    externals=getattr(codegen, '_external_modules', None))
        finally:
            print(dim(f"  ── build dir preserved: {tmpdir}"), file=sys.stderr)
    else:
        with tempfile.TemporaryDirectory() as tmpdir:
            if sdk_dir:
                _compile_sdk(codegen, bin_path, tmpdir, sdk_dir, cpp_source, source, input_file,
                             build_mode=mode)
            else:
                _compile_monolithic(cpp_source, bin_path, imported_modules, source,
                                    input_file, headless=headless, build_mode=mode,
                                    externals=getattr(codegen, '_external_modules', None))


def _project_test_files(args):
    """The test files `yeet test` would run for the project in the current
    folder, or [] when the build is not a project build with tests: an explicit
    .yeet file (`yeet release app.yeet`) has no project, and a project without
    tests/*Tests.yeet has nothing to run."""
    import glob as _glob
    raw = getattr(args, 'input', None)
    if raw and (raw.endswith('.yeet') or os.path.isfile(raw)):
        return []
    project = _load_project('.')
    if not project.get('_project_file'):
        return []
    return sorted(_glob.glob(os.path.join(project['tests'], '**', '*Tests.yeet'), recursive=True))


def _run_tests_after_build(args, built):
    """Run the project's tests after a successful build: always for `yeet release`,
    and for `yeet build --test`. The tests are `yeet test`, in a process of their
    own. A failure exits non-zero and KEEPS what was built (`built` is where it
    is), so scripts and the platform build stop while the binary stays for
    inspection. A build with no project, or a project with no tests, runs nothing."""
    tests = _project_test_files(args)
    if not tests:
        return
    print(dim(f"  Running the project's tests ({len(tests)} test file(s))…"), file=sys.stderr)
    sys.stderr.flush()
    r = subprocess.run([sys.executable, os.path.abspath(__file__), 'test'])
    if r.returncode != 0:
        print(red("  ✖ The build succeeded and its tests failed.") +
              dim(f"  The build is kept: {os.path.relpath(built)}"), file=sys.stderr)
        sys.exit(r.returncode)
    print(green("  ✓ Built and tested") + dim(f"  ({os.path.relpath(built)})"), file=sys.stderr)


def _resolve_sanitize(args):
    """The sanitizer for this build, or None. A --sanitize flag wins; otherwise, in
    project mode, the target's \"sanitize\" property in yeet.json. Only ever consulted
    by `yeet build` — `yeet release` never sanitizes."""
    cli = getattr(args, 'sanitize', None)
    if cli:
        return cli
    raw = getattr(args, 'input', None)
    if raw and (raw.endswith('.yeet') or os.path.isfile(raw)):
        return None                              # explicit file mode: no project, no property
    try:
        project = _load_project('.')
    except SystemExit:
        return None
    targets = project.get('targets', {})
    t = targets.get(raw or '_', {}) if isinstance(targets, dict) else {}
    val = t.get('sanitize') if isinstance(t, dict) else None
    if val is None:
        return None
    if val not in ('asan', 'tsan'):
        print(red(f"\n  Error: yeet.json target \"sanitize\" must be \"asan\" or \"tsan\", "
                  f"not {val!r}"), file=sys.stderr)
        sys.exit(1)
    return val


def _apply_sanitize(san):
    """Map a resolved sanitizer onto the env the build already reads (YEET_ASAN /
    YEET_TSAN). Clears both first so a stale env var can't leak in."""
    os.environ.pop("YEET_ASAN", None)
    os.environ.pop("YEET_TSAN", None)
    if san == 'asan':
        os.environ["YEET_ASAN"] = "1"
    elif san == 'tsan':
        os.environ["YEET_TSAN"] = "1"


# ── a project's build version ────────────────────────────
# A project whose yeet.json names a "versionFile" (the CLI's is assets/version.txt, which its
# binary bakes in as a Payload) has that file stamped before it is compiled:
#   `yeet build`    the platform's X.Y.Z plus a fourth segment, one higher on each build
#                   (X.Y.Z.1, X.Y.Z.2, …), so a rebuild between platform builds says so;
#   `yeet release`  the platform's X.Y.Z exactly — a release is the platform's version.
# yeet-platform builds the CLIs into its scratch area with YEET_VERSION_STAMP (their own
# X.Y.Z.M, X.Y.Z on a release) and puts the file back afterwards;
# YEET_VERSION_EXACT=1 stamps X.Y.Z as a release does. The platform version is
# the version.txt of the SDK the build links (install stamps it there), else the
# platform/version.txt beside this compiler. A failed build puts the file back as it was.

def _platform_version():
    for base in (_load_sdk_path(), os.path.dirname(os.path.dirname(os.path.abspath(__file__)))):
        if not base:
            continue
        try:
            with open(os.path.join(base, "version.txt")) as f:
                v = f.read().strip()
        except OSError:
            continue
        if re.fullmatch(r"\d+\.\d+\.\d+", v):
            return v
    return None


def _stamp_project_version(kind):
    """Stamp the project's versionFile for a `build` or a `release` (see above). Returns
    (path, previous text) to restore on failure, or None when there is nothing to stamp."""
    project = _load_project('.')
    rel = project.get('versionFile')
    if not rel:
        return None
    root = project.get('_project_root', '.')
    path = os.path.realpath(os.path.join(root, rel))
    if not path.startswith(os.path.realpath(root) + os.sep):
        print(red(f"\n  Error: yeet.json versionFile '{rel}' is outside the project.\n"), file=sys.stderr)
        sys.exit(1)
    base = _platform_version()
    if base is None:
        print(yellow("  ⚠ versionFile: no platform version found (no SDK version.txt or "
                     "platform/version.txt); left as it is"), file=sys.stderr)
        return None
    try:
        with open(path) as f:
            old = f.read()
    except OSError:
        old = None
    if os.environ.get("YEET_VERSION_STAMP"):
        # yeet-platform builds a CLI into its scratch area with the version it
        # gives (X.Y.Z.M, M counted with the installed tools), and puts the file back after
        # the build: a platform build writes nothing to the tree
        new = os.environ["YEET_VERSION_STAMP"].strip()
    elif kind == "release" or os.environ.get("YEET_VERSION_EXACT") == "1":
        new = base
    else:
        parts = (old or "").strip().split(".")
        n = int(parts[3]) + 1 if (len(parts) == 4 and ".".join(parts[:3]) == base and parts[3].isdigit()) else 1
        new = f"{base}.{n}"
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(new)                                   # bare number, no newline (as _apply_bump)
    if new != (old or "").strip():
        print(dim(f"  Version  : {new}  ({rel})"), file=sys.stderr)
    return path, old


def _restore_project_version(stamp):
    if not stamp:
        return
    path, old = stamp
    try:
        with open(path) as f:
            if old is not None and f.read() == old:
                return                     # as it was: leave the file (and its time) alone
    except OSError:
        pass
    try:
        if old is None:
            os.remove(path)
        else:
            with open(path, "w") as f:
                f.write(old)
    except OSError:
        pass


def cmd_build(args):
    _apply_sanitize(_resolve_sanitize(args))
    if _resolve_sanitize(args):
        print(dim(f"  Sanitizer: {_resolve_sanitize(args)} (diagnostic build; not for release)"),
              file=sys.stderr)
    input_file, bin_path = _resolve_build_target(args)
    # `build` is the debug build: a re-runnable binary with debug symbols. Use
    # `release` for an optimised, bundled artifact. --release/--debug still override.
    mode = _resolve_build_mode(args, 'debug')
    _stamp = _stamp_project_version("build")
    try:
        _do_build(input_file, bin_path, args, mode)
    except BaseException:
        _restore_project_version(_stamp)
        raise
    if os.environ.get("YEET_VERSION_STAMP"):
        _restore_project_version(_stamp)     # baked in; the tree keeps its own
    # `yeet build` does not run tests; `yeet build --test` does (`yeet release` always does).
    if getattr(args, 'test', False):
        _run_tests_after_build(args, bin_path)


def cmd_debug(args):
    """`yeet debug` (debugger D4): build the debug binary, then debug it at Yeet level.

    The build is `yeet build`'s debug build — its `#line` directives (D1) are what let
    the engine (lldb, through its DAP server) speak `.yeet` files and lines. The
    session and the terminal front end are debug_session.py / debug_repl.py; this is
    only the launcher. docs/yeet_debugger_design.md §4.2, §5.3."""
    _require_debugger()
    if getattr(args, 'dap', False):
        # (debugger D5) An editor's debug adapter: DAP on stdin/stdout. The editor's
        # launch request says what to build and debug; nothing is built up front,
        # and nothing but DAP may be written to stdout.
        from transpiler import debug_server

        def _dap_trace(direction, message):
            print(f"  dap {direction} {str(message)[:400]}", file=sys.stderr)
        sys.exit(debug_server.serve(trace=_dap_trace if getattr(args, 'trace_dap', False) else None))
    input_file, bin_path = _resolve_build_target(args)
    _do_build(input_file, bin_path, args, 'debug')
    sys.exit(_debug_program(bin_path, input_file, args, list(getattr(args, 'args', None) or [])))


def _require_debugger():
    """Exit with what to do when the debugger cannot work here."""
    from transpiler import debug_dap
    if not _line_directives_enabled():
        print(red("\n  ✖  YEET_NO_LINE_DIRECTIVES=1 is set: without `#line` directives the debugger "
                  "cannot map the program to its .yeet lines. Unset it to debug.\n"), file=sys.stderr)
        sys.exit(1)
    if not debug_dap.find_adapter():
        print(red("\n  ✖  no lldb-dap found — the debugger's engine is LLDB."), file=sys.stderr)
        print(dim("  →  install it (`sudo apt install lldb`), or set YEET_LLDB_DAP to the adapter's path\n"),
              file=sys.stderr)
        sys.exit(1)


def _debug_program(bin_path, input_file, args, program_args) -> int:
    """Debug a built binary at the terminal (`yeet debug`, `yeet test --debug`):
    the session, the REPL, and the commands given on the command line. Returns
    the debugger's exit status."""
    from transpiler import debug_repl, debug_session
    root = os.path.dirname(os.path.abspath(input_file))
    _d = root
    while True:                                   # the project root: the nearest yeet.json above the entry
        if os.path.exists(os.path.join(_d, 'yeet.json')):
            root = _d
            break
        _parent = os.path.dirname(_d)
        if _parent == _d:
            break
        _d = _parent

    def _program_output(category, text):
        stream = sys.stderr if category == "stderr" else sys.stdout
        stream.write(text)
        stream.flush()

    def _trace(direction, message):
        print(dim(f"  dap {direction} {str(message)[:400]}"), file=sys.stderr)

    # At a terminal the program runs ON it — it reads the keyboard, sees the window,
    # can go full-screen — and the prompt takes the terminal back at each stop.
    # Anywhere else (a pipe, a test, --no-tty) it runs on the engine's own
    # pseudo-terminal: its output is relayed and nothing is connected to its stdin.
    on_terminal = (not getattr(args, 'no_tty', False)) and sys.stdin.isatty() and sys.stdout.isatty()
    session = debug_session.DebugSession(
        bin_path, args=list(program_args), cwd=os.getcwd(),
        on_output=_program_output, trace=_trace if getattr(args, 'trace_dap', False) else None,
        terminal=on_terminal,
        # (C06.1) the binary names its sources relative to the project root; the
        # build that just ran knows where that — and the platform — are here.
        source_root=root,
        source_map=(_build_paths().source_map() if _build_paths() is not None else None))
    repl = debug_repl.DebugRepl(session, input_file, project_root=root)
    commands = [f"break {loc}" for loc in (getattr(args, 'breakpoints', None) or [])]
    commands += list(getattr(args, 'commands', None) or [])
    return repl.run(commands, interactive=not getattr(args, 'batch', False))


def _release_subfolder(parent_dir, naming, project, explicit_name):
    """Pick the per-release subfolder name under the release dir.

    Lets successive releases coexist instead of overwriting each other. Driven by
    yeet.json ``release.naming`` (or --naming), or a literal --name:
      flat        (default)  build straight into the release dir (overwrites)
      version                vX.Y.Z from the project version
      timestamp              YYYYMMDD-HHMMSS (local time) — always unique
      increment              zero-padded next free integer (0001, 0002, …)
    An explicit name always wins. Returns '' for flat."""
    if explicit_name:
        return explicit_name
    naming = (naming or 'flat').strip().lower()
    if naming in ('flat', '', 'none'):
        return ''
    if naming == 'version':
        return 'v' + str(project.get('version', '0.0.0'))
    if naming == 'timestamp':
        import datetime
        return datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    if naming in ('increment', 'incremental'):
        existing = []
        if os.path.isdir(parent_dir):
            for n in os.listdir(parent_dir):
                if n.isdigit() and os.path.isdir(os.path.join(parent_dir, n)):
                    existing.append(int(n))
        nxt = (max(existing) + 1) if existing else 1
        return f"{nxt:04d}"
    print(yellow(f"  ⚠ unknown release naming '{naming}', using flat"), file=sys.stderr)
    return ''


def _resolve_release_target(args):
    """Resolve (input_file, bin_path, release_dir, bundle, proj_root) for `release`.

    The binary lands in the project's release folder (yeet.json ``release.dir``,
    default 'release', overridable with -o). With ``release.naming`` (or --naming /
    --name) the build goes into a per-release subfolder so successive releases sit
    side by side instead of overwriting.

    ``bundle`` lists external runtime content — files *and whole folders* in the
    project root — to copy *alongside* the binary. Folders are copied wholesale,
    keeping their layout (templates/ → <dest>/templates/), so the program can open
    them by the same relative path it uses in development.

    NOTE: this is distinct from Payload ``assets/``, which are baked *into* the
    binary at compile time. ``bundle`` is for content the program reads from disk
    at runtime, which therefore must travel next to the executable."""
    raw = args.input
    project = _load_project('.')
    proj_root = project.get('_project_root', '.')

    rel_cfg = project.get('release', {})
    if not isinstance(rel_cfg, dict):
        rel_cfg = {}

    # Parent release folder (-o override, else release.dir, else 'release').
    parent_dir = getattr(args, 'output', None) or rel_cfg.get('dir', 'release')
    if not os.path.isabs(parent_dir):
        parent_dir = os.path.join(proj_root, parent_dir)
    parent_dir = os.path.abspath(parent_dir)

    naming = getattr(args, 'naming', None) or rel_cfg.get('naming', 'flat')
    explicit = getattr(args, 'name', None)

    # --list: show targets + where release would put things, then exit.
    if getattr(args, 'list', False):
        targets = project.get('targets', {})
        rdir = rel_cfg.get('dir', 'release')
        if targets:
            print(green("  Available targets:"), file=sys.stderr)
            for name, t in targets.items():
                marker = ' (default)' if name == '_' else ''
                print(f"    {name}{marker}  →  {t.get('input','?')} → {rdir}/{os.path.basename(t.get('output','') or '')}",
                      file=sys.stderr)
        else:
            entry = project.get('entry')
            print(green(f"  Default entry: {entry}") if entry
                  else red("  No targets defined in yeet.json"), file=sys.stderr)
        sub = _release_subfolder(parent_dir, naming, project, explicit)
        where = os.path.join(rdir, sub) if sub else rdir
        print(dim(f"  Release folder: {where}  (naming: {explicit and 'name=' + explicit or (naming or 'flat')})"),
              file=sys.stderr)
        if rel_cfg.get('bundle'):
            print(dim(f"  Bundled content: {', '.join(rel_cfg['bundle'])}"), file=sys.stderr)
        sys.exit(0)

    target_bundle = []

    # ── Explicit file mode ────────────────────────────────────────────
    if raw and (raw.endswith('.yeet') or os.path.isfile(raw)):
        input_file = raw
        bin_name = os.path.splitext(os.path.basename(raw))[0]
    else:
        # ── Project mode ──────────────────────────────────────────────
        target_name = raw or '_'
        targets = project.get('targets', {})
        if targets:
            if target_name not in targets:
                available = ', '.join(targets.keys())
                print(red(f"\n  Error: target '{target_name}' not found in yeet.json."),
                      file=sys.stderr)
                print(dim(f"  Available targets: {available}"), file=sys.stderr)
                sys.exit(1)
            t = targets[target_name]
            input_file = t.get('input') or project.get('entry')
            out = t.get('output')
            bin_name = (os.path.basename(out) if out
                        else (os.path.splitext(os.path.basename(input_file))[0] if input_file else None))
            target_bundle = list(t.get('bundle', []) or [])
        else:
            if target_name != '_':
                print(red(f"\n  Error: target '{target_name}' specified but yeet.json "
                          "has no 'targets' defined."), file=sys.stderr)
                sys.exit(1)
            input_file = project.get('entry')
            bin_name = (os.path.splitext(os.path.basename(input_file))[0]
                        if input_file else None)

        if not input_file:
            print(red("\n  Error: no input file. Either specify a .yeet file, "
                      "add 'entry' or 'targets' to yeet.json, or run 'yeet init'."),
                  file=sys.stderr)
            sys.exit(1)
        if not os.path.isabs(input_file):
            input_file = os.path.join(proj_root, input_file)

    # Per-release subfolder so successive releases don't collide.
    sub = _release_subfolder(parent_dir, naming, project, explicit)
    release_dir = os.path.join(parent_dir, sub) if sub else parent_dir
    release_dir = os.path.abspath(release_dir)

    bundle = list(rel_cfg.get('bundle', []) or []) + target_bundle
    bin_path = os.path.join(release_dir, bin_name)
    return (os.path.abspath(input_file), os.path.abspath(bin_path),
            release_dir, bundle, proj_root)


def cmd_release(args):
    import shutil
    # A release is the shippable artifact; it is never sanitized (
    # ). An explicit --sanitize is refused; a target's yeet.json "sanitize"
    # property is simply ignored here (so leaving it set never breaks a release).
    if getattr(args, 'sanitize', None):
        print(red("\n  Error: sanitizers aren't allowed on a release build "
                  "(a sanitized binary is ~2-15x slower and aborts on the first finding, "
                  "so it must not ship)."), file=sys.stderr)
        print(dim("  Run the hunt on a debug build instead: "
                  f"yeet build --sanitize={args.sanitize}"), file=sys.stderr)
        sys.exit(1)
    _apply_sanitize(None)                        # release is always clean, even if the env had a flag
    input_file, bin_path, release_dir, bundle, proj_root = _resolve_release_target(args)
    os.makedirs(release_dir, exist_ok=True)
    # `release` is optimised by default; --debug still overrides for a quick check.
    mode = _resolve_build_mode(args, 'release')
    _stamp = _stamp_project_version("release")
    try:
        _do_build(input_file, bin_path, args, mode)
    except BaseException:
        _restore_project_version(_stamp)
        raise

    # Copy bundled runtime content next to the binary. These are NOT Payload assets
    # (those are baked into the binary at compile time) — they are files and folders
    # the program opens from disk at runtime, so they must ship alongside it.
    # Relative entries keep their layout under the release folder (templates/ →
    # <release>/templates/); absolute entries are copied by basename.
    copied = []
    missing = []
    for b in bundle:
        src = b if os.path.isabs(b) else os.path.join(proj_root, b)
        if not os.path.exists(src):
            missing.append(b)
            continue
        dst = os.path.join(release_dir, os.path.basename(b) if os.path.isabs(b) else b)
        os.makedirs(os.path.dirname(dst) or release_dir, exist_ok=True)
        if os.path.isdir(src):
            shutil.copytree(src, dst, dirs_exist_ok=True)
        else:
            shutil.copy2(src, dst)
        copied.append(os.path.relpath(dst, release_dir) + ('/' if os.path.isdir(src) else ''))

    # The license texts under which the runtime inside the binary is distributed:
    # the GPLv3 and the Yeet Runtime Library Exception. Copied from the SDK the
    # program was built against (the SDK installer places them there), so the
    # release folder documents on what terms the program's author may ship it.
    _sdk_for_lic = _load_sdk_path()
    for _lic in ('LICENSE', 'LICENSE.RUNTIME-EXCEPTION'):
        _src = os.path.join(_sdk_for_lic, _lic) if _sdk_for_lic else None
        if _src and os.path.exists(_src):
            _dst = os.path.join(release_dir, 'YEET-' + _lic)
            shutil.copyfile(_src, _dst)
            copied.append(os.path.relpath(_dst, release_dir))

    rel = os.path.relpath(release_dir)
    print(green(f"  ✓ Release ready in {rel}/") +
          dim(f"  ({os.path.basename(bin_path)}"
              f"{', ' + str(len(copied)) + ' bundled item(s)' if copied else ''})"),
          file=sys.stderr)
    for c in copied:
        print(dim(f"    + {c}"), file=sys.stderr)
    for m in missing:
        print(yellow(f"    ⚠ bundle entry not found, skipped: {m}"), file=sys.stderr)

    # A release is built AND tested: the project's tests run after every release
    # build (the release folder is kept if they fail; the command exits non-zero).
    _run_tests_after_build(args, release_dir)


def cmd_check(args):
    if getattr(args, 'json', False):
        return _cmd_check_json(args)
    _require_yeet_file(args.input)
    source, program, codegen, cpp_source, imported_modules = _parse_and_codegen(
        args.input, tokens_only=getattr(args, 'tokens', False),
        ast_only=getattr(args, 'ast', False),
        cycle_report=getattr(args, 'cycle_report', False),
        value_report=getattr(args, 'value_report', False),
        strict_cycles=getattr(args, 'strict_cycles', False),
        explain_lanes=getattr(args, 'explain_lanes', False))
    decl_count = len(program.declarations)
    print(green(f"  ✓ {os.path.basename(args.input)} — OK "
                f"({decl_count} declaration{'s' if decl_count != 1 else ''})"),
          file=sys.stderr)


# The shape of `check --json`'s output; bump it when a key changes meaning.
CHECK_JSON_SCHEMA = 1


def _cmd_check_json(args):
    """`check --json`: exactly one JSON object on stdout, whatever happens.

        {"schema": 1, "file": <abs path>, "ok": <no errors>,
         "errors": [...], "warnings": [...], "notes": [...]}

    Each diagnostic is {"severity", "kind", "file", "line", "col", "message", "hint", "note"};
    "file" is absolute (an error can be in an included file or a src/ file, not the entry), and a
    diagnostic with no source position is at line 1, col 1 of its file. `kind` is lexer, parse,
    import, build, compile, style, payload, ownership, lanes, io or internal. Exit status 1 when
    there is an error, else 0. The diagnostics are recorded instead of printed (_DIAG_SINK); any
    other text the run writes goes to stderr, and an exit that recorded no error becomes one from
    that text, so no failure is silent. Before this, a parse or null-safety error printed its panel
    and called sys.exit(1), which `except Exception` never saw: stdout stayed empty."""
    import io as _io
    import json as _json
    import contextlib as _ctx
    global _DIAG_SINK
    if getattr(args, 'tokens', False) or getattr(args, 'ast', False):
        print(red("\n  Error: --json cannot be combined with --tokens or --ast.\n"), file=sys.stderr)
        sys.exit(2)
    sink = []
    _DIAG_SINK = sink
    CppCodeGen.diagnostic_sink = sink
    err_buf, out_buf = _io.StringIO(), _io.StringIO()
    entry = os.path.abspath(args.input) if args.input else ""
    failed, exit_text = False, ""
    try:
        with _ctx.redirect_stderr(err_buf), _ctx.redirect_stdout(out_buf):
            _require_yeet_file(args.input)
            _parse_and_codegen(
                args.input,
                cycle_report=getattr(args, 'cycle_report', False),
                value_report=getattr(args, 'value_report', False),
                strict_cycles=getattr(args, 'strict_cycles', False),
                explain_lanes=getattr(args, 'explain_lanes', False))
    except SystemExit as e:
        if isinstance(e.code, str):
            failed, exit_text = True, e.code
        else:
            failed = bool(e.code)
    except Exception as e:                                 # a compiler bug: still JSON, never a traceback
        failed = True
        _diag_record("error", "internal", getattr(e, 'path', None) or entry,
                     getattr(e, 'line', None) or getattr(e, 'lineno', None), getattr(e, 'col', None),
                     f"internal compiler error: {type(e).__name__}: {getattr(e, 'message', None) or e}",
                     hint="this is a bug in yeetc; please report it with the file that triggered it")
    finally:
        _DIAG_SINK = None
        CppCodeGen.diagnostic_sink = None
    other = _ANSI_RE.sub("", err_buf.getvalue() + out_buf.getvalue() + (exit_text and exit_text + "\n"))
    if failed and not any(d["severity"] == "error" for d in sink):
        # The error is the line that says so; the backends' notices ("[lexer] using native
        # binary: …", printed once per process) are not it, whatever comes first.
        lines = [l.strip() for l in other.splitlines() if l.strip()
                 and not re.match(r"^\[(lexer|parser|ownership)\]", l.strip())]
        _err = [l for l in lines if re.match(r"^(Error|error|✗|✖)\b", l)]
        picked = (_err or lines or ["check failed"])[0]
        msg = re.sub(r"^(Error|error|✗|✖)\s*:?\s*", "", picked)
        sink.append({"severity": "error", "kind": "io" if "not found" in msg or "UTF-8" in msg
                     or "not a Yeet source file" in msg else "build",
                     "file": entry, "line": 1, "col": 1, "message": msg, "hint": "",
                     "note": "\n".join(l for l in lines if l != picked)})
    if other.strip():
        sys.stderr.write(other)
    by = {"error": [], "warning": [], "note": []}
    for d in sink:
        by.setdefault(d["severity"], []).append(d)
    for v in by.values():
        v.sort(key=lambda d: (d["file"], d["line"], d["col"]))
    print(_json.dumps({"schema": CHECK_JSON_SCHEMA, "file": entry, "ok": not by["error"],
                       "errors": by["error"], "warnings": by["warning"], "notes": by["note"]}))
    sys.exit(1 if by["error"] else 0)


def cmd_emit(args):
    """Emit C++ source — either to a file or stdout."""
    _require_yeet_file(args.input)
    source, program, codegen, cpp_source, imported_modules = _parse_and_codegen(
        args.input,
        cycle_report=getattr(args, 'cycle_report', False),
        value_report=getattr(args, 'value_report', False),
        strict_cycles=getattr(args, 'strict_cycles', False),
        explain_lanes=getattr(args, 'explain_lanes', False))
    if args.output:
        with open(args.output, 'w') as f:
            f.write(cpp_source)
        print(f"Wrote {args.output}", file=sys.stderr)
    else:
        print(cpp_source)


_CONTRACT_REPORT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tools', 'contract_report.py')


def _wad_check(start_dir: str = '.', sdk: str = None) -> int:
    """T6, `yeet wad check` (native wad contract §3; imports step 3-8c): the
    tools T1–T5 over the native modules of the project at or above start_dir
    (its extern/: a wad's, or since imports step 3-10 an app's), as the gate
    (contract_report.py --strict). With an SDK (`sdk`, or
    the installed one unless YEET_NO_SDK=1) T5 links each smoke program against
    it and checks R5's behaviour; without one it compiles them. A wad without
    native modules passes: there is nothing for T1–T5 to check. Returns the exit
    status: 0 if the wad passes, 1 if not. `yeet publish` requires it."""
    import glob as _glob
    project = _load_project(start_dir)
    if not project['_project_file']:
        print(red(f"\n  Error: no yeet.json at or above {os.path.abspath(start_dir)}: not a wad.\n"),
              file=sys.stderr)
        return 1
    root = project['_project_root']
    namespace = project.get('namespace', '')
    # A platform module (platform/modules/<Path>/, design v0.1 §3.2, §4.2) is
    # first-party by definition: the publish rule that reserves `Yeet.` for the
    # platform doesn't apply to it, and T2 checks its namespace instead (R1.path:
    # Yeet.*, one module, path = namespace). contract_report.py recognises the
    # directory as a hosted one (origin "modules") and T4/T5 read and link its
    # SDK library rather than copying the extern/ into a smoke project.
    hosted = platform_dirs.is_platform_extern(os.path.join(root, 'extern'))
    if not hosted:
        _validate_namespace(namespace)
    sdk = sdk or _load_sdk_path()
    # a wad or module that says which platforms it works on ("platform": "^0.100"
    # in yeet.json) is checked against the SDK it is checked with (version_range.py)
    if project.get('platform') is not None:
        try:
            from transpiler import version_range
        except ImportError:
            import version_range
        sdk_version = None
        for base in ([sdk] if sdk else []) + [os.path.dirname(os.path.dirname(os.path.abspath(__file__)))]:
            try:
                with open(os.path.join(base, 'version.txt')) as f:
                    sdk_version = f.read().strip()
                break
            except OSError:
                continue
        why = version_range.problem(namespace, project.get('platform'), sdk_version or '')
        if why:
            print(red(f"\n  ✗ {why}" + (f" (the SDK at {sdk})" if sdk else " (the platform tree)") + "\n"),
                  file=sys.stderr)
            return 1
        print(green(f"  ✓ platform {project.get('platform')}: {sdk_version} satisfies it"), file=sys.stderr)
    manifests = sorted(_glob.glob(os.path.join(root, 'extern', 'manifests', '*.manifest.json')))
    if not manifests:
        print(f"\n  {bold(namespace)} has no native modules (extern/manifests): nothing for T1–T5 to check.\n",
              file=sys.stderr)
        return 0
    sdk = sdk or _load_sdk_path()
    print(f"\n  {bold('Checking')} {namespace}'s native modules ({len(manifests)} manifest"
          f"{'s' if len(manifests) != 1 else ''}){' — a platform module, hosted in the SDK —' if hosted else ''}"
          f" against the native wad contract"
          + (f", linking against the SDK {sdk}" if sdk else
             " (no SDK installed: T5 compiles its programs but doesn't link or run them)") + "…\n",
          file=sys.stderr)
    if not os.path.exists(_CONTRACT_REPORT):
        print(red("  ✗ contract_report.py not found: the check can't run"), file=sys.stderr)
        return 1
    env = dict(os.environ)
    if sdk:
        env.pop("YEET_NO_SDK", None)
    cmd = [sys.executable, _CONTRACT_REPORT, "--strict", root] + (["--sdk", sdk] if sdk else [])
    sys.stdout.flush()
    try:
        r = subprocess.run(cmd, env=env)
    except OSError as e:
        print(red(f"  ✗ the check didn't run: {e}"), file=sys.stderr)
        return 1
    return 0 if r.returncode == 0 else 1


def _wad_interface(start_dir: str = '.') -> int:
    """`yeet wad interface [dir]` (imports step 3-13): write the generated
    interface of the native modules of the project at or above start_dir,
    extern/interfaces/<Namespace>.yeeti, from their manifests
    (transpiler/wad_interface.py). `yeet wad check` (T2: R4.yeeti), and so
    `yeet publish`, require it to be current. Returns the exit status."""
    import glob as _glob
    from transpiler import wad_interface
    project = _load_project(start_dir)
    if not project['_project_file']:
        print(red(f"\n  Error: no yeet.json at or above {os.path.abspath(start_dir)}: not a wad.\n"),
              file=sys.stderr)
        return 1
    root = project['_project_root']
    namespace = project.get('namespace', '')
    extern = os.path.join(root, 'extern')
    if not platform_dirs.is_platform_extern(extern):      # a platform module is first-party (design v0.1 §3.2)
        _validate_namespace(namespace)
    if not _glob.glob(os.path.join(extern, 'manifests', '*.manifest.json')):
        print(f"\n  {bold(namespace)} has no native modules (extern/manifests): no interface to write.\n",
              file=sys.stderr)
        return 0
    path, changed = wad_interface.write(extern)
    rel = os.path.relpath(path, root)
    if changed:
        print(green(f"\n  ✓ wrote {rel}"), file=sys.stderr)
        print(dim("    from extern/manifests/; publish it with the wad (yeet wad check requires it)\n"),
              file=sys.stderr)
    else:
        print(green(f"\n  ✓ {rel} is current\n"), file=sys.stderr)
    return 0


def cmd_wad(args):
    """`yeet wad check [dir]` (T6) and `yeet wad interface [dir]` (imports step
    3-13). The CLI's other `wad` commands (load, list, unload, bake) are its
    own; it hands these to the driver."""
    if getattr(args, 'wad_cmd', None) == 'check':
        sys.exit(_wad_check(args.dir, getattr(args, 'sdk', None)))
    if getattr(args, 'wad_cmd', None) == 'interface':
        sys.exit(_wad_interface(args.dir))
    print("  Usage: yeetc.py wad check [dir] [--sdk SDK] | wad interface [dir]", file=sys.stderr)
    sys.exit(1)


def cmd_watch(args):
    """Watch source files and run yeet check on every save."""
    import glob as _glob, shutil, time, datetime, subprocess as _sp

    project = _load_project('.')
    src_dir   = getattr(args, 'src',   None) or project.get('src',   'src')
    tests_dir = getattr(args, 'tests', None) or project.get('tests', 'tests')
    watch_dirs = [d for d in [src_dir, tests_dir] if os.path.isdir(d)]

    # Also watch individual file if specified
    watch_file = getattr(args, 'file', None)
    if watch_file:
        watch_dirs = []

    if not watch_dirs and not watch_file:
        print(red("\n  Error: no src/ or tests/ directory found and no file specified.\n"
                  "  Run 'yeet init' first, or pass a file: yeet watch myfile.yeet\n"),
              file=sys.stderr)
        sys.exit(1)

    def collect_files():
        files = []
        if watch_file:
            files = [watch_file]
        else:
            for d in watch_dirs:
                files += _glob.glob(os.path.join(d, '**', '*.yeet'), recursive=True)
        return sorted(files)

    def check_file(path):
        """Run yeet check on a file, return (ok, output_lines)."""
        result = _sp.run(
            [sys.executable, __file__, 'check', path],
            capture_output=True, text=True
        )
        lines = (result.stdout + result.stderr).strip().splitlines()
        return result.returncode == 0, lines

    def check_all(files):
        """Check all files, return (all_ok, results)."""
        results = []
        all_ok = True
        for path in files:
            ok, lines = check_file(path)
            if not ok:
                all_ok = False
            results.append((path, ok, lines))
        return all_ok, results

    def ts():
        return dim(datetime.datetime.now().strftime('%H:%M:%S'))

    def print_results(results, all_ok, changed_path=None):
        # Clear screen with a separator line
        print(f"\n  {dim('─' * 50)}", file=sys.stderr)
        if changed_path:
            print(f"  {ts()}  {dim(os.path.basename(changed_path))} changed",
                  file=sys.stderr)
        print(file=sys.stderr)

        errors = [(p, lines) for p, ok, lines in results if not ok]
        passed = [(p, lines) for p, ok, lines in results if ok]

        if all_ok:
            n = len(passed)
            plural = 's' if n != 1 else ''
            print(f"  {green('✓')}  {bold('All clear')}  "
                  f"{dim(f'({n} file{plural})')}",
                  file=sys.stderr)
        else:
            for path, lines in errors:
                for line in lines:
                    print(f"  {line}", file=sys.stderr)
            n_err = len(errors)
            n_ok  = len(passed)
            plural = 's' if n_err != 1 else ''
            print(f"  {red('✗')}  {bold(f'{n_err} error{plural}')}  "
                  f"{dim(f'({n_ok} ok)')}",
                  file=sys.stderr)
        print(file=sys.stderr)

    # ── Startup ───────────────────────────────────────────────────────────────
    all_files = collect_files()
    dirs_str = ', '.join(watch_dirs) if watch_dirs else watch_file
    print(f"\n  {bold('yeet watch')}  {dim(dirs_str)}", file=sys.stderr)
    print(f"  {dim('Press Ctrl+C to stop')}\n", file=sys.stderr)

    # Initial check
    all_ok, results = check_all(all_files)
    print_results(results, all_ok)

    # ── inotify path ──────────────────────────────────────────────────────────
    has_inotify = shutil.which('inotifywait') is not None

    if has_inotify:
        # Build inotifywait command watching all directories recursively
        watch_targets = watch_dirs if watch_dirs else [os.path.dirname(os.path.abspath(watch_file))]
        inotify_cmd = [
            'inotifywait',
            '--monitor',          # keep running
            '--recursive',        # watch subdirs
            '--quiet',            # suppress startup messages
            '--format', '%w%f',   # print full path of changed file
            '--event', 'close_write,moved_to,create',
        ] + watch_targets

        try:
            proc = _sp.Popen(inotify_cmd, stdout=_sp.PIPE, stderr=_sp.DEVNULL, text=True)
            while True:
                line = proc.stdout.readline()
                if not line:
                    break
                changed = line.strip()
                if not changed.endswith('.yeet'):
                    continue
                # Re-collect in case new files were added
                all_files = collect_files()
                all_ok, results = check_all(all_files)
                print_results(results, all_ok, changed_path=changed)
        except KeyboardInterrupt:
            proc.terminate()
            print(f"\n  {dim('Stopped.')}\n", file=sys.stderr)
        return

    # ── Polling fallback ──────────────────────────────────────────────────────
    print(f"  {dim('(inotifywait not found — polling every second)')}", file=sys.stderr)
    print(f"  {dim('Install inotify-tools for instant feedback.')}\n", file=sys.stderr)

    # Build initial mtime map
    def mtime_map(files):
        result = {}
        for f in files:
            try:
                result[f] = os.path.getmtime(f)
            except OSError:
                result[f] = 0
        return result

    prev_mtimes = mtime_map(all_files)

    try:
        while True:
            time.sleep(1)
            all_files = collect_files()
            cur_mtimes = mtime_map(all_files)

            changed = None
            for f in all_files:
                if cur_mtimes.get(f, 0) != prev_mtimes.get(f, 0):
                    changed = f
                    break

            # Also detect new files
            new_files = set(all_files) - set(prev_mtimes)
            if new_files:
                changed = next(iter(new_files))

            if changed:
                prev_mtimes = cur_mtimes
                all_ok, results = check_all(all_files)
                print_results(results, all_ok, changed_path=changed)

    except KeyboardInterrupt:
        print(f"\n  {dim('Stopped.')}\n", file=sys.stderr)


def cmd_init(args):
    """Scaffold a new Yeet project."""
    import json as _json

    name = args.name or os.path.basename(os.path.abspath('.'))
    # Convert name to a valid namespace: PascalCase
    # Capitalize each dotted segment separately, so a directory named
    # "Alice.Charts" gives "Alice.Charts" (not "Alice.charts").
    namespace = '.'.join(''.join(w.capitalize() for w in seg.replace('-','_').split('_'))
                         for seg in name.split('.'))
    # Test-class stem: the namespace's last dotted segment (a directory named
    # e.g. "Alice.Charts" gives a dotted namespace; class names can't have dots).
    _stem = namespace.split('.')[-1]

    project = {
        'name': name,
        'namespace': namespace,
        'version': '0.1.0',
        'src': 'src',
        'tests': 'tests',
        'entry': 'src/main.yeet',
        # no "wad" section until `yeet wad load` adds the first dependency
        # (the CLI's ProjectFile creates it lazily, as here)
    }

    # Write yeet.json
    if os.path.exists('yeet.json') and not args.force:
        print(red("  Error: yeet.json already exists. Use --force to overwrite."),
              file=sys.stderr)
        sys.exit(1)

    with open('yeet.json', 'w') as f:
        _json.dump(project, f, indent=2)
        f.write('\n')
    os.makedirs('src', exist_ok=True)
    os.makedirs('tests', exist_ok=True)

    # Write starter main.yeet
    main_path = os.path.join('src', 'main.yeet')
    if not os.path.exists(main_path) or args.force:
        with open(main_path, 'w') as f:
            f.write(f'// {name} — entry point\n\n')
            f.write('class App {\n')
            f.write('    + (void) main {\n')
            f.write('        [[Console stdout] writeLine:"Hello from Yeet!"];\n')
            f.write('    }\n')
            f.write('}\n')

    # Write starter test
    test_path = os.path.join('tests', f'{_stem}Tests.yeet')
    if not os.path.exists(test_path) or args.force:
        with open(test_path, 'w') as f:
            f.write(f'class {_stem}Tests : YeetTest {{\n\n')
            f.write(f'    - (void) testExample {{\n')
            f.write(f'        [self assert:(1 == 1)];\n')
            f.write(f'    }}\n\n')
            f.write(f'}}\n')

    print(green(f"\n  ✓ Created project '{name}'"), file=sys.stderr)
    print(dim(f"    yeet.json         — project config"), file=sys.stderr)
    print(dim(f"    src/main.yeet     — entry point"), file=sys.stderr)
    print(dim(f"    tests/{_stem}Tests.yeet  — test suite"), file=sys.stderr)
    print(file=sys.stderr)
    print(dim(f"  Next steps:"), file=sys.stderr)
    print(dim(f"    yeet run          — run the entry point"), file=sys.stderr)
    print(dim(f"    yeet test         — run the test suite"), file=sys.stderr)
    print(file=sys.stderr)


def cmd_migrate(args):
    """yeet migrate — see migrate.py."""
    try:
        from . import migrate as _migrate
    except ImportError:
        import migrate as _migrate
    sys.exit(_migrate.run(args.paths, check=args.check))


def cmd_new(args):
    """Retired. Project templates live in the Yeet CLI (`yeet new`), the one
    scaffolder that is maintained and tested (cli/tests/ScaffoldTests.yeet).
    The Python copy had drifted: its cli/gui templates no longer compiled and
    `new lib Alice.Charts` produced an undotted namespace."""
    print(red("\n  Error: `yeetc.py new` has been retired.\n"), file=sys.stderr)
    print(dim("  Use the Yeet CLI instead:  yeet new <cli|gui|lib> [name]\n"
              "  (or `yeet init` / `yeetc.py init` to scaffold in the current directory)\n"),
          file=sys.stderr)
    sys.exit(1)


def cmd_test(args):
    """Run the test suite for a Yeet project."""
    _run_tests(args)


def _discover_test_suites(declarations):
    """Transitive YeetTest subclasses + their own instance test* methods.
    Mirrors the compiler's discovery (codegen_classes) so the generated runner
    matches what the built-in path would have run."""
    table = {d.name: d for d in declarations if type(d).__name__ == 'ClassDecl'}

    def is_test(name, seen=None):
        seen = seen or set()
        if name in seen or name not in table:
            return False
        seen.add(name)
        sup = getattr(table[name], 'superclass', None)
        if sup == 'YeetTest':
            return True
        if sup and sup in table:
            return is_test(sup, seen)
        return False

    suites = []
    for d in declarations:
        if type(d).__name__ != 'ClassDecl' or not is_test(d.name):
            continue
        tests = []
        for m in getattr(d, 'members', []):
            if type(m).__name__ == 'MethodDecl' and not getattr(m, 'is_class_method', False):
                sp = getattr(m, 'selector_parts', []) or []
                if sp and sp[0].startswith('test'):
                    tests.append(sp[0])
        suites.append({'class': d.name, 'tests': tests, 'file': getattr(d, '_source_file', None)})
    return suites


def _generate_test_main(suites):
    """Emit Yeet source for a TestMain that drives each suite by name (closure-free), then
    returns the report's exit code. The source names each suite by its Yeet name
    (_inject_pure_test_runtime gives the names their modules back).

     what one test gets:
      * the ORDER the run's seed gives (the runner's `orderFor:`), not declaration order:
        each suite is a loop over that order with one `if` per test;
      * a FRESH suite object, made for that test alone, so a property one test sets is not
        what the next one finds;
      * `setup`, the test, and `teardown` each inside a try: an exception in `setup` (or in
        the suite's initialiser) fails that test, and one in `teardown` fails it if it had
        passed — before, either ended the whole test binary with a crash trace;
      * `teardown` runs whether or not the test passed."""
    o = ["// AUTO-GENERATED by `yeet test`. Do not edit.",
         "import Yeet.Foundation.Time: Date;     // per-test timing below",
         "class TestMain {",
         "    + (Int) main {",
         "        YeetTestRunner runner = [YeetTestRunner init];"]
    u = 0
    for i, s in enumerate(suites):
        cls = qualify.yeet_name(s['class'])
        tests = s['tests']
        if not tests:
            continue
        src = os.path.basename(s.get('file') or '') or cls
        src = src.replace('\\', '/').replace('"', '')
        o.append(f"        Array#Int order{i} = [runner orderFor:{len(tests)}];")
        o.append(f"        repeat {len(tests)} as k{i} {{")
        o.append(f"            Int which{i} = [order{i} at:k{i}];")
        for ti, t in enumerate(tests):
            o.append(f"            if (which{i} == {ti}) {{")
            o.append(f'                Bool ok{u} = true; Bool skip{u} = false; Bool began{u} = false; String msg{u} = ""; Int line{u} = 0;')
            o.append(f"                Int t0_{u} = [Date monotonicMicros];")
            o.append(f"                try {{")
            o.append(f"                    {cls} s{u} = [{cls} init];")
            o.append(f"                    try {{ [s{u} setup]; began{u} = true; [s{u} {t}]; }}")
            # [self requiresDisplay] with no display: the one skip there is (module selection design §6)
            o.append(f"                    catch:(TestSkipped)e {{ skip{u} = true; msg{u} = e.message; }}")
            o.append(f"                    catch:(TestFailure)e {{ ok{u} = false; msg{u} = e.message; line{u} = e.failLine; }}")
            # Any other exception escaping a test is that test FAILING, not the run aborting
            #
            o.append(f'                    catch:(Exception)e {{ ok{u} = false; msg{u} = (began{u} ? "threw: " : "setup threw: ") ++ e.message; }}')
            o.append(f"                    try {{ [s{u} teardown]; }}")
            o.append(f'                    catch:(Exception)e {{ if (ok{u}) {{ ok{u} = false; msg{u} = "teardown threw: " ++ e.message; }} }}')
            o.append(f"                }}")
            o.append(f'                catch:(Exception)e {{ ok{u} = false; msg{u} = "the suite\'s initialiser threw: " ++ e.message; }}')
            o.append(f"                Int t1_{u} = [Date monotonicMicros];")
            o.append(f'                if (ok{u} && skip{u}) {{ [runner recordSkip:"{cls}" test:"{t}" reason:msg{u} micros:(t1_{u} - t0_{u})]; }}')
            o.append(f'                else if (ok{u}) {{ [runner recordPass:"{cls}" test:"{t}" micros:(t1_{u} - t0_{u})]; }}')
            o.append(f'                else {{ [runner recordFail:"{cls}" test:"{t}" message:msg{u} line:line{u} '
                     f'file:"{src}" micros:(t1_{u} - t0_{u})]; }}')
            o.append(f"            }}")
            u += 1
        o.append("        }")
    o += ["        return [runner report];", "    }", "}", ""]
    return "\n".join(o)


_ASSERT_SELECTORS = {("assert",), ("assert", "message"), ("assertNot",), ("assertNot", "message")}


def _stamp_assert_lines(decls, suite_names):
    """: give each `[self assert…]` of a test suite the line it is on —
    `[self assert:c]` becomes `[self assert:c line:12]` (Testing.yeet declares the `line:`
    forms). The test runtime is pure Yeet and a method cannot see its caller's line; the
    build can, so it writes it in. Only a send to `self` inside a suite class is touched."""
    import dataclasses as _dc
    from transpiler.ast_nodes import MessageSend, MessagePart, SelfExpr, IntLiteral

    def walk(node):
        if isinstance(node, (list, tuple)):
            for item in node:
                walk(item)
            return
        if not _dc.is_dataclass(node) or isinstance(node, type):
            return
        if (isinstance(node, MessageSend) and isinstance(node.receiver, SelfExpr)
                and tuple(p.selector for p in node.parts) in _ASSERT_SELECTORS
                and all(p.argument is not None for p in node.parts) and getattr(node, 'line', None)):
            node.parts.append(MessagePart(selector="line", argument=IntLiteral(
                value=int(node.line), line=node.line, col=getattr(node, 'col', None))))
        for f in _dc.fields(node):
            walk(getattr(node, f.name, None))

    for d in decls:
        if type(d).__name__ == 'ClassDecl' and d.name in suite_names:
            walk(getattr(d, 'members', None))


def _inject_pure_test_runtime(decls, imports, selected=None):
    """Prepend platform/Testing.yeet's declarations and append a generated TestMain.
    Returns (new_declarations, new_imports). The Testing *module* import is assumed
    already stripped by the caller. `selected`: the real paths of the test files
    the run was asked for — only the suites they declare run (the whole tests/
    tree is compiled, M15)."""
    testing_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'Testing.yeet')
    with open(testing_path, encoding='utf-8') as f:
        testing_prog = Parser(Lexer(f.read()).tokenize()).parse()
    # Yeet.Testing's classes keep their names and go in ::Yeet::Testing; the
    # generated TestMain is the test build's own code, in ::app, and names the
    # suites with their modules, as the build's flatten does (imports D13).
    qualify.tag(testing_prog.declarations, qualify.TESTING)
    suites = _discover_test_suites(decls)
    _stamp_assert_lines(decls, {s['class'] for s in suites})     # every suite, selected to run or not
    if selected:
        by_name = {d.name: d for d in decls if type(d).__name__ == 'ClassDecl'}
        suites = [s for s in suites
                  if os.path.realpath(getattr(by_name.get(s['class']), '_source_file', '') or '') in selected]
    tm_prog = Parser(Lexer(_generate_test_main(suites)).tokenize()).parse()
    names = {qualify.yeet_name(s['class']): s['class'] for s in suites}
    names['TestMain'] = qualify.qualified(qualify.APP, 'TestMain')
    qualify.rename(tm_prog.declarations, names)
    qualify.tag(tm_prog.declarations, qualify.APP)
    for d in tm_prog.declarations:
        d._test_main = True                      # the entry point (gen_main_if_needed)
    # Say where the injected code comes from, so nothing attributes it to the first
    # test file (compile errors; a debug build's `#line` directives, by which a
    # debugger would show the runner's line 9 as the test file's line 9). The test
    # runtime is real Yeet source; the generated runner has no file, and is named
    # as what it is — not a `.yeet` file, so the debugger treats it as runtime.
    for d in testing_prog.declarations:
        if not getattr(d, '_source_file', None):
            d._source_file = os.path.realpath(testing_path)
    for d in tm_prog.declarations:
        d._source_file = os.path.join(os.path.dirname(os.path.realpath(testing_path)), 'TestMain.generated')
    new_decls = testing_prog.declarations + decls + tm_prog.declarations
    merged_imports = list(imports)
    have = {i.module for i in merged_imports}
    # Testing.yeet's and the generated TestMain's own imports, checked against
    # the registry (which sets each one's module key, its path).
    from transpiler.import_check import check as _check_imports
    extra, _issues = _check_imports(list(testing_prog.imports) + list(tm_prog.imports), _platform_registry())
    for i in extra:
        if i.module not in (modpaths.TESTING, modpaths.CORE) and i.module not in have:
            have.add(i.module)
            merged_imports.append(i)
    return new_decls, merged_imports


def _run_coverage(project):
    """Launch platform/Coverage.yeet to produce a per-method coverage report.

    Coverage.yeet is a self-contained Yeet program: it instruments a throwaway
    copy of the project, runs the ordinary test suite against it via the command
    in YEETCOV_TEST, and diffs the markers that printed. We invoke it through
    this same toolchain and tell it to reuse this same toolchain for the inner
    run, so it works regardless of how `yeet` is installed."""
    here = os.path.dirname(os.path.abspath(__file__))      # …/platform/transpiler
    platform_dir = os.path.dirname(here)                   # …/platform
    cov = os.path.join(platform_dir, 'Coverage.yeet')      # sibling of Testing.yeet
    if not os.path.exists(cov):
        print(red(f"\n  Coverage.yeet not found at {cov}\n"), file=sys.stderr)
        return 1

    proj = os.path.abspath(project.get('_project_root') or '.')
    env = dict(os.environ)
    env['PYTHONPATH'] = platform_dir + os.pathsep + env.get('PYTHONPATH', '')
    env['YEETCOV_PROJECT'] = proj
    env['YEETCOV_TEST']    = f'{sys.executable} -m transpiler.yeetc'

    import tempfile
    with tempfile.TemporaryDirectory(prefix='yeetcov_') as td:
        cov_bin = os.path.join(td, 'coverage')
        rc = subprocess.run([sys.executable, '-m', 'transpiler.yeetc', 'build', cov, '-o', cov_bin],
                            env=env).returncode
        if rc != 0:
            return rc
        return subprocess.run([cov_bin], env=env, cwd=platform_dir).returncode


def _embed_payload_assets(codegen, proj_root):
    """Walk <proj_root>/assets and embed each readable text file into
    codegen.build_assets, keyed by its path relative to assets/.

    Security: never read outside assets/. Symlinks are skipped, every file must
    resolve inside assets/ (defends against symlink escapes), and '..'/absolute
    relpaths are skipped. Shared by the app build and the test runner so the
    traversal guard lives in exactly one place.
    """
    def _inside(path, root):
        return path == root or path.startswith(root + os.sep)
    assets_root = os.path.join(proj_root, 'assets')
    if not os.path.isdir(assets_root):
        return
    real_assets = os.path.realpath(assets_root)
    if not _inside(real_assets, os.path.realpath(proj_root)):
        if not _diag_record("warning", "payload", assets_root, 1, 1,
                            "Payload assets/ resolves outside the project; skipped"):
            print("  warning: Payload assets/ resolves outside the project; skipped", file=sys.stderr)
        return
    for root, dirs, files in os.walk(assets_root, followlinks=False):
        dirs[:] = [d for d in dirs if not os.path.islink(os.path.join(root, d))]
        for fname in files:
            fpath = os.path.join(root, fname)
            rel = os.path.relpath(fpath, assets_root)
            if os.path.islink(fpath):
                if not _diag_record("warning", "payload", fpath, 1, 1, f"Payload skipping symlink in assets/: {rel}"):
                    print(f"  warning: Payload skipping symlink in assets/: {rel}", file=sys.stderr)
                continue
            if not _inside(os.path.realpath(fpath), real_assets):
                if not _diag_record("warning", "payload", fpath, 1, 1,
                                    f"Payload skipping asset outside assets/: {rel}"):
                    print(f"  warning: Payload skipping asset outside assets/: {rel}", file=sys.stderr)
                continue
            if rel.startswith('..') or os.path.isabs(rel):
                continue
            try:
                with open(fpath, 'r', encoding='utf-8') as af:
                    codegen.build_assets[rel] = af.read()
            except (UnicodeDecodeError, IOError):
                pass  # skip binary files


def _warn_multiclass_files(program, proj_root):
    """Warn (do not fail) for any project source file that defines more than one
    class. One class per file is the recommended convention.

    Scoped to stay meaningful: skips files outside the project (the injected test
    framework / stdlib), vendored wads (vendor/...), *Tests.yeet (test fixtures are
    idiomatically co-located with their test class), and any file carrying a
    '// yeet:allow-multiclass' directive near its top.
    """
    from collections import OrderedDict
    by_file = OrderedDict()
    for d in getattr(program, 'declarations', []):
        if type(d).__name__ == 'ClassDecl':
            f = getattr(d, '_source_file', None)
            if f:
                by_file.setdefault(f, []).append(qualify.yeet_name(getattr(d, 'name', '?')))
    real_root = os.path.realpath(proj_root) if proj_root else None
    for path, names in by_file.items():
        if len(names) < 2:
            continue
        if os.path.basename(path).endswith('Tests.yeet'):
            continue
        if (os.sep + 'vendor' + os.sep) in path:
            continue
        rp = os.path.realpath(path)
        if real_root and not (rp == real_root or rp.startswith(real_root + os.sep)):
            continue  # injected framework / stdlib / external
        try:
            with open(path, 'r', encoding='utf-8') as fh:
                head = fh.read(2000)
        except (IOError, UnicodeDecodeError):
            head = ''
        if 'yeet:allow-multiclass' in head:
            continue
        rel = os.path.relpath(path, proj_root) if proj_root else path
        if _diag_record("warning", "style", path, 1, 1, f"{rel} defines {len(names)} classes ({', '.join(names)})",
                        hint="one class per file is recommended (add '// yeet:allow-multiclass' to silence)"):
            continue
        print(f"  warning: {rel} defines {len(names)} classes ({', '.join(names)}); "
              f"one class per file is recommended (add '// yeet:allow-multiclass' to silence).",
              file=sys.stderr)


def _run_tests(args):
    """Discover, compile, and run Yeet test files.

    Reads src/tests directories from yeet.json if present.
    Test files are *Tests.yeet in the tests directory (or specified explicitly).
    All src/*.yeet files are compiled together with the test files.
    If any test file imports UI, the build uses UI's headless variant. The
    merged program links the configured SDK when it holds what the suite
    needs (COMPILE_REUSE W3), and is compiled monolithically otherwise.
    """
    import glob as _glob

    # ── Load project config ───────────────────────────────────────────
    project = _load_project('.')
    if project['_project_file']:
        print(dim(f"  Project: {project['_project_file']}"), file=sys.stderr)

    # ── Coverage: hand off to the pure-Yeet driver ────────────────────
    # `yeet test --coverage` doesn't run tests here; it launches
    # platform/Coverage.yeet, which instruments a copy of the project, runs the
    # ordinary `yeet test` against it, and reports per-method coverage. All the
    # coverage logic lives in Yeet — this is just the flag routing.
    if getattr(args, 'coverage', False):
        sys.exit(_run_coverage(project))
    debugging = getattr(args, 'debug', False)
    if debugging:
        _require_debugger()

    # ── Discover test files ───────────────────────────────────────────
    test_files = list(getattr(args, 'tests', None) or [])
    tests_dir  = getattr(args, 'tests_dir', None) or project['tests']
    src_dir    = getattr(args, 'src', None) or project['src']
    seed       = getattr(args, 'seed', None)

    if not test_files:
        # Auto-discover *Tests.yeet in tests_dir
        pattern = os.path.join(tests_dir, '**', '*Tests.yeet')
        test_files = sorted(_glob.glob(pattern, recursive=True))
        if not test_files:
            # Also check top-level
            test_files = sorted(_glob.glob('*Tests.yeet'))

    if not test_files:
        print(dim(f"  No test files found in {tests_dir}/"), file=sys.stderr)
        print(dim(f"  Create tests/*Tests.yeet with classes extending YeetTest"), file=sys.stderr)
        sys.exit(0)

    # ── Discover src files ────────────────────────────────────────────
    src_files = []
    if os.path.isdir(src_dir):
        src_files = sorted(_glob.glob(os.path.join(src_dir, '**', '*.yeet'), recursive=True))


    print(f"\n  {bold('yeet test')}  {dim(f'({len(test_files)} test file(s), {len(src_files)} source file(s))')}\n",
          file=sys.stderr)

    # ── Lex + parse + codegen all files together ──────────────────────
    # Merge all declarations into a single program so test classes can
    # reference src classes without explicit imports.
    from transpiler.ast_nodes import Program

    # Every test file, the project's src/ tree and its whole tests/ tree
    # (every folder under tests/ is a namespace, M15), each file parsed once,
    # plus imported wads (step 1b-3a). The suites that run are those the
    # selected test files declare.
    _build = _resolve_build(test_files, project, src_dir=src_dir, testing=True)
    _selected = {os.path.realpath(f) for f in test_files}
    _merged = _build.merged_program(topo_sort_declarations)
    combined_decls = _merged.declarations
    deduped_imports = _merged.imports
    all_sources = {}  # filename -> source text (for error reporting)
    for _fu in _build.files.values():
        try:
            with open(_fu.path) as _f:
                all_sources[_fu.path] = _f.read()
        except OSError:
            pass

    # Pure-Yeet runtime is now the only test path; the C++ runtime has been removed.
    pure = True

    if pure:
        # Pure-Yeet runtime: YeetTest/YeetTestRunner/result types come from
        # platform/Testing.yeet, and a generated TestMain drives the suites.
        # Strip the Testing *module* import (its C++ runtime is suppressed in
        # codegen) so it can't clash with the Yeet classes of the same name.
        deduped_imports = [i for i in deduped_imports if i.module != modpaths.TESTING]
        combined_decls, deduped_imports = _inject_pure_test_runtime(
            combined_decls, deduped_imports, selected=_selected)

    merged = Program(
        declarations=combined_decls,
        imports=deduped_imports,
    )


    # Order declarations so each class is defined before any class whose method
    # bodies construct or call it. `yeet test` concatenates src/*.yeet in glob
    # (alphabetical) order, which — unlike a curated include graph — does not
    # guarantee dependencies precede dependents; methods are emitted inline, so
    # an unsorted merge yields "incomplete type" errors. (A genuine cycle falls
    # back to original order.)
    merged.declarations = topo_sort_declarations(merged.declarations)

    # ── Codegen ───────────────────────────────────────────────────────
    # UI tests always build headless — `yeet test` runs with no window/display.
    has_ui = _imports_module(_imported_modules(merged.imports), "Yeet.Graphics.UI")
    try:
        codegen = CppCodeGen()
        codegen.load_wad_externs(getattr(_merged, '_wad_extern_dirs', []))
        codegen.pure_test_runtime = pure
        imported_modules = _imported_modules(merged.imports)
        codegen.imported_modules = imported_modules
        # Use first test file as the source file for error mapping
        codegen.yeet_source_file = os.path.abspath(test_files[0])
        codegen.headless = has_ui
        codegen.value_report = getattr(args, 'value_report', False)
        # (debugger D1) The test binary is a debug build: mark statement ends so the
        # compile step gives it `#line` directives, as `yeet build` does — a failing
        # test can then be debugged at Yeet level (`yeet test --debug`).
        codegen._line_directives = _line_directives_enabled()
        # Warn about project files defining more than one class (test fixtures in
        # *Tests.yeet are exempt — see _warn_multiclass_files).
        _warn_multiclass_files(merged, project.get('_project_root') or os.getcwd())
        # Embed Payload assets so [Payload file:...] resolves in tests exactly as
        # in the app build (same traversal guard — see _embed_payload_assets).
        _embed_payload_assets(codegen, project.get('_project_root') or os.getcwd())
        _install_source_paths(project.get('_project_root') or os.getcwd())   # (C06.1)
        cpp_source = codegen.generate(merged)
        if getattr(args, 'value_report', False):
            print(codegen.format_value_report(), file=sys.stderr)
    except CodeGenError as e:
        _report_codegen_error(e, codegen)

    # ── Compile ───────────────────────────────────────────────────────
    # Against the SDK when one is configured (the build-platform gate's
    # scratch SDK, or the installed one) and it holds what the suite needs —
    # UI's headless variant when UI is imported (COMPILE_REUSE W3): the merged
    # program is then one translation unit linked to the prebuilt libraries
    # instead of a g++ run that compiles the stdlib sources in. Without an
    # SDK (none configured, YEET_NO_SDK=1, or one built without Blend2D) a
    # monolithic build, headless when UI is imported, as it always was.
    sdk_dir = _sdk_for_program(_load_sdk_path(), imported_modules, headless=has_ui)
    with tempfile.TemporaryDirectory() as tmpdir:
        bin_path = os.path.join(tmpdir, "yeet_tests")

        _suite_label = (f"test suite ({len(test_files)} tests + {len(src_files)} src)"
                        if src_files else f"test suite ({len(test_files)} tests)")
        if sdk_dir:
            _compile_sdk(codegen, bin_path, tmpdir, sdk_dir, cpp_source,
                         list(all_sources.values())[0], test_files[0],
                         source_map=all_sources, unit_label=_suite_label)
        else:
            _compile_monolithic(cpp_source, bin_path, imported_modules,
                                list(all_sources.values())[0], test_files[0],
                                headless=has_ui, source_map=all_sources,
                                unit_label=_suite_label,
                                externals=getattr(codegen, '_external_modules', None))

        # ── Run ───────────────────────────────────────────────────────
        run_cmd = [bin_path]
        if seed is not None:
            run_cmd += ['--seed', str(seed)]

        if debugging:
            # (debugger) Run the suite under the debugger instead: the same binary,
            # the same arguments. `break FooTests::testBar` stops in one test.
            sys.exit(_debug_program(bin_path, test_files[0], args, run_cmd[1:]))

        result = subprocess.run(run_cmd, capture_output=False)
        sys.exit(result.returncode)


# ─────────────────────────────────────────────────────────────────────────────
# Main — subcommand dispatch
# ─────────────────────────────────────────────────────────────────────────────

def cmd_build_platform(args):
    """Moved to yeetp.py (`yeet-platform build`), platform modules design v0.1 P1."""
    _moved_to_yeet_platform("build-platform", "build")


def cmd_bump(args):
    """Moved to yeetp.py (`yeet-platform bump`), platform modules design v0.1 P1."""
    _moved_to_yeet_platform("bump", "bump")


def _moved_to_yeet_platform(old: str, new: str):
    """The platform-side commands left the developer driver (platform modules
    design v0.1, P1): building the SDK and bumping its version are
    `yeet-platform`'s, whose Python side is yeetp.py beside this file. Keep the
    old spelling for one release as a pointer, as `yeetc.py new` was retired."""
    yeetp = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'yeetp.py')
    print(red(f"\n  `yeetc.py {old}` has moved: it is `yeet-platform {new}` now."), file=sys.stderr)
    print(dim(f"  Run:  python3 {yeetp} {new}   (or `yeet-platform {new}` with the CLI built)\n"),
          file=sys.stderr)
    sys.exit(1)


def _raise_recursion_limit():
    """: a FLAT chain — `a ++ b ++ c ++ …`, a few hundred operands, as a
    long help text or a generated table is — parses to a left-deep tree, and the passes after
    the parser spend about three Python frames per level, so at CPython's default limit of
    1000 a chain of ~330 operands was refused as "nested too deeply". Since Python 3.11 a
    Python-to-Python call no longer uses the C stack, so the limit can be raised without
    trading the clean diagnostic for a segfault; on an older Python it stays where it was.
    Real nesting far beyond this is still refused with the same message."""
    if sys.version_info >= (3, 11) and sys.getrecursionlimit() < 6000:
        sys.setrecursionlimit(6000)


def main():
    _raise_recursion_limit()
    ap = argparse.ArgumentParser(
        prog="yeet",
        description="The Yeet language toolchain",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
commands:
  new             Create a project from a template (cli, gui, lib)
  init            Scaffold a new blank project (yeet.json + src/ + tests/)
  build           Compile a .yeet file to a binary (debug build)
  release         Build an optimised binary + data files into a release folder
  check           Syntax + codegen check without compiling
  watch           Watch source files and check on every save
  emit            Emit generated C++ (default: stdout)
  test            Run project tests
  migrate         Rewrite sources for renamed stdlib names (--check: dry run)
  build-platform  Build the Yeet SDK static libraries

examples:
  yeet new cli mytool      # new CLI tool project
  yeet new gui myapp       # new GUI app project
  yeet new lib Alice.Math  # new library package
  yeet watch               # watch src/ and tests/, check on save
  yeet watch src/main.yeet # watch a single file
  yeet run hello.yeet      # (the yeet CLI) build, then run the binary with your terminal
  yeet build myapp.yeet -o ./myapp   # debug build you can re-run
  yeet release             # optimised build + assets into the release folder
  yeet test
  yeet build-platform
""")

    sub = ap.add_subparsers(dest="command", metavar="command")
    sub.required = True

    def _add_cycle_flags(p):
        """Shared ARC ownership-auditing flags (Gap C)."""
        p.add_argument("--cycle-report", action="store_true",
            help="Print the full inferred ownership graph: every reference edge, "
                 "its weak/strong decision, and which rule decided it")
        p.add_argument("--value-report", action="store_true",
            help="List every declared Int/Float/Bool slot (local, parameter, return, "
                 "property) that is carried as a tagged Value, grouped by method — "
                 "where scalar code pays the Onevalue boxing cost")
        p.add_argument("--strict-cycles", action="store_true",
            help="Treat unresolved retain cycles as an error (non-zero exit) — for CI")
        p.add_argument("--explain-lanes", action="store_true",
            help="Print the lane-crossing classes of the program and why each crosses "
                 "(Homelane: captured into a cross-lane closure, or reachable from one that is), "
                 "the cross-lane call sites in worker bodies, and the @blocking calls on a lane (H6)")

    # ── build ─────────────────────────────────────────────────────────
    p_build = sub.add_parser("build",
        help="Compile a .yeet file or project target to a binary (debug build)")
    p_build.add_argument("input", nargs="?", default=None,
        help="Input .yeet file, or target name from yeet.json (omit to build "             "default target in current project folder)")
    p_build.add_argument("-o", "--output", default=None,
        help="Output binary path (overrides yeet.json; default: ./<input stem>)")
    p_build.add_argument("--list", action="store_true",
        help="List available targets in the current project")
    p_build.add_argument("--keep-tmp", action="store_true",
        help="Keep the temporary build directory for diagnostics (prints path)")
    p_build.add_argument("--headless", action="store_true",
        help="Build a UI program with the offscreen Blend2D Window (renders "
             "to PNG, no window/display) — used for headless UI snapshot testing")
    p_build.add_argument("--debug", action="store_true",
        help="Debug build (-g -rdynamic, native backtraces) — the build default")
    p_build.add_argument("--release", action="store_true",
        help="Optimised build (-O2, no debug symbols); see also `yeet release`")
    p_build.add_argument("--sanitize", choices=["asan", "tsan"], default=None,
        help="Build under a sanitizer: asan = address+undefined, tsan = thread. Diagnostic "
             "only, default off. Can also be set per target in yeet.json (\"sanitize\"). "
             "asan and tsan can't co-link, so this takes one value")
    p_build.add_argument("--test", action="store_true",
        help="After a successful build, run the project's tests (`yeet test`); a failure "
             "exits non-zero and keeps the binary. `yeet release` always does this")
    p_build.add_argument("--traces", action="store_true",
        help="Keep crash-trace instrumentation (frame guards + line tracking) even in a release build")
    _add_cycle_flags(p_build)

    # ── debug ─────────────────────────────────────────────────────────
    def _add_remap_flag(p):
        p.add_argument("--remap-path-prefix", dest="remap_path_prefix", action="append", default=[],
                       metavar="FROM=TO",
                       help="Write source paths under directory FROM as TO/… in everything the "
                            "build produces (generated C++, crash frames, debug info). By "
                            "default paths are already relative to the project root, so the "
                            "same project builds to the same bytes anywhere; use this to pick "
                            "the spelling (an empty TO makes them relative to FROM). Repeatable; "
                            "the longest FROM wins")
    _add_remap_flag(p_build)

    p_debug = sub.add_parser("debug",
        help="Build the debug binary and debug it at Yeet level: breakpoints by "
             ".yeet file and line, stepping, the Yeet call stack")
    p_debug.add_argument("input", nargs="?", default=None,
        help="Input .yeet file, or target name from yeet.json (omit for the default target)")
    p_debug.add_argument("-o", "--output", default=None,
        help="Output binary path (as `yeet build`)")
    p_debug.add_argument("-b", "--break", dest="breakpoints", action="append", metavar="WHERE",
        help="Set a breakpoint before the first prompt: FILE:LINE, LINE or Class::selector, "
             "optionally followed by `if CONDITION` (repeatable)")
    p_debug.add_argument("-x", "--command", dest="commands", action="append", metavar="CMD",
        help="Run a debugger command before the first prompt (repeatable), e.g. -x run -x bt")
    p_debug.add_argument("--batch", action="store_true",
        help="Exit after the -b / -x commands instead of prompting")
    p_debug.add_argument("--headless", action="store_true",
        help="Build a UI program with the offscreen Blend2D Window")
    p_debug.add_argument("--keep-tmp", action="store_true",
        help="Keep the temporary build directory (prints path)")
    p_debug.add_argument("--dap", action="store_true",
        help="Be a Debug Adapter Protocol server on stdin/stdout, for an editor "
             "(the editor's launch request names the program)")
    p_debug.add_argument("--no-tty", action="store_true",
        help="Do not give the program this terminal: relay its output, leave its stdin unconnected")
    p_debug.add_argument("--trace-dap", action="store_true",
        help="Print the Debug Adapter Protocol messages exchanged with the engine")
    p_debug.add_argument("--args", nargs=argparse.REMAINDER, default=[],
        help="Everything after --args is passed to the program")

    # ── release ───────────────────────────────────────────────────────
    p_release = sub.add_parser("release",
        help="Build an optimised binary and its data files into a release folder, "
             "then run the project's tests")
    p_release.add_argument("input", nargs="?", default=None,
        help="Input .yeet file, or target name from yeet.json (omit for default target)")
    p_release.add_argument("-o", "--output", default=None,
        help="Release directory (overrides yeet.json release.dir; default: 'release')")
    p_release.add_argument("--sanitize", choices=["asan", "tsan"], default=None,
        help="(not allowed on a release build — use `yeet build --sanitize=...`)")
    p_release.add_argument("--naming", default=None,
        choices=["flat", "version", "timestamp", "increment"],
        help="Per-release subfolder strategy (overrides yeet.json release.naming): "
             "flat overwrites in place; version=vX.Y.Z; timestamp; increment=0001,0002…")
    p_release.add_argument("--name", default=None,
        help="Explicit release subfolder name (one-off; overrides --naming)")
    p_release.add_argument("--list", action="store_true",
        help="List targets and where the release would land, then exit")
    p_release.add_argument("--keep-tmp", action="store_true",
        help="Keep the temporary build directory for diagnostics (prints path)")
    p_release.add_argument("--headless", action="store_true",
        help="Build a UI program with the offscreen Blend2D Window")
    p_release.add_argument("--release", action="store_true",
        help="Optimised build (-O2, no debug symbols) — the release default")
    p_release.add_argument("--debug", action="store_true",
        help="Debug build instead of optimised (override)")
    p_release.add_argument("--traces", action="store_true",
        help="Keep crash-trace instrumentation (frame guards + line tracking) in the release build")
    _add_cycle_flags(p_release)

    # ── check ─────────────────────────────────────────────────────────
    _add_remap_flag(p_release)

    p_check = sub.add_parser("check", help="Syntax + codegen check, no compile")
    p_check.add_argument("input", help="Input .yeet file")
    p_check.add_argument("--tokens", action="store_true", help="Print token stream and exit")
    p_check.add_argument("--ast",    action="store_true", help="Print AST and exit")
    p_check.add_argument("--json",   action="store_true",
                         help="Emit every error, warning and note as one JSON object on stdout (for editor plugins)")
    _add_cycle_flags(p_check)

    # ── emit ──────────────────────────────────────────────────────────
    p_emit = sub.add_parser("emit", help="Emit generated C++ source")
    p_emit.add_argument("input",            help="Input .yeet file")
    p_emit.add_argument("-o", "--output",   default=None,
                        help="Output .cpp file (default: stdout)")
    _add_cycle_flags(p_emit)
    _add_remap_flag(p_emit)

    # ── fmt ───────────────────────────────────────────────────────────
    try:
        from transpiler.yeet_fmt_cli import add_fmt_subparser
    except ImportError:
        from yeet_fmt_cli import add_fmt_subparser
    add_fmt_subparser(sub)

    # ── doc ───────────────────────────────────────────────────────────
    try:
        from transpiler.yeet_doc import add_doc_subparser
    except ImportError:
        from yeet_doc import add_doc_subparser
    add_doc_subparser(sub)

    # ── test ──────────────────────────────────────────────────────────
    p_test = sub.add_parser("test", help="Run project tests")
    p_test.add_argument("tests", nargs="*",
                        help="Specific test files (default: auto-discover)")
    p_test.add_argument("--src",   default="src",
                        help="Source directory (default: src)")
    p_test.add_argument("--tests-dir", default="tests",
                        help="Tests directory (default: tests)")
    p_test.add_argument("--seed", type=int, default=None,
                        help="Random seed for test ordering")
    p_test.add_argument("--coverage", action="store_true",
                        help="Report per-method test coverage (drives platform/Coverage.yeet)")
    p_test.add_argument("--pure-test-runtime", action="store_true",
                        help="(deprecated; the pure-Yeet runtime is now the default and "
                             "only test path) Accepted for backward compatibility; no effect.")
    p_test.add_argument("--debug", action="store_true",
                        help="Run the suite under the Yeet debugger (as `yeet debug` runs a program): "
                             "`-b FooTests::testBar` stops in one test")
    p_test.add_argument("-b", "--break", dest="breakpoints", action="append", metavar="WHERE",
                        help="With --debug: set a breakpoint before the first prompt (FILE:LINE or "
                             "Class::selector; repeatable)")
    p_test.add_argument("-x", "--command", dest="commands", action="append", metavar="CMD",
                        help="With --debug: run a debugger command before the first prompt (repeatable)")
    p_test.add_argument("--batch", action="store_true",
                        help="With --debug: exit after the -b / -x commands instead of prompting")
    p_test.add_argument("--no-tty", dest="no_tty", action="store_true",
                        help="With --debug: do not give the suite the terminal")
    _add_cycle_flags(p_test)       # --value-report over a merged test suite (tranche-1 survey)

    # ── watch ─────────────────────────────────────────────────────────
    p_watch = sub.add_parser("watch",
                              help="Watch source files and check on every save")
    p_watch.add_argument("file", nargs="?", default=None,
                         help="Single file to watch (default: src/ and tests/)")
    p_watch.add_argument("--src",        default=None,
                         help="Source directory override")
    p_watch.add_argument("--tests",      default=None,
                         help="Tests directory override")

    # ── new ───────────────────────────────────────────────────────────
    # Retired: kept only so old invocations get a pointer to `yeet new`.
    p_new = sub.add_parser("new", help="(retired) use `yeet new` from the Yeet CLI")
    p_new.add_argument("rest", nargs=argparse.REMAINDER, help=argparse.SUPPRESS)

    # ── init ──────────────────────────────────────────────────────────
    p_init = sub.add_parser("init", help="Scaffold a new Yeet project")
    p_init.add_argument("name", nargs="?", default=None,
                        help="Project name (default: current directory name)")
    p_init.add_argument("--force", action="store_true",
                        help="Overwrite existing files")

    # ── migrate ───────────────────────────────────────────────────────
    p_mig = sub.add_parser("migrate", help="Rewrite a project's sources for renamed standard-library names")
    p_mig.add_argument("paths", nargs="*", help="Files or directories (default: the project root)")
    p_mig.add_argument("--check", action="store_true",
                       help="Change nothing; exit 1 if any file would change")

    # ── build-platform ────────────────────────────────────────────────
    p_plat = sub.add_parser("build-platform",
                             help="(moved) use `yeet-platform build`")
    p_plat.add_argument("--sdk-dir", default=None,
                        help="SDK output directory (default: ~/.config/yeet/sdk)")
    p_plat.add_argument("--fast", action="store_true",
                        help="Skip all tests (Transpiler / C++ / Codegen-compile / Yeet-level / Functional / "
                             "SDK app) and the native wad contract gate, and build the SDK directly")


    # ── bump ──────────────────────────────────────────────────────────
    p_bump = sub.add_parser("bump", help="(moved) use `yeet-platform bump`")
    p_bump.add_argument("component", nargs="?", default="patch",
                        choices=["major", "minor", "patch"],
                        help="Version component to increment (default: patch)")

    # ── wad check (T6, imports step 3-8c) ─────────────────────────────
    p_wad = sub.add_parser("wad", help="Wad tools the CLI hands to the driver: `wad check`, `wad interface`")
    wad_sub = p_wad.add_subparsers(dest="wad_cmd")
    p_wad_check = wad_sub.add_parser("check", help="Run the native wad contract checks T1–T5 on a wad (T6)")
    p_wad_check.add_argument("dir", nargs="?", default=".",
                             help="the wad (default: the project at or above the current directory)")
    p_wad_check.add_argument("--sdk", help="an installed SDK to link against (default: the installed one)")
    p_wad_iface = wad_sub.add_parser("interface",
                                     help="Write a wad's generated interface (extern/interfaces/<Namespace>.yeeti) "
                                          "from its manifests (imports step 3-13)")
    p_wad_iface.add_argument("dir", nargs="?", default=".",
                             help="the wad (default: the project at or above the current directory)")

    args = ap.parse_args()

    try:
        _PATH_REMAPS[:] = [srcpaths.parse_remap(r) for r in (getattr(args, 'remap_path_prefix', None) or [])]
    except srcpaths.RemapError as e:
        print(red(f"\n  ✖  {e}\n"), file=sys.stderr)
        sys.exit(2)

    try:
        from transpiler.yeet_fmt_cli import cmd_fmt
    except ImportError:
        from yeet_fmt_cli import cmd_fmt

    try:
        from transpiler.yeet_doc import cmd_doc
    except ImportError:
        from yeet_doc import cmd_doc

    dispatch = {
        "build":          cmd_build,
        "release":        cmd_release,
        "debug":          cmd_debug,
        "check":          cmd_check,
        "emit":           cmd_emit,
        "fmt":            cmd_fmt,
        "doc":            cmd_doc,
        "watch":          cmd_watch,
        "new":            cmd_new,
        "init":           cmd_init,
        "migrate":        cmd_migrate,
        "test":           cmd_test,
        "build-platform": cmd_build_platform,
        "bump":           cmd_bump,
        "wad":            cmd_wad,
    }
    try:
        from transpiler.resolver import ResolveError as _ResolveError_top
    except ImportError:
        from resolver import ResolveError as _ResolveError_top
    try:
        _rc = dispatch[args.command](args)
        if isinstance(_rc, int) and _rc != 0:
            sys.exit(_rc)
    except _ResolveError_top as e:
        # A located build error (e.g. D2's duplicate-declaration check in
        # resolver.merged_program) raised from the merge/codegen phase, after the
        # resolve phase's own handler. Format it as a compile-error panel, as the
        # resolve phase does, instead of letting it escape as a traceback.
        try:
            with open(e.path) as _f:
                _esrc = _f.read()
        except (OSError, TypeError):
            _esrc = ""
        _edisp = (os.path.relpath(e.path) if (e.path and os.path.isabs(e.path)) else (e.path or "<build>"))
        print_error("compile error", _edisp, _esrc, e.line or 1, e.col or 1, e.message,
                    hint=getattr(e, "hint", None))
        sys.exit(1)
    except RecursionError:
        # the lexer and parser turn a RecursionError into
        # "nested too deeply", but the passes AFTER the parser (receiver resolution,
        # codegen) walk the same tree with more Python frames per level, so an expression
        # the parser just managed — about 500 nested `!` — killed the compiler with a
        # traceback from one of them. Whatever pass runs out, the answer is the same one.
        _src = next((getattr(args, n) for n in ("input", "file", "source")
                     if isinstance(getattr(args, n, None), str)), None)
        print(red(f"\n  ✖  Error: {(_src + ' is') if _src else 'the source is'} nested too deeply to compile — "
                  f"an expression or block is nested hundreds of levels deep. Split it up.\n"), file=sys.stderr)
        sys.exit(1)


def print_ast(node, indent=0):
    prefix = "  " * indent
    if hasattr(node, '__dataclass_fields__'):
        name = type(node).__name__
        print(f"{prefix}{name}:")
        for field_name in node.__dataclass_fields__:
            value = getattr(node, field_name)
            if field_name in ('line', 'col'):
                continue
            if isinstance(value, list):
                if value:
                    print(f"{prefix}  {field_name}:")
                    for item in value:
                        print_ast(item, indent + 2)
            elif hasattr(value, '__dataclass_fields__'):
                print(f"{prefix}  {field_name}:")
                print_ast(value, indent + 2)
            else:
                print(f"{prefix}  {field_name}: {value!r}")
    else:
        print(f"{prefix}{node!r}")


if __name__ == "__main__":
    try:
        main()
    except Exception as _e:
        # A module selection that cannot be used (platform_dirs.SelectionError, module
        # selection design §3.4) is the user's to fix: its message, not a traceback.
        # Matched by name: platform_dirs is imported both as a package member and
        # top-level, which makes two classes of the same name.
        if type(_e).__name__ != "SelectionError":
            raise
        print(f"\n  Error: {_e}\n", file=sys.stderr)
        sys.exit(1)
