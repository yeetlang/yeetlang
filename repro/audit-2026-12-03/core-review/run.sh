#!/usr/bin/env bash
# Review of Yeet.Core (2026-12-06).
#   rx1  — time of [String matches:] as the input grows (K-2), then results against std::regex
#   rx2  — first match of random patterns against a real ECMAScript engine; needs `node`   (K-1)
#          ($1 cases, default 200000; $2 seed, default 7). Node's own backtracking can stall
#          on some seeds — that is node, not Yeet; try another seed.
#   b64  — base64/base32 decoding of non-canonical input                                   (K-4)
#   coll, lintcheck (LINTCHECK=1) — see below
# core-before.txt: the new test file run against the sources as they were.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
for t in rx1 rx2 b64; do g++ -std=c++17 -w -O2 -I"$M/Yeet.Core/extern" "$HERE/$t.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lpthread -o "$B/$t" || exit 1; done
echo "##### rx1"; timeout 300 "$B/rx1" 3000
echo "##### rx2"
if command -v node >/dev/null; then (cd "$B" && ./rx2 "${1:-200000}" "${2:-7}" 2>/dev/null && cp "$HERE/rx2.js" . && timeout 120 node rx2.js); else echo "   (node not found: skipped)"; fi
echo "##### b64"; "$B/b64"
# coll — YeetMap / YeetSet against a plain reference, random operations, ASan/UBSan (second pass: sound)
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined -I"$M/Yeet.Core/extern" "$HERE/coll.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lpthread -o "$B/coll" || exit 1
echo "##### coll"; "$B/coll" 300
# lintcheck — the build warning's pattern check (platform/transpiler/regex_lint.py) against what the
# real engine measures (quad), on random patterns. Slow: about four minutes for 1,500 patterns.
if [ "${LINTCHECK:-0}" = 1 ]; then
  g++ -std=c++17 -w -O2 -I"$M/Yeet.Core/extern" "$HERE/quad.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lpthread -o "$B/quad" || exit 1
  echo "##### lintcheck"; QUAD="$B/quad" python3 "$HERE/lintcheck.py" 1500 5
fi
