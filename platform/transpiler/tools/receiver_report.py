#!/usr/bin/env python3
"""receiver_report.py — measure receiver-type resolution (imports design, step 2-2).

Builds every program under the given paths the way the toolchain builds them —
per project: `yeet test`'s *Tests.yeet together, each target or entry, and every
other file outside src/ on its own; any other directory: each file on its own —
runs the receiver pass on each build, and prints how many sends it resolves, by
kind, and the most common unresolved ones.

--oracle also runs codegen on each build and compares, send by send, the
receiver type the pass found with the type codegen's own inference gives when it
emits that send, and checks that every extension call codegen emits is
attributed to that extension. Exits 1 when they disagree or an extension call
is missed.

Usage (from the repo root):
  python3 platform/transpiler/tools/receiver_report.py [PATH ...] [--oracle] [--list REASON]

PATH defaults to cli, tests, demos, tools, platform/modules, Testing.yeet,
Coverage.yeet and the native lexer / ownership apps. --list prints every
unresolved send with that reason ("receiver type unknown", "no such member",
"unknown type"), or all with "all".
"""

import collections
import contextlib
import io
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_TRANSPILER = os.path.dirname(_HERE)
_PLATFORM = os.path.dirname(_TRANSPILER)
_REPO = os.path.dirname(_PLATFORM)
sys.path.insert(0, _PLATFORM)

from transpiler import migrate, modpaths, qualify, receivers, yeetc   # noqa: E402
from transpiler.registry import Registry                              # noqa: E402
from transpiler.resolver import Resolver, ResolveError                # noqa: E402
from transpiler.import_check import check                             # noqa: E402
from transpiler.bindings import bind_build, extension_issues          # noqa: E402
from transpiler.lexer import Lexer                                    # noqa: E402
from transpiler.parser import Parser                                  # noqa: E402

DEFAULT_PATHS = ["cli", "tests", "demos", "tools", "platform/modules", "platform/Testing.yeet",
                 "platform/Coverage.yeet", "platform/transpiler/yeet_lexer", "platform/transpiler/yeet_parser",
                 "platform/transpiler/yeet_ownership"]


# ── the builds ──────────────────────────────────────────────────────────────

def builds(paths):
    """-> [(project dict, [entry files], testing)] for every build under `paths`."""
    out = []
    for root, files in migrate.plan(paths):
        if root is None:
            for f in files:
                out.append((yeetc._load_project(os.path.dirname(f)), [f], f.endswith("Tests.yeet")))
            continue
        project = yeetc._load_project(root)
        src = os.path.realpath(os.path.join(root, project.get("src") or "src"))
        for group in migrate.build_groups(root, project, src):
            out.append((project, group, all(g.endswith("Tests.yeet") for g in group)))
    return out


def _parse(path):
    with open(path, encoding="utf-8") as f:
        return Parser(Lexer(f.read()).tokenize()).parse()


def resolve(project, entries, testing, reg=None):
    """Resolve, check imports, bind, run the receiver pass and check extension
    imports, as the driver does. -> (build, registry, [problems]); problems
    stop the build."""
    state = {"reg": reg or Registry.for_platform(_PLATFORM), "build": None}
    issues = []

    def discovered(b):
        state["build"] = b
        state["reg"] = state["reg"].with_extern_dirs(b.wad_extern_dirs)

    def chk(fu):
        fu.program.imports, found = check(fu.program.imports, state["reg"], index=state["build"].index)
        issues.extend(found)

    b = Resolver(_parse, chk, on_discovered=discovered,
                 reserved=set(state["reg"].owner)).resolve(list(entries), project, testing=testing)
    if not issues:
        issues = bind_build(b, state["reg"], testing=testing)
    if not issues:
        receivers.resolve_build(b, state["reg"], testing=testing)
        issues = extension_issues(b)
    return b, state["reg"], issues


# ── codegen, as the driver runs it ──────────────────────────────────────────

def run_codegen(build, project, entries, testing):
    from transpiler.codegen import CppCodeGen
    from transpiler.ast_nodes import Program
    merged = build.merged_program(yeetc.topo_sort_declarations)
    cg = CppCodeGen()
    cg.load_wad_externs(getattr(merged, "_wad_extern_dirs", []))
    prog = merged
    if testing:
        imports = [i for i in merged.imports if i.module != modpaths.TESTING]
        decls, imports = yeetc._inject_pure_test_runtime(merged.declarations, imports)
        cg.pure_test_runtime = True
        prog = Program(declarations=yeetc.topo_sort_declarations(decls), imports=imports)
    mods = yeetc._imported_modules(prog.imports)
    decls = prog.declarations
    if any(type(d).__name__ == "ClassDecl" and "Serializable" in (d.protocols or []) for d in decls):
        mods.add("Yeet.Foundation.Data")
    if any(type(d).__name__ == "ClassDecl" and "Reflectable" in (d.protocols or []) for d in decls):
        mods.add("Yeet.Foundation.Reflect")
    cg.imported_modules = mods
    cg.yeet_source_file = os.path.abspath(entries[0])
    cg.headless = testing and "Yeet.Graphics.UI" in mods
    root = project.get("_project_root")
    if project.get("_project_file") and root:
        for k, v in (project.get("payload") or {}).items():
            if k != "assets" and isinstance(v, str):
                cg.build_constants[k] = v
        cg.build_project_root = root
    if root:
        yeetc._embed_payload_assets(cg, os.path.realpath(root))
    with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        cg.generate(prog)


