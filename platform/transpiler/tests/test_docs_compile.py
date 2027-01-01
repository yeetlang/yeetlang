#!/usr/bin/env python3
"""
test_docs_compile.py — the Yeet code the documentation shows is code the compiler builds.

Why this suite exists
---------------------
test_docs_sync.py compares the facts the docs state as LISTS (keywords, prelude names) with the
implementation. Nothing compiled the docs' EXAMPLES.   found the
user guide's own Map example —

    Map scores = [Map initWithKeys:@["a", "b"] withValues:@[1, 2]];

— fails in g++ ("temporary of non-literal type 'Array<String >' in a constant expression"), and
`String? note = findNote();` in the same guide is not Yeet syntax at all. A reader's first
contact with the language is a doc example; one that doesn't build is a bug nobody was told about.

What it does
------------
Every ```yeet fenced block in docs/**/*.md is assembled into a program and built (`yeetc build`,
never run — an example may open a socket). app_kit/ is generated from docs/app_kit_src/ and is
kept in step by gen_app_kit.py --check, so the sources are what is checked.

Assembling. A doc block is rarely a whole file, so:
  * top-level declarations (import / class / enum / protocol / extend) stay top-level;
  * bare members (`- (Int) value { … }`) are put in a class;
  * statements are put in a `+ (void) main`;
  * an import the block leaves out is added from the compiler's own hint ("add: import …;") —
    the docs show sends, not always the import line above them.

Two HTML comments, invisible in the rendered page, let a fragment name what it stands on. They
go directly above the fence:

    <!-- yeet-setup: Array list = @[1, 2, 3]; String name = "Yeet"; -->     statements placed first in main
    <!-- yeet-decls: class Point { Int x; Int y; } -->                        top-level declarations

Schematic blocks. A block that contains a placeholder — `…` or `...` outside a string or comment —
is a shape, not a program (`if (x > 0) { … }`). It is counted and listed, not built.

Waivers (the ratchet)
---------------------
tests/docs_compile_waivers.txt lists the blocks that do not build today:

    <path under the repo> <first 12 hex of the block's sha256> <reason>

The hash is of the block's text, so a waiver follows its block when lines move and DIES when the
block is edited — an edited example must build, or be waived again on purpose. The list is
strict both ways: a waived block that now builds is a failure ("stale waiver"), and so is a
waiver that matches no block. A block that fails with no waiver prints the line to add.

A block that `yeetc check` accepts and g++ then rejects is reported as a LEAK — the transpiler's
contract (test_no_cxx_leak.py) broken by a documented example.

Blocks importing a Yeet.Graphics module are checked (`yeetc check`) but not built on a host
without the Blend2D / XCB headers, like test_modules.py.

A block that uses a name it never declares (`[out writeLine:…]` with no `out`) is reported as a
FRAGMENT. (`yeetc check` does not resolve local names — the undeclared name comes back from g++ —
so this is told apart by the error, not by the stage.) Give it a yeet-setup, or waive it.

Builds run on a small pool (YEET_DOCS_COMPILE_JOBS, default 2, or 1 under YEET_JOBS=1) and are
reported in document order.

    python3 test_docs_compile.py                 # the gate's run
    python3 test_docs_compile.py guide           # only files whose path contains "guide"
    python3 test_docs_compile.py --show guide    # print each assembled program
    python3 test_docs_compile.py --suggest       # print a waiver line for every failing block
"""

import glob
import hashlib
import os
import re
import subprocess
import sys
import tempfile

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_REPO = os.path.dirname(os.path.dirname(_TRANSPILER))
_YEETC = os.path.join(_TRANSPILER, "yeetc.py")
_WAIVERS = os.path.join(_HERE, "docs_compile_waivers.txt")
sys.path.insert(0, _HERE)
sys.path.insert(0, _TRANSPILER)
from _report import Reporter  # noqa: E402
import platform_dirs  # noqa: E402  — the module selection (module selection design §3.8)

R = Reporter("Docs compile   (every ```yeet block in docs/ builds)")
SHOW = "--show" in sys.argv[1:]
SUGGEST = "--suggest" in sys.argv[1:]
try:                                  # YEET_JOBS=1 (the gate's one-at-a-time switch) is honoured
    JOBS = max(1, int(os.environ.get("YEET_DOCS_COMPILE_JOBS", "") or
                      (1 if os.environ.get("YEET_JOBS", "").strip() == "1" else 2)))
