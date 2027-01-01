#!/usr/bin/env python3
"""
test_receiver_form.py — the `.` / `->` decision.

A message send or property read on a receiver has to use `->` when C++ holds
the receiver by shared_ptr and `.` when it is an object. The decision used to be
taken from a hand-kept list at each site (three dot-access sets, one
message-send set, all different), and the message-send one defaulted to `->`:
`[r describe]` on a MatchResult emitted `r->describe()` and died in g++ with
"base operand of '->' has non-pointer type 'MatchResult'".

Now one predicate answers for every site — TypeMappingModule.receiver_form in
codegen_types.py — built from the same tables map_type spells a type from
(primitives, codegen's own shared/value sets, the manifests' `form`, the
program's classes/enums/protocols). This suite checks:

  A. the predicate agrees with every manifest type's declared `form`, with
     codegen's own type sets, and with the primitives and collections;
  B. it classifies the program's own types (class, exception, enum, protocol),
     and a program class shadowing a registry value type is the program's;
  C. generic message sends (a selector no manifest routes — the path that used
     to miscompile) emit the operator the receiver's C++ type needs, for the
     types the old lists disagreed on and for the pointer types that must not
     change;
  D. the dot-access paths take the same decision;
  E. no decision site keeps a list of its own (tools/check_value_type_consistency.py).

Emit-level only: the g++ proof for the generic-send fix lives in test_codegen.py
(`A2 — ...` cases), which the Codegen-compile phase compiles for real.
"""

# several cases here send a made-up selector (`summary`) to a type, to
# look at the `.` / `->` the generic emission chooses. The transpiler now refuses a send
# to a method that does not exist; these tests are about the operator, so they turn that
# check off for themselves. (YEET_N3_OFF is for this file and nothing else.)
import os as _os
_os.environ["YEET_N3_OFF"] = "1"

import contextlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", ".."))
from _report import Reporter, without_nil_checks  # noqa: E402

from transpiler import yeetc  # noqa: E402
from transpiler.codegen import CppCodeGen  # noqa: E402
from transpiler import codegen_types  # noqa: E402

R = Reporter("Receiver form        (A2: one `.`/`->` decision for sends and dot access)")


# ── helpers ──────────────────────────────────────────────────────────────────

def build(src):
    """Transpile `src` (a complete program) and return (codegen, cpp). The codegen's
    type tables are populated, so receiver_form can be asked about the program's
    own types. Exits are turned into a failure string."""
    root = tempfile.mkdtemp(prefix="yeet_recv_")
    try:
        entry = os.path.join(root, "main.yeet")
        with open(entry, "w") as f:
            f.write(src)
        err = io.StringIO()
        try:
            with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                _, _, cg, cpp, _ = yeetc._parse_and_codegen(entry)
        except SystemExit:
            return None, err.getvalue()
        # P2-7 wraps a send/read on a program class or a native ptr in
        # ::Yeet::Core::yeet_nn(recv, ...); these pins are about the `.`/`->` form and the
        # routing, so read the text with the null check stripped (its own suite is
        # test_codegen "P2-7 — …").
        return cg, without_nil_checks(cpp)
    finally:
        shutil.rmtree(root, ignore_errors=True)


def emits(name, src, *patterns, absent=()):
    """The program transpiles and its C++ contains every regex in `patterns`
    and none in `absent`."""
    cg, cpp = build(src)
    if cg is None:
        R.fail(name, "did not transpile:\n" + re.sub(r"\x1b\[[0-9;]*m", "", cpp)[-1500:])
        return None
    missing = [p for p in patterns if not re.search(p, cpp, re.M)]
    present = [p for p in absent if re.search(p, cpp, re.M)]
    detail = []
    if missing:
        detail.append("not found: " + ", ".join(repr(p) for p in missing))
    if present:
        detail.append("must not appear: " + ", ".join(repr(p) for p in present))
    R.record(name, not detail, "; ".join(detail))
    return cg


MAIN = """\
class App {{
    + (void) main {{
{body}    }}
}}
"""


def app(body, imports="", extra=""):
    return imports + extra + MAIN.format(body=body)


