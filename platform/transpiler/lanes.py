"""
lanes.py — the crossing set: which user classes are reached from more than one lane
.

Yeet compiles a program to one C++ unit, so the compiler sees every cross-lane capture in it
and can say, per class, whether any instance ever leaves its home lane. The set is a fact of
the PROGRAM, not of the class (C4): a library class used by one program on main only and by
another from a worker is plain in the first and crossing in the second.

    C1 — Roots.    A class is lane-crossing if an instance of it is captured into a cross-lane
                   closure (`with:<x>` into a `background` slot; `self as x`), or is passed as an
                   argument to a send on a captured object inside such a body (the object the
                   body hands to the other lane crosses too).
    C2 — Closure.  A class is lane-crossing if it is the declared type of a property, the return
                   type of a method, or the parent of a lane-crossing class — the types a worker
                   can reach by asking a crossing object. (`[stats owner]` from a worker yields an
                   `Owner` the worker will then call; `Owner` must carry the machinery or the next
                   line is  again.) A collection type contributes its element type.
    C3 — EVERY user class whose bases are user
                   classes carries the machinery (home word, trampolines) — not only the
                   lane-crossing ones; the `serialized` keyword is gone. The crossing set is
                   still computed and REPORTED (`yeet build --explain-lanes`): it tells the
                   programmer which classes actually cross, and the capture check records its
                   roots here. A program that provably has one thread (no bus, no reactor) gets
                   direct calls (codegen._program_single_threaded), so the machinery costs nothing
                   where it cannot be used.

The roots are collected by codegen as it lowers each cross-lane closure (the capture check,
codegen._check_cross_lane_captures, is where captured names already have types); the closure is
computed once the program's classes are all known (CppCodeGen.generate → CrossingSet.close).
Bundle 5 may move the root collection to a pre-pass over receivers.py's scope walk when the set
has to precede class emission.
"""

from collections import OrderedDict


class CrossingSet:
    """The lane-crossing classes of one program, each with the reasons it crosses."""

    def __init__(self):
        self.roots = OrderedDict()      # class -> [reason, ...]  (C1)
        self.derived = OrderedDict()    # class -> [reason, ...]  (C2)
        self._closed = False

    # ── C1 ─────────────────────────────────────────────────────────────────────
    def add_root(self, cls, reason):
        if not cls:
            return
        self.roots.setdefault(cls, [])
        if reason not in self.roots[cls]:
            self.roots[cls].append(reason)
        self._closed = False

    # ── C2 ─────────────────────────────────────────────────────────────────────
    def close(self, classes):
        """Close the roots over property types, method return types and parents, restricted to
        the program's own classes (`classes`: name -> ClassDecl). Natives have kinds, not
        membership (§6); values are copied. Idempotent."""
        self.derived = OrderedDict()
        seen = set(self.roots)
        work = list(self.roots)
        while work:
            cls = work.pop(0)
            decl = classes.get(cls)
            if decl is None:
                continue
            for other, why in self._reachable_from(decl, classes):
                if other in self.roots:
                    continue                      # a root already; its own reasons say why
                if other in seen:
                    if why not in self.derived.setdefault(other, []):
                        self.derived[other].append(why)       # one more way to reach it
                    continue
                seen.add(other)
                self.derived.setdefault(other, []).append(why)
                work.append(other)
        self._closed = True

    @staticmethod
    def _members(decl):
        out = []
        for m in getattr(decl, "members", []) or []:
            if type(m).__name__ == "VisibilityBlock":
                out.extend(getattr(m, "members", []) or [])
            else:
                out.append(m)
        return out

    @staticmethod
    def _type_names(ann):
        """The user-class names a type annotation can yield: the type itself, or a collection's
        element type (`Array#Owner` hands out Owners)."""
        if ann is None:
            return []
        names = []
        base = (getattr(ann, "name", "") or "").rstrip("?")
        elem = getattr(ann, "element_type", "") or ""
        if base in ("Array", "Set", "Map"):
            if elem:
                names.append(elem.rstrip("?"))
        elif "#" in base:
            names.append(base.split("#")[-1])
        elif base:
            names.append(base)
        return names

    def _reachable_from(self, decl, classes):
        cls = decl.name
        parent = getattr(decl, "superclass", None)
        if parent and parent in classes:
            yield parent, f"it is the parent of {cls} (which crosses)"
        for m in self._members(decl):
            k = type(m).__name__
            if k in ("PropertyDecl", "ComputedPropertyDecl"):
                for t in self._type_names(getattr(m, "type_annotation", None)):
                    if t in classes and t != cls:
                        yield t, f"it is the type of {cls}.{m.name} (and {cls} crosses)"
            elif k == "MethodDecl":
                rt = getattr(m, "return_type", None)
                for t in self._type_names(rt):
                    if t in classes and t != cls:
                        sel = _method_selector(m)
                        yield t, f"it is returned by [{cls} {sel}] (and {cls} crosses)"

    # ── the answer ─────────────────────────────────────────────────────────────
    def crossing(self):
        return set(self.roots) | set(self.derived)

    def is_crossing(self, cls):
        return cls in self.roots or cls in self.derived

    def explain(self, program_name=None):
        """The `--explain-lanes` report: every crossing class and why, roots first."""
        lines = []
        title = "Lane-crossing classes" + (f" of {program_name}" if program_name else "")
        if not self.roots and not self.derived:
            lines.append(f"{title}: none — every object stays on the lane that created it; no class carries "
                         f"the home-lane machinery (C3).")
            return "\n".join(lines)
        n = len(self.roots) + len(self.derived)
        lines.append(f"{title}: {n} ({len(self.roots)} root{'s' if len(self.roots) != 1 else ''}, "
                     f"{len(self.derived)} reached from them)")
        for cls, reasons in self.roots.items():
            lines.append(f"  {cls}  (C1)")
            for r in reasons:
                lines.append(f"      - {r}")
        for cls, reasons in self.derived.items():
            lines.append(f"  {cls}  (C2)")
            for r in reasons:
                lines.append(f"      - {r}")
        return "\n".join(lines)


def _method_selector(m):
    parts = list(getattr(m, "selector_parts", None) or [])
    if not parts:
        return getattr(m, "name", None) or "?"
    if getattr(m, "params", None):
        return ":".join(parts) + ":"
    return parts[0]
