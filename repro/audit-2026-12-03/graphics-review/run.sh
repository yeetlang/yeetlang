#!/usr/bin/env bash
# Review of Yeet.Graphics.Bitmap and Yeet.Graphics.Render (2026-12-07).
#   bm1                 — Bitmap sizes whose byte count does not fit, paths, formats (P-1..P-3)
#   window_dead_display — a GL window whose X server goes away: does shouldClose notice? (Q-4)
#   window_title        — a UTF-8 window title, read back from the X server (Q-5)
# The window probes need Xvfb, EGL and xcb; they run on a private virtual display.
# YEET_MODULES=<dir> uses another tree's sources (for "before").
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
V="$HERE/../../../platform/vendor/stb"
B="$(mktemp -d)"; trap 'kill $(cat "$B"/x*.pid 2>/dev/null) 2>/dev/null; rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Foundation.Geometry/extern -I$M/Yeet.Graphics.Bitmap/extern -I$M/Yeet.Graphics.Render/extern -I$V"
CORE="$M/Yeet.Core/extern/yeet_core.cpp"
BMP="$M/Yeet.Graphics.Bitmap/extern/yeet_graphics_bitmap.cpp"
g++ -std=c++17 -w -O1 $INC "$HERE/bm1.cpp" $CORE $BMP -lpthread -o "$B/bm1" || exit 1
echo "##### bm1"; "$B/bm1" 2>&1
REND="$CORE $M/Yeet.Foundation.Geometry/extern/"*.cpp" $BMP $M/Yeet.Graphics.Render/extern/yeet_graphics_render.cpp"
g++ -std=c++17 -w -O1 $INC "$HERE/window_dead_display.cpp" $REND -lEGL -lGLESv2 -lxcb -lpthread -o "$B/dead" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/window_title.cpp" $REND -lEGL -lGLESv2 -lxcb -lpthread -o "$B/title" || exit 1
gcc -w "$HERE/read_title.c" -lxcb -o "$B/read_title" || exit 1
echo "##### window_dead_display"
(Xvfb :93 -screen 0 800x600x24 >/dev/null 2>&1 & echo $! > "$B/x1.pid"); sleep 1
DISPLAY=:93 timeout 30 "$B/dead" "$(cat "$B/x1.pid")" 2>&1 | grep -v libEGL | sed 's/^/   /'
echo "##### window_title  (the title is \"café\": 63 61 66 C3 A9 in UTF-8)"
(Xvfb :94 -screen 0 800x600x24 >/dev/null 2>&1 & echo $! > "$B/x2.pid"); sleep 1
(DISPLAY=:94 "$B/title" >/dev/null 2>&1 &); sleep 1.5
DISPLAY=:94 "$B/read_title" | sed 's/^/   /'
sleep 2
