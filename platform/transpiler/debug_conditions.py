"""debug_conditions.py — breakpoint conditions, hit counts and log messages (debugger).

Design: docs/yeet_debugger_design.md §0.1 (Capabilities).

A breakpoint can carry a condition (`count > 5`), a hit count (`>= 3`) and a log
message (`count is {count}`). The engine knows none of them: lldb's own
conditions are C++ expressions over the lowered program, which is not what a
Yeet programmer can write. They are decided here, in the client — the program
stops at the breakpoint, the session reads the values the condition names (the
same read-only lookup `print` uses: a variable, a property path, an element), and
resumes at once when the answer is no.

So a condition can say what `print` can read, compared and combined:

    count > 5                       name == "Ada"            rex.friend != null
    [xs get:0] <= limit             c == Colour.Blue         not done
    count > 5 and name != "Ada"     (a or b) and [xs count] > 0

Operators: == != < <= > >=, `and`, `or`, `not`, parentheses. Literals: integers,
floats, "strings", true, false, null. It never runs the program's code: a message
send that computes something is not a condition (that needs Level 2).

This module is the grammar and its evaluation over a `read(expression)` function;
it knows nothing about the engine.
"""

import re


class ConditionError(Exception):
    """A condition that cannot be parsed, or cannot be decided; the message is for the user."""


_OPERATORS = ("==", "!=", "<=", ">=", "<", ">")
_NUMBER = re.compile(r"-?\d+(?:\.\d+)?(?![\w.])")
_NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*")
_KEYWORDS = {"and", "or", "not"}
_LITERALS = {"true": True, "false": False, "null": None}


# ── tokens ──────────────────────────────────────────────────────────────────
def _tokens(text):
    """[(kind, value)]: op, paren, kw, lit (a Python value), read (a lookup expression)."""
    out, i, n = [], 0, len(text)
    while i < n:
        ch = text[i]
        if ch.isspace():
            i += 1
        elif ch == '"':
            j, buf = i + 1, []
            while j < n and text[j] != '"':
                if text[j] == "\\" and j + 1 < n:
                    buf.append({"n": "\n", "t": "\t", "r": "\r"}.get(text[j + 1], text[j + 1]))
                    j += 2
                else:
                    buf.append(text[j])
                    j += 1
            if j >= n:
                raise ConditionError('a string is missing its closing "')
            out.append(("lit", "".join(buf)))
            i = j + 1
        elif ch == "[":
            # One element read, `[xs get:0]`, or a size, `[xs count]`, with any property path after it.
            depth, j, in_string = 0, i, False
            while j < n:
                c = text[j]
                if c == '"' and text[j - 1] != "\\":
                    in_string = not in_string
                elif not in_string and c == "[":
                    depth += 1
                elif not in_string and c == "]":
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            if j >= n:
                raise ConditionError("a `[` is missing its `]`")
            j += 1
            tail = re.compile(r"(?:\.[A-Za-z_][A-Za-z0-9_]*)*").match(text, j)
            out.append(("read", text[i:tail.end()]))
            i = tail.end()
        elif ch in "()":
            out.append(("paren", ch))
            i += 1
        elif text.startswith(_OPERATORS, i):
            op = next(o for o in _OPERATORS if text.startswith(o, i))
            out.append(("op", op))
            i += len(op)
        elif ch == "=":
            raise ConditionError("`=` assigns; a condition compares with `==`")
        else:
            m = _NUMBER.match(text, i)
            if m:
                out.append(("lit", float(m.group(0)) if "." in m.group(0) else int(m.group(0))))
                i = m.end()
                continue
            m = _NAME.match(text, i)
            if not m:
                raise ConditionError(f"`{text[i:i + 12]}` is not something a condition can contain")
            word = m.group(0)
            if word in _KEYWORDS:
                out.append(("kw", word))
            elif word in _LITERALS:
                out.append(("lit", _LITERALS[word]))
            else:
                out.append(("read", word))
            i = m.end()
    return out


