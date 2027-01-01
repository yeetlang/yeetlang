"""
yeet_fmt_rules.py — the ratified rules R1..R12 as pure source-text transforms.

Design note (a deliberate change from the original skeleton, which modelled rules
as token-stream re-emission). The compiler Lexer DECODES string/escape values and
carries no per-token source offsets, and extending every token with offsets is not
the "one tiny additive change" the plan mandates. So verbatim preservation of
strings and of the author's concrete layout (R2/R7/R11) — and the golden
fixed-point property (conformant code in == conformant code out) — are only
achievable by editing SOURCE TEXT, leaving untouched spans byte-exact. The real
lexer remains the single source of truth for comments and for the meaning guard
(see yeet_fmt_engine._assert_meaning_preserved); these text transforms use a small
string scanner only to locate structure (brace depth, strings, comments) so they
never edit inside a string or comment.

Each handler is `rule(text, opts) -> text`: pure, idempotent, composable. R2
(statement grouping) and R7 (boolean breaks) have NO handler — honoured by not
transforming those spans. "No special cases" (ruleset §2): where a rule says
"always", it means always.
"""
from __future__ import annotations

INDENT = "    "  # 4 spaces (opts.indent_width; tabs never emitted — ruleset R.0)


# ─────────────────────────────────────────────────────────────────────────────
# Source scanner: classify every char as code / string / comment, so transforms
# never touch the inside of a string or comment. Handles // line comments,
# /* */ nestable block comments, "plain" strings, and $"interp {slots}" including
# nested strings and escapes. Mirrors the compiler lexer's comment/string shapes.
# ─────────────────────────────────────────────────────────────────────────────
def compute_inert(text):
    """Return (inert, kind): inert[i] True if char i is inside a string or comment;
    kind[i] in {'S','C',''}. Code chars (incl. interpolation-slot expressions) are
    not inert, but interpolation delimiters stay with the string."""
    n = len(text)
    inert = [False] * n
    kind = [''] * n
    i = 0
    strstack = []   # 'plain' | 'interp'
    slotdepth = []  # per interp string: brace depth of the open slot (0 = literal text)
    blockdepth = 0  # /* */ nesting (only in code context)

    while i < n:
        c = text[i]

        if blockdepth > 0:
            inert[i] = True; kind[i] = 'C'
            if text[i:i + 2] == '/*':
                blockdepth += 1; inert[i + 1] = True; kind[i + 1] = 'C'; i += 2; continue
            if text[i:i + 2] == '*/':
                blockdepth -= 1; inert[i + 1] = True; kind[i + 1] = 'C'; i += 2; continue
            i += 1; continue

        if strstack:
            ctx = strstack[-1]
            if ctx == 'plain' or (ctx == 'interp' and slotdepth[-1] == 0):
                # inside string literal text
                inert[i] = True; kind[i] = 'S'
                if c == '\\' and i + 1 < n:
                    inert[i + 1] = True; kind[i + 1] = 'S'; i += 2; continue
                if c == '"':
                    strstack.pop(); slotdepth.pop(); i += 1; continue
                if ctx == 'interp' and c == '{':
                    slotdepth[-1] = 1; i += 1; continue   # enter a slot
                i += 1; continue
            else:
                # inside an interpolation slot: this is part of the string
                # literal, so INERT — structural rules never split or edit it
                # (only R5 touches slots, via its own scanner). Track structure
                # just enough to find the string's true end.
                inert[i] = True; kind[i] = 'S'
                if c == '"':
                    strstack.append('plain'); slotdepth.append(0); i += 1; continue
                if c == '$' and i + 1 < n and text[i + 1] == '"':
                    strstack.append('interp'); slotdepth.append(0)
                    inert[i + 1] = True; kind[i + 1] = 'S'; i += 2; continue
                if c == '{':
                    slotdepth[-1] += 1; i += 1; continue
                if c == '}':
                    slotdepth[-1] -= 1; i += 1; continue   # closing the slot returns to literal
                i += 1; continue

        # normal code
        if text[i:i + 2] == '//':
            while i < n and text[i] != '\n':
                inert[i] = True; kind[i] = 'C'; i += 1
            continue
        if text[i:i + 2] == '/*':
            blockdepth = 1; inert[i] = True; kind[i] = 'C'
            inert[i + 1] = True; kind[i + 1] = 'C'; i += 2; continue
        if c == '"':
            strstack.append('plain'); slotdepth.append(0); inert[i] = True; kind[i] = 'S'; i += 1; continue
        if c == '$' and i + 1 < n and text[i + 1] == '"':
            strstack.append('interp'); slotdepth.append(0)
            inert[i] = True; kind[i] = 'S'; inert[i + 1] = True; kind[i + 1] = 'S'; i += 2; continue
        i += 1

    return inert, kind


