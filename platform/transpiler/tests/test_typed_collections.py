#!/usr/bin/env python3
"""
test_typed_collections.py — typed collections, the `Array#Animal` (`#`) form.

The `#` form is the canonical typed-collection syntax. Unlike the legacy `<>`
ownership-hint form (which only annotates element_type for the ARC analyzer and
stays vector<any>), `#` lowers to a concrete container — vector<T> / YeetSet<T>
/ YeetMap<string,V> — and works in every type position, including locals.

This suite pins down:
  - parser: `#` captures the element class into element_type (bare collections
            and the retired `<>` form leave it empty);
  - codegen: `#` emits the concrete container (and `<>` still emits vector<any>,
             so the non-breaking ARC contract is preserved);
  - access:  element get: on a `#` array is cast-free (no any_cast).

    python3 test_typed_collections.py
    python3 test_typed_collections.py -v
"""

import os, sys, subprocess, tempfile

_PKG_PARENT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, _PKG_PARENT)
from transpiler.lexer import Lexer                                   # noqa: E402
from transpiler.parser import Parser                                 # noqa: E402
from transpiler.ast_nodes import (ClassDecl, PropertyDecl, MethodDecl,  # noqa: E402
                                  VarDecl)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter                                         # noqa: E402
R = Reporter("Typed collections     (Array#T concrete containers, cast-free)")


def _first_prop(src):
    prog = Parser(Lexer(src).tokenize()).parse()
    cls = next(d for d in prog.declarations if isinstance(d, ClassDecl))
    prop = next(m for m in cls.members if isinstance(m, PropertyDecl))
    return prop.type_annotation


def _first_local(src):
    """TypeAnnotation of the first VarDecl in the first method body."""
    prog = Parser(Lexer(src).tokenize()).parse()
    cls = next(d for d in prog.declarations if isinstance(d, ClassDecl))
    meth = next(m for m in cls.members if isinstance(m, MethodDecl))
    vd = next(s for s in meth.body if isinstance(s, VarDecl))
    return vd.type_annotation


def _emit(src, stem="main"):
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
            return f.read()


# ── parser: # captures the element type (which drives typed lowering) ──────────

def test_hash_array_captured():
    ta = _first_prop("class A { Array#Animal xs; }")
    assert ta.name == "Array" and ta.element_type == "Animal", repr(ta)


def test_hash_set_and_map_captured():
    ts = _first_prop("class A { Set#Int xs; }")
    assert ts.name == "Set" and ts.element_type == "Int"
    tm = _first_prop("class A { Map#Animal m; }")
    assert tm.name == "Map" and tm.element_type == "Animal"


def test_hash_nullable():
    ta = _first_prop("class A { Array#Animal? xs; }")
    assert ta.element_type == "Animal"
    assert ta.nullable is True


def test_bare_collection_not_typed():
    ta = _first_prop("class A { Array xs; }")
    assert ta.element_type == ""


def test_angle_form_rejected():
    # The legacy <> collection syntax is retired — '#' is the only form. A property
    # declared with <> must no longer parse as a collection (it now errors).
    raised = False
    try:
        _first_prop("class A { Array<Animal> xs; }")
    except Exception:
        raised = True
    assert raised, "the legacy <> collection form should no longer parse"


def test_hash_works_for_locals():
    # The whole point of `#`: it parses as a declaration in statement position,
    # where `<>` collides with comparison. `<>` never reached locals at all.
    ta = _first_local(
        "class A { + (void) main { Array#Animal xs = @[]; } }")
    assert ta is not None and ta.name == "Array"
    assert ta.element_type == "Animal"


# ── codegen: # lowers to concrete containers ──────────────────────────────────

_PROG = """\
class Animal { String name; - initWithName:(String)n { self.name = n; } }
class Box { %PROP% }
class Main { + (void) main { [[Console stdout] writeText:"ok"]; } }
"""


def test_emit_array_of_class():
    cpp = _emit(_PROG.replace("%PROP%", "Array#Animal items;"))
    # The program's own class carries its module (imports D13, step 3-6c).
    assert "::std::vector<::std::shared_ptr<::Main::Animal>> items{};" in cpp, cpp


def test_emit_array_of_int():
    cpp = _emit(_PROG.replace("%PROP%", "Array#Int ns;"))
    assert "::std::vector<int64_t> ns{};" in cpp, cpp


def test_emit_set_and_map():
    cpp = _emit(_PROG.replace("%PROP%", "Set#Int ids;"))
    assert "YeetSet<int64_t> ids{};" in cpp, cpp
    cpp = _emit(_PROG.replace("%PROP%", "Map#Animal m;"))
    assert "YeetMap<::std::string, ::std::shared_ptr<::Main::Animal>> m{};" in cpp, cpp


def test_local_empty_literal_is_typed():
    cpp = _emit("class Animal {}\n"
                "class Main { + (void) main { Array#Animal xs = @[]; } }")
    assert "::std::vector<::std::shared_ptr<::Main::Animal>> xs = "\
           "::std::vector<::std::shared_ptr<::Main::Animal>>{};" in cpp, cpp