# ── grammar ─────────────────────────────────────────────────────────────────
#   or      := and ('or' and)*
#   and     := unary ('and' unary)*
#   unary   := 'not' unary | '(' or ')' | compare
#   compare := operand (op operand)?
def parse(text):
    """A condition's syntax tree. Raises ConditionError when it is not one."""
    text = (text or "").strip()
    if not text:
        raise ConditionError("the condition is empty")
    tokens = _tokens(text)
    pos = 0

    def peek():
        return tokens[pos] if pos < len(tokens) else (None, None)

    def take():
        nonlocal pos
        token = peek()
        pos += 1
        return token

    def operand():
        kind, value = take()
        if kind in ("lit", "read"):
            return (kind, value)
        if kind is None:
            raise ConditionError("the condition ends where a value was expected")
        raise ConditionError(f"`{value}` is where a value was expected")

    def unary():
        kind, value = peek()
        if kind == "kw" and value == "not":
            take()
            return ("not", unary())
        if kind == "paren" and value == "(":
            take()
            inner = either()
            if take() != ("paren", ")"):
                raise ConditionError("a `(` is missing its `)`")
            return inner
        left = operand()
        kind, value = peek()
        if kind == "op":
            take()
            return ("cmp", value, left, operand())
        return ("truth", left)

    def both():
        node = unary()
        while peek() == ("kw", "and"):
            take()
            node = ("and", node, unary())
        return node

    def either():
        node = both()
        while peek() == ("kw", "or"):
            take()
            node = ("or", node, both())
        return node

    tree = either()
    if pos < len(tokens):
        raise ConditionError(f"`{tokens[pos][1]}` is not expected there (join comparisons with `and` / `or`)")
    return tree


# ── evaluation ──────────────────────────────────────────────────────────────
class _Object:
    """A value that is there but has no simple form (an object, an Array, a Map):
    it can only be compared with null."""

    def __init__(self, type_name):
        self.type_name = type_name


def _value_of(variable):
    """A debug_values.Variable → (Python value, its Yeet type for messages, is_enum)."""
    kind, text = variable.kind, variable.text
    if kind == "int":
        return int(text), "Int", False
    if kind == "float":
        return float(text), "Float", False
    if kind == "bool":
        return text == "true", "Bool", False
    if kind == "string":
        return text, "String", False
    if kind == "null":
        return None, "null", False
    if kind in ("enum", "other") and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", text or ""):
        return text, variable.type, True               # an enum is its case's name
    return _Object(variable.type), variable.type, False


def _type_name(value):
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "Bool"
    if isinstance(value, int):
        return "Int"
    if isinstance(value, float):
        return "Float"
    if isinstance(value, str):
        return "String"
    return value.type_name


def _resolve(operand, read):
    """(value, type name, is_enum, source text) of one operand."""
    kind, payload = operand
    if kind == "lit":
        return payload, _type_name(payload), False, None
    value, type_name, is_enum = _value_of(read(payload))
    return value, type_name, is_enum, payload