class Oracle:
    """Records, while codegen runs, the receiver type codegen infers for each
    send it emits and the extension each send dispatches to."""

    def __init__(self):
        self.types, self.exts, self._stack = {}, {}, []
        # Sends codegen legitimately rejected (the untyped-`Array` element diagnostic). The cross-check treats them as "not emitted" rather than a crash.
        self.rejected = set()

    @contextlib.contextmanager
    def watching(self):
        from transpiler.codegen import CppCodeGen
        from transpiler.codegen_core import CodeGenError
        from transpiler.ast_nodes import TypeRefExpr, SuperExpr
        o_send, o_dot, o_ext = CppCodeGen.gen_message_send, CppCodeGen.gen_dot_access, CppCodeGen._extension_lookup
        oracle = self

        def note(cg, node, recv):
            if not isinstance(recv, (TypeRefExpr, SuperExpr)):
                try:
                    t = cg._infer_type(recv)
                except Exception:
                    t = None
                oracle.types.setdefault(id(node), set()).add(t)

        def send(cg, msg):
            note(cg, msg, msg.receiver)
            oracle._stack.append(msg)
            try:
                return o_send(cg, msg)
            except CodeGenError as e:
                # Codegen now rejects a send to the value of an untyped-`Array` element
                # (`[[s split:":"] at:0] ...`) — a send the analysis layer
                # reports softly and the receivers fixture marks @unresolved. The oracle
                # cross-checks inference on the sends codegen EMITS, so a rejected send is
                # simply not-emitted (compare() already tolerates that). Record it and
                # return a placeholder so the REST of the program still generates and its
                # extension calls are still attributed — swallowing at cg.generate instead
                # would truncate the build and drop every send after this one. Any other
                # CodeGenError is a real failure and propagates.
                if not getattr(e, "untyped_array_element", False):
                    raise
                oracle.rejected.add(id(msg))
                return "/* untyped-Array element: codegen-rejected (expected) */ nullptr"
            finally:
                oracle._stack.pop()

        def dot(cg, e):
            note(cg, e, e.receiver)
            oracle._stack.append(e)
            try:
                return o_dot(cg, e)
            finally:
                oracle._stack.pop()

        def ext(cg, t, sel, node=None):
            r = o_ext(cg, t, sel, node)
            if r is not None and oracle._stack:
                # a nil-guarded send `[?a sel]` is emitted through a plain send standing in for
                # it (L2 made `a.?sel` that send); the attribution is the original node's
                top = oracle._stack[-1]
                oracle.exts.setdefault(id(getattr(top, "_yeet_origin", top)), set()).add(r)
            return r

        CppCodeGen.gen_message_send, CppCodeGen.gen_dot_access, CppCodeGen._extension_lookup = send, dot, ext
        try:
            yield self
        finally:
            CppCodeGen.gen_message_send, CppCodeGen.gen_dot_access, CppCodeGen._extension_lookup = o_send, o_dot, o_ext

    def compare(self, build, counts, notes):
        """Adds to counts: agree / pass stronger / pass weaker / disagree /
        not emitted (instance sends), ext calls / ext missed / ext pass only.
        An extension call is the attributed one when codegen calls the
        function of that module's extension on that type (step 3-7b)."""
        kinds = {m.name: m.kind for m in build.modules}
        for fu in build.files.values():
            for s in fu.sends:
                where = f"{os.path.relpath(fu.path, _REPO)}:{s.line} {s.recv}.{s.selector}"
                called = self.exts.get(id(s.node))
                is_ext = s.member is not None and s.member.kind == "extension"
                if called:
                    counts["ext calls"] += 1
                    fn = next(iter(called))
                    want = None
                    if is_ext:
                        ns = qualify.namespace(kinds.get(s.member.module, "app"), s.member.module)
                        want = f"::{ns}::__ext_{qualify.yeet_name(s.member.owner)}_"
                    if not is_ext or not fn.startswith(want):
                        counts["ext missed"] += 1
                        notes["ext missed"].append(f"{where}: codegen calls {fn}, pass: {s.member or s.reason}")
                elif is_ext:
                    counts["ext pass only"] += 1
                    notes["ext pass only"].append(where)
                if s.kind != "instance":
                    continue
                seen = self.types.get(id(s.node))
                if seen is None:
                    counts["not emitted"] += 1
                    continue
                if seen == {s.recv}:
                    counts["agree"] += 1
                elif s.recv is not None and seen == {None}:
                    counts["pass stronger"] += 1
                    notes["pass stronger"].append(where)
                elif s.recv is None:
                    counts["pass weaker"] += 1
                    notes["pass weaker"].append(f"{where} (codegen: {sorted(map(str, seen))})")
                else:
                    counts["disagree"] += 1
                    notes["disagree"].append(f"{where} (codegen: {sorted(map(str, seen))})")


