#!/usr/bin/env python3
"""
test_arc_element_type.py — ARC element-type capture for typed collections

Verifies the `Array#Animal` / `Set#Animal` typed-collection syntax from the ARC
analyzer's point of view:

  - the element class is captured into TypeAnnotation.element_type, which the
    ownership analyzer consumes for exact (non-heuristic) collection edges,
  - bare untyped collections still parse with element_type == "",
  - a typed collection lowers to a concrete container (vector<T>), distinct from
    the bare vector<any> form, while the back-reference weakening it drives is
    unchanged.

    python3 test_arc_element_type.py
    python3 test_arc_element_type.py -v     # show detail on failure
"""

import os, sys, subprocess, tempfile

# Import the transpiler as a package (tests/ is a sibling of the package root).
_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)
from transpiler.lexer import Lexer                       # noqa: E402
from transpiler.parser import Parser                     # noqa: E402
from transpiler.ast_nodes import ClassDecl, PropertyDecl  # noqa: E402

VERBOSE = "-v" in sys.argv
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
R = Reporter("ARC element-type   (typed-collection element capture)")


def _first_prop(src):
    """Parse `src` and return the TypeAnnotation of the first property found."""
    prog = Parser(Lexer(src).tokenize()).parse()
    cls = next(d for d in prog.declarations if isinstance(d, ClassDecl))
    prop = next(m for m in cls.members if isinstance(m, PropertyDecl))
    return prop.type_annotation


def check(name, fn):
    return R.run(name, fn)


# ── Parser-level: element-type capture ────────────────────────────────────────

def test_array_element_captured():
    ta = _first_prop("class A { Array#Animal xs; }")
    assert ta.name == "Array", ta.name
    assert ta.element_type == "Animal", repr(ta.element_type)
    assert ta.nullable is False


def test_set_element_captured():
    ta = _first_prop("class A { Set#Animal xs; }")
    assert ta.name == "Set", ta.name
    assert ta.element_type == "Animal", repr(ta.element_type)


def test_bare_array_unchanged():
    ta = _first_prop("class A { Array xs; }")
    assert ta.name == "Array", ta.name
    assert ta.element_type == "", repr(ta.element_type)  # non-breaking fallback


def test_typed_nullable_collection():
    ta = _first_prop("class A { Array#Animal? xs; }")
    assert ta.element_type == "Animal", repr(ta.element_type)
    assert ta.nullable is True


def test_bare_nullable_collection():
    ta = _first_prop("class A { Array? xs; }")
    assert ta.element_type == "", repr(ta.element_type)
    assert ta.nullable is True


def test_scalar_property_untouched():
    ta = _first_prop("class A { Animal home; }")
    assert ta.name == "Animal", ta.name
    assert ta.element_type == "", repr(ta.element_type)


# ── Codegen-level: capture is non-breaking ────────────────────────────────────

_TYPED = """\
class Kennel {
    String name;
    Array#Animal residents;
    - initWithName:(String)name { self.name = name; self.residents = @[]; }
}
class Animal {
    String name;
    Kennel? home;
    - initWithName:(String)name { self.name = name; self.home = null; }
}
class Main { + (void) main { [[Console stdout] writeText:"ok"]; } }
"""


def _emit(src, stem):
    """Run `yeetc emit` on src; return generated C++ with the embedded source
    path normalised out (the absolute .yeet path legitimately differs)."""
    yeetc = os.path.join(_PKG_PARENT, "transpiler", "yeetc.py")
    with tempfile.TemporaryDirectory() as d:
        yf = os.path.join(d, f"{stem}.yeet")
        cf = os.path.join(d, f"{stem}.cpp")
        with open(yf, "w") as f:
            f.write(src)
        r = subprocess.run([sys.executable, yeetc, "emit", yf, "-o", cf],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
        with open(cf) as f:
            cpp = f.read()
    # Strip the embedded absolute .yeet path so typed/bare are comparable.
    return cpp.replace(yf, "SRC")


def test_typed_differs_from_bare_emit():
    # The '#' form is deliberately NOT a no-op: a typed collection lowers to a
    # concrete container, so it must differ from the bare (vector<any>) form.
    typed = _emit(_TYPED, "main")
    bare = _emit(_TYPED.replace("Array#Animal", "Array"), "main")
    assert typed != bare, "typed collection should lower differently from bare"


def test_typed_emits_concrete_vector():
    typed = _emit(_TYPED, "main")
    # The program's own class carries its module (imports D13, step 3-6c).
    assert "::std::vector<::std::shared_ptr<::Main::Animal>> residents{};" in typed, \
        "Array#Animal must lower to a concrete vector<shared_ptr<Animal>>"
    bare = _emit(_TYPED.replace("Array#Animal", "Array"), "main")
    assert "::std::vector<::Yeet::Core::Value> residents{};" in bare, \
        "bare Array must still lower to a Value container (vector<Value> since Onevalue phase 2)"


def test_back_reference_still_weakened():
    # Tier 1 collection-asymmetry inference must be unaffected: Animal.home
    # (scalar back-ref into a class holding a collection) stays weak_ptr.
    typed = _emit(_TYPED, "main")
    assert "weak_ptr<::Main::Kennel>" in typed, "ownership inference changed unexpectedly"


if __name__ == "__main__":
    _TESTS = (
        test_array_element_captured,
        test_set_element_captured,
        test_bare_array_unchanged,
        test_typed_nullable_collection,
        test_bare_nullable_collection,
        test_scalar_property_untouched,
        test_typed_differs_from_bare_emit,
        test_typed_emits_concrete_vector,
        test_back_reference_still_weakened,
    )
    # Run every case twice: native-preferred and Python-forced (see test_arc_cycles.py;
    # the readonly Tier-2 miss hid behind the preferred backend ).
    import os
    _saved = os.environ.get("YEET_OWNERSHIP_BIN")
    for _label, _forced in (("", False), (" [python-forced]", True)):
        if _forced:
            os.environ["YEET_OWNERSHIP_BIN"] = os.path.join(os.path.dirname(__file__), ".no-such-binary")
        for fn in _TESTS:
            check(fn.__name__ + _label, fn)
    if _saved is None:
        os.environ.pop("YEET_OWNERSHIP_BIN", None)
    else:
        os.environ["YEET_OWNERSHIP_BIN"] = _saved
    sys.exit(R.finish())
