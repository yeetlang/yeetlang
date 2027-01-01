"""
test_lanes.py — Homelane bundles 2–4: the capture check on lane kinds, the synchronous cross-lane
call (: every call, void or not, is queued to the object's home lane and waited for — H5
withdrawn, the amendment, HOMELANE-design.md §14), H6 (a note), and the crossing-set
inference (§3.3–3.4, §5.1–5.3, §11 rows 2–4).

What is pinned:
  • the capture check reads `types.<T>.lane_kind`: `record`, `service`, `data`, `handle` natives
    cross (each by its kind); an UNMARKED ptr native is rejected naming the mark its module must
    carry; every user class crosses (D17, : homed, no
    keyword), except one extending a native type, which is refused pointing at `--explain-lanes`;
  • the check runs on the plain-lambda body too (a body that never names `self`) — the wider
    A5 hole: before  only the callback-object path was checked;
  • EVERY send, property read or property write to a home-laned object from a cross-lane body —
    `subscribeAsync:`, `offload:`, a loop handler, an Invocation run, void or not — is one shape:
    rt::yeet_run_on at the call site for a `data` native, MutableString or a widget, and the
    class's generated rt::yeet_run_on_home trampoline for a `serialized` user class. Inline on the
    home lane (or when the object is unhomed); otherwise queued to the home lane and WAITED for,
    the value or the home lane's exception coming back to the caller. No slot is rejected (H5 is
    withdrawn: a parked lane serves the calls that reach it);
  • a hop's arguments are evaluated on the caller; an unhomed `data` argument is adopted by the
    receiving lane (H1 amendment / D19, rt::yeet_adopt_data); H6's `@blocking` sites are a note
    and a section of `--explain-lanes`, as are the hop sites themselves;
  • the crossing set: C1 roots (a capture, `self as x`, an argument to a send on a captured
    object inside the body, a loop-slot capture as a report-only root), C2 closure over property
    types, return types, collection element types and parents, and the `--explain-lanes` text.

Runs in-process through yeetc._parse_and_codegen (a CodeGenError prints a box and exits 1; we
capture both). Standalone or via run_all_tests.py.
"""
import sys, os, io, contextlib, tempfile, shutil
_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(_HERE)))   # platform/ for transpiler.*
from transpiler import yeetc
from transpiler import bandolier as _bandolier
from transpiler.lanes import CrossingSet

sys.path.insert(0, _HERE)
from _report import Reporter, without_nil_checks
R = Reporter("Homelane lanes      (bundles 2–4: capture check on lane kinds, the synchronous cross-lane call, H6, crossing set)")
def check(name, cond, detail=""):
    return R.record(name, bool(cond), detail)


def run(src, name="main.yeet", explain=False, patch_kind=None):
    """(ok, cpp, out): compile `src` in-process. `patch_kind` = {type: kind-or-None} overrides the
    registry's lane kinds for this run (None = pretend the type is unmarked)."""
    d = tempfile.mkdtemp(prefix="yeet_lanes_")
    path = os.path.join(d, name)
    with open(path, "w") as f:
        f.write("// yeet:allow-multiclass\n" + src)
    orig = _bandolier.ManifestRegistry.lane_kind
    if patch_kind:
        def patched(self, t, _orig=orig):
            base = (t or "").rstrip("?")
            if base in patch_kind:
                return patch_kind[base]
            return _orig(self, t)
        _bandolier.ManifestRegistry.lane_kind = patched
    buf, cpp, ok, report = io.StringIO(), "", True, ""
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            res = yeetc._parse_and_codegen(path, explain_lanes=explain)
            cpp = without_nil_checks(res[3] or "")
            if explain:
                report = res[2].explain_lanes(name)
    except SystemExit:
        ok = False
    except Exception as e:
        ok = False
        buf.write(f"\n__OTHER__ {type(e).__name__}: {e}")
    finally:
        _bandolier.ManifestRegistry.lane_kind = orig
        shutil.rmtree(d, ignore_errors=True)
    return ok, cpp, buf.getvalue() + ("\n" + report if report else "")


