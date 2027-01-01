#!/usr/bin/env bash
# Review of Yeet.Graphics.Theme (2026-12-07).
#   th1 — the editing registry and the live one (TH-1), values of the wrong kind (TH-2),
#         long `extends` chains and many roles (TH-3), loadFromFile on things that are
#         not theme files (TH-4), text cut off mid-string (TH-5)
# Each case runs in its own process under a 4 GiB limit and a timer.
# YEET_MODULES=<dir> uses another tree's sources (for "before").
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
T="$M/Yeet.Graphics.Theme/extern"
# what `loadEditingFromFile:` does first, as that tree's module.json routes it
if grep -q clearOwnStyles "$T/yeet_graphics_theme.h"; then CLR='ThemeRegistry::editing().clearOwnStyles()'; else CLR='ThemeRegistry::editing().clearStyles()'; fi
INC="$(for d in "$M"/*/extern; do printf -- '-I%s ' "$d"; done)"
g++ -std=c++17 -w -O1 $INC "-DTHEME_EDITING_CLEAR=$CLR" "$HERE/th1.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$T/yeet_graphics_theme.cpp" -lpthread -o "$B/th1" || exit 1
echo "##### th1"; "$B/th1" 2>&1