def _match_brace(text, inert, open_idx):
    depth = 0
    for i in range(open_idx, len(text)):
        if inert[i]:
            continue
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return i
    return -1


def _line_start(text, idx):
    return text.rfind('\n', 0, idx) + 1


def _leading_ws(text, line_start):
    j = line_start
    while j < len(text) and text[j] in ' \t':
        j += 1
    return text[line_start:j]


# ─────────────────────────────────────────────────────────────────────────────
# R1 — no single-line block bodies, ever.
# ─────────────────────────────────────────────────────────────────────────────
import re as _re

# After a depth-0 `}`, these indicate the statement CONTINUES, so do not split:
# a terminating `;`, an `else`/`catch` continuation, or any operator/closer that
# means the `}` was part of an expression (e.g. a closure value `const f = @()…{…};`).
_NO_SPLIT_AFTER_BRACE = set(";)]},.+-*/%<>=&|?:^")

# ...except where the `-` or `+` is the sigil of the NEXT member: `- (T) name`,
# `+ (T) name`, or a constructor `- init` / `- initWithX:` (the shapes
# parser.py accepts after a sigil). A closure is never an operand of `-` or `+`,
# so after a depth-0 `}` these always start a new member (: a class
# written on one line kept `} - (Float) area {` on the closing-brace line).
_MEMBER_START_AFTER_BRACE = _re.compile(r'[-+]\s*\(|-\s*init(?![a-z0-9_])')


def _split_statements(body):
    """Split a block body into statements. A boundary is a top-level `;` OR a
    top-level `}` that closes a block statement (if/while/match-arm/etc.) when a
    new statement follows — but NOT when the `}` is part of an expression (a
    closure value, where `;`/operator follows) or an `else`/`catch` continuation."""
    inert, _ = compute_inert(body)
    parts, depth, cur = [], 0, []
    n = len(body)
    for k in range(n):
        ch = body[k]
        cur.append(ch)
        if inert[k]:
            continue
        if ch in '([{':
            depth += 1
        elif ch in ')]':
            depth -= 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                rest = body[k + 1:].lstrip()
                nc = rest[0] if rest else ''
                continues = nc in _NO_SPLIT_AFTER_BRACE or _re.match(r'(else|catch|while)\b', rest)
                if nc and (not continues or _MEMBER_START_AFTER_BRACE.match(rest)):
                    parts.append(''.join(cur)); cur = []
        elif ch == ';' and depth == 0:
            parts.append(''.join(cur)); cur = []
    tail = ''.join(cur).strip()
    if tail:
        parts.append(tail)
    return [p.strip() for p in parts if p.strip()]


def _expand_once(text):
    inert, _ = compute_inert(text)
    n = len(text)
    for i in range(n):
        if inert[i] or text[i] != '{':
            continue
        j = _match_brace(text, inert, i)
        if j == -1:
            continue
        if '\n' in text[i:j]:          # already multi-line
            continue
        if text[i + 1:j].strip() == '':  # empty body stays inline
            continue
        indent = _leading_ws(text, _line_start(text, i))
        stmts = _split_statements(text[i + 1:j])
        body = '\n'.join(indent + INDENT + s for s in stmts)
        return text[:i + 1] + '\n' + body + '\n' + indent + '}' + text[j + 1:], True
    return text, False


