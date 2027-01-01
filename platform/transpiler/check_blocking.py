#!/usr/bin/env python3
# check_blocking.py — deterministic verifier for the Homelane `/// @blocking` set (HOMELANE design
# §6.4, H6). It replaces the hand "evidence scan + owner approval" with a tool: it parses each native
# module with clang, walks every exported member's intra-module call graph, and reports which members
# reach a blocking primitive — then diffs that against the module manifest's `blocking` flag (the
# flag the build actually uses; derived from the `/// @blocking` header marks at manifest-gen).
#
# Determinism. The verdict is a pure function of (a) the source, (b) the leaf-primitive lists below,
# and (c) the reviewed waiver file. Nothing is guessed at runtime. Perfect detection is undecidable
# (opaque third-party code; a syscall blocks or not by the fd's O_NONBLOCK flag, invisible to static
# analysis), so the tool is deliberately conservative:
#
#   • A member is checked ONLY if the manifest exports it as a selector (internal helpers, the lane
#     runtime, destructors and reactor plumbing are not API and are skipped).
#   • Leaves are split by whether blocking is fd-dependent:
#       - FD_INDEPENDENT (sleep, waitpid, flock, cond_wait, curl_easy_perform …) always park the
#         thread. Reaching one while NOT marked ⇒ a DEFINITIVE missing mark.
#       - FD_DEPENDENT (recv, accept, connect, poll, read …) block only on a blocking fd; a reactor
#         path hits the same call on a non-blocking fd. Reaching one while NOT marked ⇒ INDETERMINATE
#         (a human rules once; usually a waiver "operates on the non-blocking reactor fd").
#   • A marked member that reaches NO visible leaf ⇒ INDETERMINATE ("verify the block isn't in a
#     third-party lib, or the mark is stale") — never an automatic "remove this mark".
#
# So the tool's hard assertions are only CONFIRMED and (fd-independent) MISSING; everything uncertain
# goes to a short INDETERMINATE list a person reviews once, recording the answer in the waiver file.
#
# Usage:
#   python3 check_blocking.py                 # report over the §6.4 modules
#   python3 check_blocking.py --all           # every module that parses
#   python3 check_blocking.py --module OS     # one module
#   python3 check_blocking.py --check         # exit 1 on any DEFINITIVE missing mark (gate mode)
#   python3 check_blocking.py --json
#   YEET_LIBCLANG=/path/to/libclang.so        # override the shared lib
#
# Requires: clang (the one your TSan gate already uses) + the `libclang` python binding
#   (pip install libclang, or the distro python3-clang package).

import os, re, sys, json, glob, argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import platform_dirs  # noqa: E402  — the one list of platform modules (module selection design §3.10)

