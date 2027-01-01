"""
regex_lint.py — a build-time look at a literal [String matches:] pattern.

Why: one search of Yeet's regex engine is linear in
the input, but `matches:` returns EVERY match, one search each. A pattern in which one
way of matching reads far ahead before a shorter way is accepted makes each of n
matches cost O(n): `\\d+x|\\d` on 100 KB of digits takes minutes. The
was to leave the engine as it is (Go and Rust have the same worst case) and say so
where it can be seen coming — here.

How: the pattern is not reasoned about, it is tried. This module compiles it for a
small copy of the engine's matcher (a Pike VM: same priorities, same all-matches
stepping) and counts the matcher's steps on a few synthetic inputs at two lengths —
runs of one byte and alternations of two, the bytes taken from the pattern's own
character sets. Steps that quadruple when the input doubles are the quadratic case;
steps that double are not. A structural rule was tried first and was right less than
half the time it spoke; measured against the real engine on 1,400 random patterns this
one agrees on all but a few percent.

It can still miss a pattern that is only slow on an input it does not try, and it says
nothing about a pattern it cannot parse (or that the engine refuses: lookaround,
backreferences) or one built at run time. The caller makes it a warning, never an
error.

Pure Python, no imports from the rest of the transpiler.
"""

_INF = float("inf")
_ALL = frozenset(range(256))
_DIGIT = frozenset(range(ord("0"), ord("9") + 1))
_WORD = frozenset(list(range(ord("a"), ord("z") + 1)) + list(range(ord("A"), ord("Z") + 1)) + list(_DIGIT) + [ord("_")])
_SPACE = frozenset(b" \t\n\r\f\v")
_DOT = _ALL - frozenset(b"\n\r")
_ESC_SETS = {"d": _DIGIT, "D": _ALL - _DIGIT, "w": _WORD, "W": _ALL - _WORD, "s": _SPACE, "S": _ALL - _SPACE}
_ESC_CHARS = {"n": "\n", "r": "\r", "t": "\t", "f": "\f", "v": "\v", "0": "\0"}


class _Unsupported(Exception):
    pass


class _Node:
    __slots__ = ("kind", "set", "items", "child", "min", "max", "greedy", "text")

    def __init__(self, kind, **kw):
        self.kind = kind          # 'atom' | 'assert' | 'seq' | 'alt' | 'rep'
        self.set = kw.get("set")
        self.items = kw.get("items")
        self.child = kw.get("child")
        self.min = kw.get("min", 0)
        self.max = kw.get("max", 0)
        self.greedy = kw.get("greedy", True)
        self.text = kw.get("text", "")


def split_delimited(pattern):
    """`/body/flags` (flags: only i and m) → (body, flags); anything else → (pattern, '')."""
    if len(pattern) >= 2 and pattern[0] == "/":
        end = pattern.rfind("/")
        if end > 0 and all(c in "im" for c in pattern[end + 1:]):
            return pattern[1:end], pattern[end + 1:]
    return pattern, ""