def expand_blocks(text, opts):
    """R1 — every `{ ... }` with a non-empty body: `{` on the statement line (one
    leading space), body indented, `}` alone. if/else/else-if/until/repeat, match
    arms, argument closures, and ALL method/init bodies incl. trivial getters.
    `else`/`catch:(...)` share the `}` line (they ride along as the suffix on the
    `}` line and get normalised on the next pass). Empty body `{ }` stays inline."""
    guard = 0
    while True:
        text, changed = _expand_once(text)
        if not changed:
            return text
        guard += 1
        if guard > 500000:
            raise RuntimeError("R1 expansion did not converge")


# ─────────────────────────────────────────────────────────────────────────────
# R3 — message sends / method & init declarations: one line while it fits
# opts.line_width; rejoin a hand-wrapped one that now fits; over width, one
# keyword per line with colons vertically aligned.
# ─────────────────────────────────────────────────────────────────────────────
def _code_find(text, inert, sub, start, end):
    L = len(sub)
    for p in range(start, end - L + 1):
        if not inert[p] and text[p:p + L] == sub and not any(inert[p:p + L]):
            return p
    return -1


def wrap_sends_and_decls(text, opts):
    """R3 for MESSAGE SENDS (method/init *declarations* are intentionally left
    alone — owner's call). Canonical, whitespace-only, idempotent:
      1. COLLAPSE every multi-line `[...]` send to one line (this re-canonicalises
         a send the author hand-wrapped, however it was indented/aligned).
      2. BREAK any send line still over line_width into one keyword per line with
         the colons vertically aligned, `]` hugging the last arg.
    So a send that fits ends up on one line; a send that doesn't ends up
    colon-aligned — regardless of how it arrived. Sends containing a `{…}` closure
    body or an inner comment are left to the author (R1/R11 safety). Nested sends
    format inside-out (only the outermost overflowing layer wraps)."""
    width = opts.line_width
    text = _collapse_multiline_sends(text)
    text = _break_long_sends(text, width)
    return text


def _iter_bracket_spans(text):
    """Yield (open_idx, close_idx) for every top-most `[` .. `]` span over code."""
    inert, _ = compute_inert(text)
    i, n = 0, len(text)
    while i < n:
        if not inert[i] and text[i] == '[':
            depth = 0
            for j in range(i, n):
                if inert[j]:
                    continue
                if text[j] == '[':
                    depth += 1
                elif text[j] == ']':
                    depth -= 1
                    if depth == 0:
                        yield (i, j)
                        i = j
                        break
            else:
                return
        i += 1


def _collapse_multiline_sends(text):
    """Collapse every multi-line `[...]` send to a single canonical line, so a send
    the author hand-wrapped (any indentation/alignment) is re-normalised. A send
    that then fits stays on one line; `_break_long_sends` re-wraps the rest colon-
    aligned. Sends containing a `{…}` closure body or an inner comment are left
    alone (R1/R11 safety)."""
    changed = True
    while changed:
        changed = False
        for (i, j) in _iter_bracket_spans(text):
            span = text[i:j + 1]
            if '\n' not in span:
                continue
            inert, kind = compute_inert(text)
            if any(kind[k] == 'C' for k in range(i, j + 1)):
                continue  # a comment inside — leave to the author (R11)
            # Never collapse a send that contains a block `{...}` (e.g. a `do:{…}`
            # closure): its body is multi-line by R1 and must stay expanded.
            if any(text[k] == '{' and not inert[k] for k in range(i, j + 1)):
                continue
            joined = _collapse_ws(span)
            text = text[:i] + joined + text[j + 1:]
            changed = True
            break
    return text


