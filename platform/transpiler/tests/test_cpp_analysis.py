#!/usr/bin/env python3
"""
test_cpp_analysis.py — Static analysis of Yeet-generated C++

Generates C++ from a full Yeet app and runs structural/pattern checks.
No blend2d or display required.

    python3 test_cpp_analysis.py
    python3 test_cpp_analysis.py -v       # show context on failure
    python3 test_cpp_analysis.py Struct   # filter by name
"""

import subprocess, sys, re, os, tempfile

VERBOSE = "-v" in sys.argv
FILTER  = [a for a in sys.argv[1:] if not a.startswith("-")]

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter, load_platform_dirs
from _fixtures import current
R = Reporter("C++ analysis   (structural / pattern checks)")

# ── C++ generation ────────────────────────────────────────────────────────────

def gen_cpp(yeet_src: str):
    yf = tempfile.NamedTemporaryFile(suffix=".yeet", mode="w", delete=False)
    yf.write(current(yeet_src)); yf.close()
    cf = tempfile.NamedTemporaryFile(suffix=".cpp", delete=False); cf.close()
    try:
        r = subprocess.run(["python3", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "yeetc.py"), "emit", yf.name, "-o", cf.name],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return False, r.stderr
        with open(cf.name) as f:
            return True, f.read()
    finally:
        for p in (yf.name, cf.name):
            try: os.unlink(p)
            except: pass

FULL_APP = """\
import UI;
import ControlBus;
class App {
    + (void) main {
        Window win = [Window initWithTitle:"Analysis" width:700 height:500];
        [ThemeRegistry loadFromFile:"warm_theme.json"];
        MenuBar bar = [MenuBar init];
        Menu fileMenu = [Menu initWithTitle:"File"];
        [fileMenu addItem:"New"  itemKey:"f.new"  shortcut:"Ctrl+N"];
        [fileMenu addItem:"Save" itemKey:"f.save" shortcut:"Ctrl+S"];
        [fileMenu addSeparator];
        [fileMenu addItem:"Quit" itemKey:"f.quit"];
        [bar addMenu:fileMenu];
        Menu viewMenu = [Menu initWithTitle:"View"];
        [viewMenu addItem:"Sidebar" itemKey:"v.side"];
        [viewMenu setItemChecked:"v.side" checked:true];
        [bar addMenu:viewMenu];
        [win setMenuBar:bar];
        VerticalList root = [VerticalList init];
        [root applyRole:"panel"];
        [root setPadding:20];
        [root setGap:12];
        Label title = [Label initWithText:"Test"];
        [title applyRole:"heading"];
        [root addChild:title];
        Button btn = [Button initWithRole:"primaryButton"];
        [btn setLabel:"OK"];
        [btn setTooltip:"Near the edge"];
        [root addChild:btn];
        Splitter sp = [Splitter initHorizontal];
        [sp setSplitRatio:0.4];
        VerticalList la = [VerticalList init];
        [la applyRole:"panel"];
        VerticalList ra = [VerticalList init];
        [ra applyRole:"panel"];
        [sp setFirst:la];
        [sp setSecond:ra];
        [root addChild:sp];
        [win addChild:root flexX:0.0 flexY:0.0 flexW:1.0 flexH:1.0];
        [ControlBus subscribe:@(ControlBusPacket)msg with:<title> do:{
            if (msg.key == "ok") { [title setText:"clicked"]; }
        }];
        [win run];
    }
}
"""

if R.left_out("C++ analysis of a UI app", FULL_APP):
    raise SystemExit(R.finish())     # not part of this platform build (module selection design §3.8)
R.info("Generating C++...")
ok, CPP = gen_cpp(FULL_APP)
if not ok:
    R.fail("generate C++", CPP[:300])
    raise SystemExit(R.finish())
LINES = CPP.split("\n")
R.info(f"Generated {len(LINES)} lines")


# Load all the stdlib's headers and sources (yeet_*.h / .cpp) for symbol checks

def _load_stdlib_h() -> str:
    import glob as _g
    _plat = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    _dirs = [os.path.join(_r, 'extern') for _r in load_platform_dirs().present_roots(_plat)]   # the tree's source (§3.10)
    _files = [f for _d in _dirs
              for f in _g.glob(os.path.join(_d, 'yeet_*.h')) + _g.glob(os.path.join(_d, 'yeet_*.cpp'))]
    return "".join(open(h).read() for h in sorted(_files))

STDLIB_H = _load_stdlib_h()