def _compare(op, left, right, read):
    # An enum compares with a case written the Yeet way (`Colour.Blue`, or `Blue`),
    # which is not a variable: resolve the enum side first, take the other side's
    # last name as the case.
    def case_name(operand):
        return operand[1].split(".")[-1] if operand[0] == "read" and not operand[1].startswith("[") else None

    try:
        lv, lt, l_enum, _ = _resolve(left, read)
    except Exception:
        rv, rt, r_enum, _ = _resolve(right, read)
        if not r_enum or case_name(left) is None:
            raise
        lv, lt, l_enum = case_name(left), rt, True
    else:
        if l_enum and case_name(right) is not None:
            try:
                rv, rt, r_enum, _ = _resolve(right, read)
            except Exception:
                rv, rt, r_enum = case_name(right), lt, True
        else:
            rv, rt, r_enum, _ = _resolve(right, read)

    if op in ("==", "!="):
        if isinstance(lv, _Object) or isinstance(rv, _Object):
            if lv is None or rv is None:
                same = False                          # something is never null
            else:
                raise ConditionError(f"{lt} and {rt} values can only be compared with null")
        elif isinstance(lv, bool) != isinstance(rv, bool) and lv is not None and rv is not None:
            raise ConditionError(f"cannot compare {lt} with {rt}")
        elif isinstance(lv, str) != isinstance(rv, str) and lv is not None and rv is not None:
            raise ConditionError(f"cannot compare {lt} with {rt}")
        else:
            same = lv == rv
        return same if op == "==" else not same
    numbers = all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in (lv, rv))
    strings = isinstance(lv, str) and isinstance(rv, str) and not (l_enum or r_enum)
    if not (numbers or strings):
        raise ConditionError(f"`{op}` orders numbers or strings, not {lt} and {rt}")
    return {"<": lv < rv, "<=": lv <= rv, ">": lv > rv, ">=": lv >= rv}[op]


def evaluate(tree, read) -> bool:
    """Decide a parsed condition. `read(expression)` returns the debug_values.Variable
    an expression names and raises when it cannot. Raises ConditionError (or
    whatever read raises) when the condition cannot be decided."""
    kind = tree[0]
    if kind == "and":
        return evaluate(tree[1], read) and evaluate(tree[2], read)
    if kind == "or":
        return evaluate(tree[1], read) or evaluate(tree[2], read)
    if kind == "not":
        return not evaluate(tree[1], read)
    if kind == "cmp":
        return _compare(tree[1], tree[2], tree[3], read)
    value, type_name, _, source = _resolve(tree[1], read)
    if not isinstance(value, bool):
        shown = f"`{source}`" if source else "that"
        raise ConditionError(f"{shown} is {type_name}, not a Bool: compare it with something (`==`, `>`, …)")
    return value


# ── hit counts ──────────────────────────────────────────────────────────────
_HIT = re.compile(r"^\s*(>=|<=|==|>|<|%)?\s*(\d+)\s*$")


def parse_hit(text):
    """A hit condition → (operator, number). `3` means from the 3rd hit on (`>= 3`);
    `== 3` only the 3rd; `% 3` every 3rd."""
    m = _HIT.match(text or "")
    if not m or (m.group(1) == "%" and int(m.group(2)) == 0):
        raise ConditionError(f"`{(text or '').strip()}` is not a hit count: a number, optionally after >=, >, ==, <, <= or %")
    return (m.group(1) or ">=", int(m.group(2)))


def hit_passes(spec, hits) -> bool:
    op, n = spec
    return {">=": hits >= n, ">": hits > n, "==": hits == n, "<": hits < n, "<=": hits <= n,
            "%": n > 0 and hits % n == 0}[op]


# ── log messages ────────────────────────────────────────────────────────────
_HOLE = re.compile(r"\{\{|\}\}|\{([^{}]*)\}")


def check_log(template):
    """Raise ConditionError when a log message's `{…}` holes are malformed."""
    stripped = _HOLE.sub("", template or "")
    if "{" in stripped or "}" in stripped:
        raise ConditionError("a `{` in a log message opens a value to print and needs its `}` (write `{{` for a brace)")
    for m in _HOLE.finditer(template or ""):
        if m.group(1) is not None and not m.group(1).strip():
            raise ConditionError("an empty `{}` in a log message names no value")


def render_log(template, read) -> str:
    """A log message with each `{expression}` replaced by the value it reads
    (`{{` and `}}` are literal braces). A value that cannot be read shows why."""
    def fill(m):
        if m.group(0) == "{{":
            return "{"
        if m.group(0) == "}}":
            return "}"
        try:
            variable = read(m.group(1).strip())
            return variable.text if variable.kind == "string" else variable.brief()
        except Exception as e:
            return f"<{e}>"
    return _HOLE.sub(fill, template or "")