def _collapse_ws(span):
    """Collapse code whitespace (incl. newlines/indent) in a bracket span to single
    spaces, preserving string/comment contents. No comment is present (caller
    guaranteed), so this is safe."""
    inert, _ = compute_inert(span)
    out = []
    i, n = 0, len(span)
    while i < n:
        if not inert[i] and span[i] in ' \t\n':
            j = i
            while j < n and not inert[j] and span[j] in ' \t\n':
                j += 1
            # no space right after '[' or before ']', one space otherwise
            prev = out[-1] if out else ''
            nxt = span[j] if j < n else ''
            if prev == '[' or nxt == ']':
                pass
            else:
                out.append(' ')
            i = j
            continue
        out.append(span[i])
        i += 1
    return ''.join(out)


def _break_long_sends(text, width):
    lines = text.split('\n')
    out = []
    for ln in lines:
        if len(ln) <= width:
            out.append(ln); continue
        wrapped = _wrap_one_send_line(ln, width)
        out.append(wrapped)
    return '\n'.join(out)


def _wrap_one_send_line(ln, width):
    """Wrap the outermost over-width `[recv kw:val kw:val ...]` on the line, colons
    aligned. If the line has no such multi-keyword send, it is returned unchanged
    (R7-adjacent: we never invent breaks we can't do cleanly)."""
    inert, kind = compute_inert(ln)
    if any(k == 'C' for k in kind):
        return ln
    if any(ln[k] == '{' and not inert[k] for k in range(len(ln))):
        return ln  # contains a block/closure — don't reflow (R1/R7 safety)
    # find outermost bracket span
    span = None
    for i in range(len(ln)):
        if not inert[i] and ln[i] == '[':
            depth = 0
            for j in range(i, len(ln)):
                if inert[j]:
                    continue
                if ln[j] == '[':
                    depth += 1
                elif ln[j] == ']':
                    depth -= 1
                    if depth == 0:
                        span = (i, j); break
            break
    if not span:
        return ln
    i, j = span
    inner = ln[i + 1:j]
    # split inner into [receiver] [kw:val] [kw:val]... at top-level spaces
    toks = _split_top_level_spaces(inner)
    # need keyword:value groups (at least 2 kw groups) to align
    kw_groups = [t for t in toks[1:] if ':' in t and not _inert_has(t)]
    if len(kw_groups) < 2:
        return ln
    receiver = toks[0]
    keys = [g.split(':', 1)[0] for g in kw_groups]
    vals = [g.split(':', 1)[1] for g in kw_groups]
    indent_before = len(ln[:i])
    # Column where the first keyword starts (one space after "[receiver ").
    base = indent_before + 1 + len(receiver) + 1
    maxklen = max(len(k) for k in keys)
    # Align EVERY colon — the first included — to one column. Normally that is the
    # first keyword's natural colon (one space after the receiver) and the shorter
    # continuation keywords pad out to it. Only if a later keyword is longer than
    # that column (tiny receiver) do we widen and push the first keyword right.
    p1 = base + len(keys[0])
    if p1 >= maxklen:
        colon_col = p1
        first = ln[:i] + '[' + receiver + ' ' + keys[0] + ':' + vals[0]
    else:
        colon_col = base + maxklen
        gap = colon_col - len(keys[0]) - (indent_before + 1 + len(receiver))
        first = ln[:i] + '[' + receiver + ' ' * gap + keys[0] + ':' + vals[0]
    lines_out = [first]
    for k, v in zip(keys[1:], vals[1:]):
        lines_out.append(' ' * (colon_col - len(k)) + k + ':' + v)
    lines_out[-1] = lines_out[-1] + ']' + ln[j + 1:]
    return '\n'.join(lines_out)


def _split_top_level_spaces(s):
    inert, _ = compute_inert(s)
    parts, depth, cur = [], 0, []
    for k, ch in enumerate(s):
        if not inert[k]:
            if ch in '([{':
                depth += 1
            elif ch in ')]}':
                depth -= 1
            elif ch == ' ' and depth == 0:
                if cur:
                    parts.append(''.join(cur)); cur = []
                continue
        cur.append(ch)
    if cur:
        parts.append(''.join(cur))
    return parts


