#!/usr/bin/env python3
"""
test_callback_objects.py — closures as objects, Phase 1 (ControlBus), at the
transpiler level.

A closure in a manifest slot that declares `callback_class` is lowered by
gen_callback_object to a local subclass of that class, not a lambda. Pinned:

  * the shape: `struct __YeetCb_N final : public ClosurePacketHandler`, one
    field per capture (a copy), `handlePacket(ControlBusPacket <param>)`, a
    frame of its own named "<Class>::<method> closure", and the send receiving
    `make_shared<__YeetCb_N>(captures…)` — on subscribe:, subscribe:closureHandler:
    and subscribeAsync: alike;
  * `self` in the body is the Subscription: [self deactivate] / [self active]
    route through this->subscription(); no raw `this` is captured;
  * `self as app` is a shared_ptr field; `weak self as app` a weak_ptr field
    read through yeet_weak_lock, nullable in the body;
  * S1 on this path: a property or selector of the enclosing object through
    bare `self` is an error naming the fix (with:<self as app>);
  * S3′ on this path: assigning to a captured value type is an error; a
    reference-type capture is left alone;
  * the override is scoped: after the send, `self` is the enclosing object again.
Runtime behaviour: Yeet.Foundation.ControlBus/tests/ClosureSelfTests.yeet.
"""
import contextlib
import io
import os
import re
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))  # platform/
sys.path.insert(0, _HERE)
from _report import Reporter, without_nil_checks
from transpiler.lexer import Lexer
from transpiler.parser import Parser
from transpiler.codegen import CppCodeGen
from transpiler.codegen_core import CodeGenError

R = Reporter("Callback objects      (closures as objects, Phase 1: a ControlBus closure is a ClosurePacketHandler subclass)")

IMPORTS = "import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n"


def transpile(src):
    gen = CppCodeGen()
    program = Parser(Lexer(src).tokenize()).parse()
    gen.imported_modules = {imp.module for imp in program.imports}
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            return without_nil_checks(gen.generate(program)), None
    except CodeGenError as e:
        return None, str(e) + " | " + (getattr(e, "hint", "") or "")


def lines(cpp, pat):
    return [l for l in (ln.strip() for ln in cpp.splitlines()) if re.search(pat, l)]


R.section("the shape")
SYNC = IMPORTS + '''class Game {
    Int n = 0;
    - (void) tick { self.n = self.n + 1; }
    - (void) wire {
        MutableString log = [MutableString init];
        Int limit = 3;
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<log, limit> do:{
            [log append:msg.payload];
            if ([self active]) { [self deactivate]; }
        }];
    }
}
class App {
    + (void) main { }
}
'''
cpp, err = transpile(SYNC)
R.record("transpiles", err is None, err or "")
if cpp:
    R.record("a local final subclass of ClosurePacketHandler",
             bool(lines(cpp, r"struct __YeetCb_\d+ final : public ::Yeet::Foundation::ControlBus::ClosurePacketHandler")), lines(cpp, "YeetCb"))
    R.record("one field per capture, typed from the local (a copy)",
             bool(lines(cpp, r"^__YeetCb_\d+_t_log log;")) and bool(lines(cpp, r"^__YeetCb_\d+_t_limit limit;"))
             and bool(lines(cpp, r"using __YeetCb_\d+_t_limit = ::std::decay_t<decltype\(limit\)>;")), lines(cpp, "_t_"))
    R.record("the body is handlePacket with the closure's parameter name",
             bool(lines(cpp, r"void handlePacket\(::Yeet::Foundation::ControlBus::ControlBusPacket msg\) override")), lines(cpp, "handlePacket"))
    R.record("a call-stack frame of its own, named for the enclosing method",
             bool(lines(cpp, r'_YeetFrameGuard _yeet_frame\("Game::wire closure"')), lines(cpp, "_yeet_frame"))
    R.record("the send receives make_shared<cb>(captures)",
             bool(lines(cpp, r'subscribeMain\("\*", ::std::make_shared<__YeetCb_\d+>\(log, limit\)\)')), lines(cpp, "subscribeMain"))
    R.record("`self` in the body is the Subscription (this->subscription())",
             "this->subscription().deactivate();" in cpp and "this->subscription().active()" in cpp, lines(cpp, "subscription()"))
    R.record("no lambda and no raw this on this path",
             not lines(cpp, r"\[&?log") and not lines(cpp, r"\[this") and "make_shared<::Yeet::Foundation::ControlBus::ClosurePacketHandler>" not in cpp,
             lines(cpp, r"\[&?log|\[this"))