# ── report ──────────────────────────────────────────────────────────────────

def measure(paths, oracle=False, out=sys.stdout, list_reason=None):
    """Run the pass (and, with oracle, codegen) over every build under paths.
    -> (Stats, oracle counts, oracle notes, skipped builds)."""
    reg = Registry.for_platform(_PLATFORM)
    stats = receivers.Stats()
    counts, notes = collections.Counter(), collections.defaultdict(list)
    skipped, unresolved, listed = [], collections.Counter(), []
    relevant = built = 0
    for project, entries, testing in builds(paths):
        label = os.path.relpath(entries[0], _REPO) + (f" (+{len(entries) - 1})" if len(entries) > 1 else "")
        try:
            b, _, issues = resolve(project, entries, testing, reg)
        except ResolveError as e:
            skipped.append(f"{label}: {e.message}")
            continue
        except Exception as e:                                        # parse errors
            skipped.append(f"{label}: {str(e).splitlines()[0]}")
            continue
        if issues:
            skipped.append(f"{label}: {issues[0].message}")
            continue
        built += 1
        stats.merge(b.receivers)
        for fu in b.files.values():
            for s in fu.sends:
                if s.member is None:
                    unresolved[(s.reason, s.recv or "?", s.selector)] += 1
                    if s.selector in b.world.ext_selectors:
                        relevant += 1
                    if list_reason in ("all", s.reason):
                        listed.append(f"{os.path.relpath(fu.path, _REPO)}:{s.line} {s.kind} "
                                      f"{s.recv}.{s.selector} [{s.reason}]")
        if oracle:
            o = Oracle()
            try:
                with o.watching():
                    run_codegen(b, project, entries, testing)
            except BaseException as e:                                # CodeGenError, SystemExit
                skipped.append(f"{label}: codegen: {str(e).splitlines()[0] if str(e) else type(e).__name__}")
                continue
            counts["builds compared"] += 1
            o.compare(b, counts, notes)
    pct = 100.0 * stats.resolved / stats.total if stats.total else 100.0
    print(f"builds: {built}   sends: {stats.total}   resolved: {stats.resolved} ({pct:.1f}%)", file=out)
    for kind, (r, u) in sorted(stats.by_kind.items()):
        print(f"  {kind:<9} resolved {r:>6}   unresolved {u:>4}", file=out)
    print("  members: " + ", ".join(f"{k} {n}" for k, n in sorted(stats.members.items(), key=lambda kv: -kv[1])),
          file=out)
    print("  unresolved: " + (", ".join(f"{k} {n}" for k, n in sorted(stats.reasons.items())) or "none"), file=out)
    print(f"  unresolved sends whose selector some extension in their build declares: {relevant}", file=out)
    if unresolved:
        print("  most common unresolved:", file=out)
        for (reason, recv, sel), n in unresolved.most_common(15):
            print(f"    {n:>4}  {recv}.{sel}  [{reason}]", file=out)
    for line in sorted(set(listed)):
        print("    " + line, file=out)
    if skipped:
        print(f"skipped builds: {len(skipped)}", file=out)
        for line in skipped:
            print("    " + line, file=out)
    if oracle:
        print("oracle (pass vs codegen's own inference, instance sends):", file=out)
        for k in ("builds compared", "agree", "pass stronger", "pass weaker", "disagree", "not emitted",
                  "ext calls", "ext missed", "ext pass only"):
            print(f"  {k:<16} {counts.get(k, 0)}", file=out)
        for k in ("ext missed", "disagree", "pass weaker", "ext pass only", "pass stronger"):
            for line in sorted(set(notes[k]))[:40]:
                print(f"    {k}: {line}", file=out)
    return stats, counts, notes, skipped


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    list_reason = None
    if "--list" in argv:
        i = argv.index("--list")
        if i + 1 < len(argv):
            list_reason = argv[i + 1]
            args = [a for a in args if a != list_reason]
    paths = args or [os.path.join(_REPO, p) for p in DEFAULT_PATHS if os.path.exists(os.path.join(_REPO, p))]
    _, counts, _, _ = measure(paths, oracle="--oracle" in argv, list_reason=list_reason)
    return 1 if counts.get("disagree") or counts.get("ext missed") else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