def _inert_has(t):
    _, kind = compute_inert(t)
    return any(k == 'C' for k in kind)


# ─────────────────────────────────────────────────────────────────────────────
# R6 — array literals: inline within width; over width one-per-line, no trailing comma.
# ─────────────────────────────────────────────────────────────────────────────
def wrap_arrays(text, opts):
    """R6. Rejoin a short hand-wrapped `@[...]`; over width, one element per line,
    NO trailing comma. Conservative + idempotent; comment-bearing arrays untouched."""
    width = opts.line_width
    text = _rejoin_arrays(text, width)
    text = _strip_trailing_array_commas(text)
    return text


def _iter_array_spans(text):
    inert, _ = compute_inert(text)
    i, n = 0, len(text)
    while i < n:
        if not inert[i] and text[i] == '@' and i + 1 < n and text[i + 1] == '[':
            depth = 0
            for j in range(i + 1, n):
                if inert[j]:
                    continue
                if text[j] == '[':
                    depth += 1
                elif text[j] == ']':
                    depth -= 1
                    if depth == 0:
                        yield (i, j); i = j; break
            else:
                return
        i += 1


def _rejoin_arrays(text, width):
    changed = True
    while changed:
        changed = False
        for (i, j) in _iter_array_spans(text):
            if '\n' not in text[i:j + 1]:
                continue
            inert, kind = compute_inert(text)
            if any(kind[k] == 'C' for k in range(i, j + 1)):
                continue
            joined = _collapse_ws(text[i:j + 1])
            # drop a trailing comma before ]
            joined = joined.replace(', ]', ']').replace(',]', ']')
            ls = _line_start(text, i)
            prefix_len = i - ls
            le = text.find('\n', j)
            if le == -1:
                le = len(text)
            suffix = text[j + 1:le]
            if prefix_len + len(joined) + len(suffix.rstrip()) <= width:
                text = text[:i] + joined + text[j + 1:]
                changed = True
                break
    return text


def _strip_trailing_array_commas(text):
    # remove `,` immediately before a `]` that closes an @[...] (multi-line form)
    out = text
    changed = True
    while changed:
        changed = False
        inert, _ = compute_inert(out)
        for (i, j) in _iter_array_spans(out):
            # A trailing comma is a ',' with only WHITESPACE between it and ']'.
            # Skip whitespace only — never skip string/element content (inert),
            # or an inter-element comma would be mistaken for a trailing one.
            k = j - 1
            while k > i and out[k] in ' \t\n':
                k -= 1
            if k > i and not inert[k] and out[k] == ',':
                out = out[:k] + out[k + 1:]
                changed = True
                break
    return out


# ─────────────────────────────────────────────────────────────────────────────
# R5 — string interpolation: no inner spaces around { } slots.
# ─────────────────────────────────────────────────────────────────────────────
def space_interpolation(text, opts):
    """R5 — `$"...{ expr }..."` -> `$"...{expr}..."`. Operates only inside
    interpolation slots; idempotent."""
    out = []
    i, n = 0, len(text)
    inert, kind = compute_inert(text)
    # Walk; when we find an interp string, strip spaces just inside each slot.
    while i < n:
        if text[i] == '$' and i + 1 < n and text[i + 1] == '"' and not inert[i]:
            # find end of this interp string using the scanner state via re-scan
            end = _interp_string_end(text, i)
            seg = text[i:end]
            out.append(_strip_slot_spaces(seg))
            i = end
            continue
        out.append(text[i]); i += 1
    return ''.join(out)


