"""
Yeet — SDK-backed editor features from the live .yeeti interfaces:
  * "Go to SDK Definition" (a dedicated, SDK-only jump),
  * import-statement completion (module paths + exported type names), and
  * live import validation (underline module paths / names the SDK rejects).
All three share one auto-refreshed index built from the live SDK.

── Go to SDK Definition ─────────────────────────────────────────────────────

Sublime's built-in Goto Definition is index-based: it only jumps to symbols
declared in files inside the window's folders. Yeet's native types live in the
SDK (platform/modules/*/extern/interfaces/*.yeeti), outside every project, so
the native index never sees them.

This plugin adds a SEPARATE action that does one thing: jump into the *live*
SDK interface files. It does NOT touch, rebind, or wrap Sublime's own Goto
Definition — F12 and the built-in menu item keep working exactly as before, for
your project's own symbols. Use this action (context menu / command palette)
when you want the SDK; use native Goto Definition for everything else.

It reads the live .yeeti files directly, builds a small symbol index
(auto-refreshed whenever the SDK changes), and resolves:

  * a native type name (Window, HTTPResponse, …)        → its class/protocol/enum decl;
  * a selector inside a message send `[recv sel:…]`     → that selector on recv's inferred type;
  * a property / dot access (resp.status)               → the property.

If the symbol under the click isn't part of the SDK, it says so in the status
bar and stops — it deliberately does not fall back to native behavior, so the
two actions stay independent.

Point it at the SDK with the `sdk_interfaces_path` setting (see
Yeet.sublime-settings). It may be the platform root, `platform/modules`, a
single interfaces dir, or a list — anything is scanned recursively for *.yeeti.

The .yeeti parser (parse_yeeti_text / build_index) has no Sublime dependency so
it can be unit-tested headlessly.
"""

import os
import re
import glob

try:
    import sublime
    import sublime_plugin
    _HAS_SUBLIME = True
except ImportError:                      # headless (tests) — parser still works
    _HAS_SUBLIME = False


# ── .yeeti parsing (pure, Sublime-free) ─────────────────────────────────────

# A type declaration:  `class HTTP {`  /  `protocol Foo {`  /  `enum E {` / `struct S`
_TYPE_DECL = re.compile(r'^\s*(class|protocol|enum|struct)\s+([A-Za-z_]\w*)')

# A routed method stub, body-less, ending in ';':
#   + (HTTPResponse) get:(String) headers:(Array);
#   - (void) cancel;
#   + stream:(String) body:(String) handler:;
_METHOD = re.compile(r'^\s*[-+]\s*(?:\([^)]*\)\s*)?(.+?)\s*;\s*$')

# A property:  `Int status;`  `Array#String headers;`  `Window? parent;`
_PROPERTY = re.compile(r'^\s*([A-Z][\w#?.<>]*)\s+([a-z_]\w*)\s*;\s*$')

# Keyword part of a selector:  `headers:`
_KEYWORD_PART = re.compile(r'([A-Za-z_]\w*)\s*:')
# A leading bare identifier (unary selector like `cancel`, `run`)
_UNARY = re.compile(r'^\s*([A-Za-z_]\w*)\s*$')


def _strip_comment(line):
    i = line.find('//')
    return line[:i] if i != -1 else line