# ── leaf blocking primitives (THE reviewable lists) ───────────────────────────────────────────────
# A leaf is a libc / std / known-third-party primitive that itself parks the caller. Yeet members
# block by transitively calling one; the call-graph walk finds them, so these lists name only leaves.
FD_INDEPENDENT = {
    "nanosleep": "sleeps", "clock_nanosleep": "sleeps", "usleep": "sleeps", "sleep": "sleeps",
    "sigwait": "waits for a signal", "sigwaitinfo": "waits for a signal",
    "sigtimedwait": "waits for a signal", "sigsuspend": "waits for a signal",
    "waitpid": "waits for a child", "wait4": "waits for a child", "waitid": "waits for a child",
    "pthread_cond_wait": "waits on a condvar", "pthread_cond_timedwait": "waits on a condvar",
    "pthread_join": "joins a thread",
    "curl_easy_perform": "runs a synchronous HTTP transfer (libcurl)",
    "snd_pcm_writei": "blocks until the ALSA ring buffer has room", "snd_pcm_drain": "blocks until playback drains",
}
FD_DEPENDENT = {
    "accept": "waits for a peer (blocking fd)", "accept4": "waits for a peer (blocking fd)",
    "connect": "waits for the connection (blocking fd)",
    "recv": "waits for peer data (blocking fd)", "recvfrom": "waits for peer data (blocking fd)",
    "recvmsg": "waits for peer data (blocking fd)",
    "poll": "waits for fd readiness", "ppoll": "waits for fd readiness",
    "select": "waits for fd readiness", "pselect": "waits for fd readiness",
    "epoll_wait": "waits for fd readiness", "epoll_pwait": "waits for fd readiness",
    "read": "fd-dependent (socket/pipe/stdin block; local file does not)", "pread": "fd-dependent",
    "readv": "fd-dependent", "getline": "stream-dependent (stdin blocks)", "fgets": "stream-dependent",
    "fread": "stream-dependent", "getchar": "stream-dependent",
    "ioctl": "device-dependent", "fcntl": "F_SETLKW blocks; other commands do not",
    "flock": "blocks unless LOCK_NB; LOCK_UN never blocks (flag-dependent)",
    "lockf": "blocks unless F_TLOCK (flag-dependent)",
    "SSL_read": "TLS read — blocks iff the underlying fd is blocking", "SSL_write": "TLS write — fd-dependent",
    "SSL_connect": "TLS handshake (client) — fd-dependent", "SSL_accept": "TLS handshake (server) — fd-dependent",
}
# std:: member waits, matched as (record, method) → fd-independent
BLOCKING_STD_METHODS = {
    ("condition_variable", "wait"): "i", ("condition_variable", "wait_for"): "i",
    ("condition_variable", "wait_until"): "i", ("condition_variable_any", "wait"): "i",
    ("future", "wait"): "i", ("future", "get"): "i", ("shared_future", "wait"): "i",
    ("shared_future", "get"): "i", ("thread", "join"): "i",
}

SCOPE_6_4 = ["Yeet.Core", "Yeet.Foundation.OS", "Yeet.Net.Sockets",
             "Yeet.Net.WebSocket", "Yeet.Net.HTTP", "Yeet.Media.Audio"]


def _load_libclang():
    import clang.cindex as ci
    override = os.environ.get("YEET_LIBCLANG")
    for c in ([override] if override else []) + [
            "/usr/lib/x86_64-linux-gnu/libclang-18.so.1",
            "/usr/lib/x86_64-linux-gnu/libclang-18.so.18",
            "/usr/lib/llvm-18/lib/libclang.so.1"]:
        if c and os.path.exists(c):
            try:
                ci.Config.set_library_file(c); ci.Index.create(); return ci
            except Exception:
                continue
    ci.Index.create(); return ci


def repo_root():
    return os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def extern_dirs(root):
    """Every PRESENT module's extern/: a check of the tree's source, so an excluded
    module is still checked (module selection design §3.10)."""
    return [os.path.join(r, "extern") for r in platform_dirs.present_roots(os.path.join(root, "platform"))]


def module_name(extern_dir):
    return os.path.basename(os.path.dirname(extern_dir))


def _kind(cur):
    # clang can emit a CursorKind newer than the binding's enum (e.g. C++20 concept/requires nodes):
    # accessing .kind then raises ValueError. Treat any such cursor as "not interesting" and skip it.
    try:
        return cur.kind
    except ValueError:
        return None


def qualname(cur):
    parts, c = [], cur
    while c is not None:
        k = _kind(c)
        if k is None or not k.is_declaration():
            break
        if c.spelling:
            parts.append(c.spelling)
        c = c.semantic_parent
    return "::".join(reversed(parts))


def _in_module(cur, extern_dir):
    try:
        f = cur.location.file
        return f is not None and os.path.abspath(f.name).startswith(os.path.abspath(extern_dir) + os.sep)
    except Exception:
        return False


def analyze_module(ci, extern_dir, incs):
    """Return (defs, errors). defs: qualname -> {'fi':set,'fd':set,'calls':set}."""
    args = ["-std=c++20", "-x", "c++"] + incs
    index = ci.Index.create()
    defs, errors = {}, []
    cpps = sorted(glob.glob(os.path.join(extern_dir, "*.cpp"))) or \
        sorted(glob.glob(os.path.join(extern_dir, "*.h")))
    for cpp in cpps:
        try:
            tu = index.parse(cpp, args=args)
        except Exception as e:
            errors.append(f"{os.path.basename(cpp)}: parse failed: {e}"); continue
        fatals = [d for d in tu.diagnostics if d.severity >= ci.Diagnostic.Fatal]
        if fatals:
            errors.append(f"{os.path.basename(cpp)}: {fatals[0].spelling}")
        _walk(ci, tu.cursor, extern_dir, defs)
    return defs, errors


