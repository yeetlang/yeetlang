#!/usr/bin/env python3
"""
survey_calls.py — classify every `call` template across all committed manifests,
so B-4 is scoped against reality. Strips a null-guard wrapper first (we've decided
plain), then buckets the underlying call shape. Also tallies as_string/as_double,
constructors-with-args, and type-level base/cases/element_type.

Usage: python3 survey_calls.py <repo_root>
"""
import json, os, re, sys, glob
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # platform/transpiler
import platform_dirs  # noqa: E402  — the one list of platform modules (module selection design §3.10)

ROOT = sys.argv[1]
MAN = [p for r in platform_dirs.present_roots(os.path.join(ROOT, "platform"))
       for p in glob.glob(os.path.join(r, "extern", "manifests", "*.manifest.json"))]

PH = r"\{\d+\}(?:\s*,\s*\{\d+\})*"      # {0}, {1}, ...
RE_ENUM   = re.compile(r"^static_cast<int64_t>\(-?\d+\)$")
RE_MKS    = re.compile(r"^::std::make_shared<[^>]*>\((.*)\)$")
RE_PTR    = re.compile(r"^\{recv\}->(\w+)\((" + PH + r")?\)$")
RE_VAL    = re.compile(r"^\{recv\}\.(\w+)\((" + PH + r")?\)$")
RE_STATIC = re.compile(r"^::[\w:]+\((" + PH + r")?\)$")   # ::NS::Class::m({0}) OR ::ns::free({0})

# null-guard shapes seen in the tree, e.g.:
#   ({recv} ? {recv}->foo({0}) : throw ...), or  {recv} ? X : Y
RE_GUARD = re.compile(r"^\(?\s*\{recv\}\s*\?\s*(?P<body>.+?)\s*:\s*(?P<els>.+?)\s*\)?$")

def strip_guard(c):
    m = RE_GUARD.match(c)
    if not m: return c, False
    return m.group("body").strip(), True

def classify(c):
    if RE_ENUM.match(c):   return "enum"
    m = RE_MKS.match(c)
    if m:                  return "make_shared(noargs)" if m.group(1).strip()=="" else "make_shared(args)"
    if RE_PTR.match(c):    return "ptr_passthrough"
    if RE_VAL.match(c):    return "val_passthrough"
    if RE_STATIC.match(c): return "static_passthrough"
    if "{recv}" in c:      return "recv_as_arg"      # [f sqrt] -> yeet_float_sqrt({recv}) etc.
    return "other"

buckets = Counter()
guarded_n = 0
total = 0
examples = defaultdict(list)
recvarg_shapes = Counter()
as_fields = Counter()
type_fields = Counter()
per_module = defaultdict(Counter)

for mf in MAN:
    man = json.load(open(mf))
    mod = man.get("module","?")
    for t,info in (man.get("types") or {}).items():
        for k in ("base","cases","element_type"):
            if k in info: type_fields[k]+=1
    for route in man.get("routing", []):
        for sel in route.get("selectors", []):
            call = sel.get("call")
            for k in ("as_string","as_double"):
                if k in sel: as_fields[k]+=1
            if call is None:
                buckets["<no call>"]+=1; total+=1; per_module[mod]["<no call>"]+=1
                continue
            total += 1
            inner, g = strip_guard(call)
            if g: guarded_n += 1
            b = classify(inner)
            buckets[b]+=1
            per_module[mod][b]+=1
            if b in ("recv_as_arg","other","make_shared(args)") and len(examples[b])<25:
                examples[b].append((mod, sel.get("selector"), call))
            if b == "recv_as_arg":
                # normalize to a shape signature: replace identifiers/numbers
                shape = re.sub(r"\{recv\}","R", inner)
                shape = re.sub(r"\{\d+\}","A", shape)
                recvarg_shapes[re.sub(r"[A-Za-z_][\w:]*","f", shape)] += 1

print(f"manifests: {len(MAN)}   total selectors: {total}   (guarded: {guarded_n})\n")
print("=== call-shape buckets ===")
for b,n in buckets.most_common():
    print(f"  {n:5d}  {100*n/total:5.1f}%  {b}")
print(f"\n  generator-ready today (enum/ptr/val/static/make_shared noargs/properties-not-counted): "
      f"{sum(buckets[x] for x in ('enum','ptr_passthrough','val_passthrough','static_passthrough','make_shared(noargs)'))}")

print("\n=== recv_as_arg shape signatures (f=identifier, R={recv}, A=arg) ===")
for s,n in recvarg_shapes.most_common():
    print(f"  {n:4d}  {s}")

print("\n=== extra fields ===")
print("  selector as_string/as_double:", dict(as_fields))
print("  type base/cases/element_type:", dict(type_fields))

for b in ("recv_as_arg","make_shared(args)","other"):
    if examples[b]:
        print(f"\n=== examples: {b} ===")
        for mod,sel,call in examples[b]:
            print(f"  [{mod}] {sel}\n        {call}")

print("\n=== per-module non-trivial counts (recv_as_arg + other + make_shared(args)) ===")
rows=[]
for mod,c in per_module.items():
    hard = c["recv_as_arg"]+c["other"]+c["make_shared(args)"]
    tot = sum(c.values())
    rows.append((hard, tot, mod))
for hard,tot,mod in sorted(rows, reverse=True):
    if hard: print(f"  {hard:4d}/{tot:<4d}  {mod}")