def parse_yeeti_text(text, filename):
    """Parse one .yeeti file's text.

    Returns (types, members) where
      types[name]   = list of {file,row,col,kind}          (row/col 1-based)
      members       = list of {owner,selector,parts,file,row,col}
    """
    types = {}
    members = []
    depth = 0
    current = None   # the type we are inside, or None

    for idx, raw in enumerate(text.splitlines()):
        row = idx + 1
        code = _strip_comment(raw)

        mt = _TYPE_DECL.match(code)
        if mt and depth == 0:
            kind, name = mt.group(1), mt.group(2)
            col = mt.start(2) + 1
            types.setdefault(name, []).append(
                {"file": filename, "row": row, "col": col, "kind": kind})
            current = name
            depth += code.count('{') - code.count('}')
            continue

        # Track nesting so members are attributed to the right type.
        opens, closes = code.count('{'), code.count('}')
        if current is not None and (opens or closes):
            depth += opens - closes
            if depth <= 0:
                depth = 0
                current = None

        if current is None:
            continue

        mm = _METHOD.match(code)
        if mm:
            spec = mm.group(1)
            parts = _KEYWORD_PART.findall(spec)
            if parts:
                selector = ''.join(p + ':' for p in parts)
                first = parts[0]
            else:
                um = _UNARY.match(spec)
                if not um:
                    continue
                selector = um.group(1)
                first = selector
                parts = []
            # Column of the first selector token in the ORIGINAL line.
            col = raw.find(first)
            col = (col + 1) if col != -1 else 1
            members.append({
                "owner": current, "selector": selector, "parts": parts,
                "file": filename, "row": row, "col": col,
            })
            continue

        mp = _PROPERTY.match(code)
        if mp:
            name = mp.group(2)
            col = raw.find(name)
            col = (col + 1) if col != -1 else 1
            members.append({
                "owner": current, "selector": name, "parts": [],
                "file": filename, "row": row, "col": col, "property": True,
            })

    return types, members


def _iter_yeeti_files(paths):
    """Yield every *.yeeti under each configured path (dir → recursive; file → itself)."""
    seen = set()
    for p in paths:
        p = os.path.expanduser(p)
        if os.path.isdir(p):
            for f in glob.glob(os.path.join(p, '**', '*.yeeti'), recursive=True):
                rp = os.path.realpath(f)
                if rp not in seen:
                    seen.add(rp)
                    yield rp
        elif os.path.isfile(p) and p.endswith('.yeeti'):
            rp = os.path.realpath(p)
            if rp not in seen:
                seen.add(rp)
                yield rp


def _module_path_of(f):
    """A .yeeti file is named for its module: Yeet.Net.HTTP.yeeti → Yeet.Net.HTTP."""
    base = os.path.basename(f)
    return base[:-6] if base.endswith('.yeeti') else base


def build_index(paths):
    """Scan paths and return a merged index dict {types, members, files, modules}.

    `modules` maps each module path to the sorted list of type names it exports —
    the data that drives import-statement completion.
    """
    types = {}
    members = []
    files = []
    modules = {}
    for f in sorted(_iter_yeeti_files(paths)):
        files.append(f)
        try:
            with open(f, 'r', encoding='utf-8') as fh:
                text = fh.read()
        except OSError:
            continue
        t, m = parse_yeeti_text(text, f)
        for name, entries in t.items():
            types.setdefault(name, []).extend(entries)
        members.extend(m)
        if t:
            mp = _module_path_of(f)
            bucket = modules.setdefault(mp, [])
            for name in t.keys():
                if name not in bucket:
                    bucket.append(name)
    for mp in modules:
        modules[mp].sort()
    return {"types": types, "members": members, "files": files, "modules": modules}