class _Parser:
    def __init__(self, text):
        self.s = text
        self.i = 0

    def parse(self):
        node = self._alt()
        if self.i != len(self.s):
            raise _Unsupported()
        return node

    def _alt(self):
        start = self.i
        branches = [self._seq()]
        while self.i < len(self.s) and self.s[self.i] == "|":
            self.i += 1
            branches.append(self._seq())
        if len(branches) == 1:
            return branches[0]
        return _Node("alt", items=branches, text=self.s[start:self.i])

    def _seq(self):
        start = self.i
        items = []
        while self.i < len(self.s) and self.s[self.i] not in "|)":
            items.append(self._quantified())
        return _Node("seq", items=items, text=self.s[start:self.i])

    def _quantified(self):
        start = self.i
        atom = self._atom()
        if self.i >= len(self.s):
            return atom
        c = self.s[self.i]
        lo = hi = None
        if c == "*":
            lo, hi = 0, _INF
            self.i += 1
        elif c == "+":
            lo, hi = 1, _INF
            self.i += 1
        elif c == "?":
            lo, hi = 0, 1
            self.i += 1
        elif c == "{":
            end = self.s.find("}", self.i)
            body = self.s[self.i + 1:end] if end > 0 else ""
            parts = body.split(",")
            if end > 0 and 1 <= len(parts) <= 2 and parts[0].isdigit() and (len(parts) == 1 or parts[1] == "" or parts[1].isdigit()):
                lo = int(parts[0])
                hi = lo if len(parts) == 1 else (_INF if parts[1] == "" else int(parts[1]))
                self.i = end + 1
        if lo is None:
            return atom
        if atom.kind == "assert":
            raise _Unsupported()
        greedy = True
        if self.i < len(self.s) and self.s[self.i] == "?":
            greedy = False
            self.i += 1
        return _Node("rep", child=atom, min=lo, max=hi, greedy=greedy, text=self.s[start:self.i])

    def _atom(self):
        s = self.s
        c = s[self.i]
        start = self.i
        if c == "(":
            self.i += 1
            if s.startswith("?:", self.i):
                self.i += 2
            elif self.i < len(s) and s[self.i] == "?":
                raise _Unsupported()              # lookaround, named groups: the engine refuses or we don't model
            inner = self._alt()
            if self.i >= len(s) or s[self.i] != ")":
                raise _Unsupported()
            self.i += 1
            inner.text = s[start:self.i]
            return inner
        if c == "[":
            return self._class()
        if c in "^$":
            self.i += 1
            return _Node("assert", text=c)
        if c == ".":
            self.i += 1
            return _Node("atom", set=_DOT, text=c)
        if c == "\\":
            if self.i + 1 >= len(s):
                raise _Unsupported()
            e = s[self.i + 1]
            self.i += 2
            if e in "bB":
                return _Node("assert", text=s[start:self.i])
            if e in _ESC_SETS:
                return _Node("atom", set=_ESC_SETS[e], text=s[start:self.i])
            if e.isdigit() and e != "0" or e == "k":
                raise _Unsupported()              # backreference
            if e in "xu":
                n = 2 if e == "x" else 4
                hexs = s[self.i:self.i + n]
                if len(hexs) != n or any(h not in "0123456789abcdefABCDEF" for h in hexs):
                    raise _Unsupported()
                self.i += n
                return _Node("atom", set=frozenset([int(hexs, 16) & 0xFF]), text=s[start:self.i])
            ch = _ESC_CHARS.get(e, e)
            return _Node("atom", set=frozenset([ord(ch) & 0xFF]), text=s[start:self.i])
        if c in "*+?{}":
            if c in "{}":                         # a literal brace, as ECMAScript allows
                self.i += 1
                return _Node("atom", set=frozenset([ord(c)]), text=c)
            raise _Unsupported()
        self.i += 1
        return _Node("atom", set=frozenset(c.encode("utf-8")[:1]), text=c)

    def _class(self):
        s = self.s
        start = self.i
        self.i += 1
        negate = self.i < len(s) and s[self.i] == "^"
        if negate:
            self.i += 1
        members = set()
        first = True
        while self.i < len(s) and (s[self.i] != "]" or first and False):
            first = False
            lo = self._class_item(members)
            if lo is not None and self.i + 1 < len(s) and s[self.i] == "-" and s[self.i + 1] != "]":
                self.i += 1
                hi = self._class_item(members)
                if hi is None or hi < lo:
                    raise _Unsupported()
                members.update(range(lo, hi + 1))
        if self.i >= len(s):
            raise _Unsupported()
        self.i += 1
        chosen = frozenset(members)
        return _Node("atom", set=(_ALL - chosen) if negate else chosen, text=s[start:self.i])

    def _class_item(self, members):
        """Consume one class member; add it to `members`; return its byte when it is a single one."""
        s = self.s
        c = s[self.i]
        if c == "\\":
            if self.i + 1 >= len(s):
                raise _Unsupported()
            e = s[self.i + 1]
            self.i += 2
            if e in _ESC_SETS:
                members.update(_ESC_SETS[e])
                return None
            b = ord(_ESC_CHARS.get(e, e)) & 0xFF
            members.add(b)
            return b
        self.i += 1
        b = c.encode("utf-8")[0]
        members.add(b)
        return b