def _included(cpp: str) -> str:
    """The text of the stdlib headers the generated program includes, directly
    or through other stdlib headers: since imports step 3-2 a program includes
    only its modules' headers (e.g. yeet_graphics_ui.h), which bring in their own
    system headers (xcb, blend2d, eventfd)."""
    import re as _re, glob as _g
    _plat = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    _dirs = [os.path.join(_r, 'extern') for _r in load_platform_dirs().present_roots(_plat)]   # the tree's source (§3.10)
    seen, todo, out = set(), _re.findall(r'#include "([^"]+)"', cpp), []
    while todo:
        h = todo.pop()
        p = next((q for q in (os.path.join(_d, h) for _d in _dirs) if os.path.exists(q)), None)
        if h in seen or p is None:
            continue
        seen.add(h)
        with open(p) as f:
            body = f.read()
        out.append(body)
        todo.extend(_re.findall(r'#include "([^"]+)"', body))
    return "\n".join(out)

# ── Check runner ──────────────────────────────────────────────────────────────

def check(name, fn):
    if FILTER and not any(f.lower() in name.lower() for f in FILTER):
        return
    try:
        result = fn(CPP, LINES)
        if result is True:
            R.ok(name)
            return
        detail = str(result)
        if VERBOSE:
            kws = str(result).split()[:3]
            for i, line in enumerate(LINES):
                if any(kw in line for kw in kws):
                    lo, hi = max(0, i-2), min(len(LINES), i+4)
                    detail += "\n" + "\n".join(f"| {l}" for l in LINES[lo:hi])
                    break
        R.fail(name, detail)
    except Exception as e:
        R.fail(name, f"raised {e}")

def strip_strings(cpp):
    """Remove string literal contents for brace-counting."""
    clean = re.sub(r'"([^"\\]|\\.)*"', '""', cpp)
    clean = re.sub(r'//[^\n]*', '', clean)
    clean = re.sub(r'/\*.*?\*/', '', clean, flags=re.DOTALL)
    return clean

# ── Structural ────────────────────────────────────────────────────────────────

check("Struct — no indented class definitions", lambda cpp, lines:
    True if not re.search(r'^    class Yeet', cpp, re.MULTILINE)
    else f"indented: {re.search(r'^    class Yeet.*', cpp, re.MULTILINE).group()}")

for cls in ["Tooltip", "ToastManager", "Menu ", "MenuBar",
            "ContextMenu", "Window"]:
    check(f"Struct — {cls.strip()} at column 0",
          lambda cpp, lines, c=cls: True if re.search(rf'^class {c.strip()}', STDLIB_H, re.MULTILINE)
          else f"class {c.strip()} not at col0")

check("Struct — no orphan public:", lambda cpp, lines:
    True if not any(
        lines[i].strip() == "public:" and i > 0 and
        not (lines[i-1].strip().startswith("class ") or
             lines[i-1].strip().startswith("struct ") or
             lines[i-1].strip() == "{")
        for i in range(1, len(lines))
    ) else "orphan public: found without preceding class/struct")

check("Struct — brace balance (±2 tolerance for fn-body };)", lambda cpp, lines: (
    lambda c: (
        lambda o, cl: True if abs(o - cl) <= 2 else f"braces: {o} open vs {cl} close"
    )(c.count("{"), c.count("}"))
)(strip_strings(cpp)))

# ── Bad patterns ──────────────────────────────────────────────────────────────

check("Pattern — no auto* from YeetThemeRegistry::instance()", lambda cpp, lines:
    True if not re.search(r'auto\s*\*\s*\w+\s*=\s*YeetThemeRegistry::instance\(\)', cpp)
    else "found auto* = YeetThemeRegistry::instance()")

check("Pattern — no drawText with string alignment arg", lambda cpp, lines:
    True if not re.search(r'drawText\([^;]*?"(?:left|right|center|middle)"', cpp)
    else 'drawText(..., "left"/"right") — wrong arg type')

check("Pattern — no reg->get() on ThemeRegistry", lambda cpp, lines:
    True if "reg->get(" not in cpp
    else "reg->get() — use styleFor() instead")

check("Pattern — shortcut right-aligned via sc_w", lambda cpp, lines:
    True if "sc_w" in STDLIB_H else "sc_w missing — shortcut may overflow right edge")

# ── Features ──────────────────────────────────────────────────────────────────

check("Feature — tooltip flip-left (tx = _x - tw)", lambda cpp, lines:
    True if re.search(r'tx\s*=\s*_x\s*-\s*tw', STDLIB_H) else "tooltip left-flip missing")

