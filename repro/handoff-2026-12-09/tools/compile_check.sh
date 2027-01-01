#!/usr/bin/env bash
# compile_check.sh <yeet repo root> <entry.yeet>
# Transpile with the headless UI variant (Blend2D offscreen, no XCB) and run
# `g++ -std=c++17 -fsyntax-only` on the result against the repo's module headers.
# Prints "C++ OK" or the first g++ errors.
#
# Needs Blend2D HEADERS only (no library, no link): set BLEND2D_INC to the directory
# that contains blend2d/blend2d.h (default: /usr/local/include/blend2d, /usr/include).
# A git checkout of github.com/blend2d/blend2d works as-is: BLEND2D_INC=<checkout>.
#
# Known headless-only gaps (not bugs in a real XCB build): the headless Window has no
# registerTimer:withInterval: / startTimer: / stopTimer: / cancelTimer:, fillRect:,
# fillRectClick, onRightClick:. Those errors are filtered out.
set -uo pipefail
ROOT="$(cd "$1" && pwd)"; ENTRY="$2"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
B2D="${BLEND2D_INC:-}"
if [ -z "$B2D" ]; then
    for c in /usr/local/include/blend2d /usr/local/include /usr/include; do
        [ -f "$c/blend2d/blend2d.h" ] && B2D="$c" && break
    done
fi
[ -z "$B2D" ] && { echo "compile_check: Blend2D headers not found; set BLEND2D_INC" >&2; exit 2; }
INC=""
for d in "$ROOT"/platform/modules/*/extern; do INC="$INC -I$d"; done
INC="$INC -I$ROOT/platform/vendor -I$ROOT/platform/vendor/stb -I$B2D"
CPP="$(mktemp --suffix=.cpp)"; trap 'rm -f "$CPP"' EXIT
if ! python3 "$HERE/headless_emit.py" "$ROOT/platform/transpiler" "$ENTRY" "$CPP" >/dev/null 2>&1; then
    echo "transpile refused (a Yeet diagnostic - run yeetc check for it)"; exit 0
fi
ERR="$(g++ -std=c++17 -fsyntax-only $INC "$CPP" 2>&1 | grep ' error: ' \
      | grep -vE "registerTimer|startTimer|stopTimer|cancelTimer|'fillRect'|fillRectClick|onRightClick" \
      | sed 's/^[^:]*:[0-9]*:[0-9]*: //' | head -1 | cut -c1-170)"
if [ -n "$ERR" ]; then echo "FAILS IN C++: $ERR"; else echo "C++ OK"; fi