# ── a small Pike VM that counts its steps ────────────────────────────────────────────
_BYTE, _SPLIT, _JMP, _ASSERT, _MATCH = range(5)
_MAX_INSTS = 400          # a pattern larger than this is not tried


def _compile(n, prog):
    """Append instructions for n. Raises _Unsupported when the program grows too large."""
    if len(prog) > _MAX_INSTS:
        raise _Unsupported()
    if n.kind == "atom":
        prog.append([_BYTE, n.set, None])
    elif n.kind == "assert":
        prog.append([_ASSERT, n.text, None])
    elif n.kind == "seq":
        for c in n.items:
            _compile(c, prog)
    elif n.kind == "alt":
        jumps = []
        for k, c in enumerate(n.items):
            if k + 1 < len(n.items):
                split = len(prog)
                prog.append([_SPLIT, split + 1, None])
                _compile(c, prog)
                jumps.append(len(prog))
                prog.append([_JMP, None, None])
                prog[split][2] = len(prog)
            else:
                _compile(c, prog)
        for j in jumps:
            prog[j][1] = len(prog)
    else:                                              # rep
        for _ in range(int(n.min)):
            _compile(n.child, prog)
        if n.max == _INF:
            split = len(prog)
            prog.append([_SPLIT, None, None])
            _compile(n.child, prog)
            prog.append([_JMP, split, None])
            end = len(prog)
            prog[split][1], prog[split][2] = (split + 1, end) if n.greedy else (end, split + 1)
        else:
            splits = []
            for _ in range(int(n.max - n.min)):
                splits.append(len(prog))
                prog.append([_SPLIT, None, None])
                _compile(n.child, prog)
                if len(prog) > _MAX_INSTS:
                    raise _Unsupported()
            end = len(prog)
            for sp in splits:
                prog[sp][1], prog[sp][2] = (sp + 1, end) if n.greedy else (end, sp + 1)


_WORD_BYTES = _WORD


def _assert_holds(kind, data, pos):
    n = len(data)
    if kind == "^":
        return pos == 0
    if kind == "$":
        return pos == n
    before = pos > 0 and data[pos - 1] in _WORD_BYTES
    after = pos < n and data[pos] in _WORD_BYTES
    return (before != after) == (kind == "\\b")


class _Budget(Exception):
    pass


class _Vm:
    def __init__(self, prog, budget):
        self.prog = prog
        self.steps = 0
        self.budget = budget

    def _add(self, lst, seen, pc0, start, data, pos):
        stack = [pc0]
        prog = self.prog
        while stack:
            pc = stack.pop()
            if pc in seen:
                continue
            seen.add(pc)
            self.steps += 1
            op, x, y = prog[pc]
            if op == _JMP:
                stack.append(x)
            elif op == _SPLIT:
                stack.append(y)
                stack.append(x)
            elif op == _ASSERT:
                if _assert_holds(x, data, pos):
                    stack.append(pc + 1)
            else:
                lst.append((pc, start))

    def search(self, data, start, anchored, not_null):
        """The engine's exec: (match_start, match_end) of the highest-priority match
        beginning at or after `start`, or None."""
        prog = self.prog
        n = len(data)
        cur, best = [], None
        pos = start
        while True:
            if best is None and (not anchored or pos == start):
                seen = {pc for pc, _ in cur}
                self._add(cur, seen, 0, pos, data, pos)
            if not cur:
                if best is not None or anchored or pos >= n:
                    break
                pos += 1
                continue
            nxt, seen = [], set()
            for pc, st in cur:
                self.steps += 1
                op, x, _y = prog[pc]
                if op == _MATCH:
                    if not_null and pos == start and st == start:
                        continue
                    best = (st, pos)
                    break                          # cut every lower-priority thread
                if pos < n and data[pos] in x:
                    self._add(nxt, seen, pc + 1, st, data, pos + 1)
            if self.steps > self.budget:
                raise _Budget()
            if pos >= n:
                break
            cur = nxt
            pos += 1
            if not cur and (best is not None or anchored):
                break
        return best

    def all_matches(self, data):
        """Steps to find every match, with the engine's stepping rule."""
        n = len(data)
        m = self.search(data, 0, False, False)
        while m is not None:
            if m[1] == m[0]:
                if m[1] >= n:
                    break
                again = self.search(data, m[1], True, True)
                if again is not None:
                    m = again
                    continue
                nxt = m[1] + 1
            else:
                nxt = m[1]
            m = self.search(data, nxt, False, False)
        return self.steps