def prog(body, imports="", classes=""):
    return (f"import Yeet.Foundation.ControlBus: ControlBus, ControlBusPacket, Subscription;\n{imports}\n"
            f"{classes}\n"
            f"class App {{\n    + (void) main {{\n        {body}\n    }}\n}}\n")


# ── 1. the capture check reads lane kinds ───────────────────────────────────────
print("\n[1] the capture check on lane kinds (§3.3's table)")
ok, cpp, out = run(prog('Logger lg = [Logger initWithName:"t" outputStream:[Console stdout]];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<lg> async:{ [lg info:"from the pool"]; }];',
                        imports="import Yeet.Foundation.Logging: Logger;"))
check("a `service` native (Logger) crosses: a reference, any send anywhere", ok and "lg->info(" in cpp, out[-400:])

ok, cpp, out = run(prog('Mirror m = [Mirror of:[App init]];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)p with:<m> async:{ String n = [m typeName]; }];',   #
                        imports="import Yeet.Foundation.Reflect: Mirror;"))
check("a `record` native (Mirror) crosses: a reference, any read anywhere", ok, out[-400:])

ok, cpp, out = run(prog('DataTree t = [DataTree init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<t> async:{ [t setInt:"n" to:1]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;"))
check("a `data` native (DataTree) crosses — the A5 repro's capture is admitted", ok, out[-400:])
check("... and its void send from the body is the synchronous cross-lane call (rt::yeet_run_on: queued to the home lane, waited for)",
      'yeet_run_on(t, "setInt:to:", "DataTree", [=](const auto& __yeet_r) { __yeet_r->setInt("n", (int64_t)1); })' in cpp, cpp[-600:] if ok else out[-400:])

ok, cpp, out = run(prog('Socket s = [Socket connect:"localhost" port:9 timeoutMs:0];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<s> async:{ String l = [s readLine]; }];',
                        imports="import Yeet.Net.Sockets: Socket;"))
check("a `handle` native (Socket) crosses into a background body: home-checked inside",
      ok and 'yeet_home_check(s, "readLine", "Socket")' in cpp, out[-400:])

ok, cpp, out = run(prog('DataTree t = [DataTree init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<t> async:{ [t setInt:"n" to:1]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;"), patch_kind={"DataTree": None})
check("an UNMARKED ptr native is rejected (the grandfather branch is gone)", not ok, out[-300:])
check("... naming the type and the mark its module must carry",
      "carries no lane kind" in out and "/// @lane handle|service|data|record" in out and "class DataTree" in out, out[-500:])

ok, cpp, out = run(prog('Array#DataTree ts = @[];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<ts> async:{ Int n = [ts count]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;"))
check("a typed collection of a marked native crosses by its element kind (Array#DataTree)", ok, out[-400:])
ok, cpp, out = run(prog('Array#DataTree ts = @[];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<ts> async:{ Int n = [ts count]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;"), patch_kind={"DataTree": None})
check("... and is rejected when the element type is unmarked", not ok and "carries no lane kind" in out, out[-300:])

ok, cpp, out = run(prog('Plain p = [Plain init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<p> async:{ [p poke]; }];',
                        classes="class Plain { Int n = 0; - (void) poke { self.n = self.n + 1; } }"))
check("D17 (bundle 5″): a plain user class captured into a body that never names `self` CROSSES — every class is homed; the body's send is the trampoline hop",
      ok and "p->poke()" in cpp and 'yeet_run_on_home(_yeet_home_lane, "poke", "Plain"' in cpp, out[-400:])
check("... no keyword anywhere: `serialized class` is a parse error naming D17",
      not run(prog('Int x = 1;', classes="serialized class Stats { Int n = 0; }"))[0]
      and "no longer a keyword" in run(prog('Int x = 1;', classes="serialized class Stats { Int n = 0; }"))[2], "")
ok, cpp, out = run(prog('Stopper st = [Stopper init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<st> async:{ [st onTick]; }];',
                        imports="import Yeet.Foundation.Timer: TimerHandler;",
                        classes="class Stopper : TimerHandler { Int n = 0; - (void) onTick { self.n = self.n + 1; } }"))
check("... a class extending a NATIVE type (a TimerHandler) is not homed — its base owns the threading contract — and is still refused at the capture, in a body that never names `self` (the lambda-path hole stays closed)",
      not ok and "--explain-lanes" in out, out[-400:])

# ── 2. sends to a data native in a cross-lane body ─────────────────────────────
print("\n[2] sends to a `data` native from a cross-lane body (§5.3, §14): one shape in every slot")
ok, cpp, out = run(prog('DataTree t = [DataTree init];\n'
                        '        Subscription s = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<t> do:{ Int n = [t count]; Bool k = [t isLeaf]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;"))
check("a NON-void send from a subscribeAsync: body compiles — the synchronous call (H5 withdrawn: a reactor lane may wait; parked, it serves the calls that reach it)",
      ok and '::Yeet::Core::Value n = ::Yeet::Core::rt::yeet_run_on(t, "count", "DataTree", [=](const auto& __yeet_r) { return __yeet_r->count(); });' in cpp, out[-400:])
check("... a query sent from the same body is the same call at the site (L2: a query is sent, so its label has no dot)",
      ok and 'yeet_run_on(t, "isLeaf", "DataTree", [=](const auto& __yeet_r) { return __yeet_r->get_isLeaf(); })' in cpp, cpp[-600:])

ok, cpp, out = run(prog('DataTree t = [DataTree init];\n'
                        '        Socket lis = [Socket listenOnPort:0];\n'
                        '        [lis onConnection:@(Socket)c with:<t> do:{ Int n = [t count]; [t setInt:"n" to:n]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;\nimport Yeet.Net.Sockets: Socket;"))
check("in a loop-lane body the non-void send and the void send are the same call (no lane assertion, no separate tell)",
      ok and 'yeet_run_on(t, "count", "DataTree"' in cpp and 'yeet_run_on(t, "setInt:to:", "DataTree", [=](const auto& __yeet_r) { __yeet_r->setInt("n", ::Yeet::Core::yeet_arg_int(n)); })' in cpp
      and "yeet_data_tell" not in cpp and "yeet_data_call_on_home" not in cpp, out[-400:])

ok, cpp, out = run(prog('DataTree t = [DataTree init];\n        [t setInt:"n" to:1]; Int n = [t count];',
                        imports="import Yeet.Foundation.Data: DataTree;"))
check("on the home lane a data native is a direct call (no hop)",
      ok and "yeet_run_on" not in cpp and 't->setInt("n", (int64_t)1)' in cpp, out[-400:])

ok, cpp, out = run(prog('Subscription s = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<> do:{\n'
                        '            DataTree? r = [JSON tryParse:m.payload];\n'
                        '            if (r != null) { Int n = [r count]; Bool k = [r isLeaf]; }\n'
                        '        }];',
                        imports="import Yeet.Foundation.Data: DataTree, JSON;"))
check("a data native DECLARED in the body (created on the worker) is called through the same shape — inline at runtime, since it is unhomed or homed where it was made",
      ok and 'yeet_run_on(r, "count", "DataTree"' in cpp and 'yeet_run_on(r, "isLeaf"' in cpp, out[-500:])

ok, cpp, out = run(prog('Probe p = [Probe init]; [ControlBus subscribe:@(ControlBusPacket)m with:<p> async:{ }];',
                        imports="import Yeet.Foundation.Data: DataTree, JSON;",
                        classes=("class Probe : Invocation {\n"
                                 "    - (String) run { DataTree? r = [JSON tryParse:\"{}\"]; if (r != null) { return $\"{[r count]}\"; } return \"\"; }\n"
                                 "}")))
check("... and one declared in an Invocation's `run` (lighthouse's Probe) likewise — never raced, never rejected",
      ok and 'yeet_run_on(r, "count", "DataTree"' in cpp, out[-500:])

ok, cpp, out = run(prog('MutableString ms = [MutableString init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<ms> async:{ [ms append:"x"]; }];'))
check("MutableString (rt::Serialized) takes the call-site shape too; the home it carries is read by rt::yeet_run_on",
      ok and 'yeet_run_on(ms, "append:", "MutableString"' in cpp, out[-400:])

# ── 3. the crossing set ────────────────────────────────────────────────────────
print("\n[3] the crossing set (C1 roots, C2 closure) and --explain-lanes")
cs = CrossingSet()
check("an empty set explains itself", "none" in cs.explain("p.yeet"))

C2_PROG = prog('Stats s = [Stats init];\n'
               '        [ControlBus subscribe:@(ControlBusPacket)m with:<s> async:{ [s tick]; }];',
               classes=("class Owner { Int n = 0; - (void) bump { self.n = self.n + 1; } }\n"
                        "class Base { Int z = 0; }\n"
                        "class Leaf { Int q = 0; }\n"
                        "class Unrelated { Int u = 0; }\n"
                        "class Stats : Base {\n"
                        "    Owner owner;\n"
                        "    Array#Leaf leaves = @[];\n"
                        "    - init { self.owner = [Owner init]; }\n"
                        "    - (Owner) ownerOf { return self.owner; }\n"
                        "    - (void) tick { }\n"
                        "}\n"))
ok, cpp, out = run(C2_PROG, explain=True)
check("C1: the captured class is a root, with the capture line", ok and "::Main::Stats  (C1)" in out and "captured into a cross-lane closure at line" in out, out[-900:])
check("C2: its parent crosses", "::Main::Base  (C2)" in out and "parent of ::Main::Stats" in out, out[-900:])
check("C2: the type of its property crosses, and the return type of its method is the second reason",
      "::Main::Owner  (C2)" in out and "type of ::Main::Stats.owner" in out and "returned by [::Main::Stats ownerOf]" in out, out[-900:])
check("C2: a typed collection property contributes its element type (Array#Leaf → Leaf)", "::Main::Leaf  (C2)" in out, out[-900:])
check("a class nobody reaches is not in the set", "Unrelated" not in out, out[-900:])
check("the header counts roots and derived", "4 (1 root, 3 reached from them)" in out, out[-900:])

SELF_PROG = prog('[ControlBus subscribe:@(ControlBusPacket)m with:<self as me> async:{ [me tick]; }];',
                 classes="class Worker { - (void) tick { } - (void) go { [ControlBus subscribe:@(ControlBusPacket)m with:<self as me> async:{ [me tick]; }]; } }"
                 ).replace("        [ControlBus subscribe:@(ControlBusPacket)m with:<self as me> async:{ [me tick]; }];\n", "        Worker w = [Worker init]; [w go];\n")
ok, cpp, out = run(SELF_PROG, explain=True)
check("C1: `self as me` makes the enclosing class a root", ok and "::Main::Worker  (C1)" in out and "`self as me` captured" in out, out[-600:])

ARG_PROG = prog('Hub h = [Hub init];\n'
                '        [ControlBus subscribe:@(ControlBusPacket)m with:<h> async:{ Job j = [Job init]; [h take:j]; }];',
                classes=("class Job { Int n = 0; }\n"
                         "class Hub { Array#Job jobs = @[]; - (void) take:(Job)j { [self.jobs append:j]; } }\n"))
ok, cpp, out = run(ARG_PROG, explain=True)
check("C1: an object handed as an argument to a send on a captured object inside the body is a root",
      ok and "::Main::Job  (C1)" in out and "passed to [h take:]" in out, out[-600:])

LOOP_PROG = prog('Hub h = [Hub init]; Socket lis = [Socket listenOnPort:0];\n'
                 '        [lis onConnection:@(Socket)c with:<h> do:{ [h attach:c]; }];',
                 imports="import Yeet.Net.Sockets: Socket;",
                 classes="class Hub { Int n = 0; - (void) attach:(Socket)s { self.n = self.n + 1; } }")
ok, cpp, out = run(LOOP_PROG, explain=True)
check("a loop-slot capture is a report-only root (crosses when connections are sharded) and is not rejected",
      ok and "::Main::Hub  (C1)" in out and "loop-lane handler" in out and "YEET_LANES>0" in out, out[-600:])


# ── 4. : the synchronous call on a serialized class, adoption, the hop report, H6 ──
print("\n[4] the synchronous cross-lane call (bundle 4), adoption, --explain-lanes hops, H6")
STATS = ("class Stats {\n"
         "    Int count = 0;\n"
         "    - (void) bump { self.count = self.count + 1; }\n"
         "    - (Int) total { return self.count; }\n"
         "    - (String) describe:(String)p { return p; }\n"
         "    - (Array#Int) rows { return @[]; }\n"
         "}")
ok, cpp, out = run(prog('Stats s = [Stats init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<s> async:{ [s bump]; Int n = [s total]; String d = [s describe:"x"]; Int c = s.count; }];',
                        classes=STATS), explain=True)
check("an `offload:` body: void and non-void sends to a serialized object compile", ok, out[-500:])
check("... every public method carries ONE trampoline shape (rt::yeet_run_on_home with the home word and a weak self), void included",
      'yeet_run_on_home(_yeet_home_lane, "bump", "Stats", static_cast<const void*>(this), [_yeet_weak_self]()' in cpp
      and 'yeet_run_on_home(_yeet_home_lane, "total", "Stats", static_cast<const void*>(this), [_yeet_weak_self]()' in cpp
      and 'yeet_run_on_home(_yeet_home_lane, "describe:", "Stats", static_cast<const void*>(this), [_yeet_weak_self, p = ::Yeet::Core::yeet_lane_copy(p)]()' in cpp
      and "_yeet_home_lane->post(" not in cpp and "yeet_ask_on" not in cpp, cpp[-1500:])
check("... the inline fast path: unhomed, home not running, or already on the home lane",
      "if (_yeet_home_lane == nullptr || !_yeet_home_lane->has_thread() || _yeet_home_lane->is_current()) {" in cpp
      and "return _total_impl();" in cpp, "")
check("... the home word is the lane the object was CREATED on (nullable), not main",
      "::Yeet::Core::rt::Lane* _yeet_home_lane = ::Yeet::Core::rt::Lane::current();" in cpp, "")
check("... a property read in the body is the call at the site",
      'yeet_run_on(s, ".count", "::Main::Stats", [=](const auto& __yeet_r) { return __yeet_r->count; })' in cpp, cpp[-1500:])
check("... a dead receiver is NullReferenceException on the caller", "found its receiver released" in cpp, "")
check("... --explain-lanes lists the hop sites, trampoline and call site alike",
      "Cross-lane calls from worker bodies: 4" in out and "[::Main::Stats total] from a worker body" in out and "(trampoline)" in out
      and "[::Main::Stats .count]" in out and "(call site)" in out, out[-900:])

ok, cpp, out = run(prog('Stats s = [Stats init];\n'
                        '        Subscription sub = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<s> do:{ Int n = [s total]; }];',
                        classes=STATS))
check("the same send in a subscribeAsync: body compiles — no H5 error (withdrawn, owner 2026-11-15)",
      ok and "a lane never waits" not in out and "s->total()" in cpp, out[-400:])

ok, cpp, out = run(prog('Stats s = [Stats init];\n'
                        '        Subscription sub = [ControlBus subscribeAsync:@(ControlBusPacket)m with:<s> do:{ s.count = 3; }];',
                        classes=STATS))
check("a property WRITE from a cross-lane body is the call too (runs on the home lane; the caller waits)",
      ok and 'yeet_run_on(s, ".count=", "::Main::Stats", [=](const auto& __yeet_r) { __yeet_r->count = ::Yeet::Core::yeet_arg_int((int64_t)3); });' in cpp, out[-400:] + cpp[-600:])   # tranche 2b: a raw property's write goes through its helper

ok, cpp, out = run(prog('DataTree t = [DataTree init]; Stats s = [Stats init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<t, s> async:{ Int n = [t count]; DataTree? c = [t at:"k"]; [t setInt:"n" to:n + [s total]]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;", classes=STATS))
check("a non-void send to a `data` native in a cross-lane body is rt::yeet_run_on at the call site",
      ok and 'yeet_run_on(t, "count", "DataTree", [=](const auto& __yeet_r) { return __yeet_r->count(); })' in cpp, out[-500:])
check("... an object result comes back as a reference (shared_ptr), still homed where it was",
      '::std::shared_ptr<::Yeet::Foundation::Data::DataTree> c = ::Yeet::Core::rt::yeet_run_on(t, "at:"' in cpp, "")
check("a hop's non-trivial argument is evaluated on the CALLER, bound to a local before the post",
      "auto __yeet_a1 = " in cpp and 'yeet_run_on(t, "setInt:to:", "DataTree", [=](const auto& __yeet_r) { __yeet_r->setInt("n", __yeet_a1); })' in cpp, cpp[-1200:])

ok, cpp, out = run(prog('DataTree t = [DataTree init]; Holder h = [Holder init];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<t, h> async:{ DataTree mine = [DataTree init]; [h keep:mine]; [t appendChild:mine]; }];',
                        imports="import Yeet.Foundation.Data: DataTree;",
                        classes="class Holder { DataTree? kept; - (void) keep:(DataTree)d { self.kept = d; } }"))
check("D19: a `data` argument to a serialized class's method is adopted by the receiving lane (inline path and queued path)",
      ok and cpp.count("::Yeet::Core::rt::yeet_adopt_data(d);") == 2, out[-500:] + cpp[-800:])
check("... and a `data` argument to a data native's call is adopted inside the posted body",
      "yeet_adopt_data(mine); __yeet_r->appendChild(mine)" in cpp, cpp[-600:])

ok, cpp, out = run(prog('MutableString ms = [MutableString init]; Label l = [Label initWithText:"x"];\n'
                        '        [ControlBus subscribe:@(ControlBusPacket)m with:<ms, l> async:{ String a = [ms toString]; Int n = [ms length]; String b = [l getText]; }];',
                        imports="import Yeet.Graphics.UI: Label;"))
check("MutableString and the widgets are on the same call path (rt::yeet_run_on reads the home it can see; a widget's is main)",
      ok and 'yeet_run_on(ms, "toString", "MutableString"' in cpp and 'yeet_run_on(ms, "length", "MutableString"' in cpp
      and 'yeet_run_on(l, "getText", "Label"' in cpp, out[-500:] + cpp[-900:])


_old_h6 = os.environ.get("YEET_H6")
os.environ["YEET_H6"] = "error"
ok, cpp, out = run(prog('Socket lis = [Socket listenOnPort:0]; [ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ Int x = 1; }]; Socket c = [lis accept];',
                        imports="import Yeet.Net.Sockets: Socket;"))
if _old_h6 is None: del os.environ["YEET_H6"]
else: os.environ["YEET_H6"] = _old_h6
check("... YEET_H6=error makes it an error for a project that wants it strict, naming the call, the lane and the fix",
      not ok and "[Socket accept] blocks" in out and "HOMELANE H6" in out and "Coordinator unit" in out, out[-500:])

ok, cpp, out = run(prog('Socket lis = [Socket listenOnPort:0]; Socket c = [lis accept];', imports="import Yeet.Net.Sockets: Socket;"), explain=True)
check("a program with no cross-lane body may block on main as it always has (no note)",
      ok and "HOMELANE H6" not in out and "(no cross-lane body in this program, so free)" in out, out[-400:])

# the multiplexed blocking wait: sleepMs: and the console line reads serve the lane
# while they wait, so they are no longer `@blocking` and never H6 sites
ok, cpp, out = run(prog('[ControlBus subscribe:@(ControlBusPacket)m with:<> async:{ Int x = 1; }]; [OS sleepMs:1]; String s = [[Console stdin] readLine];',
                        imports="import Yeet.Foundation.OS: OS;"), explain=True)
check("bundle 4c: `sleepMs:` and the console line reads are not H6 sites (they serve the lane while they wait)",
      ok and "HOMELANE H6" not in out and "Blocking calls on a lane (H6): none." in out, out[-500:])

# the CrossingSet on its own: idempotent close, reasons de-duplicated
cs = CrossingSet()
cs.add_root("A", "r1"); cs.add_root("A", "r1"); cs.add_root("A", "r2")
check("add_root de-duplicates reasons", cs.roots["A"] == ["r1", "r2"])
cs.close({}); cs.close({})
check("close() without declarations keeps the roots and derives nothing", cs.crossing() == {"A"} and not cs.derived)

raise SystemExit(R.finish())
