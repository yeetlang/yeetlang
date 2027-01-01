"""line_directives.py — real `#line` directives for a debug build (debugger D1).

Design: docs/yeet_debugger_design.md §5.1.

Codegen already marks every statement with `// yeet:N` (CppCodeGen.emit_marker)
and every declaration boundary with `// yeetfile:PATH`. With
`CppCodeGen._line_directives` on it also closes each statement's region with
`// yeet:end` (emit_marker_end). apply() reads those three comments in the
finished C++ and writes the `#line` directives a native debugger (and the C++
compiler) needs:

  * every physical line of a statement's C++ is attributed to that statement's
    Yeet file and line — all of them to the SAME line, so a statement that
    lowers to several C++ lines does not drift onto the Yeet lines below it;
  * when an inner statement ends, the lines that follow (a closing brace, a
    loop's tail) belong to the enclosing statement again;
  * a method's `_YeetFrameGuard` line is attributed to the method's entry line,
    so a breakpoint on the declaration line has somewhere to land — and so is
    the rest of the method's prologue (parameter unboxing, up to its first
    statement), so a step from the entry line does not surface in glue;
  * everything else — class scaffolding, trampolines, metaclasses, the generated
    `main` — is generated glue and stays attributed to the generated file at its
    real line number, so no injected code is ever charged to a Yeet line.

Why a pass over the finished text, not directives written by codegen: resetting
to the generated file needs that file's real line number, and codegen writes to
several streams that are assembled later — it cannot know the number when it
emits. The finished text can.

The pass is a no-op on text without a `// yeet:end` (emit, check, release, and
every caller that did not ask for directives), and never changes a line of code:
it only inserts `#line` lines and removes the `// yeet:end` comments.

`#line` has no effect on the code the compiler generates.
"""

import os
import re

# The two shapes emit_marker writes (debug: with the runtime store; release: bare).
_MARKER = re.compile(r'^\s*(?:::Yeet::Core::_yeet_line = \d+; )?//\s*yeet:(\d+)\s*$')
_END = re.compile(r'^\s*//\s*yeet:end\s*$')
_FILE = re.compile(r'^\s*//\s*yeetfile:(.+?)\s*$')
_FRAME = re.compile(
    r'^\s*::Yeet::Core::_YeetFrameGuard _yeet_frame\('
    r'"(?:[^"\\]|\\.)*", "(?:[^"\\]|\\.)*", (\d+)[,)]')
_RAW_OPEN = re.compile(r'R"([^()\\\s]{0,16})\(')

END_SENTINEL = '// yeet:end'


def wants_directives(cpp_text: str) -> bool:
    """True when codegen wrote statement-end sentinels into this text."""
    return END_SENTINEL in cpp_text


def _quote(path: str) -> str:
    return path.replace('\\', '\\\\').replace('"', '\\"')


def apply(cpp_text: str, generated_path: str, default_file: str = None, stats: dict = None,
          paths=None) -> str:
    """Return cpp_text with `#line` directives in place of the `// yeet:end` sentinels.

    generated_path — the name the compiler will know the generated file by (the
                     path handed to g++); generated glue is attributed to it.
    default_file   — the Yeet file of statements that precede any `// yeetfile:`.
    stats          — optional dict, filled with counts: regions, directives,
                     unclosed (regions still open at a declaration boundary or
                     at the end — 0 in a well-formed file), stray_ends.
    paths          — the build's srcpaths.SourcePaths. With it, no directive names
                     a location on this machine (output determinism, C06.1): a
                     Yeet file is written in its debug spelling
                     (`/yeet-project/src/A.yeet`, which a debugger maps back to
                     the project root) and the generated file as
                     `/yeet-build/<its name>`. Without it (a caller with no build
                     context) paths are made absolute, as before.
    """
    if not wants_directives(cpp_text):
        return cpp_text

    if paths is not None:
        from . import srcpaths as _srcpaths
        _name = paths.debug
        gen = _quote(f"{_srcpaths.BUILD_PREFIX}/{os.path.basename(generated_path)}")
    else:
        _name = os.path.abspath
        gen = _quote(generated_path)
    cur_file = _name(default_file) if default_file else None
    stack = []                 # open statement regions: (file, line)
    # The method whose prologue we are in: (file, entry line, the frame guard's
    # indentation), from its frame guard until its first statement or a dedent.
    entry = None
    out = []
    # What the compiler believes the NEXT physical line is, absent a directive.
    presumed = (None, 1)       # file None = the generated file
    in_raw = None              # closing delimiter of an open raw string literal
    prev_continues = False     # previous line ended with a backslash
    n_regions = n_directives = n_unclosed = n_stray = 0

    for line in cpp_text.split('\n'):
        if in_raw is None and not prev_continues:
            fm = _FILE.match(line)
            if fm:
                # A declaration boundary: no statement region survives one.
                n_unclosed += len(stack)
                stack = []
                entry = None
                cur_file = _name(fm.group(1))
            elif _END.match(line):
                if stack:
                    stack.pop()
                else:
                    n_stray += 1
                continue                       # the sentinel is consumed
            else:
                mm = _MARKER.match(line)
                if mm and cur_file:
                    stack.append((cur_file, int(mm.group(1))))
                    entry = None
                    n_regions += 1

        stripped = line.strip()
        is_code = bool(stripped) and not stripped.startswith('//')
        can_insert = in_raw is None and not prev_continues

        if is_code and can_insert:
            if stack:
                want = stack[-1]
            else:
                indent = len(line) - len(line.lstrip(' '))
                fr = _FRAME.match(line) if cur_file else None
                if fr:
                    entry = (cur_file, int(fr.group(1)), indent)
                elif entry is not None and indent < entry[2]:
                    entry = None               # dedented out of the method's body
                # +1: this line's own number once nothing is inserted before it.
                want = entry[:2] if entry is not None else (None, len(out) + 1)
            if want != presumed:
                if want[0] is None:
                    # The directive takes a line itself: the code lands one below.
                    want = (None, len(out) + 2)
                    out.append(f'#line {want[1]} "{gen}"')
                else:
                    out.append(f'#line {want[1]} "{_quote(want[0])}"')
                n_directives += 1
                presumed = want

        out.append(line)
        presumed = (presumed[0], presumed[1] + 1)

        # Track what must not be split: a backslash continuation, a raw string.
        prev_continues = line.endswith('\\')
        rest = line
        while True:
            if in_raw is not None:
                at = rest.find(in_raw)
                if at < 0:
                    break
                rest = rest[at + len(in_raw):]
                in_raw = None
            ro = _RAW_OPEN.search(rest)
            if not ro:
                break
            in_raw = ')' + ro.group(1) + '"'
            rest = rest[ro.end():]

    n_unclosed += len(stack)
    if stats is not None:
        stats.update(regions=n_regions, directives=n_directives,
                     unclosed=n_unclosed, stray_ends=n_stray)
    return '\n'.join(out)
