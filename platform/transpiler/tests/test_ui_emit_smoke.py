"""
test_ui_emit_smoke.py — UI dispatch smoke test (C.5 native tail).

The former four-selector UI-thread-only guard (_UI_ONLY_WINDOW_SELECTORS /
_check_thread_safety) is RETIRED. Window is a serialized object, and its four
structural selectors (addChild/addChildFlex/setMenuBar/showContextMenu) now
marshal to the main lane through the Window funnel (UIQueue::push + wake), so a
VOID structural send from a background (subscribeAsync) body is no longer a
compile error — it emits a plain call and queues safely, serialized with render.

This test pins the post-retirement behaviour: `[win addChild:b]` inside a
subscribeAsync closure COMPILES (no guard error) and emits the call. Run
standalone or via run_all_tests.py.

(The former "UI ships via static header, not inline emission" contract check was
removed earlier: inline UI codegen no longer exists.)
"""
import sys, os
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/ for transpiler.*
from transpiler import yeetc

sys.path.insert(0, _HERE)
from _report import Reporter
from _fixtures import current
R = Reporter("UI dispatch smoke   (cross-lane Window structural send, guard retired)")
def check(name, cond, detail=""):
    return R.record(name, bool(cond), detail)

# ── Guard-retirement contract ─────────────────────────────────────────────────
# A VOID Window structural selector used inside a subscribeAsync closure now
# compiles: the lane rule allows a cross-lane void send to a serialized object,
# and the Window funnel marshals it. No "UI-thread-only" error is produced.
print("\n[UI-SMOKE] cross-lane void Window structural send compiles (guard retired)")
import tempfile, io, contextlib

_PROG = (
    "import UI;\n"
    "import ControlBus;\n\n"
    "class GuardProbe : YTObject {\n"
    "    - (void) buildLater:(Window)win {\n"
    "        [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<win> do:{\n"
    "            Button b = [Button init];\n"
    #
    "            [win addChild:b atX:0 y:0 width:10 height:10];\n"
    "        }];\n"
    "    }\n"
    "}\n"
)
if R.left_out("cross-lane void Window structural send (UI emit contract)", current(_PROG)):
    sys.exit(R.finish())        # UI is excluded: not part of this platform build (§3.8)
_tmpdir = tempfile.mkdtemp()
_tmp = os.path.join(_tmpdir, "guard_probe.yeet")
with open(_tmp, "w") as _f:
    _f.write(current(_PROG))

# _parse_and_codegen returns (source, program, codegen, cpp_source,
# imported_modules) on success, or prints a source-annotated error box and
# sys.exit(1)s on a CodeGenError. Capture stdout so a (now-unexpected) failure
# doesn't kill this test process, and assert on the emitted C++ (index 3).
_buf = io.StringIO()
_cpp = ""
_exited = False
try:
    with contextlib.redirect_stdout(_buf), contextlib.redirect_stderr(_buf):
        _res = yeetc._parse_and_codegen(_tmp, headless=False)
        _cpp = (_res[3] if _res and len(_res) > 3 else "") or ""
except SystemExit:
    _exited = True
except Exception as e:
    _buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    _exited = True
_out = _buf.getvalue()

check("[win addChild:] in subscribeAsync compiles (no guard exit)",
      (not _exited) and "__OTHER__" not in _out,
      (_out[-200:] if _out else "no error"))
check("no retired UI-thread-only error is produced",
      "UI-thread-only" not in _out and "UI-thread-only" not in _cpp,
      _out[-200:] if _out else "")
check("the structural send is emitted (win->addChild)",
      "addChild(" in _cpp,
      (_cpp[-200:] if _cpp else "no cpp returned"))

sys.exit(R.finish())
