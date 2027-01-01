"""Pure ownership (ARC) analysis for the Yeet transpiler.

Extracted from ``CppCodeGen`` (adversarial handoff §4.1): the strong-reference
graph build, the iterative Tarjan SCC, the cycle-break tiers and the legacy
untyped-collection heuristic, as a free function with no ``self`` — pure data in,
pure data out — so the algorithm can be unit-tested on hand-built graphs instead
of only through whole compiles. ``CppCodeGen._analyse_ownership_python`` is now a
thin adapter that collects the inputs from the AST, calls :func:`analyse`, and
stores the results on itself for codegen and diagnostics.

Determinism is a hard requirement: the generated C++ must be byte-stable and the
native port (``yeet_ownership/src/Own.yeet``) must stay in step. Every traversal
is explicitly ordered — ``sorted(user_classes)``, ``sorted(adj[w])``,
``sorted(breakable, key=…)`` — so the only order carried in from the caller is
the declaration/member order of the two inputs, which is part of the contract
(handoff §4.2):

* ``class_props`` — ``{class_name: [(prop, type, is_const, is_coll, elem), …]}``
  in **declaration order**, each class's properties in **member order**. This
  fixes the edge list order, and hence the order in which Step 6's heuristic
  notes are emitted; the native port mirrors that order.
* ``explicit`` — ``{"Class.prop": "weak" | "strong"}`` in the order the
  annotations were collected (member order), so that if one property is named in
  both a ``weak { }`` and a ``strong { }`` block, the block that comes **later**
  wins identically on both backends.

Pass ordinary dicts (Python ≥ 3.7 preserves insertion order); the native port's
map must reproduce the same order. ``is_const`` is ``"const"``, ``"readonly"`` or
``False`` — a *truthy* tri-state, not a plain bool, and the code below is careful
to treat ``"readonly"`` as const (the one divergence that shipped before the
handoff: the Python path once dropped ``readonly`` owners from Tier 2).
"""

from dataclasses import dataclass, field
from typing import Dict, List


@dataclass
class OwnershipResult:
    """The pure analysis output. The adapter copies these straight onto the
    ``CppCodeGen`` instance (``_ownership``, ``_ownership_reasons``,
    ``_ownership_notes``, ``_unresolved_cycles``, ``_ref_edges``)."""
    ownership: Dict[str, str] = field(default_factory=dict)   # "Class.prop" -> "weak" | "strong"
    reasons: Dict[str, str] = field(default_factory=dict)     # "Class.prop" -> human reason
    notes: List[str] = field(default_factory=list)            # compiler notes, in emission order
    unresolved: List[dict] = field(default_factory=list)      # [{"nodes": [...], "label": str}]
    ref_edges: List[dict] = field(default_factory=list)       # snapshot for --cycle-report


class _Edge:
    __slots__ = ("src", "dst", "prop", "is_const", "kind", "key")

    def __init__(self, src, dst, prop, is_const, kind):
        self.src = src
        self.dst = dst
        self.prop = prop
        self.is_const = is_const
        self.kind = kind          # 'scalar' | 'collection'
        self.key = f"{src}.{prop}"


