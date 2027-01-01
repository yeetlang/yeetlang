"""
Yeet Language C++ Code Generator - shared error type.

CodeGenError is defined here, once, and re-exported by codegen.py, so an error
raised by any codegen_*.py module is the class yeetc.py catches.
(This file also held an older copy of the CppCodeGen class, which nothing used;
it was removed in imports step 3-2. CppCodeGen lives in codegen.py.)
"""

try:
    from .qualify import yeet_text
except ImportError:
    from qualify import yeet_text


class CodeGenError(Exception):
    def __init__(self, message: str, line: int = None, col: int = None, hint: str = None):
        # A message names types as Yeet code does: in codegen, a type the app
        # or a wad declares carries its module (`::app::Label`; imports D13,
        # step 3-6c), and the message says `Label`.
        message = yeet_text(message)
        self.raw_message = message
        self.line = line
        self.col = col
        # An optional remedy, rendered on the panel's `→` line (print_error's
        # `hint`). Keeps the `✖` line to the problem and the `→` line to the fix.
        self.hint = yeet_text(hint) if hint else None
        loc = f" (line {line})" if line else ""
        super().__init__(f"{message}{loc}")


# ---------------------------------------------------------------------------
# Control-flow termination analysis (shared).
#
# These live here, in the tiny shared core, so the main-wrapper check
# (codegen_expressions.gen_main_if_needed) and the general method check
# (codegen_semantics.check_semantics) analyse control flow the same way from a
# single copy. They match on type name rather than importing AST classes, so
# this module stays import-light and free of cycles.
# ---------------------------------------------------------------------------

def _block_always_terminates(stmts) -> bool:
    """True if control cannot fall off the end of this statement list — i.e. some
    statement unconditionally returns or throws (so anything after it is
    unreachable). Used to require that a `+ (Int) main` (and every non-void
    method) returns a value on every path; falling off a non-void function is
    undefined behaviour (a crash)."""
    return any(_stmt_always_terminates(s) for s in (stmts or []))


def _block_always_leaves(stmts) -> bool:
    """True if control cannot fall off the end of this statement list INTO THE CODE
    THAT FOLLOWS ITS ENCLOSING STATEMENT: it returns, throws — or leaves the
    enclosing loop iteration with `continue` / `break`.

    null narrowing used _block_always_terminates
    for "this arm does not fall through", which knows `return` and `throw` only.
    So `if (v == null) { continue; }` — the ordinary "skip this element" of a
    loop — did not prove `v` non-null afterwards, where the same line with
    `return` did.

    This is deliberately a separate question from _block_always_terminates (which
    asks "does every path leave the METHOD", for the missing-return check): a
    `break` leaves the block but not the method.

    Only statements at this level and in nested if / match / try arms are looked
    at. A `break` or `continue` inside a nested loop belongs to that loop and
    says nothing about this block, so loops are not descended into.
    """
    return any(_stmt_always_leaves(s) for s in (stmts or []))


def _stmt_always_leaves(stmt) -> bool:
    t = type(stmt).__name__
    if t in ("BreakStatement", "ContinueStatement"):
        return True
    if t == "IfStatement":
        if not getattr(stmt, "else_body", None):
            return False
        if not _block_always_leaves(getattr(stmt, "body", [])):
            return False
        for ei in getattr(stmt, "else_ifs", None) or []:
            if not _block_always_leaves(getattr(ei, "body", [])):
                return False
        return _block_always_leaves(stmt.else_body)
    if t == "TryCatchStatement":
        if not _block_always_leaves(getattr(stmt, "try_body", [])):
            return False
        catches = getattr(stmt, "catches", None) or []
        return bool(catches) and all(
            _block_always_leaves(getattr(c, "body", [])) for c in catches)
    # return / throw, a forever loop, a match whose every arm returns …
    return _stmt_always_terminates(stmt)


def _stmt_always_terminates(stmt) -> bool:
    t = type(stmt).__name__
    if t in ("ReturnStatement", "ThrowStatement"):
        return True
    if t == "IfStatement":
        # Only guaranteed when there is a final `else` and every branch terminates.
        if not getattr(stmt, "else_body", None):
            return False
        if not _block_always_terminates(getattr(stmt, "body", [])):
            return False
        for ei in getattr(stmt, "else_ifs", None) or []:
            if not _block_always_terminates(getattr(ei, "body", [])):
                return False
        return _block_always_terminates(stmt.else_body)
    if t == "MatchStatement":
        # match is exhaustiveness-checked elsewhere, so if every arm terminates so
        # does the match.
        arms = getattr(stmt, "arms", None) or []
        return bool(arms) and all(
            _block_always_terminates(getattr(a, "body", [])) for a in arms)
    if t == "TryCatchStatement":
        # A try/catch leaves the method on every path only if the try body
        # terminates (the no-exception path) AND every catch body terminates
        # (each caught-exception path). A try with no catches can't guarantee it.
        # (This AST has no `finally` clause.)
        if not _block_always_terminates(getattr(stmt, "try_body", [])):
            return False
        catches = getattr(stmt, "catches", None) or []
        return bool(catches) and all(
            _block_always_terminates(getattr(c, "body", [])) for c in catches)
    if t == "UntilStatement":
        # `until (false) { … }` is Yeet's forever loop: its condition never
        # becomes true, so control leaves it only through a `return` or `throw`
        # inside — or a `break` of its own, which lands past the loop. Without
        # such a `break` the loop terminates every path through it, whatever
        # its body does. Any other condition may hold on some iteration, so the
        # loop can fall through and nothing is assumed (
        # a `repeat N` always finishes, so it never counts).
        cond = getattr(stmt, "condition", None)
        if type(cond).__name__ != "BoolLiteral" or getattr(cond, "value", None) is not False:
            return False
        return not _block_breaks(getattr(stmt, "body", []))
    return False


