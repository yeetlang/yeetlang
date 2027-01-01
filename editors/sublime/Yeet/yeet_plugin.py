"""
Yeet SublimeText Plugin
Inline error annotations via `yeet check --json`, plus commands.
"""

import sublime
import sublime_plugin
import subprocess
import threading
import json
import os
import re
import shutil

# view.id() → list of parsed error dicts
_ERRORS = {}

# Per-view debounce timers (not needed for on-save, kept for future)
_TIMERS = {}


# ── Settings helpers ──────────────────────────────────────────────────────────

def _settings():
    return sublime.load_settings("Yeet.sublime-settings")

def _installed_sdk_bin(name):
    """
    Path of `name` in the installed SDK's bin folder, or None if it isn't there.

    Mirrors the toolchain's own lookup: the SDK dir is `sdk_dir` from
    <config>/yeet/config, else <config>/yeet/sdk, where <config> is
    $XDG_CONFIG_HOME or ~/.config. `yeet-platform install` puts the CLIs in
    <sdk>/bin.
    """
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(
        os.path.expanduser("~"), ".config")
    config_dir = os.path.join(base, "yeet")
    sdk_dir = os.path.join(config_dir, "sdk")
    try:
        with open(os.path.join(config_dir, "config"), "r") as f:
            for line in f:
                if line.startswith("sdk_dir="):
                    configured = line[len("sdk_dir="):].strip()
                    if configured:
                        sdk_dir = os.path.expanduser(configured)
                    break
    except OSError:
        pass
    candidate = os.path.join(sdk_dir, "bin", name)
    if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
        return candidate
    return None


def _yeet_bin():
    """
    Resolve the `yeet_path` setting to something runnable.

    Used by BOTH the linter and the build system (see YeetExecCommand), so the
    binary is located the same way everywhere:
      - ~ and $VARS are expanded;
      - a directory (e.g. the SDK's bin folder) means the `yeet` inside it;
      - a bare name such as the default "yeet" is looked up on $PATH, and if
        it isn't there, in the installed SDK's bin folder. Sublime started from
        the desktop doesn't see PATH changes made in ~/.bashrc, so this is what
        makes a default install work with no configuration.
    """
    raw = _settings().get("yeet_path") or "yeet"
    path = os.path.expandvars(os.path.expanduser(str(raw).strip()))
    if os.path.isdir(path):
        return os.path.join(path, "yeet")
    if os.path.basename(path) == path and not shutil.which(path):
        return _installed_sdk_bin(path) or path
    return path

def _lint_on_save():
    return _settings().get("lint_on_save", True)

def _lint_on_load():
    return _settings().get("lint_on_load", True)

def _lint_timeout():
    return _settings().get("lint_timeout", 15)

def _format_on_save():
    return _settings().get("format_on_save", False)

def _format_timeout():
    return _settings().get("format_timeout", _settings().get("lint_timeout", 15))


# ── Core linting ──────────────────────────────────────────────────────────────

def _strip_ansi(s):
    return re.sub(r'\x1b\[[0-9;]*m', '', s)

def _check_file_async(view):
    """Spawn yeet check --json in a background thread, apply results on UI thread."""
    path = view.file_name()
    if not path or not path.endswith('.yeet'):
        return

    def run():
        try:
            result = subprocess.run(
                [_yeet_bin(), 'check', '--json', path],
                capture_output=True,
                text=True,
                cwd=os.path.dirname(path),
                timeout=_lint_timeout(),
            )
            # Try stdout first (--json mode), fall back to parsing stderr
            raw = result.stdout.strip()
            if raw:
                try:
                    data = json.loads(raw)
                except json.JSONDecodeError:
                    data = _parse_stderr_errors(path, result.stderr)
            else:
                data = _parse_stderr_errors(path, result.stderr)

        except subprocess.TimeoutExpired:
            data = {'ok': True, 'errors': [], '_timeout': True}
        except FileNotFoundError:
            data = {'ok': True, 'errors': [], '_not_found': True}
        except Exception as e:
            data = {'ok': True, 'errors': []}

        sublime.set_timeout(lambda: _apply_errors(view, data), 0)

    threading.Thread(target=run, daemon=True).start()


def _parse_stderr_errors(path, stderr):
    """
    Fallback parser for when --json isn't supported yet.
    Reads the pretty-printed error panels and extracts line numbers + messages.
    """
    errors = []
    text = _strip_ansi(stderr)

    # Each error panel starts with a line number indicator like:
    #   compile error  foo.yeet  line 42
    # or from parse errors:
    #   parse error  foo.yeet  line 7
    for m in re.finditer(
        r'(?:parse|compile|runtime) error.*?line (\d+).*?\n.*?✖\s+(.+?)(?:\n.*?→\s+(.+?))?(?=\n\s*[╰╭]|\Z)',
        text, re.DOTALL
    ):
        line = int(m.group(1))
        message = m.group(2).strip()
        hint = (m.group(3) or '').strip()
        errors.append({'severity': 'error', 'line': line, 'col': 1,
                       'message': message, 'hint': hint})

    return {'ok': len(errors) == 0, 'errors': errors}