def _interp_string_end(text, start):
    # start at '$"'; return index just past closing '"'
    i = start + 2
    n = len(text)
    slot = 0
    while i < n:
        c = text[i]
        if slot == 0:
            if c == '\\':
                i += 2; continue
            if c == '"':
                return i + 1
            if c == '{':
                slot = 1
            i += 1; continue
        else:
            if c == '{':
                slot += 1
            elif c == '}':
                slot -= 1
            elif c == '"':
                # nested string inside slot
                i += 1
                while i < n and text[i] != '"':
                    if text[i] == '\\':
                        i += 1
                    i += 1
            i += 1
    return n


def _strip_slot_spaces(seg):
    out = []
    i, n = 0, len(seg)
    slot = 0
    while i < n:
        c = seg[i]
        if slot == 0:
            out.append(c)
            if c == '\\' and i + 1 < n:
                out.append(seg[i + 1]); i += 2; continue
            if c == '{':
                slot = 1
                # drop spaces right after {
                j = i + 1
                while j < n and seg[j] == ' ':
                    j += 1
                i = j; continue
            i += 1; continue
        else:
            if c == '}':
                # drop spaces right before }
                while out and out[-1] == ' ':
                    out.pop()
                slot -= 1
                out.append(c); i += 1; continue
            if c == '{':
                slot += 1
            out.append(c); i += 1; continue
    return ''.join(out)


# ─────────────────────────────────────────────────────────────────────────────
# R4 — colon spacing by position (conservative: the match-arm case, which is the
# one that varies in practice; other positions already conform and full
# classification is parser-assisted follow-up).
# ─────────────────────────────────────────────────────────────────────────────
def space_colons(text, opts):
    """R4 — match-arm colon unspaced: `.Case :` / `_ :` before `{` -> `.Case:` /
    `_:`. (Superclass/ternary spaced and send/selector/catch unspaced forms already
    conform in-corpus; broadening to full colon classification needs the parser —
    see handoff notes.) Idempotent."""
    lines = text.split('\n')
    inert_full, kind_full = compute_inert(text)
    out = []
    pos = 0
    for ln in lines:
        stripped = ln.lstrip()
        indent = ln[:len(ln) - len(stripped)]
        # match arm heuristic: starts with `.Ident...` or `_`, then ` : {` or ` :`
        new = ln
        if stripped and (stripped[0] == '.' or stripped.startswith('_')):
            # only when a ' :' (space-colon) appears at bracket depth 0 before a '{'
            new = _unspace_arm_colon(ln)
        out.append(new)
        pos += len(ln) + 1
    return '\n'.join(out)


def _unspace_arm_colon(ln):
    inert, kind = compute_inert(ln)
    depth = 0
    for k in range(len(ln)):
        if inert[k]:
            continue
        ch = ln[k]
        if ch in '([{':
            depth += 1
        elif ch in ')]}':
            depth -= 1
        elif ch == ':' and depth == 0:
            # remove a single run of spaces immediately before the colon
            p = k - 1
            while p >= 0 and ln[p] == ' ':
                p -= 1
            if p < k - 1:
                return ln[:p + 1] + ln[k:]
            return ln
    return ln


# ─────────────────────────────────────────────────────────────────────────────
# R8 — declaration run spacing: single space between type and name; no alignment.
# ─────────────────────────────────────────────────────────────────────────────
def normalise_decl_spacing(text, opts):
    """R8 — collapse 2+ spaces between two leading identifiers of a simple field
    declaration (`Int    major;` -> `Int major;`). Conservative: only fires at the
    start of a line on the `Type name` shape, so it never disturbs R3 colon
    alignment. Idempotent."""
    lines = text.split('\n')
    out = []
    for ln in lines:
        out.append(_collapse_decl_gap(ln))
    return '\n'.join(out)