def compute_import_completions(left, index):
    """Completions for an `import` line, from the left-of-caret text.

    Returns None when `left` is not an import context, else a list of
    {trigger, completion, annotation, kind} where kind is 'module', 'package'
    or 'type'. Pure (no Sublime dependency) so it can be tested headlessly.
    """
    m = re.match(r'^\s*import\s+(.*)$', left, re.DOTALL)
    if not m:
        return None
    rest = m.group(1)
    modules = index.get("modules", {})

    if ':' in rest:
        # ── name region:  import <path>: a, b, <caret>
        path, after = rest.split(':', 1)
        path = path.strip()
        existing = set(re.findall(r'[A-Za-z_]\w*', after))
        if path in modules:
            sources = [(path, modules[path])]
        else:                                   # package-level: every module under it
            sources = [(mp, names) for mp, names in modules.items()
                       if mp == path or mp.startswith(path + '.')]
        out, seen = [], set()
        for mp, names in sorted(sources):
            for n in names:
                if n in existing or n in seen:
                    continue
                seen.add(n)
                out.append({"trigger": n, "completion": n,
                            "annotation": mp, "kind": "type"})
        return out

    # ── module-path region:  import Yeet.Ne<caret>
    typed = rest.strip()
    if ' ' in typed or '\t' in typed:           # past the path (e.g. an alias) — not ours
        return []
    last = typed.rfind('.')
    base = typed[:last + 1] if last != -1 else ''   # dotted prefix incl. trailing dot
    paths = list(modules.keys())
    segs = {}
    for mp in paths:
        if mp.startswith(base):
            tail = mp[len(base):]
            if not tail:
                continue
            seg = tail.split('.')[0]
            full = base + seg
            info = segs.setdefault(seg, {"module": False, "package": False})
            if full in modules:
                info["module"] = True
            if any(p.startswith(full + '.') for p in paths):
                info["package"] = True
    out = []
    for seg, info in sorted(segs.items()):
        kind = "module" if info["module"] else "package"
        ann = "module" if info["module"] else "package"
        if info["module"] and info["package"]:
            ann = "module + package"
        out.append({"trigger": seg, "completion": seg,
                    "annotation": ann, "kind": kind})
    return out


def compute_import_diagnostics(text, index):
    """Best-effort, index-only validation of `import` lines. Pure/testable.

    Returns a list of {line, col, end_col, message} (line 0-based; cols are
    char offsets within the line). Deliberately conservative — it flags only
    what the SDK index can decide, and stays silent on anything it cannot
    positively attribute: a namespace it hasn't indexed, extension-category
    (`Type+Cat`) imports, and tokens still being typed — so it never
    underlines a valid import.

    What it flags:
      * a committed module path whose root is indexed but the path isn't a
        known module or package ("Unknown module 'Yeet.Databse.SQLite'");
      * a committed, non-extension name a known module/package doesn't export
        ("'Wdget' is not exported by Yeet.Net.HTTP").
    """
    modules = index.get("modules", {})
    if not modules:
        return []
    mod_paths = list(modules.keys())
    known_roots = set(p.split('.')[0] for p in mod_paths)

    diags = []
    for i, raw in enumerate(text.splitlines()):
        m = re.match(r'(\s*)import\s+', raw)
        if not m:
            continue
        after_kw = m.end()
        pm = re.match(r'([A-Za-z_][A-Za-z0-9_.]*)', raw[after_kw:])
        if not pm:
            continue
        path = pm.group(1)
        path_start = after_kw + pm.start(1)
        path_end = after_kw + pm.end(1)
        tail = raw[path_end:]
        has_colon = ':' in tail
        committed = has_colon or (';' in tail)

        # Resolve the path to an allowed export set (leaf module or package).
        allowed = None
        if path in modules:
            allowed = set(modules[path])
        else:
            pkg = [mp for mp in mod_paths if mp.startswith(path + '.')]
            if pkg:
                allowed = set()
                for mp in pkg:
                    allowed.update(modules[mp])

        if allowed is None:
            # Unknown path: flag only once committed AND its root is one we have
            # indexed (so its absence is meaningful); otherwise stay silent.
            if committed and path.split('.')[0] in known_roots:
                diags.append({"line": i, "col": path_start, "end_col": path_end,
                              "message": "Unknown module '%s'" % path})
            continue

        if not has_colon:
            continue   # whole-module import, or the path is still being typed

        colon = raw.index(':', path_end)
        semi = raw.find(';', colon + 1)
        terminated = semi != -1
        region_end = semi if terminated else len(raw)

        items, off = [], colon + 1
        for part in raw[colon + 1:region_end].split(','):
            items.append((part, off))
            off += len(part) + 1

        for j, (part, part_start) in enumerate(items):
            if j == len(items) - 1 and not terminated:
                continue                       # in-progress token; don't judge yet
            stripped = part.strip()
            if not stripped or '+' in stripped:
                continue                       # empty, or an extension import
            token = stripped.split()[0]        # 'Type' from 'Type as Alias'
            if not re.match(r'^[A-Za-z_]\w*$', token):
                continue
            if token[0].isupper() and token not in allowed:
                local = part.find(token)
                ts = part_start + (local if local != -1 else 0)
                diags.append({"line": i, "col": ts, "end_col": ts + len(token),
                              "message": "'%s' is not exported by %s" % (token, path)})
    return diags


