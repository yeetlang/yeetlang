# Yeet — xed / GtkSourceView syntax highlighting

Syntax highlighting for the **Yeet** programming language in **xed** (the default
text editor in Linux Mint Cinnamon) and any other GtkSourceView-based editor —
**gedit**, **pluma**, **gnome-builder**, etc.

It is a single language-definition file, `yeet.lang`, in the GtkSourceView
language-spec v2.0 format (compatible with GtkSourceView **3.0** and **4**).

## Install

Drop `yeet.lang` into a GtkSourceView `language-specs` directory, then restart
xed.

**Per-user (no root) — recommended.** Match the directory to the GtkSourceView
version your editor uses (xed on current Mint uses 4; older releases use 3.0):

```bash
# GtkSourceView 4 (Mint 20+/current)
mkdir -p ~/.local/share/gtksourceview-4/language-specs
cp yeet.lang ~/.local/share/gtksourceview-4/language-specs/

# GtkSourceView 3.0 (older Mint)
mkdir -p ~/.local/share/gtksourceview-3.0/language-specs
cp yeet.lang ~/.local/share/gtksourceview-3.0/language-specs/
```

If you aren't sure which version you have, create both directories and copy the
file into each — the unused one is harmless.

**System-wide (all users, needs root):**

```bash
sudo cp yeet.lang /usr/share/gtksourceview-4/language-specs/
```

After copying, fully quit and reopen xed. `.yeet` files (and `.yeeti`
interfaces) are then detected automatically; you can also force it from the
highlight-mode menu at the bottom of the window (**View → Highlight Mode →
Sources → Yeet**).

## What's highlighted

- **Comments** — `//` line and nestable `/* */` block, with TODO/FIXME/NOTE/HACK/XXX
- **Strings** — escapes (`\n \t \xNN \NNN \uNNNN`), invalid escapes flagged, and
  `%` / `%%` format placeholders
- **Numbers** — decimal, hex (`0xFF`), float
- **Keywords** — structure (`class`/`enum`/`protocol`), storage
  (`const`/`readonly`/`computed`/`private`/`protected`/`weak`/`strong`), control flow
  (`if`/`else`/`match`/`guard`/`try`/`catch`/`throw`/`repeat`/`until`/`as`/…),
  `self`/`super`/`init`, `true`/`false`/`null`, `void`
- **Imports** — `import Yeet.Graphics.UI: Window, Button;` (the namespace path highlighted; the imported names highlight as types)
- **Types** — built-in core types, the full stdlib type list, and PascalCase
  user-defined types
- **Message sends** — class-name receiver after `[`, and `keyword:` selectors
- **Method prefixes** — `-` / `+`, and `(ReturnType)` annotations / casts
- **Closures** — `@(Type)name` element bindings and `with:<…>` capture lists
- **Protocol conformance** — `<Proto, Proto>` after a class name
- **Operators** — arithmetic, logical, bitwise, comparison, `??`, `.?`, nullable `?`

### Note on `with:<…>` vs comparisons

The capture-list rule only fires after `with:`, and its body is bounded so it
cannot swallow a later `>`. A bare comparison such as `if (i < limit)` is
highlighted as a normal operator and does **not** start a region — this avoids
the failure mode where everything after a capture list lost its highlighting.

## Theme / colours

The grammar maps every token to GtkSourceView's standard style ids
(`def:keyword`, `def:type`, `def:string`, …), so it inherits whatever colour
scheme you've selected in **Edit → Preferences → Font & Colors**. No custom
theme is required.

## Validation

`yeet.lang` was loaded and highlighted with the GtkSourceView 4 engine
(`libgtksourceview-4`) to confirm it parses without warnings and scopes tokens
correctly, including the capture-list / comparison edge case above.
