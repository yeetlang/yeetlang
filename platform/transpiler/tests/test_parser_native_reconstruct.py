#!/usr/bin/env python3
"""
test_parser_native_reconstruct.py — adversarial handoff §3.2 / §3.1.

§3.2: _reconstruct_ast rebuilds AST objects from the native parser's JSON with
getattr(_ast_nodes, name)(**kwargs). Unvalidated, a stale/buggy binary emitting
{"node":"field"} or {"node":"List"} would fetch dataclasses.field / typing.List
and call them; unexpected field keys would hit the constructor. The fix is an
allowlist (every dataclass defined in ast_nodes) plus a field-name check, raising
_NativeParserError — which the caller turns into a clean Python fallback. This
suite pins that containment, and that a legitimate node still reconstructs.

§3.1: the deep-nesting guard lives in the driver; a caller that invokes
Parser(tokens).parse() directly must still fail *cleanly* (ParseError or
RecursionError), never with a different exception and never by hanging.

    python3 test_parser_native_reconstruct.py
"""

import os, sys

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter                                           # noqa: E402
from transpiler.parser import (                                        # noqa: E402
    _reconstruct_ast, _NativeParserError, _AST_NODE_CLASSES, Parser, ParseError)
from transpiler.lexer import Lexer                                     # noqa: E402

R = Reporter("Parser reconstruct    (§3.2/§3.1: allowlist, direct-parse clean raise)")


def check(name, fn):
    return R.run(name, fn)


HOSTILE = [
    ("dataclasses.field by name", {"node": "field"}),
    ("typing.List by name", {"node": "List"}),
    ("a real module attr that isn't a node", {"node": "annotations"}),
    ("unknown field key on a real node", {"node": "Program", "bogus": 1}),
    ("non-string node name", {"node": 123}),
    ("hostile node nested in a field", {"node": "Program", "declarations": [{"node": "field"}]}),
]


def test_hostile_dicts_raise_native_parser_error():
    for label, obj in HOSTILE:
        try:
            _reconstruct_ast(obj)
            raise AssertionError(f"{label}: expected _NativeParserError, got a value")
        except _NativeParserError:
            pass


def test_allowlist_excludes_non_node_callables():
    # Sanity: the allowlist is the ast_nodes dataclasses, and it does NOT contain
    # the names that would be dangerous to construct.
    assert "Program" in _AST_NODE_CLASSES
    assert "NameExpr" in _AST_NODE_CLASSES
    for danger in ("field", "List", "Dict", "annotations", "dataclass"):
        assert danger not in _AST_NODE_CLASSES, danger


def test_valid_node_reconstructs():
    obj = {"node": "NameExpr", "name": "x", "line": 1, "col": 1}
    node = _reconstruct_ast(obj)
    assert type(node).__name__ == "NameExpr", node
    assert node.name == "x" and node.line == 1 and node.col == 1


def test_scalars_and_lists_pass_through():
    assert _reconstruct_ast(42) == 42
    assert _reconstruct_ast("hi") == "hi"
    assert _reconstruct_ast([1, 2, 3]) == [1, 2, 3]
    assert _reconstruct_ast(None) is None


def test_direct_deep_nesting_raises_cleanly():
    # §3.1: no driver here to raise the recursion limit and translate the error.
    # Deeply nested parentheses must fail cleanly (ParseError or RecursionError),
    # not with some other exception and not by looping forever.
    depth = 5000
    src = "x = " + "(" * depth + "1" + ")" * depth
    try:
        Parser(Lexer(src).tokenize()).parse()
    except (ParseError, RecursionError):
        pass  # clean, expected
    except Exception as e:  # noqa: BLE001
        raise AssertionError(f"unexpected {type(e).__name__}: {e}")
    else:
        # Not reaching the limit is fine too (it parsed); the point is "no crash".
        pass


TESTS = [
    ("hostile dicts raise _NativeParserError", test_hostile_dicts_raise_native_parser_error),
    ("allowlist excludes non-node callables", test_allowlist_excludes_non_node_callables),
    ("a legitimate node still reconstructs", test_valid_node_reconstructs),
    ("scalars and lists pass through", test_scalars_and_lists_pass_through),
    ("direct Parser.parse() deep nesting raises cleanly", test_direct_deep_nesting_raises_cleanly),
]


def main():
    for name, fn in TESTS:
        check(name, fn)
    return R.finish()


if __name__ == "__main__":
    raise SystemExit(main())
