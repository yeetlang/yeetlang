#!/usr/bin/env python3
"""
manifest_audit.py — differential audit of hand-built manifests vs. what a
Clang-AST generator could derive from the C++ headers. Runs on the current
tree with nothing marked: the manifest says which exported types to look at,
the AST is ground truth.

Buckets, per exported type:
  MATCH       derived selector in manifest routing; returns + param_types agree
  PROP_MATCH  derived niladic getter/field matches a manifest property
  MISMATCH    in manifest routing but returns/param_types differ
  ORPHAN      manifest selector with no derived C++ method, classified:
                sugar   - a same-named C++ method exists but takes a closure/template
                naming  - a same-named C++ method exists; keywords differ (needs YEET_API_AS)
                stale   - no C++ method of that base name at all
  UNDECLARED  public C++ method (not '_'-prefixed, not a property) absent from the manifest

Usage: python3 manifest_audit.py <root> <Module.Namespace|all> [--json out] [--details MOD]
"""
import json, os, sys, subprocess, glob, re

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # platform/transpiler
import platform_dirs  # noqa: E402  — the one list of platform modules (module selection design §3.10)

ROOT = sys.argv[1]
WHICH = sys.argv[2] if len(sys.argv) > 2 else "all"
JSON_OUT = sys.argv[sys.argv.index("--json")+1] if "--json" in sys.argv else None
DETAILS = sys.argv[sys.argv.index("--details")+1] if "--details" in sys.argv else None

MODULES_DIR = os.path.join(ROOT, "platform/modules")
# every PRESENT module (a source audit; module selection design §3.10)
_PRESENT = platform_dirs.present_roots(os.path.join(ROOT, "platform"))
INCLUDE_DIRS = [os.path.join(r, "extern") for r in _PRESENT]
INCLUDE_DIRS += [os.path.join(ROOT, "platform/vendor"), os.path.join(ROOT, "platform/vendor/stb")]

_BASE = {'void':'void','bool':'Bool','_Bool':'Bool','int':'Int','int64_t':'Int','long':'Int',
         'long long':'Int','size_t':'Int','uint64_t':'Int','int32_t':'Int','uint32_t':'Int',
         'unsigned':'Int','unsigned int':'Int','double':'Float','float':'Float'}

def map_type(q):
    if q is None: return None
    t = re.sub(r'\bconst\b','',q).replace('&','').strip()
    t = re.sub(r'\s+',' ',t).lstrip(':')
    if 'basic_string<char' in t or t in ('std::string','string'): return 'String'
    if t in _BASE: return _BASE[t]
    m = re.search(r'shared_ptr<\s*(.+?)\s*>', t)
    if m:
        inner = m.group(1).strip().lstrip(':').split('::')[-1]
        return re.sub(r'Ptr$','',inner) or None
    if 'vector<' in t: return 'Array'
    if any(x in t for x in ('std::any','function<','std::map','unordered','std::set','initializer_list','...','*')):
        return None
    if '<' not in t and '(' not in t:
        name = re.sub(r'Ptr$','', t.split('::')[-1])
        if re.match(r'^[A-Z]\w*$', name): return name
    return None

def ret_of(qt):
    i = qt.find(' (')
    return qt[:i].strip() if i >= 0 else qt.strip()

def snake_to_camel(s):
    if not s: return s or "_"
    parts = s.split('_')
    return parts[0] + ''.join(p[:1].upper()+p[1:] for p in parts[1:] if p)

def derive_selector(name, params):
    if not params: return name
    if len(params) == 1: return name + ":"
    return name + ":" + "".join(snake_to_camel(p[0])+":" for p in params[1:])

def walk_ns(node, segs):
    if not segs: return [node]
    out = []
    for ch in node.get("inner", []):
        if ch.get("kind") == "NamespaceDecl" and ch.get("name") == segs[0]:
            out += walk_ns(ch, segs[1:])
    return out

def run_clang(namespace, main_header):
    inc = []
    for d in INCLUDE_DIRS: inc += ["-I", d]
    cmd = ["clang++","-std=c++17","-x","c++","-ferror-limit=0","-fsyntax-only",
           "-Xclang","-ast-dump=json","-Xclang","-ast-dump-filter="+namespace, *inc, main_header]
    p = subprocess.run(cmd, capture_output=True, text=True)
    raw = p.stdout
    if not raw.strip(): return None, (p.stderr or "")[:160]
    objs, dec, i = [], json.JSONDecoder(), 0
    while i < len(raw):
        while i < len(raw) and raw[i] in ' \n\t\r': i += 1
        if i >= len(raw): break
        try: o, i = dec.raw_decode(raw, i); objs.append(o)
        except Exception: break
    return objs, None

