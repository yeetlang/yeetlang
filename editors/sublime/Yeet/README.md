# Yeet for Sublime Text

Syntax highlighting, inline error linting, smart completions, snippets, and a
dedicated **Go to SDK Definition** action for the
[Yeet programming language](https://yeet-lang.org).

## Installation

```bash
ln -s ~/dev/yeet/yeetlang/editors/sublime/Yeet \
      ~/.config/sublime-text/Packages/Yeet
```

Sublime Text hot-reloads the package immediately — no restart needed.

## Features

- **Syntax highlighting** — keywords, types, message sends, closures, string interpolation
- **Inline errors and warnings** — red (error) and yellow (warning) squiggles on save via `yeet check --json`; the message in the status bar on the affected line, and an error in another file of the project named in the status bar
- **Formatting** — Ctrl+Alt+F reformats the buffer with the canonical formatter (`yeet fmt`); optional format-on-save (see Settings)
- **Smart completions** — context-aware completions inside `[...]` based on the receiver variable's declared type
- **Go to SDK Definition** — a separate action that jumps from a native type or selector to its declaration in the live SDK interface files (see below)
- **Snippets** — `class`, `class-ui`, `extend`, `main`, `method`, `method-static`, `closure`, `onkey`, `subscribe`, `test`, `until`
- **Build system** — F5 to run, Ctrl+Shift+C to check, Command Palette for build/test/emit
- **Debugging** — breakpoints, stepping, the Yeet call stack and variables, through the *Debugger* package (see Debugging)

## Debugging

Sublime Text has no debugger UI of its own. This package plugs Yeet into the
**Debugger** package (Package Control: `Debugger`, by daveleroy), a Debug Adapter
Protocol client: `yeet_debugger.py` registers a `yeet` adapter type with it, and
the adapter it starts is the Yeet debugger itself, `yeet debug --dap`. You get
breakpoints by `.yeet` line, a call stack of Yeet frames, steps that stay in Yeet
code, and variables as Yeet values.

**Not yet run inside Sublime Text.** It is written against the Debugger package's
source (commit `dd45769`, 2026-11-08) and tested against a stand-in for the part
of that package it touches, plus a replay of the requests that package's client
sends. Expect to shake out details on first use.

Setup:

1. Install the **Debugger** package (Package Control → Install Package → Debugger).
   Without it this part of the Yeet package does nothing.
2. LLDB must be installed (`./check_deps.sh` reports it), and the `yeet` binary is
   found through the same `yeet_path` setting the linter and build system use.
3. Open your project (`Project → Save Project As…` if it has no project file),
   run **Debugger: Add Configuration**, pick **yeet**, and choose a snippet. It
   adds to the project file:

   ```json
   "debugger_configurations": [
       {
           "name": "Yeet: debug this file",
           "type": "yeet",
           "request": "launch",
           "program": "${file}",
           "cwd": "${folder}",
       },
   ]
   ```

4. Click in the gutter to set breakpoints, then **Debugger: Start**.

Configuration fields:

| field         | meaning                                                                   |
|---------------|---------------------------------------------------------------------------|
| `program`     | a `.yeet` file to build and debug, or an already-built binary              |
| `target`      | instead of `program`: a target name from `yeet.json`                       |
| `cwd`         | the directory to build and run in; with neither `program` nor `target`, the project there is built (its default target) |
| `args`        | the program's arguments                                                    |
| `stopOnEntry` | stop on the program's first Yeet line                                      |
| `build`       | `false`: debug `program` as the binary it is, without building            |

The debugger builds the program itself, so no `pre_debug_task` is needed; the
build's output and the program's output appear in the Debugger console.

Breakpoints can decide (the Debugger package's *Edit Breakpoint*): a **condition**
compares what a hover can read with `== != < <= > >=`, joined by `and`, `or`,
`not`, `( )` — `count > 5 and name != "Ada"`; a **hit count** (`10`: from the 10th
pass on, `== 10`, `% 10`); a **log message** (`count is {count}`) prints instead
of stopping. **Function breakpoints** take a method named as the call stack names
it (`Counter::add:`, `+Main::main`, `Box::init`), and the **Thrown exceptions**
filter stops where an exception is thrown, caught later or not.

Not supported yet: changing a variable's value, evaluating a message send (hovers
and watches read variables and property paths), attaching to a running program,
and typing into the program's stdin.

## Go to SDK Definition

Sublime's built-in Goto Definition is **index-based**: it can only jump to
symbols declared in files inside the window's folders. Yeet's native types
(`Window`, `HTTP`, `HTTPResponse`, …) are declared in the SDK's `.yeeti`
interface files under `platform/modules/*/extern/interfaces/`, which live
outside every project — so the native index never sees them. (This is why it
"just works" for a language like PHP, whose `vendor/` sits *inside* the project.)

This package adds a **separate, dedicated action** that reaches those SDK
symbols. It is completely independent of Sublime's own Goto Definition:

- **Native Goto Definition is left intact.** F12 and the built-in right-click
  *Goto Definition* behave exactly as before — use them for your project's own
  symbols.
- **"Yeet: Go to SDK Definition"** (right-click menu + Command Palette) reads
  the *live* `.yeeti` files directly and jumps into the SDK. It does **not**
  fall back to native behavior: if the symbol isn't part of the SDK, it says so
  in the status bar and stops, so the two actions never blur together.

Right-click a symbol and choose **Yeet: Go to SDK Definition** (it jumps to the
symbol you clicked on, not wherever the caret happened to be):

- a **native type name** → jumps to its `class` / `protocol` / `enum` declaration;
- a **selector inside a message send** (`[client get:…]`) → infers the
  receiver's type and jumps to that exact selector's line;
- a **property / dot access** (`resp.status`) → jumps to the property.

The symbol index rebuilds automatically whenever the SDK changes, so what you
jump to is always the current interface, never a stale snapshot. SDK files open
**read-only** so a jump can't accidentally edit the live interface (toggle with
`sdk_readonly`).