except ValueError:
    JOBS = 2
FILTERS = [a for a in sys.argv[1:] if not a.startswith("-")]

_DECL_KEYWORDS = ("import", "class", "enum", "protocol", "extend")
_FENCE = re.compile(r"^ {0,3}```yeet[ \t]*\n(.*?)^ {0,3}```[ \t]*$", re.S | re.M)
_DIRECTIVES = re.compile(r"(?:<!--\s*yeet-(?:setup|decls):.*?-->\s*)+\Z", re.S)
_DIRECTIVE = re.compile(r"<!--\s*yeet-(setup|decls):(.*?)-->", re.S)


def has_ui_deps():
    return (any(os.path.exists(p) for p in ("/usr/local/include/blend2d/blend2d.h", "/usr/include/blend2d/blend2d.h"))
            and os.path.exists("/usr/include/xcb/xcb.h"))


# ── reading the docs ───────────────────────────────────────────────────────────

class Block:
    def __init__(self, rel, line, text, setup, decls):
        self.rel, self.line, self.text, self.setup, self.decls = rel, line, text, setup, decls
        self.sha = hashlib.sha256(text.encode("utf-8")).hexdigest()[:12]

    @property
    def label(self):
        return f"{self.rel}:{self.line}"

    @property
    def key(self):
        return (self.rel, self.sha)


def doc_blocks():
    out = []
    for path in sorted(glob.glob(os.path.join(_REPO, "docs", "**", "*.md"), recursive=True)):
        rel = os.path.relpath(path, _REPO).replace(os.sep, "/")
        if FILTERS and not any(f in rel for f in FILTERS):
            continue
        with open(path, encoding="utf-8") as f:
            s = f.read()
        for m in _FENCE.finditer(s):
            setup, decls = [], []
            d = _DIRECTIVES.search(s[:m.start()])
            if d:
                for kind, body in _DIRECTIVE.findall(d.group(0)):
                    (setup if kind == "setup" else decls).append(body.strip())
            out.append(Block(rel, s[:m.start()].count("\n") + 2, m.group(1), "\n".join(setup), "\n".join(decls)))
    return out


# ── splitting a block into declarations, members and statements ────────────────

def _scan(text):
    """Yield (index, char, kind) with kind 'code' | 'str' | 'comment', so callers can ignore
    braces and semicolons inside string literals and comments."""
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == '"':
            yield i, c, "str"
            i += 1
            while i < n:
                if text[i] == "\\" and i + 1 < n:
                    yield i, text[i], "str"
                    yield i + 1, text[i + 1], "str"
                    i += 2
                    continue
                yield i, text[i], "str"
                if text[i] == '"':
                    i += 1
                    break
                i += 1
            continue
        if text.startswith("//", i):
            while i < n and text[i] != "\n":
                yield i, text[i], "comment"
                i += 1
            continue
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            for j in range(i, end):
                yield j, text[j], "comment"
            i = end
            continue
        yield i, c, "code"
        i += 1


def is_schematic(text):
    code = "".join(c for _, c, kind in _scan(text) if kind == "code")
    return "…" in code or "..." in code


def split_items(text):
    """-> (imports, decls, members, statements): lists of source text, in order."""
    kinds = {}
    for i, _, kind in _scan(text):
        kinds[i] = kind
    imports, decls, members, statements = [], [], [], []
    i, n = 0, len(text)

    def code_at(j):
        return kinds.get(j) == "code"

    while i < n:
        # skip blank space; a comment between items travels with the statements
        while i < n and text[i].isspace():
            i += 1
        if i >= n:
            break
        start = i
        if kinds.get(i) == "comment":
            while i < n and kinds.get(i) == "comment":
                i += 1
            statements.append(text[start:i])
            continue
        word = re.match(r"[A-Za-z_]+", text[i:])
        word = word.group(0) if word else ""
        is_decl = word in _DECL_KEYWORDS and text[i + len(word):i + len(word) + 1].isspace()
        is_member = bool(re.match(r"[-+]\s*(\(|init\b)", text[i:]))
        depth, seen_brace = 0, False
        while i < n:
            c = text[i]
            if code_at(i):
                if c in "{([":
                    depth += 1
                    seen_brace = seen_brace or c == "{"
                elif c in "})]":
                    depth -= 1
                    if depth <= 0 and c == "}":
                        i += 1
                        # an enum literal / closure argument ends at its `;`, not at the brace
                        j = i
                        while j < n and text[j] in " \t":
                            j += 1
                        if not (is_decl and word != "import") and not is_member and j < n and text[j] == ";" and code_at(j):
                            i = j + 1
                        break
                elif c == ";" and depth <= 0:
                    i += 1
                    break
            i += 1
        item = text[start:i]
        if is_decl and word == "import":
            imports.append(item)
        elif is_decl:
            decls.append(item)
        elif is_member:
            members.append(item)
        else:
            statements.append(item)
    return imports, decls, members, statements