check("Feature — tooltip flip-above (ty = _y - th)", lambda cpp, lines:
    True if re.search(r'ty\s*=\s*_y\s*-\s*th', STDLIB_H) else "tooltip above-flip missing")

check("Feature — tooltip final clamp (std::max/min)", lambda cpp, lines:
    True if "std::max" in STDLIB_H and "std::min" in STDLIB_H else "tooltip clamp missing")

check("Feature — MenuItem bool checked field", lambda cpp, lines:
    True if "bool checked" in STDLIB_H else "bool checked missing from Item struct")

check("Feature — setItemChecked", lambda cpp, lines:
    True if "setItemChecked" in cpp else "setItemChecked missing")

check("Feature — toggleItemChecked", lambda cpp, lines:
    True if "toggleItemChecked" in STDLIB_H else "toggleItemChecked missing")

check("Feature — Alt key (keycode 64) handler", lambda cpp, lines:
    True if "kp->detail == 64" in STDLIB_H else "Alt handler missing")

check("Feature — F10 key handler", lambda cpp, lines:
    True if '"F10"' in STDLIB_H else "F10 handler missing")

check("Feature — dynamic _drop_w calculation", lambda cpp, lines:
    True if "_drop_w = needed" in STDLIB_H else "dynamic _drop_w missing")

check("Feature — hasRole() call in setMenuBar", lambda cpp, lines:
    True if "hasRole" in STDLIB_H else "hasRole() missing")

# ── Includes ──────────────────────────────────────────────────────────────────

check("Include — <algorithm>", lambda cpp, lines:
    True if "#include <algorithm>" in cpp or "#include <algorithm>" in STDLIB_H
    else "missing #include <algorithm>")

check("Include — xcb/xcb.h (through the UI header)", lambda cpp, lines:
    True if "xcb/xcb.h" in cpp or "xcb/xcb.h" in _included(cpp) else "missing xcb/xcb.h")

check("Include — blend2d (through the UI header)", lambda cpp, lines:
    True if "blend2d" in cpp or "blend2d/blend2d.h" in _included(cpp) else "missing blend2d")

# ── Widgets ───────────────────────────────────────────────────────────────────

for w in ["Label", "Button", "ProgressBar", "Checkbox",
          "Toggle", "Slider", "TextInput", "Dropdown",
          "SelectList", "RadioGroup", "Splitter", "TabView",
          "ScrollView", "ZStack", "Badge", "Image",
          "NumberInput", "MultiLineTextInput"]:
    check(f"Widget — {w} defined", lambda cpp, lines, w=w:
          True if f"class {w}" in STDLIB_H else f"class {w} not found")

# ── UI thread-safety compliance ───────────────────────────────────────────────
# Every raw structural mutation of a container's child vector (_kids / _flex_kids)
# must be tagged @kids-raw — meaning it lives in a constructor (pre-sharing) or a
# private _*Direct helper reached only through _ui_post's UI-thread guard. An
# unmarked raw mutation is the cross-thread use-after-free class: a worker freeing
# _kids while the render thread walks it (see VerticalList::minHeight). This gate
# fails with file:line so a newly added widget cannot silently reintroduce it.
def _kids_thread_safety(cpp, lines):
    import re, os, glob
    # yeet_graphics_ui_widgets.h is UI's platform module (platform/modules/Yeet.Graphics.UI).
    _plat = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    _cands = [p for p in (os.path.join(r, "extern", "yeet_graphics_ui_widgets.h")
                          for r in load_platform_dirs().present_roots(_plat)) if os.path.exists(p)]
    hdr = next((p for p in _cands if os.path.exists(p)), _cands[0] if _cands else "")
    pat = re.compile(r'_kids\.(push_back|clear|erase|insert|emplace|emplace_back|resize|pop_back)\b')
    bad = []
    for i, line in enumerate(open(hdr), 1):
        if pat.search(line) and "@kids-raw" not in line:
            bad.append(f"yeet_graphics_ui_widgets.h:{i}: {line.strip()[:88]}")
    if bad:
        return ("unmarked raw _kids/_flex_kids mutation — route it through _ui_post "
                "(a _*Direct helper) and tag the raw line @kids-raw:\n        "
                + "\n        ".join(bad[:10]))
    return True
check("UI thread-safety — _kids mutation is UI-thread-guarded", _kids_thread_safety)

# ── Summary ───────────────────────────────────────────────────────────────────

raise SystemExit(R.finish())