def _walk(ci, cursor, extern_dir, defs):
    CK = ci.CursorKind
    METHODS = {CK.CXX_METHOD, CK.FUNCTION_DECL, CK.CONSTRUCTOR, CK.DESTRUCTOR, CK.FUNCTION_TEMPLATE}
    for cur in cursor.walk_preorder():
        if _kind(cur) not in METHODS or not cur.is_definition() or not _in_module(cur, extern_dir):
            continue
        qn = qualname(cur)
        e = defs.setdefault(qn, {"fi": set(), "fd": set(), "calls": set()})
        for node in cur.walk_preorder():
            if _kind(node) != CK.CALL_EXPR:
                continue
            callee = node.referenced
            name = (callee.spelling if callee else node.spelling) or ""
            if name in FD_INDEPENDENT:
                e["fi"].add(name)
            elif name in FD_DEPENDENT:
                e["fd"].add(name)
            elif callee is not None and callee.semantic_parent is not None:
                key = (callee.semantic_parent.spelling, name)
                if key in BLOCKING_STD_METHODS:
                    e["fi"].add(f"{key[0]}::{name}")
            if callee is not None and _in_module(callee, extern_dir):
                tgt = callee.get_definition() or callee
                e["calls"].add(qualname(tgt))


def close_over(defs):
    """qualname -> (fi set, fd set) over the transitive intra-module call graph."""
    out = {}
    for qn in defs:
        seen, stack, fi, fd = set(), [qn], set(), set()
        while stack:
            c = stack.pop()
            if c in seen:
                continue
            seen.add(c)
            d = defs.get(c)
            if not d:
                continue
            fi |= d["fi"]; fd |= d["fd"]; stack.extend(d["calls"])
        out[qn] = (fi, fd)
    return out


def tail_index(defs):
    """Index defs by the 'Type::method' tail (last two qualname components) and by method name."""
    by_tail, by_method = {}, {}
    for qn in defs:
        comps = qn.split("::")
        if len(comps) >= 2:
            by_tail.setdefault("::".join(comps[-2:]), qn)
        by_method.setdefault(comps[-1], []).append(qn)
    return by_tail, by_method


CALL_METHOD_RE = re.compile(r"->\s*([A-Za-z_]\w*)\s*\(")
CALL_QUAL_RE = re.compile(r"::([A-Za-z_]\w*)::([A-Za-z_]\w*)\s*\(")


def resolve_target(call, receiver_type, by_tail, by_method):
    """Map a manifest `call` string to a def qualname. Returns (qualname|None, 'Type::method')."""
    m = CALL_METHOD_RE.search(call)
    if m:
        tail = f"{receiver_type}::{m.group(1)}"
    else:
        q = CALL_QUAL_RE.search(call)
        tail = f"{q.group(1)}::{q.group(2)}" if q else None
    if not tail:
        return None, None
    if tail in by_tail:
        return by_tail[tail], tail
    method = tail.split("::")[-1]
    cands = by_method.get(method, [])
    return (cands[0] if len(cands) == 1 else None), tail


def iter_selectors(manifest):
    for r in manifest.get("routing", []):
        rtype = r.get("receiver_type", "")
        for s in r.get("selectors", []):
            yield rtype, s.get("selector", ""), s.get("call", ""), bool(s.get("blocking", False))


def load_manifest(extern_dir):
    ms = glob.glob(os.path.join(extern_dir, "manifests", "*.json"))
    if not ms:
        return None
    with open(ms[0]) as f:
        return json.load(f)


def load_waivers(root):
    path = os.path.join(root, "platform", "docs", "blocking-waivers.json")
    if not os.path.exists(path):
        return {}, path
    with open(path) as f:
        data = json.load(f)
    return {w["selector"]: w for w in data.get("waivers", [])}, path


