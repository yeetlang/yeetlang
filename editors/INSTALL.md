# Installing the Yeet editor packages

Each editor has its own `install.sh`. Run the one you need from inside its
folder. All three default to **copying** the files; pass `--symlink` to link the
source instead (handy while developing the packages), and `--uninstall` to
remove a previous install. Pass `-h` to any script for its full options.

```bash
# Vim / Neovim  (installs to pack/yeet/start/yeet-vim; --vim / --nvim to pick one)
cd editors/vim    && ./install.sh            # or: ./install.sh --symlink

# Sublime Text  (auto-detects the Packages dir on Linux/macOS, ST3 or ST4)
cd editors/sublime && ./install.sh           # or: ./install.sh --symlink

# xed / gedit / pluma  (GtkSourceView; auto-detects v3.0 vs v4; --system for all users)
cd editors/xed    && ./install.sh            # or: ./install.sh --symlink
```

Notes:
- **Vim**: your config needs `filetype plugin indent on` and `syntax on`. Errors and
  warnings on save come from the `yeet` CLI, found on `$PATH` or in the installed SDK.
- **Sublime**: highlighting works immediately; the linter/completions shell out
  to the `yeet` CLI, so it must be on `$PATH`.
- **xed**: restart the editor after installing. Editing a symlinked `yeet.lang`
  still requires a restart to take effect (specs are cached at load).

## Debugging

The debugger is a Debug Adapter Protocol server (`yeet debug --dap`) that an
editor starts as its debug adapter.

- **Vim / Neovim**: `editors/vim/install.sh` installs the Neovim (nvim-dap) side;
  `editors/vim/README.md` (Debugging) has the launch configuration and both setups.
- **Sublime Text**: the Yeet package registers a `yeet` adapter with the
  *Debugger* package when that package is installed; see Debugging in
  `editors/sublime/Yeet/README.md`.