def collect_types(objs, namespace):
    segs = namespace.split("::"); leaf = segs[-1]
    ns_nodes = []
    for o in objs:
        if o.get("kind") != "NamespaceDecl": continue
        if o.get("name") == leaf: ns_nodes.append(o)
        elif o.get("name") == segs[0]: ns_nodes += walk_ns(o, segs[1:])
    types = {}
    for ns in ns_nodes:
        for d in ns.get("inner", []):
            k = d.get("kind")
            if k == "CXXRecordDecl" and d.get("name") and d.get("completeDefinition") and not d.get("isImplicit"):
                methods, fields = [], []
                access = "public" if d.get("tagUsed") == "struct" else "private"
                for m in d.get("inner", []):
                    kk = m.get("kind")
                    if kk == "AccessSpecDecl": access = m.get("access", access); continue
                    if m.get("isImplicit") or access != "public": continue
                    if kk == "CXXConstructorDecl":
                        if m.get("explicitlyDeleted"): continue
                        if not any(c.get("kind")=="ParmVarDecl" for c in m.get("inner",[])):
                            methods.append({"cpp":"<ctor>","selector":"init","returns":d["name"],
                                            "param_types":[],"hard":False})
                        continue
                    if kk == "CXXMethodDecl":
                        nm = m.get("name","")
                        if nm.startswith("operator") or m.get("explicitlyDeleted"): continue
                        qt = (m.get("type") or {}).get("qualType","")
                        params = [(c.get("name"),(c.get("type") or {}).get("qualType"))
                                  for c in m.get("inner",[]) if c.get("kind")=="ParmVarDecl"]
                        pts = [map_type(pt) for (_,pt) in params]
                        rt = map_type(ret_of(qt))
                        methods.append({"cpp":nm,"selector":derive_selector(nm,params),
                                        "returns":rt,"param_types":pts,
                                        "hard": (None in pts)})
                    elif kk == "FieldDecl" and m.get("name"):
                        fields.append(m.get("name"))
                bases = [b.get("type",{}).get("qualType","").split("::")[-1] for b in d.get("bases",[])]
                types[d["name"]] = {"methods":methods,"fields":fields,
                                    "bases":[b for b in bases if b],"cases":[],"kind":"class"}
            elif k == "EnumDecl" and d.get("name"):
                types[d["name"]] = {"methods":[],"fields":[],"bases":[],
                                    "cases":[c.get("name") for c in d.get("inner",[]) if c.get("kind")=="EnumConstantDecl"],
                                    "kind":"enum"}
    return types

def audit_module(dname):
    ext = os.path.join(MODULES_DIR, dname, "extern")
    mf = glob.glob(os.path.join(ext, "manifests", "*.manifest.json"))
    if not mf: return None
    man = json.load(open(mf[0]))
    ns = man.get("path", dname).replace(".", "::")
    header = (man.get("cpp") or {}).get("header")
    main = os.path.join(ext, header) if header else None
    if not main or not os.path.exists(main): return {"module":dname,"error":"no header"}
    objs, err = run_clang(ns, main)
    if not objs: return {"module":dname,"error":"clang: "+(err or "no AST")}
    at_all = collect_types(objs, ns)
    midx = {}
    for r in man.get("routing", []):
        midx.setdefault(r.get("receiver_type"), {})
        for s in r.get("selectors", []): midx[r["receiver_type"]][s["selector"]] = s
    mprops = man.get("properties", {}) or {}
    exports = set(man.get("exports", []))

    res = {"module":dname,"exports":len(exports),
           "MATCH":0,"PROP_MATCH":0,"MISMATCH":0,"UNDECLARED":0,
           "ORPH_sugar":0,"ORPH_naming":0,"ORPH_stale":0,
           "ast_base":0,"ast_cases":0,"unparsed_types":0,
           "mismatch_ex":[],"orphan_ex":[],"undeclared_ex":[]}
    man_sel_total = sum(len(v) for v in midx.values())
    res["manifest_selectors"] = man_sel_total

    for tname in exports:
        at = at_all.get(tname); msel = midx.get(tname, {}); mp = mprops.get(tname, {}) or {}
        if at is None:
            res["unparsed_types"] += 1; continue
        if at["bases"]: res["ast_base"] += 1
        if at["cases"]: res["ast_cases"] += 1
        derived, basenames, satisfied = {}, set(), set()
        for m in at["methods"]:
            if m["cpp"].startswith("_"): continue
            derived[m["selector"]] = m
            basenames.add(m["selector"].split(":")[0]); basenames.add(m["cpp"])
        for sel, m in derived.items():
            me = msel.get(sel)
            if me is not None:
                mret, mpt = me.get("returns"), me.get("param_types")
                if (mret in (None, m["returns"])) and (mpt in (None, m["param_types"])):
                    res["MATCH"] += 1
                else:
                    res["MISMATCH"] += 1
                    if len(res["mismatch_ex"])<8:
                        res["mismatch_ex"].append(f"{tname}.{sel}: man(ret={mret},pt={mpt}) ast(ret={m['returns']},pt={m['param_types']})")
                satisfied.add(sel); continue
            if ":" not in sel:                       # niladic: try accessor / getter forms
                cand = m["cpp"][4:] if m["cpp"].startswith("get_") else sel
                if cand in msel or sel in msel:
                    res["MATCH"] += 1; satisfied.add(cand if cand in msel else sel); continue
                if cand in mp or sel in mp:
                    res["PROP_MATCH"] += 1; continue
            res["UNDECLARED"] += 1
            if len(res["undeclared_ex"])<8:
                res["undeclared_ex"].append(f"{tname}.{m['selector']} (ret {m['returns']})")
        for f in at["fields"]:                        # public fields as accessors
            if f.startswith("_"): continue
            if f in msel and f not in satisfied:
                res["MATCH"] += 1; satisfied.add(f)
            elif f in mp:
                res["PROP_MATCH"] += 1
        for sel in msel:
            if sel in derived or sel in satisfied: continue
            bn = sel.split(":")[0]
            if sel.startswith("init"):
                res["ORPH_sugar"] += 1
            else:
                hard = any(mm["cpp"]==bn and mm["hard"] for mm in at["methods"])
                res["ORPH_sugar" if (bn in basenames and hard) else ("ORPH_naming" if bn in basenames else "ORPH_stale")] += 1
            if len(res["orphan_ex"])<10: res["orphan_ex"].append(f"{tname}.{sel}")
    res["ORPHAN"] = res["ORPH_sugar"]+res["ORPH_naming"]+res["ORPH_stale"]
    return res