def test_element_access_is_cast_free():
    cpp = _emit(
        "class Animal { - (void) speak {} }\n"
        "class Main { + (void) main { Array#Animal xs = @[];"
        " [xs append:[Animal init]]; [[xs get:0] speak]; } }")
    assert "->speak()" in cpp, cpp
    assert "any_cast" not in cpp, "typed-collection access must not any_cast:\n" + cpp


# ── module VALUE types as elements ──
# A manifest `form: value` type (Subscription, BrokerFault, the Broker cells, …) is held by
# value everywhere a variable of it is declared, so an Array of it must be a vector of the
# value, qualified — not vector<shared_ptr<T>>, which no `Subscription s` could be appended
# to or read out of. Found by the Broker demo (worked around with an `Agent`
# object); fixed in _stdlib_type_to_cpp (receiver_form decides) and the
# initWithType: type-argument slot (handed the Yeet name, not the pre-qualified spelling).

_CB_SUB = "::Yeet::Foundation::ControlBus::Subscription"
_CB_FAULT = "::Yeet::Foundation::ControlBus::BrokerFault"
_CB_BROKER = "::Yeet::Foundation::ControlBus::Broker"


def test_emit_array_of_module_value_type():
    cpp = _emit(
        "import Yeet.Foundation.ControlBus: Subscription, BrokerFault;\n"
        "class Main {\n"
        "    Array#Subscription subs;\n"
        "    + (void) main { Array#BrokerFault faults = @[]; Set#Subscription ss = @[]; }\n"
        "}")
    # a property, a local literal, a Set — each by value, fully qualified
    assert f"::std::vector<{_CB_SUB}> subs{{}};" in cpp, cpp
    assert f"::std::vector<{_CB_FAULT}> faults = ::std::vector<{_CB_FAULT}>{{}};" in cpp, cpp
    assert f"YeetSet<{_CB_SUB}> ss" in cpp, cpp
    assert "shared_ptr<::Yeet::Foundation::ControlBus::Subscription>" not in cpp, cpp
    assert "shared_ptr<::Yeet::Foundation::ControlBus::BrokerFault>" not in cpp, cpp


def test_emit_init_with_type_of_module_value_type():
    cpp = _emit(
        "import Yeet.Foundation.ControlBus: Subscription, Broker;\n"
        "class Main { + (void) main {\n"
        "    Array a = [Array initWithType:Subscription];\n"
        "    Array b = [Array initWithType:Broker];\n"
        "    Set s = [Set initWithType:Subscription];\n"
        "} }")
    # the type-argument slot agrees with the `#` form: value by value, ptr as shared_ptr
    assert f"::std::vector<{_CB_SUB}>()" in cpp, cpp
    assert f"::std::vector<::std::shared_ptr<{_CB_BROKER}>>()" in cpp, cpp
    assert f"YeetSet<{_CB_SUB}>()" in cpp, cpp


def test_emit_array_of_module_ptr_type_unchanged():
    # the fix is keyed on the manifest form: a `ptr` module type still lowers to shared_ptr
    cpp = _emit(
        "import Yeet.Foundation.ControlBus: Broker;\n"
        "class Main { Array#Broker bs; + (void) main { } }")
    assert f"::std::vector<::std::shared_ptr<{_CB_BROKER}>> bs{{}};" in cpp, cpp


def test_module_value_element_round_trips_by_value():
    # append a value, read it back into a value-typed local: both sides spell the same type
    cpp = _emit(
        "import Yeet.Foundation.ControlBus: Broker, Subscription, ControlBusPacket;\n"
        "class Main { + (void) main {\n"
        "    Broker b = [Broker init];\n"
        "    Subscription s = [b subscribe:\"t\" closureHandler:@(ControlBusPacket)m do:{ }];\n"
        "    Array#Subscription subs = @[];\n"
        "    [subs append:s];\n"
        "    Subscription back = [subs get:0];\n"
        "} }")
    assert f"{_CB_SUB} s = " in cpp, cpp
    assert f"::std::vector<{_CB_SUB}> subs = " in cpp, cpp          # the container the value goes into
    assert f"{_CB_SUB} back = ::Yeet::Core::yeet_array_at(subs," in cpp, cpp
    assert "any_cast" not in cpp, cpp


if __name__ == "__main__":
    for fn in (
        test_hash_array_captured,
        test_hash_set_and_map_captured,
        test_hash_nullable,
        test_bare_collection_not_typed,
        test_angle_form_rejected,
        test_hash_works_for_locals,
        test_emit_array_of_class,
        test_emit_array_of_int,
        test_emit_set_and_map,
        test_local_empty_literal_is_typed,
        test_element_access_is_cast_free,
        test_emit_array_of_module_value_type,
        test_emit_init_with_type_of_module_value_type,
        test_emit_array_of_module_ptr_type_unchanged,
        test_module_value_element_round_trips_by_value,
    ):
        R.run(fn.__name__, fn)
    sys.exit(R.finish())