ASYNC = IMPORTS + '''class App {
    + (void) main {
        MutableString log = [MutableString init];
        Subscription a = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<log> do:{ [log append:m.key]; }];
        Subscription b = [ControlBus subscribe:"t" closureHandler:@(ControlBusPacket)m with:<log> do:{ [log append:m.key]; }];
    }
}
'''
cpp, err = transpile(ASYNC)
R.record("subscribeAsync: and subscribe:closureHandler: lower the same way, each to its own class",
         err is None and bool(lines(cpp, r'subscribeBackground\("\*", ::std::make_shared<__YeetCb_\d+>\(log\)\)'))
         and bool(lines(cpp, r'subscribeMain\(::std::string\("t"\)|subscribeMain\("t"'))
         and len(set(re.findall(r"struct (__YeetCb_\d+) final", cpp))) == 2,
         err or lines(cpp, "subscribe"))

R.section("the enclosing object under a name")
# Game is `serialized` because `weak self as app` is captured into a cross-lane
# (subscribeAsync:) closure below — crossing `self` to another lane requires the
# enclosing class be serialized (§3.4), enforced by default since Step D. The
# callback-object lowering is byte-identical to a plain class, so the assertions
# below are unchanged; `serialized` here only makes the async capture legal.
ALIAS = IMPORTS + '''class Game {
    Int n = 0;
    - (void) tick { self.n = self.n + 1; }
    - (void) wire {
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<self as app> do:{
            [app tick];
            [self deactivate];
        }];
        Subscription w = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<weak self as app> do:{
            if (app != null) { [app tick]; }
        }];
        [self tick];
    }
}
class App {
    + (void) main { }
}
'''
cpp, err = transpile(ALIAS)
R.record("transpiles", err is None, err or "")
if cpp:
    R.record("`self as app` is a shared-owner field (static_pointer_cast of shared_from_this)",
             bool(lines(cpp, r"using __YeetCb_\d+_t_app = ::std::decay_t<decltype\(::std::static_pointer_cast<[^>]*Game>\(shared_from_this\(\)\)\)>;"))
             and bool(lines(cpp, r"^__YeetCb_\d+_t_app app;")), lines(cpp, "_t_app"))
    R.record("the body sends through it and through the subscription",
             "app->tick();" in cpp and "this->subscription().deactivate();" in cpp, lines(cpp, "tick|subscription"))
    R.record("`weak self as app` is a weak_ptr field…",
             bool(lines(cpp, r"using __YeetCb_\d+_t_app = ::std::weak_ptr<::std::decay_t<decltype\(::std::static_pointer_cast<[^>]*Game>\(shared_from_this\(\)\)\)>::element_type>;"))
             and bool(lines(cpp, r"^__YeetCb_\d+_t_app __weak_app;")), lines(cpp, "weak"))
    R.record("…read through yeet_weak_lock at the top of the method, nullable in the body",
             "auto app = ::Yeet::Core::yeet_weak_lock(__weak_app);" in cpp and bool(lines(cpp, r"if \(\(app != nullptr\)\)|if \(app\)|app != nullptr")),
             lines(cpp, "app"))
    # a self-send inside an `_impl` body, outside the closure, is the direct
    # `_impl` call (tick is not overridden); inside the closures `app->tick()` stays the trampoline
    R.record("after the send, `self` is the enclosing object again (the direct impl call, D6)",
             "this->_tick_impl();" in cpp, lines(cpp, "tick"))
    R.record("Game gets enable_shared_from_this",
             bool(lines(cpp, r"class Game\s*:\s*public ::std::enable_shared_from_this<")), lines(cpp, "class Game"))

