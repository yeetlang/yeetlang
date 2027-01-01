#!/usr/bin/env bash
# Review of Yeet.Foundation.Stream, .Timer, .Logging, .Reflect and .Geometry (2026-12-06).
#   f1                     — FileStream / NetworkStream / BackgroundTimer / Logger / Vec3 with
#                            edge inputs                                  (W-1, W-2, U-1, U-2, L-1, E-1)
#   u3                     — the timer registry from four threads, under ThreadSanitizer (U-3)
#   reflect_subclasses.yeet — a Reflectable class, a subclass that does not repeat the
#                            protocol and one that does                   (X-1, X-2)
#                            Needs the transpiler and a built SDK (run after `yeet-platform build`).
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$HERE/../../.."
M="${YEET_MODULES:-$ROOT/platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; SRC=""
for m in Yeet.Core Yeet.Foundation.EventLoop Yeet.Foundation.Stream Yeet.Foundation.Timer Yeet.Foundation.Logging Yeet.Foundation.Geometry; do INC="$INC -I$M/$m/extern"; done
for f in Yeet.Core/extern/yeet_core.cpp Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp Yeet.Foundation.Stream/extern/yeet_foundation_stream.cpp Yeet.Foundation.Timer/extern/yeet_foundation_timer.cpp Yeet.Foundation.Logging/extern/yeet_foundation_logging.cpp Yeet.Foundation.Geometry/extern/yeet_foundation_geometry.cpp; do SRC="$SRC $M/$f"; done
g++ -std=c++17 -w -O1 $INC "$HERE/f1.cpp" $SRC -lpthread -o "$B/f1" || exit 1
echo "##### f1"; "$B/f1" 2>&1 | sed 's|/tmp/fprobe\.[A-Za-z0-9]*|<dir>|g'
g++ -std=c++17 -w -O1 -g -fsanitize=thread -I"$M/Yeet.Core/extern" -I"$M/Yeet.Foundation.EventLoop/extern" -I"$M/Yeet.Foundation.Timer/extern" "$HERE/u3.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp" "$M/Yeet.Foundation.Timer/extern/yeet_foundation_timer.cpp" -lpthread -o "$B/u3" || exit 1
echo "##### u3 (ThreadSanitizer): four threads register and cancel timers"
N=$(timeout 180 setarch -R "$B/u3" 2>&1 | grep -c "WARNING: ThreadSanitizer"); if [ "$N" = 0 ]; then echo "   no report"; else echo "   data race reported on the timer registry"; fi
echo "##### reflect_subclasses.yeet"
if [ -z "${YEET_MODULES:-}" ] && python3 "$ROOT/platform/transpiler/yeetc.py" build "$HERE/reflect_subclasses.yeet" -o "$B/reflect" > "$B/build.log" 2>&1 && [ -x "$B/reflect" ]; then
    "$B/reflect"
else
    sed 's/\x1b\[[0-9;]*m//g' "$B/build.log" 2>/dev/null | tr '\r' '\n' | grep "✖\|ℹ" | sed 's/^ */   /' | cut -c1-200
    [ -n "${YEET_MODULES:-}" ] && echo "   (not run: YEET_MODULES points at other sources; this program needs the tree's own SDK)"
fi