def _block_breaks(stmts) -> bool:
    """True if a `break` in this statement list targets the loop that encloses
    the list: a `break` written directly in it or inside an `if`, `guard`,
    `match` arm or `try`/`catch` body within it. A `break` inside a nested
    `until`/`repeat` belongs to that inner loop and doesn't count; a closure
    body is an expression and isn't entered (its `break` couldn't reach the
    loop)."""
    return any(_stmt_breaks(s) for s in (stmts or []))


def _stmt_breaks(node) -> bool:
    t = type(node).__name__
    if t == "BreakStatement":
        return True
    if t in ("UntilStatement", "RepeatStatement"):
        return False
    names = {c.__name__ for c in type(node).__mro__}
    if "ASTNode" not in names or "Expression" in names:
        return False
    for value in vars(node).values():
        if isinstance(value, list):
            if any(_stmt_breaks(v) for v in value if hasattr(v, "__dataclass_fields__")):
                return True
        elif hasattr(value, "__dataclass_fields__") and _stmt_breaks(value):
            return True
    return False


# ---------------------------------------------------------------------------
# String built-in "properties" (no-arg selectors) lowered by hardcoded codegen.
#
# These String selectors are NOT driven by a module manifest's routing table —
# they are lowered directly to a C++ expression by the property ladder in
# codegen_expressions. This table is the single source of truth for that ladder
# AND for the extension-shadow diagnostic (codegen._ext_shadows_builtin), so the
# "an extension shadows a built-in" check can never silently drift out of step
# with what the ladder actually dispatches. It retires the old hand-maintained
# `_TRANSITIONAL_BUILTIN_SELECTORS` copy (the diagnostic was keyed
# off a second, hand-edited list that "you couldn't trust the absence of").
#
# Each value is a C++ expression template with the literal token `{recv}` for
# the already-generated receiver expression; callers substitute it with
# str.replace, so a template may safely contain other braces (none do today).
# ---------------------------------------------------------------------------
STRING_BUILTIN_PROPERTY_EXPRS = {
    "length":      "static_cast<int64_t>({recv}.size())",
    "codepoints":  "::Yeet::Core::yeet_string_codepoints({recv})",
    "isEmpty":     "{recv}.empty()",
    "uppercased":  "::Yeet::Core::yeet_string_uppercased({recv})",
    "lowercased":  "::Yeet::Core::yeet_string_lowercased({recv})",
    "trimmed":     "::Yeet::Core::yeet_string_trimmed({recv})",
    "reversed":    "::Yeet::Core::yeet_string_reversed({recv})",
    "lines":       "::Yeet::Core::yeet_string_lines({recv})",
    "words":       "::Yeet::Core::yeet_string_words({recv})",
    "urlEncoded":  "::Yeet::Core::yeet_string_urlEncoded({recv})",
    "urlDecoded":  "::Yeet::Core::yeet_string_urlDecoded({recv})",
    "jsonEscaped": "::Yeet::Core::yeet_string_jsonEscaped({recv})",
    "first":       "::Yeet::Core::yeet_string_first({recv})",
    "last":        "::Yeet::Core::yeet_string_last({recv})",
}

# The selector names only — what the extension-shadow diagnostic consults.
STRING_BUILTIN_PROPERTIES = frozenset(STRING_BUILTIN_PROPERTY_EXPRS)

# ── Binary hardening flags ────────────────────────────────────────
# A release was `g++ -std=c++17 -fwrapv -O2` and nothing else. Ubuntu's gcc adds
# PIE, the stack protector and FORTIFY by distro default; a vanilla gcc, clang, or
# another distro gets none of them, so what a shipped Yeet binary had depended on
# where it was built. These are spelled out explicitly for every build (monolithic
# g++ and both CMake paths), and are the conventional, essentially free set:
#   -fstack-protector-strong    canaries on frames with arrays / address-taken locals
#   -fstack-clash-protection    probe large stack allocations
#   -fcf-protection             CET shadow-stack / IBT markers (x86 only)
#   -fPIE / -pie                position-independent executable (ASLR for the text)
#   -D_FORTIFY_SOURCE=2         checked libc string/memory calls (needs -O; release only)
#   -Wl,-z,relro,-z,now         read-only relocations, bind at load
#   -Wl,-z,noexecstack          no executable stack
import platform as _platform
_X86 = _platform.machine() in ("x86_64", "AMD64", "i686", "i386")
HARDEN_COMPILE_FLAGS = ["-fstack-protector-strong", "-fstack-clash-protection", "-fPIE"] + (["-fcf-protection"] if _X86 else [])
HARDEN_COMPILE_FLAGS_RELEASE = ["-D_FORTIFY_SOURCE=2"]   # only meaningful with optimisation
HARDEN_LINK_FLAGS = ["-pie", "-Wl,-z,relro,-z,now", "-Wl,-z,noexecstack"]

def cmake_hardening_lines(release_only_in_release: bool = True) -> list:
    """The hardening set as CMake directives (for the SDK and app CMakeLists)."""
    lines = ["# Binary hardening (Audit C13): the same set the monolithic g++ build uses.",
             "set(CMAKE_POSITION_INDEPENDENT_CODE ON)",
             "add_compile_options(" + " ".join(HARDEN_COMPILE_FLAGS) + ")",
             'if(CMAKE_BUILD_TYPE STREQUAL "Release")',
             "    add_compile_options(" + " ".join(HARDEN_COMPILE_FLAGS_RELEASE) + ")",
             "endif()",
             "add_link_options(" + " ".join(HARDEN_LINK_FLAGS) + ")"]
    return lines