R.section("nesting, extensions, placement")
NESTED = IMPORTS + '''class App {
    + (void) main {
        MutableString log = [MutableString init];
        Array xs = @[1, 2];
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<xs, log> do:{
            [xs forEach:@(Int)x with:<log> do:{ [log append:[x toString]]; }];
            [xs forEach:@(Int)x with:<self as sub> do:{ if (x == 2) { [sub deactivate]; } }];
        }];
        Subscription a = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<xs, log> do:{
            [xs forEach:@(Int)x with:<log> do:{ [log append:[x toString]]; }];
        }];
    }
}
'''
cpp, err = transpile(NESTED)
R.record("transpiles", err is None, err or "")
if cpp:
    R.record("a lambda nested in the body captures the object's field through `this` (by reference, sync)",
             "[&log = this->log]" in cpp, lines(cpp, r"forEach\(xs"))
    R.record("...a sync HOF nested in an async body too (it runs inside handlePacket, on that thread)",
             cpp.count("[&log = this->log]") == 2 and "[log = this->log]" not in cpp, lines(cpp, r"forEach\(xs"))
    R.record("a nested `self as sub` copies the Subscription into a mutable lambda",
             bool(lines(cpp, r"\[sub = this->subscription\(\)\]\(int64_t x\) mutable")), lines(cpp, "sub = "))
    R.record("...and sends through it", "sub.deactivate();" in cpp, lines(cpp, r"sub\."))

EXT = IMPORTS + '''class Tally {
    Int n = 0;
    - (void) add:(Int)k { self.n = self.n + k; }
}
extend Tally+Bus {
    - (Subscription) countOn:(String)topic {
        return [ControlBus subscribe:topic closureHandler:@(ControlBusPacket)m with:<self as me> do:{ [me add:1]; }];
    }
}
class App {
    + (void) main { }
}
'''
cpp, err = transpile(EXT)
R.record("in an extension body `self as me` is the receiver parameter, copied into the field",
         err is None and bool(lines(cpp, r"using __YeetCb_\d+_t_me = ::std::decay_t<decltype\(__self\)>;"))
         and bool(lines(cpp, r"make_shared<__YeetCb_\d+>\(__self\)")), err or lines(cpp, "_t_me|make_shared"))
if cpp:
    R.record("the frame is labelled for the extension method",
             bool(lines(cpp, r'_yeet_frame\("extend Tally::countOn closure"')), lines(cpp, "_yeet_frame"))

SUBEXPR = IMPORTS + '''class Keeper {
    Subscription kept;
    - (void) keep:(Subscription)s { self.kept = s; }
    - (void) wire {
        MutableString log = [MutableString init];
        [self keep:[ControlBus subscribe:@(ControlBusPacket)m with:<log> do:{ [log append:m.key]; }]];
    }
}
class App {
    + (void) main { }
}
'''
cpp, err = transpile(SUBEXPR)
R.record("transpiles", err is None, err or "")
if cpp:
    ls = cpp.splitlines()
    i_struct = next((i for i, l in enumerate(ls) if "struct __YeetCb_" in l), -1)
    i_send = next((i for i, l in enumerate(ls) if "this->_keep_impl(" in l), -1)   # (D6) the direct impl call
    R.record("the closure object is hoisted ahead of the statement whose sub-expression sends it",
             0 <= i_struct < i_send, (i_struct, i_send))

R.section("diagnostics")
def rejects(name, src, *words):
    cpp, err = transpile(src)
    missing = [w for w in words if err is None or w not in err]
    R.record(name, err is not None and not missing, err or "transpiled (should have been an error)")

rejects("S1: a property of the enclosing object through bare `self`",
        IMPORTS + '''class Game {
    Int n = 0;
    - (void) wire {
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg do:{ self.n = 1; }];
    }
}
class App {
    + (void) main { }
}
''', "`self` is its Subscription", "property `n`", "with:<self as app>")
rejects("S1: a selector of the enclosing object through bare `self`",
        IMPORTS + '''class Game {
    - (void) refresh { }
    - (void) wire {
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg do:{ [self refresh]; }];
    }
}
class App {
    + (void) main { }
}
''', "`self` is its Subscription", "`refresh`", "with:<self as app>")
rejects("S3′: assigning to a captured value type (Bool)",
        IMPORTS + '''class App {
    + (void) main {
        Bool fired = false;
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<fired> do:{ fired = true; }];
    }
}
''', "'fired' is captured by copy", "repeat")
rejects("S3′: assigning to a captured value type (Int accumulator)",
        IMPORTS + '''class App {
    + (void) main {
        Int total = 0;
        Subscription s = [ControlBus subscribeAsync:@(ControlBusPacket)msg with:<total> do:{ total = total + 1; }];
    }
}
''', "'total' is captured by copy")
rejects("S6 on this path: `self as app` inside a class method has no enclosing instance",
        IMPORTS + '''class App {
    + (void) main {
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<self as app> do:{ [app main]; }];
    }
}
''', "class method has none")
rejects("the enclosing scope's rule still applies: an uncaptured local",
        IMPORTS + '''class App {
    + (void) main {
        MutableString log = [MutableString init];
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg do:{ [log append:msg.key]; }];
    }
}
''', "'log' is a local of the enclosing scope")
cpp, err = transpile(IMPORTS + '''class Box { Int n = 0; }
class App {
    + (void) main {
        Box box = [Box init];
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<box> do:{ box.n = box.n + 1; }];
    }
}
''')
R.record("mutating a captured reference type through it is fine", err is None, err or "")

