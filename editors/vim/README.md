# yeet-vim

Vim and Neovim support for the **Yeet** programming language: syntax highlighting, filetype detection,
indentation, errors and warnings from `yeet check` on save, and debugging.

## Files

```
yeet-vim/
├── autoload/
│   └── yeet.vim        ← errors and warnings from `yeet check --json` (see Errors and warnings)
├── ftdetect/
│   └── yeet.vim        ← auto-detect .yeet and .yeeti files
├── ftplugin/
│   └── yeet.vim        ← buffer settings (indent, commentstring, folds)
├── indent/
│   └── yeet.vim        ← smart indentation
├── lua/
│   └── yeet_dap.lua    ← debugging in Neovim, through nvim-dap (see Debugging)
├── syntax/
│   └── yeet.vim        ← syntax rules
└── vimspector.json     ← debugging in Vim, through vimspector (see Debugging)
```

## Installation

### Manual

Copy the runtime directories into your Vim runtime path:

**Vim** (`~/.vim/`):
```bash
cp -r autoload ftdetect ftplugin indent syntax ~/.vim/
```

**Neovim** (`~/.config/nvim/`):
```bash
cp -r autoload ftdetect ftplugin indent syntax lua ~/.config/nvim/
```

Make sure your `vimrc` / `init.vim` has filetype support enabled:
```vim
filetype plugin indent on
syntax on
```

### Plugin managers

**vim-plug** — add to your `vimrc`:
```vim
Plug 'your-username/yeet-vim'
```

**Packer (Neovim)** — add to your `init.lua`:
```lua
use 'your-username/yeet-vim'
```

**lazy.nvim**:
```lua
{ 'your-username/yeet-vim' }
```

---

## Errors and warnings

Each time you write a `.yeet` file, the plugin runs `yeet check --json` on it in the
background and shows the result:

- the **location list** of the window holds every error, warning and note, with its hint
  (`:lopen` to see it, `:lnext` / `:lprev` to move through it). An error in another file of
  the project, a `src/` file say, is listed with that file's name;
- the **sign column** marks the lines of this file: `✖` for an error, `⚠` for a warning;
- moving the cursor onto a marked line shows its message below.

`:YeetCheck` runs the check without saving. It needs Vim 8.1+ or Neovim to run in the
background; an older Vim runs it in the foreground. Settings:

| setting                  | default  | meaning                                                         |
|--------------------------|----------|-----------------------------------------------------------------|
| `g:yeet_path`            | `"yeet"` | the CLI: a binary, the folder it is in, or a name on `$PATH`; not on `$PATH`, the SDK's `~/.config/yeet/sdk/bin/yeet` |
| `g:yeet_check_on_save`   | `1`      | `0`: check only on `:YeetCheck`                                  |
| `g:yeet_open_loclist`    | `0`      | `1`: open the location list when there are errors              |
| `g:yeet_echo_diagnostic` | `1`      | `0`: don't show the cursor line's message                       |

## What's highlighted

| Syntax element | Vim group | Default color |
|---|---|---|
| `//` and `/* */` comments | `Comment` | grey |
| `TODO` / `FIXME` in comments | `Todo` | yellow bg |
| String literals | `String` | green |
| `%` format placeholders | `Special` | orange |
| Escape sequences `\n` `\t` `\"` etc. | `SpecialChar` | orange |
| Bad escapes | `Error` | red |
| Integer and float literals | `Number` / `Float` | yellow |
| `true` / `false` | `Boolean` | orange |
| `null` | `Constant` | orange |
| `class` `protocol` `enum` | `Structure` | yellow |
| `import` | `Include` | green |
| `const` `readonly` `private` `protected` `computed` | `StorageClass` | yellow |
| `weak` `strong` | `StorageClass` | yellow |
| `if` `else` `match` `guard` | `Conditional` | magenta |
| `try` `catch` `finally` `throw` | `Exception` | magenta |
| `repeat` `until` `break` `continue` | `Repeat` | magenta |
| `return` | `Statement` | magenta |
| `and` `or` | `Operator` | cyan |
| `self` / `super` | `Special` | orange |
| Built-in types (`Int`, `String`, `Array`, `Args`, `Build` …) | `Type` | cyan |
| Stdlib types (`File`, `Thread`, `Socket`, `DB` …) | `Type` | cyan |
| UI types (`Button`, `Label`, `Window` …) | `Type` | cyan |
| User-defined PascalCase types | `Type` | cyan |
| `- ` / `+ ` method prefix | `Define` | green |
| Return type `(Type)` in method sig | `Type` | cyan |
| `@` closure binding marker | `Operator` | cyan |
| Closure element type `@(Type)` | `Type` | cyan |
| Closure element param name | `Identifier` | white |
| `with:<var, var>` capture list vars | `Identifier` | white |
| `[` `]` brackets | `Delimiter` | white |
| Class receiver `[ClassName` | `Type` | cyan |
| Keyword selectors `name:` | `Function` | green |
| `forEach` `map` `filter` `find` `sortedBy` `reduce` … | `Function` | green |
| `??` null coalescing | `Operator` | cyan |
| `.?` null propagation | `Operator` | cyan |
| `->` match arm arrow | `Operator` | cyan |
| `_` wildcard | `Special` | orange |
| Protocol names in `<P, Q>` | `Type` | cyan |

