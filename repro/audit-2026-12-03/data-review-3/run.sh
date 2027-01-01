#!/usr/bin/env bash
# Third pass on Yeet.Foundation.Data (2026-12-05): the DataTree path API (P-1 … P-5) and
# XML / CSV round trips (P-6).
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined -I"$M/Yeet.Core/extern" -I"$M/Yeet.Foundation.Data/extern" "$HERE/tree.cpp" \
    "$M/Yeet.Foundation.Data/extern/yeet_foundation_data.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lpthread -o "$B/tree" || exit 1
"$B/tree"