def main():
    ap = argparse.ArgumentParser(description="Verify the @blocking set against the code.")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--module", action="append", default=[])
    ap.add_argument("--check", action="store_true", help="exit 1 on any definitive missing mark")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    ci = _load_libclang()
    root = repo_root()
    all_externs = extern_dirs(root)
    incs = []
    for d in all_externs:
        incs += ["-I", d]

    want = all_externs if args.all else [d for d in all_externs if module_name(d) in SCOPE_6_4]
    if args.module:
        sel = set(args.module) | {m.split(".")[-1] for m in args.module}
        want = [d for d in all_externs if module_name(d).split(".")[-1] in sel or module_name(d) in sel]

    waivers, waiver_path = load_waivers(root)
    confirmed, missing, indet, unresolved, errors, known_gaps = [], [], [], [], [], []

    for d in want:
        mod = module_name(d)
        man = load_manifest(d)
        if not man:
            continue
        defs, errs = analyze_module(ci, d, incs)
        errors += [f"{mod}: {e}" for e in errs]
        verdict = close_over(defs)
        by_tail, by_method = tail_index(defs)

        for rtype, selector, call, marked in iter_selectors(man):
            key = f"{mod}:{rtype}:{selector}"
            w = waivers.get(key)
            if w:
                # 'known-gap' stays visible (a real blocking selector the @blocking mechanism can't
                # reach — default-arg or re-routed; fix is in gen_manifest, not a header mark). All
                # other statuses (not-blocking / blocking-verified) are settled and suppressed.
                if w.get("status") == "known-gap":
                    known_gaps.append((mod, f"{rtype} {selector}", w.get("reason", "")[:60]))
                continue
            qn, tail = resolve_target(call, rtype, by_tail, by_method)
            if qn is None:
                # only report unresolved for marked selectors or those with a method call shape
                if marked:
                    unresolved.append((mod, f"{rtype} {selector}", f"call={call[:40]}"))
                continue
            fi, fd = verdict.get(qn, (set(), set()))
            disp = f"{rtype} {selector}"
            if marked:
                if fi or fd:
                    confirmed.append((mod, disp, ",".join(sorted(fi | fd))))
                else:
                    indet.append((mod, disp, "marked but no primitive visible — verify (3rd-party lib?) or stale"))
            else:
                if fi:
                    missing.append((mod, disp, ",".join(sorted(fi)) + " (fd-independent — always blocks)"))
                elif fd:
                    indet.append((mod, disp, ",".join(sorted(fd)) + " (fd-dependent — blocking fd? else waive)"))

    if args.json:
        print(json.dumps({"confirmed": confirmed, "missing": missing, "indeterminate": indet,
                          "unresolved": unresolved, "known_gaps": known_gaps, "errors": errors}, indent=2))
    else:
        def section(t, rows):
            print(f"\n{t} ({len(rows)})")
            for mod, disp, ev in rows:
                print(f"  {mod:24} {disp:34} {ev}")
        print(f"@blocking verification — {'all modules' if args.all else '§6.4 modules'}")
        section("✅ confirmed (marked blocking, reaches a primitive)", confirmed)
        section("⚠️  MISSING (not marked, reaches an fd-INDEPENDENT primitive — definitive)", missing)
        section("❓ indeterminate (human rules once → waiver)", indet)
        section("⚙️  known gaps (blocking, but @blocking can't reach the selector — fix in gen_manifest)", known_gaps)
        if unresolved:
            section("· unresolved (marked selector; call target not found in AST)", unresolved)
        if errors:
            print(f"\nparse notes ({len(errors)}):")
            for e in errors:
                print(f"  {e}")
        print(f"\nwaivers: {waiver_path} ({len(waivers)} entries)")
        print(f"\nsummary: {len(confirmed)} confirmed, {len(missing)} MISSING, "
              f"{len(indet)} indeterminate, {len(known_gaps)} known-gap, {len(unresolved)} unresolved")

    if args.check and missing:
        print(f"\nFAIL: {len(missing)} selector(s) reach a thread-parking primitive but are not marked @blocking.")
        sys.exit(1)


if __name__ == "__main__":
    main()