def _indent(text, by):
    pad = " " * by
    return "\n".join((pad + l) if l.strip() else l for l in text.splitlines())


def assemble(block, extra_imports=()):
    imports, decls, members, statements = split_items(block.text)
    d_imports, d_decls, d_members, d_statements = split_items(block.decls) if block.decls else ([], [], [], [])
    all_imports = list(dict.fromkeys(list(extra_imports) + d_imports + imports))
    parts = [f"// assembled by test_docs_compile.py from {block.label}"]
    parts += all_imports
    parts.append("// yeet:allow-multiclass")
    parts += d_decls + decls
    all_members = d_members + members
    if all_members:
        parts.append("class DocFragment {\n" + _indent("\n".join(all_members), 4) + "\n}")
    body = "\n".join(([block.setup] if block.setup else []) + d_statements + statements)
    own_main = re.search(r"^\s*\+\s*(\(void\)|\(Int\))?\s*main\b", "\n".join(decls + d_decls), re.M)
    if body.strip() or not own_main:
        parts.append("class DocBlockMain {\n    + (void) main {\n" + _indent(body, 8) + "\n    }\n}")
    return "\n".join(parts) + "\n"


# ── building ───────────────────────────────────────────────────────────────────

def _clean(text):
    text = re.sub(r"\x1b\[[0-9;]*m", "", text).replace("\r", "\n")
    return "\n".join(l for l in text.splitlines()
                     if l.strip() and not re.search(r"[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]", l) and "native binary not found" not in l)


def _first_error(text):
    lines = _clean(text).splitlines()
    for l in lines:
        if "✖" in l:
            return l.strip()[:260]
    for l in lines:
        if " error" in l.lower() and "╭" not in l:
            return l.strip()[:260]
    return "\n".join(lines)[-260:]


def _env():
    env = dict(os.environ, NO_COLOR="1")
    if not env.get("YEET_SDK_OVERRIDE"):
        env.setdefault("YEET_NO_SDK", "1")
    return env


def _yeetc(cmd, src, work, *more):
    p = subprocess.run([sys.executable, _YEETC, cmd, src, *more], capture_output=True, text=True, cwd=work, env=_env())
    return p.returncode == 0, p.stdout + p.stderr


def excluded_by_selection(block):
    """The excluded modules a block needs (platform_dirs.uses_excluded): [] with no
    selection file (module selection design §3.8)."""
    return platform_dirs.uses_excluded("\n".join(x for x in (block.decls, block.setup, block.text) if x))