def _signature(paths):
    """A cheap change-signature so we rebuild only when the live SDK changes."""
    sig = []
    for f in _iter_yeeti_files(paths):
        try:
            sig.append((f, os.path.getmtime(f)))
        except OSError:
            sig.append((f, 0))
    return tuple(sorted(sig))


# Everything below needs the Sublime API.
if _HAS_SUBLIME:

    _INDEX = {"sig": None, "data": None, "dirs": ()}

    # ── settings ────────────────────────────────────────────────────────────

    def _settings():
        return sublime.load_settings("Yeet.sublime-settings")

    def _sdk_paths():
        raw = _settings().get("sdk_interfaces_path", "")
        if not raw:
            return []
        if isinstance(raw, str):
            return [raw]
        return list(raw)

    def _sdk_dirs_real():
        out = []
        for p in _sdk_paths():
            p = os.path.expanduser(p)
            if os.path.isdir(p):
                out.append(os.path.realpath(p))
        return out

    # ── index cache ─────────────────────────────────────────────────────────

    def _get_index(force=False):
        paths = _sdk_paths()
        if not paths:
            return None
        sig = _signature(paths)
        if force or _INDEX["sig"] != sig or _INDEX["data"] is None:
            _INDEX["data"] = build_index(paths)
            _INDEX["sig"] = sig
            _INDEX["dirs"] = tuple(_sdk_dirs_real())
        return _INDEX["data"]

    # ── receiver typing (file-local, best-effort) ───────────────────────────

    _VAR_DECL_FMT = r'^\s*(?:const\s+)?([A-Z]\w*)\s+{name}\b\s*='

    def _infer_receiver_type(view, receiver, index):
        """Type of `receiver`: a type name used directly, or a locally declared var."""
        if receiver and receiver[0].isupper() and receiver in index["types"]:
            return receiver            # static send: [Window init…]
        text = view.substr(sublime.Region(0, min(view.size(), 200_000)))
        m = re.search(_VAR_DECL_FMT.format(name=re.escape(receiver)), text, re.MULTILINE)
        if m:
            return m.group(1)
        return None

    def _receiver_context(view, word):
        """Receiver of the send/access ending at the caret: `[recv … tok` (message)
        or `recv.tok` (dot access). Line-local, best-effort. Returns recv or None."""
        line = view.line(word.begin())
        left = view.substr(sublime.Region(line.begin(), word.begin()))
        m = re.search(r'\[\s*([A-Za-z_]\w*)\s+[^\]\[]*$', left)   # message send
        if m:
            return m.group(1)
        m = re.search(r'([A-Za-z_]\w*)\s*\.\s*$', left)           # dot access
        if m:
            return m.group(1)
        return None

    def _open(window, entry):
        window.open_file("{file}:{row}:{col}".format(**entry),
                         sublime.ENCODED_POSITION)

    def _panel(window, entries, label):
        items = [
            sublime.QuickPanelItem(
                trigger=label(e),
                annotation=os.path.basename(e["file"]),
                kind=sublime.KIND_FUNCTION if e.get("parts") or e.get("selector", "")[-1:] == ":"
                     else sublime.KIND_NAVIGATION,
            )
            for e in entries
        ]

        def done(i):
            if i >= 0:
                _open(window, entries[i])

        window.show_quick_panel(items, done, flags=sublime.MONOSPACE_FONT)

    def _status(view, msg):
        view.window().status_message(msg) if view.window() else None
        sublime.status_message(msg)

    # ── the command (dedicated; never calls native goto) ─────────────────────

    class YeetGotoSdkDefinitionCommand(sublime_plugin.TextCommand):
        """Jump to the symbol under the click/caret in the live SDK interfaces.

        Standalone: it never invokes Sublime's own goto_definition, so the
        built-in Goto Definition is left completely intact as a separate action.
        """

        def want_event(self):
            return True

        def run(self, edit, event=None):
            view = self.view
            window = view.window()
            if window is None:
                return

            # Prefer the point the user right-clicked; else the caret.
            if event is not None:
                pt = view.window_to_text((event["x"], event["y"]))
            else:
                sel = view.sel()
                pt = sel[0].b if len(sel) else 0

            index = _get_index()
            if index is None:
                return _status(view, "Yeet: set 'sdk_interfaces_path' in "
                                     "Yeet settings to enable SDK jumps")

            word = view.word(pt)
            token = view.substr(word).strip()
            if not token or not re.match(r'^[A-Za-z_]\w*$', token):
                return _status(view, "Yeet: no symbol under the cursor")

            types, members = index["types"], index["members"]

            # 1) selector / property qualified by a receiver we can type
            receiver = _receiver_context(view, word)
            if receiver:
                rtype = _infer_receiver_type(view, receiver, index)
                if rtype:
                    hits = [m for m in members
                            if m["owner"] == rtype
                            and (token in m["parts"] or m["selector"] == token)]
                    if len(hits) == 1:
                        return _open(window, hits[0])
                    if len(hits) > 1:
                        return _panel(window, hits,
                                      lambda e: "{owner}.{selector}".format(**e))
                    return _status(
                        view, "Yeet: '{t}' is not on {r}'s SDK surface "
                              "(inherited or project-defined)".format(t=token, r=rtype))

            # 2) a native type name under the caret
            if token in types:
                hits = types[token]
                if len(hits) == 1:
                    return _open(window, hits[0])
                return _panel(window, hits,
                              lambda e: "{kind} {name}".format(
                                  kind=e["kind"], name=token))

            # 3) a selector / member anywhere in the SDK (no usable receiver type)
            hits = [m for m in members
                    if token in m["parts"] or m["selector"] == token]
            if len(hits) == 1:
                return _open(window, hits[0])
            if len(hits) > 1:
                return _panel(window, hits,
                              lambda e: "{owner}.{selector}".format(**e))

            # Not an SDK symbol — say so and stop (native goto is separate).
            return _status(view, "Yeet: no SDK definition for '{t}'".format(t=token))

        def is_visible(self, event=None):
            return self.view.match_selector(0, 'source.yeet')

        def is_enabled(self, event=None):
            return self.view.match_selector(0, 'source.yeet')


    class YeetRebuildSdkIndexCommand(sublime_plugin.WindowCommand):
        """Force a fresh scan of the live SDK interfaces."""

        def run(self):
            data = _get_index(force=True)
            if data is None:
                sublime.status_message("Yeet: 'sdk_interfaces_path' is not set")
                return
            sublime.status_message(
                "Yeet SDK index: {t} types, {m} members from {f} files".format(
                    t=len(data["types"]), m=len(data["members"]),
                    f=len(data["files"])))


    # ── protect the live SDK from accidental edits ───────────────────────────

    class YeetSdkReadOnly(sublime_plugin.EventListener):

        def on_load_async(self, view):
            if not _settings().get("sdk_readonly", True):
                return
            path = view.file_name()
            if not path or not path.endswith('.yeeti'):
                return
            real = os.path.realpath(path)
            dirs = _INDEX["dirs"] or tuple(_sdk_dirs_real())
            if any(real.startswith(d + os.sep) for d in dirs):
                view.set_read_only(True)
                view.set_status('yeet_sdk', '◆ Yeet SDK interface (read-only)')


    # ── import-statement completions (same live SDK index) ───────────────────

    class YeetImportCompletions(sublime_plugin.EventListener):
        """Complete module paths and exported type names inside `import` lines.

        Fires only on a line that begins with `import`, so it never competes with
        the `[receiver …]` selector completions in yeet_completions.py.
        """

        def on_query_completions(self, view, prefix, locations):
            if not locations or not view.match_selector(locations[0], 'source.yeet'):
                return None
            pt = locations[0]
            line = view.line(pt)
            left = view.substr(sublime.Region(line.begin(), pt))
            if not re.match(r'^\s*import\s', left):
                return None

            index = _get_index()
            if index is None:
                return None

            items = compute_import_completions(left, index)
            if items is None:
                return None
            comps = [
                sublime.CompletionItem(
                    trigger=it["trigger"],
                    completion=it["completion"],
                    completion_format=sublime.COMPLETION_FORMAT_TEXT,
                    kind=(sublime.KIND_NAMESPACE if it["kind"] in ("module", "package")
                          else sublime.KIND_TYPE),
                    annotation=it["annotation"],
                )
                for it in items
            ]
            # Inhibit buffer-word noise even when we have nothing to add, so an
            # import line doesn't fill with random identifiers from the file.
            return sublime.CompletionList(comps, flags=sublime.INHIBIT_WORD_COMPLETIONS)


    # ── live import validation (same index; highlight invalid imports) ───────

    _IMPORT_DIAGS = {}     # view.id() -> list of diagnostics
    _LINT_TOKENS = {}      # view.id() -> debounce token

    class YeetImportLinter(sublime_plugin.EventListener):
        """Underline import paths/names the SDK index knows are wrong, live.

        Conservative: see compute_import_diagnostics. Reuses the cached index —
        pure in-memory lookups over the file's `import` lines, no subprocess.
        The compiler's `yeet check` stays authoritative on save; this is the
        instant, as-you-type layer, and only for what the SDK can decide.
        """

        def on_load_async(self, view):
            self._lint(view)

        def on_activated_async(self, view):
            self._lint(view)

        def on_modified_async(self, view):
            if not view.match_selector(0, 'source.yeet'):
                return
            vid = view.id()
            tok = _LINT_TOKENS.get(vid, 0) + 1
            _LINT_TOKENS[vid] = tok
            sublime.set_timeout_async(lambda: self._debounced(view, tok), 250)

        def on_selection_modified_async(self, view):
            self._status_for_caret(view)

        def on_close(self, view):
            _IMPORT_DIAGS.pop(view.id(), None)
            _LINT_TOKENS.pop(view.id(), None)

        def _debounced(self, view, tok):
            if _LINT_TOKENS.get(view.id()) == tok:
                self._lint(view)

        def _lint(self, view):
            if not view.match_selector(0, 'source.yeet'):
                return
            if not _settings().get("lint_imports", True):
                view.erase_regions('yeet_import_errors')
                _IMPORT_DIAGS.pop(view.id(), None)
                return
            index = _get_index()
            if index is None:
                view.erase_regions('yeet_import_errors')
                _IMPORT_DIAGS.pop(view.id(), None)
                return

            text = view.substr(sublime.Region(0, view.size()))
            diags = compute_import_diagnostics(text, index)
            _IMPORT_DIAGS[view.id()] = diags

            regions = [
                sublime.Region(view.text_point(d["line"], d["col"]),
                               view.text_point(d["line"], d["end_col"]))
                for d in diags
            ]
            if regions:
                view.add_regions(
                    'yeet_import_errors', regions,
                    scope='region.redish', icon='dot',
                    flags=(sublime.DRAW_SQUIGGLY_UNDERLINE |
                           sublime.DRAW_NO_FILL | sublime.DRAW_NO_OUTLINE),
                )
            else:
                view.erase_regions('yeet_import_errors')
            self._status_for_caret(view)

        def _status_for_caret(self, view):
            diags = _IMPORT_DIAGS.get(view.id())
            if not diags or not len(view.sel()):
                view.erase_status('yeet_import')
                return
            row = view.rowcol(view.sel()[0].b)[0]
            for d in diags:
                if d["line"] == row:
                    view.set_status('yeet_import', '✖ ' + d["message"])
                    return
            view.erase_status('yeet_import')