def analyse(class_props: Dict[str, List], explicit: Dict[str, str]) -> OwnershipResult:
    """Decide which inter-class references become ``weak_ptr`` vs ``shared_ptr``.

    Resolution order (highest priority first):
      1. Explicit ``weak { }`` / ``strong { }`` annotations → always honoured
      2. Tier 1 auto-inference: collection asymmetry (no user message)
      3. Tier 2 auto-inference: const/mutable asymmetry (compiler note emitted)
      4. Tier 3: ambiguous mutual reference → warning, leave both strong

    Non-mutual references are always strong (no cycle possible). The result is
    leak-safe by default: when it cannot infer a direction it leaves both edges
    strong and records an unresolved cycle rather than risk a use-after-free.
    """
    result = OwnershipResult()

    # --- Step 3: build the strong-reference graph --------------------------
    # Nodes = user classes. Directed edges = strong references that could
    # take part in a retain cycle:
    #   * scalar       A.p : B        -> edge A -> B  (kind 'scalar')
    #   * typed coll.  A.p : Array#B -> edge A -> B  (kind 'collection', owning)
    # Untyped collections (Array with no element type) carry no precise edge;
    # they are handled by the legacy heuristic in Step 6. Typing a collection
    # is the opt-in to exact analysis (ARC_PRECISION_ANALYSIS.md §6).
    user_classes = set(class_props.keys())

    edges: List[_Edge] = []
    has_bare_collection: Dict[str, bool] = {}
    for class_a, props_a in class_props.items():
        bare = False
        for (prop_name, type_name, is_const, is_coll, elem) in props_a:
            if is_coll:
                if elem and elem in user_classes:
                    # Typed collection of a user class -> precise owning edge.
                    edges.append(_Edge(class_a, elem, prop_name, is_const, "collection"))
                elif not elem:
                    # Untyped Array/Set -> imprecise; see Step 6.
                    bare = True
                # Typed collection of a non-user type (e.g. Array#String) is
                # deliberately ignored — that is the precision fix for the old
                # "has any collection" false positive.
            elif type_name in user_classes:
                edges.append(_Edge(class_a, type_name, prop_name, is_const, "scalar"))
        has_bare_collection[class_a] = bare

    adj: Dict[str, set] = {c: set() for c in user_classes}
    for e in edges:
        adj[e.src].add(e.dst)

    # Snapshot edges for --cycle-report (decisions are filled in below).
    result.ref_edges = [
        {"key": e.key, "src": e.src, "dst": e.dst, "prop": e.prop,
         "kind": e.kind, "is_const": e.is_const}
        for e in edges
    ]

    # --- Step 4: Tarjan strongly-connected components (iterative) ----------
    # An SCC of size >= 2 is a cycle; a size-1 SCC is a cycle only via a
    # self-loop (handled in Step 5).
    counter = [0]
    index: Dict[str, int] = {}
    lowlink: Dict[str, int] = {}
    on_stack: Dict[str, bool] = {}
    tstack: List[str] = []
    sccs: List[List[str]] = []

    for root in sorted(user_classes):
        if root in index:
            continue
        work = [(root, iter(sorted(adj[root])))]
        index[root] = lowlink[root] = counter[0]
        counter[0] += 1
        tstack.append(root)
        on_stack[root] = True
        while work:
            node, it = work[-1]
            pushed = False
            for w in it:
                if w not in index:
                    index[w] = lowlink[w] = counter[0]
                    counter[0] += 1
                    tstack.append(w)
                    on_stack[w] = True
                    work.append((w, iter(sorted(adj[w]))))
                    pushed = True
                    break
                elif on_stack.get(w):
                    lowlink[node] = min(lowlink[node], index[w])
            if pushed:
                continue
            if lowlink[node] == index[node]:
                comp = []
                while True:
                    m = tstack.pop()
                    on_stack[m] = False
                    comp.append(m)
                    if m == node:
                        break
                sccs.append(comp)
            work.pop()
            if work:
                parent = work[-1][0]
                lowlink[parent] = min(lowlink[parent], lowlink[node])

    # --- Step 5: break each cyclic SCC at exactly one scalar edge ----------
    # Only scalar edges are weakenable: weakening a collection property has no
    # codegen effect today (an untyped collection is a std::vector<Value> and a
    # typed one a std::vector<shared_ptr<T>>; neither has a weak element form),
    # so the break edge must be scalar to actually take effect.
    def _intra(nodes, kind=None, const=None):
        # e.is_const is "const", "readonly" or False (see _collect_props), so the
        # const filter must compare truthiness: `e.is_const != True` is true for
        # "readonly" and silently dropped every readonly owner from Tier 2 on the
        # Python path while the native port (Bool isConst) kept it — the one
        # diff_ownership mismatch on OwnershipTests.yeet (Department/Manager).
        out = []
        for e in edges:
            if e.src in nodes and e.dst in nodes:
                if kind is not None and e.kind != kind:
                    continue
                if const is not None and bool(e.is_const) != const:
                    continue
                out.append(e)
        return out

    for comp in sccs:
        comp_set = set(comp)
        scalars = _intra(comp_set, kind="scalar")

        if len(comp) == 1:
            node = comp[0]
            self_scalars = [e for e in scalars if e.src == node and e.dst == node]
            # A lone self-reference (e.g. list 'next') is a spine, not a retain
            # cycle to break. Require >= 2 distinct self-refs to act.
            if len(self_scalars) < 2:
                continue
            candidates = self_scalars
            # Two references to the class's own type are a tree's children
            # (left/right) as often as a list's prev/next, and the types cannot
            # tell them apart. An author who marks every one of them
            # `strong { }` has said which it is: nothing to report (audit
            #  it used to warn "no weakenable
            # reference", so a correct binary tree could not be silenced).
            if all(explicit.get(e.key) == "strong" for e in candidates):
                continue
        else:
            candidates = scalars

        # An explicit weak edge inside the SCC is the designer's chosen break.
        if any(explicit.get(e.key) == "weak" for e in candidates):
            continue

        breakable = [e for e in candidates
                     if not e.is_const and explicit.get(e.key) != "strong"]

        cycle_names = ", ".join(sorted(comp_set))

        if not breakable:
            # Every cyclic edge is const, collection, or pinned strong — nothing
            # safe to weaken. Leak-safe; record for the aggregated report.
            result.unresolved.append({
                "nodes": sorted(comp_set),
                "label": (f"cycle among [{cycle_names}] — no weakenable reference "
                          f"(all edges are const, collection, or pinned strong)"),
            })
            continue

        has_coll_owner = bool(_intra(comp_set, kind="collection"))
        has_const_owner = bool(_intra(comp_set, kind="scalar", const=True))

        if has_coll_owner or has_const_owner:
            # Tier 1 (collection owner) / Tier 2 (const owner) signal present:
            # the non-const scalar edges are back-references. Break exactly one.
            break_edge = sorted(breakable, key=lambda e: e.key)[0]
            result.ownership[break_edge.key] = "weak"
            if len(comp) >= 3:
                # Transitive cycle — new and non-obvious, so always surface it.
                result.reasons[break_edge.key] = (
                    f"tier1/2: broke cycle [{cycle_names}]")
                result.notes.append(
                    f"note: auto-weakened '{break_edge.key}' to break reference "
                    f"cycle among [{cycle_names}]. "
                    f"Use 'weak {{ }}' / 'strong {{ }}' to choose a different edge."
                )
            elif has_const_owner and not has_coll_owner:
                # Tier 2 const asymmetry — preserve the historical note.
                const_owner = sorted(_intra(comp_set, kind="scalar", const=True),
                                     key=lambda e: e.key)[0]
                _kw = const_owner.is_const if isinstance(const_owner.is_const, str) else "const"
                result.reasons[break_edge.key] = (
                    f"tier2: '{const_owner.key}' is {_kw} owner")
                result.notes.append(
                    f"note: auto-weakened '{break_edge.key}' "
                    f"('{const_owner.key}' is {_kw} — inferred owner). "
                    f"Use 'weak {{ }}' or 'strong {{ }}' to override."
                )
            else:
                # Tier 1 collection asymmetry. Previously silent; surfaced now
                # so the heuristic is auditable (ARC_CYCLE_HANDOFF Gap B/C).
                # This break is exact: the container's typed collection element
                # matches the back-referenced class.
                coll_owner = sorted(_intra(comp_set, kind="collection"),
                                    key=lambda e: e.key)[0]
                result.reasons[break_edge.key] = (
                    f"tier1: '{coll_owner.src}' owns collection of '{coll_owner.dst}'")
                result.notes.append(
                    f"note: auto-weakened '{break_edge.key}' "
                    f"('{coll_owner.src}' owns a collection of '{coll_owner.dst}' "
                    f"— inferred back-reference). "
                    f"Use 'weak {{ }}' or 'strong {{ }}' to override."
                )
        else:
            # Tier 3 — fully ambiguous (all back-refs look alike). Leak-safe;
            # record the whole cycle once for the aggregated report.
            if len(comp) > 1:
                label = (f"cycle among [{cycle_names}] — could not infer which "
                         f"edge to weaken")
            else:
                keys = " and ".join(repr(e.key)
                                    for e in sorted(candidates, key=lambda e: e.key))
                label = (f"{keys} both refer to their own class '{comp[0]}' — if they can "
                         f"point back at each other (prev/next), mark the back-reference "
                         f"'weak {{ }}'; if they are children (a tree's left/right), "
                         f"mark them 'strong {{ }}'")
            result.unresolved.append({
                "nodes": sorted(comp_set),
                "label": label,
            })

    # --- Step 6: legacy untyped-collection fallback ------------------------
    # For a scalar A.p : B where B owns an *untyped* collection, treat A.p as a
    # back-reference and weaken it (the historical "has any collection" rule).
    # This remains a heuristic — we cannot confirm the collection holds A — so:
    #   * skip it when A.p is const, since a const reference is its own evidence
    #     that A owns B (ARC_CYCLE_HANDOFF Gap B, item 2 — reduce false positives);
    #   * skip it when the user pinned the edge or the SCC pass already decided it;
    #   * emit a note so the inference is visible and points at the precise fix
    #     (type the collection as Array<...>), per Gap B item 3.
    # Typed collections never reach here, which removes the old false positive.
    #   * skip a self-loop (A.p -> A). The evidence "dst owns things" is symmetric
    #     when src and dst are the same class, so it says nothing about direction;
    #     Step 5 already ruled a lone self-reference a spine. Without this guard
    #     `class Node { Node? next; Array payload; }` had `next` weakened and every
    #     node past the head freed on the spot (adversarial
    #     follow-up; mirrored in yeet_ownership/src/Own.yeet step6).
    for e in edges:
        if e.kind != "scalar":
            continue
        if e.is_const:
            continue
        if e.src == e.dst:
            continue
        if not has_bare_collection.get(e.dst):
            continue
        if e.key in result.ownership or explicit.get(e.key) == "strong":
            continue
        result.ownership[e.key] = "weak"
        result.reasons[e.key] = (
            f"tier1 (heuristic): '{e.dst}' holds an untyped collection")
        result.notes.append(
            f"note: auto-weakened '{e.key}' (heuristic: '{e.dst}' holds an "
            f"untyped collection assumed to own '{e.src}'). "
            f"Type the collection as 'Array#{e.src}' for exact analysis, or use "
            f"'weak {{ }}' / 'strong {{ }}' to override."
        )

    # Explicit annotations are always authoritative — apply them last.
    for k, v in explicit.items():
        result.ownership[k] = v
        result.reasons[k] = f"explicit {v} {{ }}"

    return result
