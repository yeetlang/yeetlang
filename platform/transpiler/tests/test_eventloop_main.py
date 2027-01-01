#!/usr/bin/env python3
"""
test_eventloop_main.py — ASYNC-1 generated-main drain gating.

The generated int main() must call EventLoop::shared().runUntilEmpty() after the
user's main() *iff* the EventLoop is in the build — imported directly, or pulled
in transitively by a module like Sockets that depends on it. Compute-only programs
must stay byte-identical (no drain emitted). int-returning mains must preserve
their exit code while still draining.
"""

import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
YEETC = os.path.join(HERE, "..", "yeetc.py")


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _fixtures import current  # noqa: E402

def emit(src: str):
    yf = tempfile.NamedTemporaryFile(suffix=".yeet", mode="w", delete=False)
    yf.write(current(src)); yf.close()
    cf = tempfile.NamedTemporaryFile(suffix=".cpp", delete=False); cf.close()
    try:
        r = subprocess.run(["python3", YEETC, "emit", yf.name, "-o", cf.name],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return None
        with open(cf.name) as f:
            return f.read()
    finally:
        for p in (yf.name, cf.name):
            try: os.unlink(p)
            except OSError: pass


NET_ONLY = 'import Sockets;\nclass S { + (void) main { Socket x = [Socket listenOnPort:9099]; [x close]; } }\n'
COMPUTE  = 'class C { + (void) main { [[Console stdout] writeLine:"hi"]; } }\n'
INT_MAIN = 'import Yeet.Foundation.EventLoop: EventLoop;\nclass I { + (Int) main { const loop = [EventLoop shared]; return 7; } }\n'
# A.2 (headless loop-driven, L0.2): a loop-driven program that links ControlBus but has
# no window must install a main-lane wake so an off-main sync publish rides the loop and
# is delivered on the main thread each turn (not only at the exit drain).
HEADLESS_LOOP = (
    'import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n'
    'import Yeet.Foundation.EventLoop: EventLoop;\n'
    'class H { + (void) main {\n'
    '  const loop = [EventLoop shared];\n'
    '  Subscription s = [ControlBus subscribe:@(ControlBusPacket)m with:<> do:{ [[Console stdout] writeLine:m.key]; }];\n'
    '  [ControlBus publish:"x" payload:""];\n'
    '} }\n'
)
# The distinctive generated wake: post() rouses the loop, which drains the mailbox.
WAKE_SIG = "set_wake([]{ ::Yeet::Foundation::EventLoop::EventLoop::shared().postToLoop([]{"


def main():
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from _report import Reporter
    R = Reporter("Event-loop main   (ASYNC-1 generated-main drain)")

    net = emit(NET_ONLY)
    comp = emit(COMPUTE)
    intm = emit(INT_MAIN)
    headless = emit(HEADLESS_LOOP)
    if net is None or comp is None or intm is None or headless is None:
        R.fail("emit one or more programs")
        return R.finish()

    checks = [
        ("Sockets program drains the loop (no explicit EventLoop import)",
         "EventLoop::shared().runUntilEmpty();" in net),
        ("compute-only program does NOT drain (byte-identical)",
         "runUntilEmpty" not in comp),
        ("int main captures the return code before draining",
         "int _yeet_rc = static_cast<int>(" in intm),
        ("int main drains then returns the captured code",
         "EventLoop::shared().runUntilEmpty();" in intm and "return _yeet_rc;" in intm),
        # A.2 headless loop-driven continuous drain
        ("headless loop+ControlBus installs the continuous-drain wake",
         WAKE_SIG in headless),
        # a Sockets program's objects are homed and a reactor under YEET_LANES>1 may
        # call them, so main is bound and woken whenever the program has a class of its own
        ("Sockets-only program (loop, no ControlBus) installs the wake when it declares a class (homed, D17)",
         WAKE_SIG in net),
        ("compute-only program does NOT install the wake",
         WAKE_SIG not in comp),
        # C1.2 auto-start wiring: an EventLoop-linking program starts and stops the
        # worker reactor lanes around main() (runtime no-op at the dark default); a
        # compute-only program links no reactor and stays byte-identical.
        ("Sockets program starts the reactor pool (links EventLoop)",
         "::Yeet::Foundation::EventLoop::ReactorPool::instance().start();" in net),
        ("Sockets program stops the reactor pool at teardown",
         "::Yeet::Foundation::EventLoop::ReactorPool::instance().stop();" in net),
        ("int-main EventLoop program starts the pool and stops it before returning",
         "ReactorPool::instance().start();" in intm
         and "ReactorPool::instance().stop();" in intm
         and intm.find("ReactorPool::instance().stop();") < intm.find("return _yeet_rc;")),
        ("compute-only program does NOT start the reactor pool (byte-identical)",
         "ReactorPool" not in comp),
    ]

    for label, ok in checks:
        R.record(label, ok)

    return R.finish()


if __name__ == "__main__":
    sys.exit(main())