def _apply_errors(view, data):
    """Apply error regions to the view. Called on the UI thread."""
    view.erase_regions('yeet_errors')
    view.erase_regions('yeet_warnings')
    _ERRORS.pop(view.id(), None)

    if data.get('_not_found'):
        view.set_status('yeet', '⚠ yeet not found — check yeet_path in settings')
        return

    if data.get('_timeout'):
        view.set_status('yeet', '⚠ yeet check timed out')
        return

    # `check --json` (schema 1) lists errors and warnings apart, each naming its file: an
    # error can be in another file of the project (a src/ file), not the one in this view.
    here = os.path.realpath(view.file_name() or '')
    everything = list(data.get('errors', [])) + list(data.get('warnings', []))
    errors = [d for d in everything
              if not d.get('file') or os.path.realpath(d['file']) == here]
    elsewhere = [d for d in data.get('errors', [])
                 if d.get('file') and os.path.realpath(d['file']) != here]
    if not errors:
        if elsewhere:
            e = elsewhere[0]
            view.set_status('yeet', '✖ {}:{}: {}'.format(
                os.path.basename(e['file']), e.get('line', 1), e.get('message', '')))
        else:
            view.set_status('yeet', '✓ Yeet')
        return

    _ERRORS[view.id()] = errors

    error_regions = []
    warning_regions = []

    for err in errors:
        line = max(0, err.get('line', 1) - 1)
        col  = max(0, err.get('col',  1) - 1)
        pt   = view.text_point(line, col)
        word = view.word(pt)
        # Ensure at least 1 char so the region is visible
        if word.empty():
            word = sublime.Region(pt, pt + 1)

        if err.get('severity', 'error') == 'warning':
            warning_regions.append(word)
        else:
            error_regions.append(word)

    if error_regions:
        view.add_regions(
            'yeet_errors', error_regions,
            scope='invalid.illegal',
            icon='dot',
            flags=(sublime.DRAW_SQUIGGLY_UNDERLINE |
                   sublime.DRAW_NO_FILL |
                   sublime.DRAW_NO_OUTLINE),
        )
    if warning_regions:
        view.add_regions(
            'yeet_warnings', warning_regions,
            scope='invalid.deprecated',
            icon='dot',
            flags=(sublime.DRAW_SQUIGGLY_UNDERLINE |
                   sublime.DRAW_NO_FILL |
                   sublime.DRAW_NO_OUTLINE),
        )

    n_err  = len(error_regions)
    n_warn = len(warning_regions)
    parts = []
    if n_err:  parts.append(f'✖ {n_err} error{"s" if n_err  > 1 else ""}')
    if n_warn: parts.append(f'⚠ {n_warn} warning{"s" if n_warn > 1 else ""}')
    view.set_status('yeet', '  '.join(parts))


# ── Event listener ────────────────────────────────────────────────────────────

class YeetEventListener(sublime_plugin.EventListener):

    def on_post_save_async(self, view):
        if _lint_on_save() and view.match_selector(0, 'source.yeet'):
            _check_file_async(view)

    def on_load_async(self, view):
        if _lint_on_load() and view.match_selector(0, 'source.yeet'):
            _check_file_async(view)

    def on_pre_save(self, view):
        # Optional format-on-save (default off). Runs synchronously BEFORE the file
        # is written, so the saved bytes are the formatted ones. The command is a
        # no-op on parse failure, so a syntax error mid-edit never blocks a save.
        if _format_on_save() and view.match_selector(0, 'source.yeet'):
            view.run_command('yeet_format')

    def on_close(self, view):
        _ERRORS.pop(view.id(), None)

    def on_selection_modified_async(self, view):
        """Show error/hint for the current line in the status bar."""
        errors = _ERRORS.get(view.id())
        if not errors:
            return
        row = view.rowcol(view.sel()[0].begin())[0] + 1
        for err in errors:
            if err.get('line') == row:
                msg = err.get('message', '')
                hint = err.get('hint', '')
                mark = '⚠' if err.get('severity') == 'warning' else '✖'
                full = f'{mark} {msg}'
                if hint:
                    full += f'  →  {hint}'
                view.set_status('yeet_inline', full)
                return
        view.erase_status('yeet_inline')


# ── Build system target ───────────────────────────────────────────────────────

class YeetExecCommand(sublime_plugin.WindowCommand):
    """
    Target of Yeet.sublime-build. The build file lists its commands as
    ["yeet", ...]; this swaps that leading "yeet" for the binary configured in
    `yeet_path`, then hands everything to Sublime's built-in `exec`, so builds
    find the binary the same way the linter does instead of relying on $PATH.
    """

    def run(self, kill=False, **kwargs):
        if kill:
            # "Cancel Build" — see the "cancel" key in Yeet.sublime-build.
            self.window.run_command("exec", {"kill": True})
            return

        cmd = kwargs.get("cmd")
        if isinstance(cmd, list) and cmd and cmd[0] == "yeet":
            kwargs["cmd"] = [_yeet_bin()] + cmd[1:]

        self.window.run_command("exec", kwargs)


