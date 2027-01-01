"""
yeet_doc.py — `yeet doc` driver pass.

go-doc-style API documentation: text (default) or --markdown / --json to stdout
or a file. Declaration structure comes from the real AST; doc text comes from the
shared trivia primitive (yeet_trivia) — no new lexer work.

Plan: docs/yeet_doc_implementation_plan_v0_2.md.
Markers: docs/yeet_structured_comments_convention_v0_1.md (exactly `///` == doc).
"""
from __future__ import annotations
from dataclasses import dataclass, field
from typing import List, Optional
import glob
import json
import os
import sys

try:                                   # match yeetc.py's dual-import convention
    from transpiler.lexer import Lexer
    from transpiler.parser import Parser
    from transpiler import ast_nodes as ast
    from transpiler.yeet_trivia import tokenize_with_trivia, leading_comments_of, Comment
except ImportError:
    from lexer import Lexer
    from parser import Parser
    import ast_nodes as ast
    from yeet_trivia import tokenize_with_trivia, leading_comments_of, Comment


# --------------------------------------------------------------------------
# Model
# --------------------------------------------------------------------------
@dataclass
class DocUnit:
    kind: str                       # class | protocol | enum | extend | method | init | property | computed | case
    name: str
    signature: str
    doc: str = ""
    visibility: str = "public"
    members: List["DocUnit"] = field(default_factory=list)


# --------------------------------------------------------------------------
# CLI (registered from yeetc.py, mirroring add_fmt_subparser / cmd_fmt)
# --------------------------------------------------------------------------
def add_doc_subparser(sub):
    p = sub.add_parser("doc", help="Generate API docs from source")
    p.add_argument("input", nargs="?", default="src",
                   help="A .yeet file or a directory (default: src)")
    p.add_argument("--markdown", action="store_true", help="Markdown instead of plain text")
    p.add_argument("--private", action="store_true", help="Include non-public members")
    p.add_argument("--json", action="store_true", help="Machine-readable units")
    p.add_argument("-o", "--output", default=None, help="Output file (default: stdout)")


def cmd_doc(args) -> int:
    inp = args.input
    if os.path.isdir(inp):
        files = sorted(glob.glob(os.path.join(inp, "**", "*.yeet"), recursive=True))
    elif inp.endswith(".yeet"):
        files = [inp]
    else:
        sys.stderr.write(f"yeet doc: {inp}: not a .yeet file or directory\n")
        return 2

    units: List[DocUnit] = []
    for f in files:
        try:
            src = open(f, encoding="utf-8").read()
            comments = tokenize_with_trivia(src).comments
            prog = Parser(Lexer(src).tokenize()).parse()
        except Exception as e:                       # lex/parse failure: non-destructive
            sys.stderr.write(f"yeet doc: {f}: {e}\n")
            return 2
        for decl in prog.declarations:
            if _documentable(decl):
                units.append(_build_unit(decl, comments, args.private))

    out = _render(units, markdown=args.markdown, as_json=args.json)
    if args.output:
        open(args.output, "w", encoding="utf-8").write(out)
    else:
        sys.stdout.write(out)
    return 0


# --------------------------------------------------------------------------
# Core
# --------------------------------------------------------------------------
def _documentable(decl) -> bool:
    return isinstance(decl, (ast.ClassDecl, ast.ProtocolDecl, ast.EnumDecl, ast.ExtendDecl))


def _doc_of(node, comments: List[Comment]) -> str:
    """The contiguous `///` run directly above `node`, markers stripped. A bare
    `///` becomes a blank line (paragraph break). Non-doc comments in the run
    (plain `//`, `////` banners) are dropped."""
    run = [c for c in leading_comments_of(comments, getattr(node, "line", 0)) if c.is_doc]
    lines = []
    for c in run:
        body = c.text[3:]                 # drop exactly the three slashes
        if body.startswith(" "):
            body = body[1:]
        lines.append(body.rstrip())
    return "\n".join(lines).strip("\n")


def _render_type(t) -> str:
    """TypeAnnotation -> text. fmt reflows tokens and has no AST type-renderer to
    share, so this is doc's own (no duplication). Handles plain, nullable `?`,
    typed collections `Array#T`, and `(T Do)` block types."""
    if t is None:
        return ""
    name = getattr(t, "name", "") or ""
    if getattr(t, "is_do", False):
        base = f"({getattr(t, 'element_type', '')} Do)".strip()
    elif getattr(t, "element_type", ""):
        base = f"{name}#{t.element_type}"
    else:
        base = name
    if getattr(t, "nullable", False):
        base += "?"
    return base


def _render_selector(selector_parts, params) -> str:
    if not params:
        return selector_parts[0] if selector_parts else ""
    segs = []
    for i, p in enumerate(params):
        kw = selector_parts[i] if i < len(selector_parts) else (p.keyword or "")
        segs.append(f"{kw}:({_render_type(p.type_annotation)}){p.name}")
    return " ".join(segs)


def _method_sig(m) -> str:
    prefix = "+ " if getattr(m, "is_class_method", False) else "- "
    return f"{prefix}({_render_type(m.return_type)}) {_render_selector(m.selector_parts, m.params)}"


def _init_sig(m) -> str:
    return f"- {_render_selector(m.selector_parts, m.params)}"