# ── A. the predicate vs. the registry and codegen's own tables ───────────────
R.section("A. receiver_form agrees with every table map_type spells a type from")

cg0 = CppCodeGen()
forms = {t: d.get("form") for t, d in cg0._bandolier.types.items()}
R.record(f"the manifests declare types to check ({len(forms)} entries)", len(forms) >= 50,
         f"only {len(forms)} manifest types loaded")

bad = []
for t, form in sorted(forms.items()):
    want = "ptr" if form == "ptr" else "value"     # value / ref / handle are objects
    got = cg0.receiver_form(t)
    if got != want:
        bad.append(f"{t}: manifest form={form!r} -> expected {want!r}, got {got!r}")
R.record("every manifest `ptr` type is 'ptr' and every `value`/`ref`/`handle` type is 'value'",
         not bad, "\n".join(bad))

n_ptr = sum(1 for f in forms.values() if f == "ptr")
n_obj = len(forms) - n_ptr
R.record(f"...covering {n_ptr} pointer types and {n_obj} object types", n_ptr >= 40 and n_obj >= 15,
         f"ptr={n_ptr} obj={n_obj}")

bad = [t for t in sorted(codegen_types._SHARED_TYPES) if cg0.receiver_form(t) != "ptr"]
R.record("codegen's own shared_ptr types (Window, the widgets, the streams, the handlers) are 'ptr'",
         not bad, ", ".join(bad))
bad = [t for t in sorted(codegen_types._VALUE_TYPES) if cg0.receiver_form(t) != "value"]
R.record("codegen's own value types (UIEvent, Style, ComponentStyle, Menu, MenuBar, ContextMenu, "
         "ThemeRegistry, TypeRef) are 'value'", not bad, ", ".join(bad))
# Module enums are registered from manifest.enums, not listed by codegen.
# a module the selection excludes is not in the registry: its enum is left out by name (§3.8)
_enums = [t for t in ("UIEventType", "BrokerOverflow", "LogLevel") if not R.left_out(f"module enum {t}", t)]
bad = [t for t in _enums
       if cg0.receiver_form(t) != "value" or not cg0._is_enum_type(t) or t in codegen_types._VALUE_TYPES]
R.record("the module enums (UIEventType, BrokerOverflow, LogLevel) are 'value' enums from the registry, not codegen's own list",
         not bad, ", ".join(bad))
bad = [t for t in ("Int", "Float", "String", "Bool", "Array", "Map", "Set", "Entry")
       if cg0.receiver_form(t) != "value"]
R.record("the primitives, the collections and Entry are 'value'", not bad, ", ".join(bad))

for t in ("ComponentStyle", "Datagram", "Match", "MatchResult", "StringBuilder", "Style", "UIEventType"):
    if R.left_out(f"{t} (missing from the old message-send list) is 'value'", t):
        continue
    R.record(f"{t} (missing from the old message-send list) is 'value'",
             cg0.receiver_form(t) == "value", repr(cg0.receiver_form(t)))

R.record("a name nobody knows is None (the sites keep `->`, map_type's own default spelling)",
         cg0.receiver_form("NoSuchTypeAnywhere") is None and cg0.receiver_form(None) is None
         and cg0.receiver_form("") is None)
R.record("_access_op: None / unknown receiver type -> '->'",
         cg0._access_op(object(), None) == "->" and cg0._access_op(object(), "NoSuchType") == "->")


# ── B. the program's own types ───────────────────────────────────────────────
R.section("B. the program's own types")

PROGRAM_TYPES = """\
protocol Speaker {
    - (String) speak
}
enum Color {
    Red
    Green
}
class Boom : Exception {
    - initWithMsg:(String)m {
        self.message = m;
    }
    - (String) detail { return self.message; }
}
class Dog <Speaker> {
    Int legs;
    - (String) speak { return "woof"; }
    - (Int) size { return self.legs; }
}
class App {
    + (void) main {
        Dog d = [Dog init];
        Int n = [d size];
        Color c = Color.Red;
        Boom b = [Boom initWithMsg:"x"];
        String m = [b detail];
    }
}
"""
cg = emits("a program with a class, an exception, an enum and a protocol transpiles", PROGRAM_TYPES,
           r"\bd->size\(\)", r"\bb\.detail\(\)")
