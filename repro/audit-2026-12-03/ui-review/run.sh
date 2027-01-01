#!/usr/bin/env bash
# Review of Yeet.Graphics.UI (2026-12-07).
#   fuzz1  — random hostile operations on every widget kind, headless, under ASan/UBSan (U-1, U-2)
#   undo1  — undo and redo in the text fields (U-7)
#   perf2  — the cost of a frame with one long line; where the caret is drawn (U-11)
#   fd1    — the file dialog on odd directories and starting points (U-8); saving over a file (U-13)
#   misc1  — size hints on a window with no display (U-10); the picture cache (U-9)
#   png1   — a PNG file that stops after its header (U-14)
#   x1     — the WINDOWED backend on a private X server, driven with synthetic input:
#            dropdowns and cut/copy inside each container kind (U-4, U-6)
#   kb1    — what the window names each key on five keyboard layouts (U-12); needs setxkbmap
#   xfuzz  — random input on the windowed backend with handlers that change the tree (found nothing)
# Needs Blend2D, xcb and Xvfb. YEET_MODULES=<dir> uses another tree's sources (for "before").
# SEEDS=<n> sets the fuzz rounds (default 150 / 12).
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC="$(for d in "$M"/*/extern; do printf -- '-I%s ' "$d"; done) -I$HERE/../../../platform/vendor/stb -I/usr/local/include/blend2d -I/usr/include/blend2d -I$HERE"
DEPS="$M/Yeet.Core/extern/yeet_core.cpp $(ls $M/Yeet.Foundation.ControlBus/extern/*.cpp $M/Yeet.Foundation.EventLoop/extern/*.cpp $M/Yeet.Foundation.Timer/extern/*.cpp $M/Yeet.Graphics.Theme/extern/*.cpp $M/Yeet.Graphics.Bitmap/extern/*.cpp $M/Yeet.Foundation.Geometry/extern/*.cpp 2>/dev/null)"
HL="$DEPS $M/Yeet.Graphics.UI/extern/yeet_graphics_ui_headless.cpp"
XW="$DEPS $M/Yeet.Graphics.UI/extern/yeet_graphics_ui.cpp"
SAN="-fsanitize=address,undefined,float-cast-overflow -fsanitize-recover=all -fno-omit-frame-pointer"
quiet() { grep -v '^\[yeet'; }
g++ -std=c++20 -w -O1 -g $INC $SAN "$HERE/fuzz1.cpp" $HL -lblend2d -lpthread -o "$B/fuzz1" || exit 1
echo "##### fuzz1  (${SEEDS:-150} seeds; every sanitizer report is counted, none stops the run)"
ASAN_OPTIONS=detect_leaks=0:halt_on_error=0 "$B/fuzz1" 1 "${SEEDS:-150}" 60 > "$B/f.out" 2> "$B/f.err"
echo "   seeds that ended badly: $(grep -c '^seed' "$B/f.out")"
echo "   distinct source lines with undefined behaviour: $(grep 'runtime error' "$B/f.err" | sed -E 's/^.*\/(yeet_[a-z_]+\.h:[0-9]+):.*/\1/' | sort -u | wc -l)"
echo "   memory errors: $(grep -c 'ERROR: AddressSanitizer' "$B/f.err")$(grep 'SUMMARY: AddressSanitizer' "$B/f.err" | sed -E 's/SUMMARY: AddressSanitizer: ([a-z-]+).*/ (\1)/' | sort -u | tr '\n' ' ')"
grep -A12 'ERROR: AddressSanitizer' "$B/f.err" | grep -o 'Yeet::Graphics::UI::[A-Za-z_:]*' | head -3 | sed 's/^/      in /'
g++ -std=c++20 -w -O1 $INC "$HERE/undo1.cpp" $HL -lblend2d -lpthread -o "$B/undo1" || exit 1
echo "##### undo1"; "$B/undo1" 2>&1 | quiet
g++ -std=c++20 -w -O2 $INC "$HERE/perf2.cpp" $HL -lblend2d -lpthread -o "$B/perf2" || exit 1
echo "##### perf2"; "$B/perf2" 2>&1 | quiet
g++ -std=c++20 -w -O1 $INC "$HERE/fd1.cpp" $HL -lblend2d -lpthread -o "$B/fd1" || exit 1
echo "##### fd1"; "$B/fd1" 20 2>&1 | quiet
g++ -std=c++20 -w -O1 $INC "$HERE/png1.cpp" $HL -lblend2d -lpthread -o "$B/png1" || exit 1
echo "##### png1"; "$B/png1" 2>&1 | quiet
g++ -std=c++20 -w -O1 $INC "$HERE/misc1.cpp" $XW -lblend2d -lxcb -lpthread -ldl -o "$B/misc1" || exit 1
echo "##### misc1"; "$B/misc1" 2>&1 | quiet
g++ -std=c++20 -w -O1 $INC "$HERE/x1.cpp" $XW -lblend2d -lxcb -lpthread -ldl -o "$B/x1" || exit 1
echo "##### x1"; xvfb-run -a -s "-screen 0 1280x1024x24 -noreset" "$B/x1" 2>&1 | quiet
KM=""; [ -f "$M/Yeet.Graphics.UI/extern/yeet_graphics_ui_keymap.h" ] && KM="-DHAVE_UI_KEYMAP"
g++ -std=c++20 -w -O1 $INC $KM "$HERE/kb1.cpp" $XW -lblend2d -lxcb -lpthread -ldl -o "$B/kb1" || exit 1
echo "##### kb1"
xvfb-run -a -s "-screen 0 1280x1024x24 -noreset" bash -c '
  for l in "us" "de" "fr" "us -variant intl" "us,ru"; do setxkbmap $l; if [ "$l" = "us -variant intl" ]; then "$0" "$l" 48; else "$0" "$l"; fi; done' "$B/kb1" 2>&1 | quiet
g++ -std=c++20 -w -O1 -g $INC -fsanitize=address,undefined -fno-omit-frame-pointer "$HERE/xfuzz.cpp" $XW -lblend2d -lxcb -lpthread -ldl -o "$B/xfuzz" || exit 1
echo "##### xfuzz  (${XSEEDS:-12} seeds)"
XH_PAUSE_US=2500 ASAN_OPTIONS=detect_leaks=0 xvfb-run -a -s "-screen 0 1280x1024x24 -noreset" "$B/xfuzz" 1 "${XSEEDS:-12}" 120 2>&1 | quiet | tail -3