def _property_sig(p) -> str:
    mods = []
    if getattr(p, "is_const", False):
        mods.append("const")
    if getattr(p, "is_readonly", False):
        mods.append("readonly")
    lead = (" ".join(mods) + " ") if mods else ""
    return f"{lead}{_render_type(p.type_annotation)} {p.name}"


def _case_sig(c) -> str:
    if getattr(c, "associated_values", None):
        inner = ", ".join(_render_type(av.type_annotation) for av in c.associated_values)
        return f"{c.name}({inner})"
    return c.name


def _flatten_members(members, inherited="public"):
    """Yield (node, visibility) pairs, recursing VisibilityBlock / weak / strong
    blocks. A method's own .visibility wins; a property inherits the block it is in."""
    for m in members:
        if isinstance(m, ast.VisibilityBlock):
            yield from _flatten_members(m.members, m.visibility)
        elif isinstance(m, (ast.WeakBlock, ast.StrongBlock)):
            yield from _flatten_members(m.members, inherited)
        else:
            vis = getattr(m, "visibility", None) or inherited
            yield (m, vis)


def _member_unit(node, vis, comments) -> Optional[DocUnit]:
    doc = _doc_of(node, comments)
    if isinstance(node, ast.MethodDecl):
        return DocUnit("method", _render_selector(node.selector_parts, node.params),
                       _method_sig(node), doc, vis)
    if isinstance(node, ast.InitDecl):
        return DocUnit("init", _render_selector(node.selector_parts, node.params),
                       _init_sig(node), doc, vis)
    if isinstance(node, ast.PropertyDecl):
        return DocUnit("property", node.name, _property_sig(node), doc, vis)
    if isinstance(node, ast.ComputedPropertyDecl):
        return DocUnit("computed", node.name,
                       f"computed {node.name}: {_render_type(node.type_annotation)}", doc, vis)
    return None


def _build_unit(decl, comments, include_private) -> DocUnit:
    doc = _doc_of(decl, comments)
    kept = lambda v: include_private or v == "public"

    if isinstance(decl, ast.ClassDecl):
        sig = f"class {decl.name}"
        if decl.superclass:
            sig += f" : {decl.superclass}"
        if decl.protocols:
            sig += f" <{', '.join(decl.protocols)}>"
        unit = DocUnit("class", decl.name, sig, doc)
        for node, vis in _flatten_members(decl.members):
            if not kept(vis):
                continue
            mu = _member_unit(node, vis, comments)
            if mu:
                unit.members.append(mu)
        return unit

    if isinstance(decl, ast.ProtocolDecl):
        unit = DocUnit("protocol", decl.name, f"protocol {decl.name}", doc)
        for m in decl.methods:
            unit.members.append(DocUnit("method", _render_selector(m.selector_parts, m.params),
                                        _method_sig(m), _doc_of(m, comments)))
        return unit

    if isinstance(decl, ast.EnumDecl):
        unit = DocUnit("enum", decl.name, f"enum {decl.name}", doc)
        for c in decl.cases:
            unit.members.append(DocUnit("case", c.name, _case_sig(c), _doc_of(c, comments)))
        for m in decl.methods:
            vis = getattr(m, "visibility", "public")
            if kept(vis):
                unit.members.append(DocUnit("method", _render_selector(m.selector_parts, m.params),
                                            _method_sig(m), _doc_of(m, comments), vis))
        return unit

    # ExtendDecl
    sig = f"extend {decl.target}"
    if getattr(decl, "category", None):
        sig += f"+{decl.category}"
    if decl.protocols:
        sig += f" <{', '.join(decl.protocols)}>"
    unit = DocUnit("extend", decl.target, sig, doc)
    for m in decl.members:
        unit.members.append(DocUnit("method", _render_selector(m.selector_parts, m.params),
                                    _method_sig(m), _doc_of(m, comments)))
    return unit


# --------------------------------------------------------------------------
# Render
# --------------------------------------------------------------------------
def _indent(text, n) -> str:
    pad = " " * n
    return "\n".join((pad + ln if ln else ln) for ln in text.split("\n"))


def _render_text(units: List[DocUnit]) -> str:
    out = []
    for u in units:
        out.append(u.signature)
        if u.doc:
            out.append(_indent(u.doc, 4))
        for m in u.members:
            tag = "" if m.visibility == "public" else f"  [{m.visibility}]"
            out.append(_indent(m.signature + tag, 4))
            if m.doc:
                out.append(_indent(m.doc, 8))
        out.append("")
    return "\n".join(out).rstrip("\n") + "\n"


def _render_markdown(units: List[DocUnit]) -> str:
    out = []
    for u in units:
        out.append(f"## {u.signature}")
        if u.doc:
            out.append("")
            out.append(u.doc)
        for m in u.members:
            tag = "" if m.visibility == "public" else f" _({m.visibility})_"
            out.append("")
            out.append(f"### `{m.signature}`{tag}")
            if m.doc:
                out.append("")
                out.append(m.doc)
        out.append("")
    return "\n".join(out).rstrip("\n") + "\n"


def _to_dict(u: DocUnit) -> dict:
    return {"kind": u.kind, "name": u.name, "signature": u.signature, "doc": u.doc,
            "visibility": u.visibility, "members": [_to_dict(m) for m in u.members]}


def _render(units, markdown=False, as_json=False) -> str:
    if as_json:
        return json.dumps([_to_dict(u) for u in units], indent=2) + "\n"
    if markdown:
        return _render_markdown(units)
    return _render_text(units)
