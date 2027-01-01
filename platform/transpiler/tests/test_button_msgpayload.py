"""
test_button_msgpayload.py — Button.setMsgPayload: manifest routing.

A plain Button publishes (msgKey, label) on click, so its payload was pinned to
its visible label. setMsgPayload: lets a Button carry a payload distinct from its
label (empty = fall back to the label, in the C++ onClick). This verifies the
ui.manifest.json routing for the new selector against the real manifest, and that
the sibling setMsgKey: still routes (no regression to the Button ptr block).
"""
import sys, os
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter
from transpiler.bandolier import ManifestRegistry, selector_key

UI_MANIFEST = os.path.join(os.path.dirname(os.path.dirname(_HERE)),
                           "stdlib", "manifests", "ui.manifest.json")

R = Reporter("Button msgPayload     (setMsgPayload: manifest routing)")
def eq(name, got, want):
    R.record(name, got == want, f"got {got!r}, want {want!r}")

reg = ManifestRegistry()
reg.load_file(UI_MANIFEST)

# The new selector routes to the C++ setter.
eq("Button setMsgPayload: routes",
   reg.render_call("Button", selector_key("setMsgPayload:"), "b", ['"42"']),
   'b->setMsgPayload("42")')

# The payload override is a distinct selector from the topic key.
eq("Button setMsgKey: still routes",
   reg.render_call("Button", selector_key("setMsgKey:"), "b", ['"k"']),
   'b->setMsgKey("k")')

# Return type is void (a setter) — no accidental return-type declaration.
eq("Button setMsgPayload: returns void",
   reg.return_type("Button", selector_key("setMsgPayload:")),
   None)

sys.exit(R.finish())