def verify(block, ui_ok):
    """-> (status, detail, program). status: 'ok' | 'checked' (accepted, not built: UI deps
    missing) | 'excluded' (needs a module the selection excludes: not part of this platform
    build) | 'rejected' (a Yeet diagnostic) | 'fragment' (uses a name it does not declare) |
    'leak' (accepted by `yeetc check`, then g++ refused it for another reason)."""
    _excl = excluded_by_selection(block)
    if _excl:
        return "excluded", platform_dirs.excluded_note(_excl), ""
    extra = []
    with tempfile.TemporaryDirectory(prefix="yeet_docs_") as work:
        src = os.path.join(work, "docblock.yeet")
        for _ in range(8):                                   # supply imports the compiler asks for
            program = assemble(block, extra)
            with open(src, "w", encoding="utf-8") as f:
                f.write(program)
            ok, out = _yeetc("check", src, work)
            if ok:
                break
            hint = re.search(r"add:\s*(import [^;\n]+;)", _clean(out))
            if not hint or hint.group(1) in extra:
                return "rejected", _first_error(out), program
            extra.append(hint.group(1))
        else:
            return "rejected", _first_error(out), program
        if "Yeet.Graphics" in program and not ui_ok:
            return "checked", "accepted by `yeetc check`; not built (Blend2D / XCB headers not installed)", program
        ok, out = _yeetc("build", src, work, "-o", os.path.join(work, "docblock_bin"))
        if ok:
            return "ok", "", program
        err = _first_error(out)
        # `yeetc check` does not resolve local names, so a name the block never declares
        # surfaces from g++. For a doc block that is a fragment standing on outside names.
        missing = re.search(r"'([^']+)' was not declared in this scope", err)
        if missing:
            return "fragment", f"uses `{missing.group(1)}`, which the block does not declare", program
        return "leak", err, program


# ── waivers ────────────────────────────────────────────────────────────────────

def load_waivers():
    waivers = {}
    if os.path.exists(_WAIVERS):
        with open(_WAIVERS, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                line = line.split("#", 1)[0].strip()
                if not line:
                    continue
                parts = line.split(None, 2)
                if len(parts) < 3:
                    R.fail(f"docs_compile_waivers.txt:{n}", "a waiver is `<path> <sha12> <reason>` — the reason is required")
                    continue
                waivers[(parts[0], parts[1])] = parts[2]
    return waivers


def main():
    blocks = doc_blocks()
    waivers = load_waivers()
    ui_ok = has_ui_deps()
    if not blocks:
        R.fail("docs", "no ```yeet blocks found under docs/")
        return R.finish()
    used, schematic, built = set(), [], 0
    todo = []
    for b in blocks:
        if is_schematic(b.text):
            schematic.append(b.label)
        else:
            todo.append(b)
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(max_workers=JOBS) as pool:
        verdicts = dict(zip([b.key + (b.line,) for b in todo], pool.map(lambda b: verify(b, ui_ok), todo)))
    suggestions = []
    current = None
    for b in todo:
        if b.rel != current:
            current = b.rel
            R.section(current)
        status, detail, program = verdicts[b.key + (b.line,)]
        if SHOW:
            print(f"\n----- {b.label}  [{status}] {detail}\n{program}")
        reason = waivers.get(b.key)
        if reason is not None:
            used.add(b.key)
        if status == "excluded":
            R.skip(b.label, f"left out — {detail}")
            continue
        if status in ("ok", "checked"):
            built += status == "ok"
            if reason is not None and status == "ok":
                R.fail(b.label, f"stale waiver: this block now builds — remove `{b.rel} {b.sha}` from docs_compile_waivers.txt")
            elif status == "checked":
                R.skip(b.label, detail)
            else:
                R.ok(b.label)
            continue
        what = {"leak": "LEAK — `yeetc check` accepts it and the generated C++ does not compile: ",
                "fragment": "is a fragment: ",
                "rejected": "does not compile: "}[status] + detail
        if reason is not None:
            R.skip(b.label, f"waived ({reason})")
        else:
            suggestions.append(f"{b.rel} {b.sha} {status.upper()}: {detail}")
            R.fail(b.label, f"{what}\n        fix the example, give it what it stands on "
                            f"(<!-- yeet-setup: … --> / <!-- yeet-decls: … --> above the fence), or waive it:\n"
                            f"        {b.rel} {b.sha} <reason>")
    if SUGGEST and suggestions:
        print("\n# waiver lines for the blocks that failed (edit each reason before committing):")
        for line in suggestions:
            print(line)
    if not FILTERS:
        for key in sorted(set(waivers) - used):
            R.fail(f"waiver {key[0]} {key[1]}", "matches no ```yeet block — the block was edited or removed; delete the waiver "
                                               "(an edited block must build, or be waived again on purpose)")
    R.section("summary")
    R.info(f"{len(blocks)} blocks: {built} built, {len(schematic)} schematic (contain … / ...), "
           f"{len(used)} waived")
    if schematic:
        R.info("schematic, not built: " + ", ".join(schematic))
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