# ── Commands ──────────────────────────────────────────────────────────────────

class YeetShowErrorsCommand(sublime_plugin.TextCommand):
    """Show all errors in a quick panel; select one to jump to it."""

    def run(self, edit):
        errors = _ERRORS.get(self.view.id(), [])
        if not errors:
            sublime.status_message('Yeet: no errors')
            return

        items = []
        for err in errors:
            line = err.get('line', '?')
            msg  = err.get('message', '')
            hint = err.get('hint', '')
            items.append(sublime.QuickPanelItem(
                trigger=f"Line {line}: {msg}",
                annotation=hint,
                kind=sublime.KIND_AMBIGUOUS,
            ))

        def on_select(i):
            if i < 0:
                return
            line = errors[i].get('line', 1) - 1
            pt   = self.view.text_point(line, 0)
            self.view.sel().clear()
            self.view.sel().add(pt)
            self.view.show_at_center(pt)

        self.view.window().show_quick_panel(items, on_select,
                                            flags=sublime.MONOSPACE_FONT)

    def is_enabled(self):
        return self.view.match_selector(0, 'source.yeet')


class YeetNextErrorCommand(sublime_plugin.TextCommand):
    """Jump cursor to the next error after the current line."""

    def run(self, edit):
        errors = _ERRORS.get(self.view.id(), [])
        if not errors:
            sublime.status_message('Yeet: no errors')
            return
        cur_row = self.view.rowcol(self.view.sel()[0].begin())[0] + 1
        # Find first error after current line; wrap around
        after = [e for e in errors if e.get('line', 0) > cur_row]
        target = after[0] if after else errors[0]
        line = target.get('line', 1) - 1
        pt   = self.view.text_point(line, 0)
        self.view.sel().clear()
        self.view.sel().add(pt)
        self.view.show_at_center(pt)

    def is_enabled(self):
        return self.view.match_selector(0, 'source.yeet')


class YeetClearErrorsCommand(sublime_plugin.TextCommand):
    """Clear all error annotations from the current view."""

    def run(self, edit):
        view = self.view
        view.erase_regions('yeet_errors')
        view.erase_regions('yeet_warnings')
        _ERRORS.pop(view.id(), None)
        view.erase_status('yeet')
        view.erase_status('yeet_inline')

    def is_enabled(self):
        return self.view.match_selector(0, 'source.yeet')


class YeetFormatCommand(sublime_plugin.TextCommand):
    """
    Format the current buffer with the canonical formatter by piping it through
    `yeet fmt` in filter mode (stdin -> stdout). Operates on the active view's
    text — no file on disk, no filename needed — exactly the JSON-formatter model:
    it reformats whatever is in the window and replaces it in place.

    Safety (matches the engine contract): if `yeet fmt` cannot format the buffer
    (parse error, exit 2), the buffer is left completely untouched and the reason
    goes to the status bar. A syntax error mid-edit can therefore never let a
    partial reformat clobber your code. Timeout and a missing `yeet` binary are
    handled the same non-destructive way.
    """

    def run(self, edit):
        view = self.view
        region = sublime.Region(0, view.size())
        src = view.substr(region)

        path = view.file_name()
        cwd = os.path.dirname(path) if path else None

        try:
            result = subprocess.run(
                [_yeet_bin(), 'fmt'],
                input=src,
                capture_output=True,
                text=True,
                cwd=cwd,
                timeout=_format_timeout(),
            )
        except FileNotFoundError:
            view.set_status('yeet', '⚠ yeet not found — check yeet_path in settings')
            return
        except subprocess.TimeoutExpired:
            view.set_status('yeet', '⚠ yeet fmt timed out')
            return
        except Exception as e:
            view.set_status('yeet', f'⚠ yeet fmt failed: {e}')
            return

        if result.returncode != 0:
            # Parse error / could not format — leave the buffer untouched (contract).
            lines = _strip_ansi(result.stderr or '').strip().splitlines()
            detail = lines[-1] if lines else 'could not format (invalid syntax)'
            view.set_status('yeet', f'✖ yeet fmt: {detail}')
            return

        out = result.stdout
        if out == src:
            view.set_status('yeet', '✓ Yeet (already formatted)')
            return

        # Preserve cursor offsets (clamped) and viewport across the replacement.
        old_sel = [sublime.Region(r.a, r.b) for r in view.sel()]
        viewport = view.viewport_position()

        view.replace(edit, region, out)

        new_size = view.size()
        view.sel().clear()
        for r in old_sel:
            view.sel().add(sublime.Region(min(r.a, new_size), min(r.b, new_size)))
        if not list(view.sel()):
            view.sel().add(sublime.Region(0, 0))
        # Restore the scroll position on the next tick (after the edit settles).
        sublime.set_timeout(lambda: view.set_viewport_position(viewport, False), 0)

        view.set_status('yeet', '✓ Yeet formatted')

    def is_enabled(self):
        return self.view.match_selector(0, 'source.yeet')