if cg is not None:
    # The program's types are keyed by their module-qualified name (an app's in
    # ::app; imports D13, step 3-6c), which is also what _infer_type returns.
    R.record("a class is 'ptr'", cg.receiver_form("::Main::Dog") == "ptr", repr(cg.receiver_form("::Main::Dog")))
    R.record("an exception class is 'value' (thrown and caught by value)",
             cg.receiver_form("::Main::Boom") == "value", repr(cg.receiver_form("::Main::Boom")))
    R.record("an enum is 'value'", cg.receiver_form("::Main::Color") == "value", repr(cg.receiver_form("::Main::Color")))
    R.record("a protocol is 'ptr'", cg.receiver_form("::Main::Speaker") == "ptr", repr(cg.receiver_form("::Main::Speaker")))
    R.record("the registry is still answered on the same codegen (Match is 'value', File is 'ptr')",
             cg.receiver_form("Match") == "value" and cg.receiver_form("File") == "ptr")

SHADOW = """\
class Match {
    Int n;
    - (Int) describe { return self.n; }
}
class App {
    + (void) main {
        Match m = [Match init];
        Int a = [m describe];
        Int b = m.n;
    }
}
"""
cg = emits("a program class named like a registry value type (Match) is the program's: `->` for its "
           "sends and its properties", SHADOW, r"\bm->describe\(\)", r"\bm->n\b", absent=(r"\bm\.describe", r"\bm\.n\b"))
if cg is not None:
    R.record("...and receiver_form says 'ptr' for it (::Main::Match), while Core's Match stays 'value'",
             cg.receiver_form("::Main::Match") == "ptr" and cg.receiver_form("Match") == "value",
             f"{cg.receiver_form('::Main::Match')!r} / {cg.receiver_form('Match')!r}")


# ── C. generic message sends ─────────────────────────────────────────────────
# A selector no manifest routes reaches the generic send path, which used to
# default to `->`. `describe` is a real (unrouted) method of Match/MatchResult —
# test_codegen.py compiles those two with g++. The other selectors below are
# unrouted on purpose: the operator is what is under test, and codegen does not
# validate stdlib selectors, so the send reaches the generic path as written.
R.section("C. a generic message send uses the operator the receiver's C++ type needs")

emits("MatchResult (Core value): [r describe] -> r.describe()",
      app('        MatchResult r = ["abc" matches:"b"];\n'
          '        String d = [r describe];\n'),
      r"\br\.describe\(\)", absent=(r"\br->describe",))

emits("Match (Core value) as a local: [m describe] -> m.describe()",
      app('        MatchResult r = ["abc" matches:"b"];\n'
          '        Match m = [r.matches at:0];\n'
          '        String s = [m describe];\n'),
      r"\bm\.describe\(\)", absent=(r"\bm->describe",))

emits("Match as a closure parameter (a value binding): mm.describe()",
      app('        MatchResult r = ["abc" matches:"b"];\n'
          '        [r.matches forEach:@(Match)mm do:{ String t = [mm describe]; }];\n'),
      r"\bmm\.describe\(\)", absent=(r"\bmm->describe",))

emits("Datagram (Sockets manifest value): `.`",
      app('        UDPSocket rx = [UDPSocket boundToHost:"0.0.0.0" port:9000];\n'
          '        Datagram d = [rx receive];\n'
          '        String s = [d summary];\n',
          imports="import Yeet.Net.Sockets: UDPSocket, Datagram;\n"),
      r"\bd\.summary\(\)", absent=(r"\bd->summary",))

emits("Subscription (ControlBus manifest value): `.`",
      app('        Subscription s = [ControlBus subscribe:@(ControlBusPacket)p do:{ String k = p.key; }];\n'
          '        String t = [s summary];\n',
          imports="import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"),
      r"\bs\.summary\(\)", absent=(r"\bs->summary",))

emits("Vec3 (Geometry manifest value): `.`",
      app('        Vec3 v = [Vec3 zero];\n'
          '        String t = [v summary];\n',
          imports="import Yeet.Foundation.Geometry: Vec3;\n"),
      r"\bv\.summary\(\)", absent=(r"\bv->summary",))

