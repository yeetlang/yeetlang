#!/usr/bin/env bash
set -euo pipefail

# install.sh -- install the Yeet Vim/Neovim plugin.
#
# Installs into Vim's native package path (pack/yeet/start/yeet-vim), which keeps
# the runtime dirs out of your top-level ~/.vim and makes removal a one-liner.
# Requires Vim 8+ or any Neovim.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REL="pack/yeet/start/yeet-vim"

usage() { cat <<'EOF'
install.sh -- install the Yeet Vim/Neovim plugin.

Usage: ./install.sh [--symlink] [--vim] [--nvim] [--uninstall] [-h|--help]
  --symlink    Link the source dir instead of copying (edits stay live).
  --vim        Target Vim only (~/.vim).
  --nvim       Target Neovim only (~/.config/nvim).
  --uninstall  Remove a previous install from the selected targets.
  (no target)  Vim, plus Neovim if ~/.config/nvim already exists.

Then make sure your config has:  filetype plugin indent on  |  syntax on
EOF
}

MODE=copy; ACTION=install; WANT_VIM=0; WANT_NVIM=0
for arg in "$@"; do case "$arg" in
  --symlink|--link)     MODE=symlink ;;
  --uninstall|--remove) ACTION=uninstall ;;
  --vim)                WANT_VIM=1 ;;
  --nvim)               WANT_NVIM=1 ;;
  -h|--help)            usage; exit 0 ;;
  *) echo "unknown option: $arg" >&2; usage; exit 2 ;;
esac; done

declare -a BASES=()
if [ "$WANT_VIM" -eq 0 ] && [ "$WANT_NVIM" -eq 0 ]; then
  BASES+=("$HOME/.vim")
  [ -d "$HOME/.config/nvim" ] && BASES+=("$HOME/.config/nvim")
else
  [ "$WANT_VIM" -eq 1 ]  && BASES+=("$HOME/.vim")
  [ "$WANT_NVIM" -eq 1 ] && BASES+=("$HOME/.config/nvim")
fi
[ ${#BASES[@]} -eq 0 ] && { echo "no target selected" >&2; exit 1; }

for base in "${BASES[@]}"; do
  dest="$base/$REL"
  if [ "$ACTION" = uninstall ]; then
    if [ -L "$dest" ] || [ -e "$dest" ]; then rm -rf "$dest"; echo "removed $dest";
    else echo "nothing at $dest"; fi
    continue
  fi
  mkdir -p "$(dirname "$dest")"; rm -rf "$dest"
  if [ "$MODE" = symlink ]; then
    ln -s "$SCRIPT_DIR" "$dest"; echo "linked  $dest -> $SCRIPT_DIR"
  else
    mkdir -p "$dest"
    cp -R "$SCRIPT_DIR/autoload" "$SCRIPT_DIR/ftdetect" "$SCRIPT_DIR/ftplugin" \
          "$SCRIPT_DIR/indent"   "$SCRIPT_DIR/syntax" \
          "$SCRIPT_DIR/lua" "$dest"/
    echo "copied  $dest"
  fi
done

if [ "$ACTION" = install ]; then
  echo; echo "Done. Ensure your config has: filetype plugin indent on | syntax on"
fi
exit 0