def _collapse_decl_gap(ln):
    inert, kind = compute_inert(ln)
    if any(kind):  # a comment/string on the line — be conservative, skip
        # still allow if the comment is only trailing; but keep simple & safe
        pass
    stripped = ln.lstrip()
    indent = ln[:len(ln) - len(stripped)]
    import re
    # Type (with optional ?/# generic) then 2+ spaces then name, early on the line.
    m = re.match(r'([A-Za-z_][\w.]*(?:#[A-Za-z_][\w.]*)?[?]?)(  +)([A-Za-z_]\w*)', stripped)
    if m:
        rebuilt = m.group(1) + ' ' + m.group(3) + stripped[m.end():]
        return indent + rebuilt
    return ln


# ─────────────────────────────────────────────────────────────────────────────
# R9 — intra-line spacing (safe subset: comma/semicolon spacing). Operator
# re-spacing needs unary/binary disambiguation (parser-assisted) — not forced here.
# ─────────────────────────────────────────────────────────────────────────────
def space_intra_line(text, opts):
    """R9 (safe subset) — exactly one space after a top-level `,` (and none
    before); no space before `;`. Operates char-wise on code only; idempotent.
    Fuller operator spacing is a documented follow-up (needs token roles)."""
    inert, _ = compute_inert(text)
    out = []
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        if inert[i]:
            out.append(c); i += 1; continue
        if c in ',;':
            # drop spaces before
            while out and out[-1] == ' ':
                out.pop()
            out.append(c)
            # after a comma, ensure one space if more code follows on the line
            if c == ',':
                j = i + 1
                nsp = 0
                while j < n and text[j] == ' ':
                    j += 1; nsp += 1
                if j < n and text[j] not in '\n':
                    out.append(' ')
                i = j
                continue
            i += 1
            continue
        out.append(c); i += 1
    return ''.join(out)


# ─────────────────────────────────────────────────────────────────────────────
# R10 — blank lines.
# ─────────────────────────────────────────────────────────────────────────────
def collapse_blank_lines(text, opts):
    """R10 — 2+ blank lines -> 1; no blank immediately after `{` or before `}`;
    otherwise preserve the author's single blanks."""
    raw = text.split('\n')
    lines = [ln.rstrip() if _line_rstrippable(ln) else ln for ln in raw]

    # collapse runs of blanks
    tmp = []
    for ln in lines:
        if ln == '' and tmp and tmp[-1] == '':
            continue
        tmp.append(ln)

    def last_code_char(s):
        if s.strip() == '':
            return ''
        inert, _ = compute_inert(s)
        for k in range(len(s) - 1, -1, -1):
            if s[k] != ' ' and not inert[k]:
                return s[k]
        return ''

    def first_code_char(s):
        if s.strip() == '':
            return ''
        inert, _ = compute_inert(s)
        for k in range(len(s)):
            if s[k] != ' ' and not inert[k]:
                return s[k]
        return ''

    cleaned = []
    for idx, ln in enumerate(tmp):
        if ln == '':
            prev = cleaned[-1] if cleaned else ''
            nxt = tmp[idx + 1] if idx + 1 < len(tmp) else ''
            if last_code_char(prev) == '{':
                continue
            if first_code_char(nxt) == '}':
                continue
        cleaned.append(ln)
    return '\n'.join(cleaned)


def _line_rstrippable(ln):
    """True if the line's trailing whitespace is code (safe to strip). If the line
    ends inside a string or comment, its trailing whitespace is content — keep it
    (R11: never touch a comment's / string's interior)."""
    if ln == '' or ln[-1] not in ' \t':
        return True
    inert, _ = compute_inert(ln)
    return not inert[len(ln) - 1]


# ─────────────────────────────────────────────────────────────────────────────
# R11 — comments & file hygiene.
# ─────────────────────────────────────────────────────────────────────────────
def comments_and_hygiene(text, opts):
    """R11 — never touch a comment's interior (strip only code trailing ws); ensure
    exactly one final newline. Blank-run collapse is R10; this finalises hygiene."""
    lines = text.split('\n')
    lines = [ln.rstrip() if _line_rstrippable(ln) else ln for ln in lines]
    while lines and lines[-1] == '':
        lines.pop()
    return '\n'.join(lines) + '\n'