def main():
    mods = [os.path.basename(r) for r in _PRESENT]
    if WHICH != "all": mods = [WHICH]
    allres, tot = [], {k:0 for k in ["MATCH","PROP_MATCH","MISMATCH","ORPHAN","ORPH_sugar",
                       "ORPH_naming","ORPH_stale","UNDECLARED","manifest_selectors","ast_base","ast_cases","unparsed_types"]}
    print(f"{'MODULE':30}{'msel':>5}{'MATCH':>6}{'PROP':>5}{'MISM':>5}{'ORPH':>5}{'UNDEC':>6}  orphans(sugar/naming/stale)")
    print("-"*92)
    for d in mods:
        r = audit_module(d)
        if r is None: continue
        allres.append(r)
        if "error" in r:
            print(f"{r['module']:30}{'':>5}{'':>6}{'':>5}{'':>5}{'':>5}{'':>6}  {r['error']}"); continue
        for k in tot: tot[k]+=r.get(k,0)
        print(f"{r['module']:30}{r['manifest_selectors']:5d}{r['MATCH']:6d}{r['PROP_MATCH']:5d}{r['MISMATCH']:5d}{r['ORPHAN']:5d}{r['UNDECLARED']:6d}  {r['ORPH_sugar']}/{r['ORPH_naming']}/{r['ORPH_stale']}")
    print("-"*92)
    print(f"{'TOTAL':30}{tot['manifest_selectors']:5d}{tot['MATCH']:6d}{tot['PROP_MATCH']:5d}{tot['MISMATCH']:5d}{tot['ORPHAN']:5d}{tot['UNDECLARED']:6d}  {tot['ORPH_sugar']}/{tot['ORPH_naming']}/{tot['ORPH_stale']}")
    ms = tot['manifest_selectors'] or 1
    reproduced = tot['MATCH']+tot['PROP_MATCH']
    print(f"\nFidelity: {tot['MATCH']} routing selectors + {tot['PROP_MATCH']} properties derived to MATCH "
          f"({100*tot['MATCH']//ms}% of {ms} routing selectors reproduced exactly).")
    print(f"MISMATCH (selector found, types differ): {tot['MISMATCH']}")
    print(f"ORPHAN manifest selectors with no clean C++ method: {tot['ORPHAN']} "
          f"= sugar/closure {tot['ORPH_sugar']}, needs-AS/naming {tot['ORPH_naming']}, stale {tot['ORPH_stale']}")
    print(f"UNDECLARED public C++ methods (non-'_', non-property): {tot['UNDECLARED']}")
    print(f"AST would restore: base on {tot['ast_base']} types, cases on {tot['ast_cases']} enums (absent today).")
    print(f"Types the manifest exports but the AST pass could not resolve (templates/parse): {tot['unparsed_types']}")
    if DETAILS:
        r = next((x for x in allres if x["module"]==DETAILS), None)
        if r:
            print(f"\n--- {DETAILS} examples ---")
            print("MISMATCH:"); [print("  ",x) for x in r["mismatch_ex"]]
            print("ORPHAN:  "); [print("  ",x) for x in r["orphan_ex"]]
            print("UNDECLARED:"); [print("  ",x) for x in r["undeclared_ex"]]
    if JSON_OUT:
        json.dump(allres, open(JSON_OUT,"w"), indent=1); print(f"\nwrote {JSON_OUT}")

if __name__ == "__main__":
    main()
