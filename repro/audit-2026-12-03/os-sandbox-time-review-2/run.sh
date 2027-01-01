#!/usr/bin/env bash
# Second pass on Yeet.Foundation.OS and Yeet.Foundation.Time (2026-12-06).
#   os4 — move/copy edge cases, argument forms, Unix socket reads      (G-1 … G-5)
#   tm2 — formatting, parsing and daylight-saving edge cases           (N-1, N-2)
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; for m in Yeet.Core Yeet.Foundation.OS Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus Yeet.Foundation.Time; do INC="$INC -I$M/$m/extern"; done
g++ -std=c++17 -w -O1 $INC "$HERE/os4.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Foundation.OS/extern/yeet_foundation_os.cpp" "$M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp" "$M/Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp" -lpthread -o "$B/os4" || exit 1
echo "##### os4"; timeout 120 "$B/os4"
g++ -std=c++17 -w -O1 $INC "$HERE/tm2.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.Foundation.Time/extern/yeet_foundation_time.cpp" -lpthread -o "$B/tm2" || exit 1
echo "##### tm2"; "$B/tm2"