### Setup

Point the package at your active SDK — this is a *pointer to the live files*,
not a copy:

```json
// Preferences → Package Settings → Yeet → Settings
{
    "sdk_interfaces_path": "~/dev/yeet/yeetlang/platform/modules"
}
```

It may be the platform root, its `platform/modules` directory, a single
interfaces folder, or a list — every `*.yeeti` beneath each entry is scanned.
Leave it empty and the action just reports that it's not configured.

If you edit the SDK and want to force a re-scan immediately, run
**Yeet: Rebuild SDK Index** from the Command Palette (it also happens
automatically on the next jump after a file changes).

### Optional hotkey

There is **no** default key binding, so native F12 is untouched. If you want a
key, add one on a free combo in your keymap, e.g.:

```json
{
    "keys": ["ctrl+f12"],
    "command": "yeet_goto_sdk_definition",
    "context": [{ "key": "selector", "operator": "equal", "operand": "source.yeet" }]
}
```

### Known limitations

- Resolution is **line-local** and uses file-local type inference (a receiver's
  declared type in the current file, or a type named directly). It does not yet
  follow a type's **inheritance chain** — a selector inherited from a base class
  isn't on the subclass's own `.yeeti` surface, so the action reports that
  rather than locating it. Backing this with the compiler's own receiver typing
  (`receivers.py`) is the natural next step if you want full inheritance- and
  import-aware jumps.

## Keybindings

| Key | Action |
|---|---|
| F5 | `yeet run` current file |
| Ctrl+Shift+C | `yeet check` current file |
| Ctrl+Shift+E | Show all errors in quick panel |
| Ctrl+Shift+N | Jump to next error |
| Ctrl+Alt+F | Format the current buffer (`yeet fmt`) |
| F12 | *(unchanged)* Sublime's native Goto Definition |

"Go to SDK Definition" lives on the right-click menu and the Command Palette
(no default key — see *Optional hotkey* above).

## Requirements

- `yeet` CLI: found on `$PATH` or in the installed SDK (`~/.config/yeet/sdk/bin`) automatically; set `yeet_path` (the binary or its folder) only to use a different one. Linting and builds both use it.
- `yeet check --json` with errors and warnings as separate lists (JSON schema 1)
- `yeet fmt` support, for the formatter (Ctrl+Alt+F / format-on-save)
- For Go to SDK Definition: `sdk_interfaces_path` pointing at your SDK's `.yeeti` files

## Formatting

Ctrl+Alt+F (or **Yeet: Format File** in the Command Palette / right-click menu)
reformats the current buffer with the canonical formatter. It pipes the buffer
through `yeet fmt` in filter mode (stdin → stdout) and replaces it in place — no
save required, and it works on an unsaved or unnamed buffer. Cursor offset and
scroll position are preserved.

If the buffer has a syntax error, `yeet fmt` exits non-zero and the command
**leaves the buffer untouched**, reporting the reason in the status bar — a
mid-edit reformat can never clobber your code. Turn on `format_on_save` to format
automatically on every save (it inherits the same safety).

## Settings

Open `Preferences → Package Settings → Yeet → Settings`:

```json
{
    "yeet_path": "yeet",
    "lint_on_save": true,
    "lint_on_load": true,
    "lint_timeout": 15,
    "format_on_save": false,
    "format_timeout": 15,
    "sdk_interfaces_path": "",
    "sdk_readonly": true
}
```