emits("Style (UI) and ComponentStyle (Theme), codegen value types: `.`",
      app('        Style st = [Style init];\n'
          '        String a = [st summary];\n'
          '        ComponentStyle cs = [ThemeRegistry styleFor:"button"];\n'
          '        String b = [cs summary];\n',
          imports="import Yeet.Graphics.UI: Style;\nimport Yeet.Graphics.Theme: ComponentStyle, ThemeRegistry;\n"),
      r"\bst\.summary\(\)", r"\bcs\.summary\(\)", absent=(r"\bst->summary", r"\bcs->summary"))

emits("UIEventType (ev.type, a C++ enum class) and Menu (a UI value) `.`; Label (a widget, shared_ptr) `->`",
      app('        Button b = [Button initWithLabel:"go"];\n'
          '        [b onClick:@(UIEvent)ev do:{ String s = [ev.type summary]; }];\n'
          '        Menu m = [Menu init];\n'
          '        String t = [m summary];\n'
          '        Label l = [Label initWithText:"x"];\n'
          '        String u = [l summary];\n',
          imports="import Yeet.Graphics.UI: Button, UIEvent, Menu, Label;\n"),
      r"\bev\.type\.summary\(\)", r"\bm\.summary\(\)", r"\bl->summary\(\)",
      absent=(r"\bev\.type->summary", r"\bm->summary", r"\bl\.summary"))

emits("File (OS manifest ptr) keeps `->`",
      app('        File f = [File open:"/tmp/x"];\n'
          '        String t = [f summary];\n',
          imports="import Yeet.Foundation.OS: File;\n"),
      r"\bf->summary\(\)", absent=(r"\bf\.summary",))

emits("a program class keeps `->`; its exception class keeps `.`; an enum keeps `.`",
      "enum Color {\n    Red\n    Green\n}\n"
      "class Boom : Exception {\n    - initWithMsg:(String)m {\n        self.message = m;\n    }\n    - (String) detail { return self.message; }\n}\n"
      "class Dog {\n    Int legs;\n    - (Int) size { return self.legs; }\n}\n"
      + app('        Dog d = [Dog init];\n'
            '        Int n = [d size];\n'
            '        Boom b = [Boom initWithMsg:"x"];\n'
            '        String m = [b detail];\n'
            '        Color c = Color.Red;\n'
            '        String s = [c summary];\n'),
      r"\bd->size\(\)", r"\bb\.detail\(\)", r"\bc\.summary\(\)",
      absent=(r"\bd\.size\(", r"\bb->detail", r"\bc->summary"))

emits("`self` in an extension of a native value type (String) is an object: `.`",
      "extend String+Shouting {\n"
      "    - (String) shout { return [self summary]; }\n"
      "}\n"
      + app('        String s = ["abc" shout];\n'),
      r"\w+\.summary\(\)", absent=(r"->summary",))


# ── D. dot access takes the same decision ────────────────────────────────────
R.section("D. the dot-access paths agree")

emits("a Match field through a value local and a value binding: `.`",
      app('        MatchResult r = ["abc" matches:"b"];\n'
          '        Match m = [r.matches at:0];\n'
          '        Int a = m.start;\n'
          '        [r.matches forEach:@(Match)mm do:{ Int b = mm.end; }];\n'),
      r"\bm\.start\b", r"\bmm\.end\b", absent=(r"\bm->start", r"\bmm->end"))

emits("a class property keeps `->`",
      "class Dog {\n    Int legs;\n}\n"
      + app('        Dog d = [Dog init];\n'
            '        Int n = d.legs;\n'),
      r"\bd->legs\b", absent=(r"\bd\.legs\b",))


# ── E. no site keeps a list of its own ───────────────────────────────────────
R.section("E. no decision site keeps a value-type list of its own")

checker = os.path.join(HERE, "..", "tools", "check_value_type_consistency.py")
r = subprocess.run([sys.executable, checker], capture_output=True, text=True)
R.record("tools/check_value_type_consistency.py passes (exit 0)", r.returncode == 0,
         (r.stdout + r.stderr)[-2000:])

sys.exit(R.finish())