## Debugging

The Yeet debugger is a **Debug Adapter Protocol (DAP) server**: the editor starts

```
yeet debug --dap
```

as its debug adapter and speaks DAP to it on stdin/stdout. You get the same
debugger as `yeet debug` at a terminal: breakpoints by `.yeet` file and line, a
call stack of Yeet frames, steps that stay in Yeet code, and variables as Yeet
values.

Requirements: the `yeet` CLI on `$PATH` (or give its full path in the config), and
LLDB installed — `./check_deps.sh` reports it, `./install_deps.sh` installs it.
Without the CLI, the driver works the same way:
`python3 platform/transpiler/yeetc.py debug --dap`.

### The launch configuration

| field         | meaning                                                                   |
|---------------|---------------------------------------------------------------------------|
| `program`     | a `.yeet` file to build and debug, or an already-built binary              |
| `target`      | instead of `program`: a target name from `yeet.json`                       |
| `cwd`         | the directory to build and run in; with neither `program` nor `target`, the project there is built (its default target) |
| `args`        | the program's arguments                                                    |
| `stopOnEntry` | stop on the program's first Yeet line                                      |
| `build`       | `false`: debug `program` as the binary it is, without building            |

The debugger builds the program itself (a debug build), so there is no build task
to configure. The build's output and the program's output both appear in the
debug console.

### Neovim — nvim-dap

Tested: Neovim 0.9.5 with nvim-dap 0.8.0, headless — breakpoint from the buffer,
stop, stack, locals, step, continue, program output, exit.

`lua/yeet_dap.lua` is installed with this plugin. Add to your config, after
[nvim-dap](https://github.com/mfussenegger/nvim-dap) is set up:

```lua
require('yeet_dap')
```

Then in a `.yeet` buffer: `:lua require('dap').toggle_breakpoint()` and
`:lua require('dap').continue()`. It defines two configurations: debug this file,
and debug the project in the working directory.

### Vim — vimspector

**Not tested** — written from vimspector's documented configuration format.

Copy `vimspector.json` to your project root as `.vimspector.json`. It declares the
`yeet` adapter and the same two configurations.

### Breakpoints that decide

nvim-dap passes these through; the debugger evaluates them itself, in Yeet terms:

- **Condition** — `:lua require('dap').set_breakpoint(vim.fn.input('Condition: '))`.
  It compares what a hover can read (variables, property paths, `[xs get:0]`,
  `[xs count]`) with `== != < <= > >=`, joined by `and`, `or`, `not`, `( )`:
  `count > 5 and name != "Ada"`. A condition that is not well-formed is refused,
  with the reason, and that breakpoint is not set.
- **Hit count** — `set_breakpoint(nil, '10')` stops from the 10th pass on;
  `== 10` only the 10th; `% 10` every 10th.
- **Log point** — `set_breakpoint(nil, nil, 'count is {count}')` prints to the
  debug console instead of stopping.
- **Thrown exceptions** — `:lua require('dap').set_exception_breakpoints({'thrown'})`
  stops where an exception is thrown, caught later or not (an exception nothing
  catches always stops the program).
- **By method name** — DAP function breakpoints named as the call stack names
  methods: `Counter::add:`, `+Main::main`, `Box::init`. (nvim-dap has no command
  for function breakpoints; the terminal debugger does: `break Counter::add:`.)

### What the debugger does not do yet

- Changing a variable's value; evaluating a message send (`[obj method]`) —
  watches and hovers read variables and property paths only.
- Attaching to a running program.
- The program's stdin is not connected in an editor session (it is at a
  terminal: `yeet debug`).

## Language version

Tracks the current Yeet language release.
