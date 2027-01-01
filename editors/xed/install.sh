#!/usr/bin/env bash
set -euo pipefail

# install.sh -- install the Yeet GtkSourceView language spec (xed, gedit, pluma).
# Linux only (GtkSourceView is GTK).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LANG_SRC="$SCRIPT_DIR/yeet.lang"

usage() { cat <<'EOF'
install.sh -- install the Yeet GtkSourceView language spec (xed, gedit, pluma).

Usage: ./install.sh [--symlink] [--system] [--v3] [--v4] [--uninstall] [-h|--help]
  --symlink    Link yeet.lang instead of copying.
  --system     Install to /usr/share (all users; uses sudo). Default: per-user.
  --v3 / --v4  Force GtkSourceView 3.0 / 4. Default: auto-detect (both if unsure).
  --uninstall  Remove a previous install.

Restart xed after installing.
EOF
}

MODE=copy; ACTION=install; SYSTEM=0; FORCE_V=""
for arg in "$@"; do case "$arg" in
  --symlink|--link)     MODE=symlink ;;
  --system)             SYSTEM=1 ;;
  --v3)                 FORCE_V="3.0" ;;
  --v4)                 FORCE_V="4" ;;
  --uninstall|--remove) ACTION=uninstall ;;
  -h|--help)            usage; exit 0 ;;
  *) echo "unknown option: $arg" >&2; usage; exit 2 ;;
esac; done

[ -f "$LANG_SRC" ] || { echo "language spec not found: $LANG_SRC" >&2; exit 1; }

if [ "$SYSTEM" -eq 1 ]; then BASE="/usr/share"; else BASE="$HOME/.local/share"; fi

declare -a VERS=()
if [ -n "$FORCE_V" ]; then VERS+=("$FORCE_V")
else
  [ -d "/usr/share/gtksourceview-4" ]   && VERS+=("4")
  [ -d "/usr/share/gtksourceview-3.0" ] && VERS+=("3.0")
  [ ${#VERS[@]} -eq 0 ] && VERS+=("4" "3.0")   # unsure: cover both
fi

SUDO=""
if [ "$SYSTEM" -eq 1 ] && [ "$(id -u)" -ne 0 ]; then SUDO="sudo"; fi

for v in "${VERS[@]}"; do
  dir="$BASE/gtksourceview-$v/language-specs"; dest="$dir/yeet.lang"
  if [ "$ACTION" = uninstall ]; then
    if [ -L "$dest" ] || [ -e "$dest" ]; then $SUDO rm -f "$dest"; echo "removed $dest";
    else echo "nothing at $dest"; fi
    continue
  fi
  $SUDO mkdir -p "$dir"
  if [ "$MODE" = symlink ]; then $SUDO ln -sf "$LANG_SRC" "$dest"; echo "linked  $dest -> $LANG_SRC";
  else $SUDO cp -f "$LANG_SRC" "$dest"; echo "copied  $dest"; fi
done

if [ "$ACTION" = install ]; then
  echo; echo "Done. Fully quit and reopen xed. (View -> Highlight Mode -> Sources -> Yeet)"
fi
exit 0