R.section("copy and weak on the stored path (D21, 2026-11-18)")

# `copy` of a @copyable native (DataTree): a deep-copy snapshot built in the constructor,
# unhomed → local in the body. The member keeps the native's own type (shared_ptr<DataTree>).
COPY_NATIVE = IMPORTS + "import Yeet.Foundation.Data: DataTree;\n" + '''class App {
    + (void) main {
        DataTree t = [DataTree init];
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<copy t as snap> do:{
            DataTree d = snap;
        }];
    }
}
'''
cpp, err = transpile(COPY_NATIVE)
R.record("transpiles", err is None, err or "")
if cpp:
    R.record("a @copyable native is deep-copied into the callback object (unhomed clone)",
             bool(lines(cpp, r"::std::make_shared<__YeetCb_\d+>\(\(t \? t->yeet_deep_copy\(\) : nullptr\)\)")),
             lines(cpp, "make_shared|yeet_deep_copy"))

# `copy` of a value: an ordinary by-value member (already a detached copy on this path) — no deep copy.
COPY_VALUE = IMPORTS + '''class App {
    + (void) main {
        Int limit = 3;
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<copy limit as cap> do:{
            Int k = cap;
        }];
    }
}
'''
cpp, err = transpile(COPY_VALUE)
R.record("a value `copy` is a by-value member (no deep-copy call)",
         err is None and bool(lines(cpp, r"::std::make_shared<__YeetCb_\d+>\(limit\)")) and "yeet_deep_copy" not in cpp,
         err or lines(cpp, "make_shared"))

# `weak <local>` on the stored path: a weak_ptr member derived with decltype, locked at the top,
# nullable in the body — the same escape hatch as `weak self`, for any captured object.
WEAK_LOCAL = IMPORTS + '''class Svc {
    Int n = 7;
    - (Int) val { return self.n; }
}
class App {
    + (void) main {
        Svc s = [Svc init];
        Subscription sub = [ControlBus subscribe:@(ControlBusPacket)msg with:<weak s as w> do:{
            Int v = [?w val] ?? -1;
        }];
    }
}
'''
cpp, err = transpile(WEAK_LOCAL)
R.record("transpiles", err is None, err or "")
if cpp:
    R.record("a weak_ptr member of the local's type (decltype), locked at the top of the body",
             bool(lines(cpp, r"using __YeetCb_\d+_t_w = ::std::weak_ptr<typename ::std::decay_t<decltype\(s\)>::element_type>;"))
             and bool(lines(cpp, r"^__YeetCb_\d+_t_w __weak_w;"))
             and "auto w = ::Yeet::Core::yeet_weak_lock(__weak_w);" in cpp, lines(cpp, "weak|__weak_w"))

# the refusals mirror the lambda path — copyability is an allow-list, no cascading tag
rejects("`copy` of a user class is refused (not an allow-listed copyable)",
        IMPORTS + '''class Thing { Int n = 1; }
class App {
    + (void) main {
        Thing it = [Thing init];
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<copy it as snap> do:{ Thing d = snap; }];
    }
}
''', "isn't copyable")

rejects("`copy` of a collection of non-primitives is refused (a shared object would ride inside)",
        IMPORTS + '''class Thing { Int n = 1; }
class App {
    + (void) main {
        Array#Thing xs = [Array initWithType:Thing];
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<copy xs as snap> do:{ Int k = [snap count]; }];
    }
}
''', "elements are primitives")

rejects("`weak` on a value local is refused on the stored path too",
        IMPORTS + '''class App {
    + (void) main {
        Int n = 5;
        Subscription s = [ControlBus subscribe:@(ControlBusPacket)msg with:<weak n as w> do:{ Int v = w ?? -1; }];
    }
}
''', "value")

sys.exit(R.finish())
