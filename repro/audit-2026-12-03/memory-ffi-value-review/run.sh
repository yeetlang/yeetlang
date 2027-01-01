#!/usr/bin/env bash
# Review of Yeet.System.Memory, Yeet.System.FFI and Core's Value type (2026-12-06).
#   mem1 — MemoryMap: what gets opened, byte values, sync, descriptor inheritance, and a
#          region shrunk by whoever else holds its fd                       (R-1..R-6)
#   val1 — Value: over edge numbers and strings, is == transitive, do equal values hash
#          alike, do comparisons match exact arithmetic, and is any operator undefined
#          behaviour (UBSan)                                                (V-1, open)
# FFI's Pointer is an opaque address with five trivial members; nothing to probe.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
SP=""; grep -q get_isShrinkProof "$M/Yeet.System.Memory/extern/yeet_system_memory.h" && SP="-DHAVE_SHRINKPROOF"
g++ -std=c++17 -w -O1 $SP -I"$M/Yeet.Core/extern" -I"$M/Yeet.System.Memory/extern" "$HERE/mem1.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.System.Memory/extern/yeet_system_memory.cpp" -lpthread -o "$B/mem1" || exit 1
echo "##### mem1"; "$B/mem1" 2>&1 | sed 's|/tmp/memprobe\.[A-Za-z0-9]*|<dir>|g'
g++ -std=c++17 -w -O1 -fsanitize=undefined -I"$M/Yeet.Core/extern" "$HERE/val1.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lpthread -o "$B/val1" || exit 1
echo "##### val1"; "$B/val1" 2>&1 | sed 's/^.*\(runtime error: .*\)$/   UBSan: \1/' | awk '!s[$0]++'
