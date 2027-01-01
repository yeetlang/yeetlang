#!/usr/bin/env python3
"""
test_dangling_receiver.py — operands of a send or an operator stay alive until the call
.

Yeet evaluates a send's receiver and arguments, and an operator's operands, in source
order. The code generator used to get that order by binding each operand in its own
C++ statement (`auto&& _yr = <receiver>; auto&& _ya0 = <argument>; return _yr->m(_ya0);`).
A temporary dies at the end of its statement, so a receiver that was a FRESH object —
`[[self worker] greet:[self name]]` — had been destroyed by the time its method ran. It
usually printed the right answer anyway, which is why nothing caught it: an application
found it as a segfault with `this == nullptr`.

So this suite builds its program with AddressSanitizer (`yeet build --sanitize=asan`) and
runs it: a use-after-free is then a report and a non-zero exit, every time, instead of a
lucky pass. What is pinned:

  • the handoff's shape, and the same with a method that reads a field;
  • a binary operator whose operands are both sends, one a field of a fresh object;
  • an argument that is a field of a fresh object;
  • a receiver-owned closure (`self` is the array being walked) over a field of a fresh
    object — bound in a statement of its own, that one was a heap-use-after-free;
  • a value-type receiver reached through a send is still the SAME value (a mutating
    send must reach it, not a copy);
  • operands are still evaluated left to right, each exactly once — including the owner
    of a collection argument, which the old pinning code evaluated twice.

One build, about a minute (it compiles the runtime with the sanitizer). Standalone, or in
the gate's Codegen-compile phase.
"""
import os, re, subprocess, sys, tempfile
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
from _report import Reporter
_YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
R = Reporter("Dangling receiver     (operands live until the call; built with AddressSanitizer)")

SRC = r'''// yeet:allow-multiclass
class Worker {
    String prefix;
    Array#Int items;
    - init { self.prefix = "hello, "; self.items = @[1, 2, 3]; }
    - (String) greet:(String)name { return self.prefix ++ name; }
    - (Int) weigh:(Int)n { return [self.prefix length] + n; }
}
class Holder {
    Worker kept;
    - init { self.kept = [Worker init]; }
    - (Worker) kept2 { return self.kept; }
}
class Sink {
    - (Int) take:(Array#Int)xs { return [xs count]; }
}
class Repro {
    StringBuilder trace;
    Int made = 0;
    Holder holder;
    - init { self.trace = [StringBuilder init]; self.holder = [Holder init]; }
    - (Worker) worker { self.made = self.made + 1; [self.trace append:"w"]; return [Worker init]; }
    - (String) name { [self.trace append:"n"]; return "world"; }
    - (Int) three { [self.trace append:"3"]; return 3; }
    - (void) run {
        ConsoleStream out = [Console stdout];
        [out writeLine:("greet=" ++ [[self worker] greet:[self name]])];
        [out writeLine:$"weigh={[[self worker] weigh:[self three]]}"];
        [out writeLine:$"plus={[[self worker].prefix length] + [self three]}"];
        [out writeLine:("concat=" ++ ([self worker].prefix ++ [self name]))];
        [out writeLine:("fieldarg=" ++ [[self worker] greet:[self worker].prefix])];
        [out writeLine:$"order={[self.trace toString]}"];

        // a value-type receiver reached through a send: the send must reach THAT array
        [[self.holder kept2].items append:[self three]];
        [out writeLine:$"mutated={[self.holder.kept.items count]}"];

        // the owner of a collection argument / receiver is evaluated once
        self.made = 0;
        Sink s = [Sink init];
        Int n = [s take:[self worker].items];
        [out writeLine:$"arg_owner_once={self.made} count={n}"];
        self.made = 0;
        Int total = 0;
        [[self worker].items forEach:@(Int)x with:<self as me> do:{ me.made = me.made + 0; }];
        [out writeLine:$"iter_owner_once={self.made}"];

        // a closure that names `self` (the array it walks), over a field of a fresh object
        Int sum = 0;
        [[self worker].items forEach:@(Int)x with:<sum> do:{ sum = sum + x + [self count]; }];
        [out writeLine:$"owner_closure={sum}"];
    }
    + (void) main { Repro r = [Repro init]; [r run]; }
}
'''

EXPECT = {
    "greet": "hello, world",
    "weigh": "10",
    "plus": "10",
    "concat": "hello, world",
    "fieldarg": "hello, hello, ",
    "order": "wnw3w3wnww",           # every send's receiver before its arguments, left before right
    "mutated": "4",
    "arg_owner_once": "1 count=3",
    "iter_owner_once": "1",
    "owner_closure": "15",
}
LABEL = {
    "greet": "`[[self worker] greet:[self name]]` — the handoff's shape",
    "weigh": "… with a method that reads a field of the receiver",
    "plus": "a binary operator, both operands sends, one a field of a fresh object",
    "concat": "`++` with a field of a fresh object",
    "fieldarg": "an argument that is a field of a fresh object",
    "order": "operands are evaluated left to right, each once",
    "mutated": "a value-type receiver reached through a send is the same value, not a copy",
    "arg_owner_once": "the owner of a collection argument is evaluated once",
    "iter_owner_once": "the owner of an iterated collection is evaluated once",
    "owner_closure": "a closure whose `self` is the walked array, over a field of a fresh object",
}

with tempfile.TemporaryDirectory(prefix="yeet_dangle_") as work:
    src = os.path.join(work, "main.yeet")
    binp = os.path.join(work, "main_bin")
    with open(src, "w") as f:
        f.write(SRC)
    env = dict(os.environ, YEET_NO_SDK="1")
    b = subprocess.run([sys.executable, _YEETC, "build", src, "--sanitize=asan", "-o", binp],
                       capture_output=True, text=True, cwd=work, env=env)
    built = b.returncode == 0 and os.path.exists(binp)
    R.record("the program builds with --sanitize=asan", built,
             re.sub(r"\x1b\[[0-9;]*m", "", b.stdout + b.stderr)[-600:])
    if built:
        r = subprocess.run([binp], capture_output=True, text=True, cwd=work, timeout=120,
                           env=dict(env, ASAN_OPTIONS="detect_leaks=0:abort_on_error=0"))
        out = r.stdout + r.stderr
        report = next((l.strip() for l in out.splitlines() if "AddressSanitizer" in l or "runtime error" in l), "")
        R.record("AddressSanitizer reports nothing and the program exits 0",
                 r.returncode == 0 and not report, report or f"exit {r.returncode}: {out[-300:]}")
        got = dict(l.split("=", 1) for l in r.stdout.splitlines() if "=" in l)
        for key, want in EXPECT.items():
            R.record(LABEL[key], got.get(key) == want, f"got {got.get(key)!r}, want {want!r}")

sys.exit(R.finish())
