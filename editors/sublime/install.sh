#!/usr/bin/env bash
set -euo pipefail

# install.sh -- install the Yeet Sublime Text package.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PKG_SRC="$SCRIPT_DIR/Yeet"

usage() { cat <<'EOF'
install.sh -- install the Yeet Sublime Text package.

Usage: ./install.sh [--symlink] [--uninstall] [-h|--help]
  --symlink    Link the package dir instead of copying (Sublime hot-reloads).
  --uninstall  Remove a previous install.

Detects the Sublime Packages directory on Linux and macOS (ST4 and ST3).
On Windows, run under WSL/Git-Bash, or copy editors/sublime/Yeet into
%APPDATA%\Sublime Text\Packages\ by hand.
EOF
}

MODE=copy; ACTION=install
for arg in "$@"; do case "$arg" in
  --symlink|--link)     MODE=symlink ;;
  --uninstall|--remove) ACTION=uninstall ;;
  -h|--help)            usage; exit 0 ;;
  *) echo "unknown option: $arg" >&2; usage; exit 2 ;;
esac; done

[ -d "$PKG_SRC" ] || { echo "package source not found: $PKG_SRC" >&2; exit 1; }

declare -a CAND=()
case "$(uname -s)" in
  Linux)  CAND+=("$HOME/.config/sublime-text/Packages" \
                 "$HOME/.config/sublime-text-3/Packages") ;;
  Darwin) CAND+=("$HOME/Library/Application Support/Sublime Text/Packages" \
                 "$HOME/Library/Application Support/Sublime Text 3/Packages") ;;
  *) echo "Unsupported OS for auto-detect. See --help." >&2; exit 1 ;;
esac

PKGDIR=""
for c in "${CAND[@]}"; do [ -d "$c" ] && { PKGDIR="$c"; break; }; done
[ -z "$PKGDIR" ] && PKGDIR="${CAND[0]}"   # default to the ST4 path
dest="$PKGDIR/Yeet"

if [ "$ACTION" = uninstall ]; then
  if [ -L "$dest" ] || [ -e "$dest" ]; then rm -rf "$dest"; echo "removed $dest";
  else echo "nothing at $dest"; fi
  exit 0
fi

mkdir -p "$PKGDIR"; rm -rf "$dest"
if [ "$MODE" = symlink ]; then ln -s "$PKG_SRC" "$dest"; echo "linked  $dest -> $PKG_SRC";
else cp -R "$PKG_SRC" "$dest"; echo "copied  $dest"; fi
echo; echo "Done. Highlighting is live; linting and builds use the 'yeet' CLI from \$PATH or the installed SDK (~/.config/yeet/sdk/bin)."
exit 0