def _collect_sets(n, out):
    if n.kind == "atom":
        if n.set not in out:
            out.append(n.set)
    elif n.kind in ("seq", "alt"):
        for c in n.items:
            _collect_sets(c, out)
    elif n.kind == "rep":
        _collect_sets(n.child, out)


_PREFERRED = b"a1 x=b_.\n-/"


def _sample_bytes(ast):
    """A few bytes worth trying, taken from the character sets the pattern uses (a byte
    no set matches cannot feed a long run, so none is added)."""
    sets = []
    _collect_sets(ast, sets)
    chosen = []
    for st in sets:
        pick = next((b for b in _PREFERRED if b in st), None)
        if pick is None:
            printable = [b for b in sorted(st) if 33 <= b < 127]
            pick = printable[0] if printable else (min(st) if st else None)
        if pick is not None and pick not in chosen:
            chosen.append(pick)
        # a second byte from a broad set, so two different sets can be fed by one input
        for b in _PREFERRED:
            if len(chosen) >= 6:
                break
            if b in st and b not in chosen and len(st) > 1:
                chosen.append(b)
                break
        if len(chosen) >= 6:
            break
    return chosen[:6]


_SHORT, _LONG = 48, 96


def slow_all_matches(pattern):
    """If finding every match of `pattern` (as written for [String matches:]) takes a
    number of steps that grows with the SQUARE of the input's length on some simple
    input, return the unit of that input as text (e.g. "1", or "a="): the input is
    that unit repeated. Otherwise None."""
    body, _flags = split_delimited(pattern)     # the i and m flags do not change how the work grows
    try:
        ast = _Parser(body).parse()
        prog = []
        _compile(ast, prog)
        prog.append([_MATCH, None, None])
    except (_Unsupported, IndexError, ValueError, RecursionError):
        return None
    samples = _sample_bytes(ast)
    units = [bytes([b]) for b in samples] + [bytes([a, b]) for a in samples for b in samples if a != b]
    for unit in units:
        short = (unit * _SHORT)[:_SHORT]
        long_ = (unit * _LONG)[:_LONG]
        try:
            s1 = _Vm(prog, 400000).all_matches(short)
            if s1 < 6 * _SHORT:                     # hardly any work: not this input
                continue
            s2 = _Vm(prog, 2000000).all_matches(long_)
        except _Budget:
            return unit.decode("latin-1")
        except RecursionError:
            return None
        if s2 > 3.0 * s1:
            return unit.decode("latin-1")
    return None


def describe(pattern):
    """A one-sentence account for a build warning, or None."""
    unit = slow_all_matches(pattern)
    if unit is None:
        return None
    shown = unit.encode("unicode_escape").decode("ascii").replace('"', '\\"')
    what = f'a long run of "{shown}"' if len(unit) == 1 else f'"{shown}" repeated many times'
    return (f"on {what} every match makes the engine read on to the end of the input before it settles, "
            f"so the time grows with the square of the input's length")
