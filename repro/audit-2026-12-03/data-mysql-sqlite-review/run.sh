#!/usr/bin/env bash
# Review of Yeet.Foundation.Data, Yeet.Database.MySQL, Yeet.Database.SQLite (2026-12-05).
#   types9  — a value sent through each format and back: does it keep its type?   (D-1)
#   strict9 — inputs each format forbids: accepted or refused?                    (D-2 … D-5, D-7)
#   xmlrt   — XML read, then written back                                         (D-6)
#   fuzz9   — ASan/UBSan mutation fuzzer over all six decoders (seconds per format as $1, default 20)
# The MySQL and SQLite findings are reproduced by the modules' own new test files
# (tests/cpp/test_mysql_review_20261205.cpp, test_sqlite_review_20261205.cpp); their
# results against the sources as they were are in mysql-before.txt and sqlite-before.txt.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Foundation.Data/extern"
SRC="$M/Yeet.Foundation.Data/extern/yeet_foundation_data.cpp $M/Yeet.Core/extern/yeet_core.cpp"
for t in types9 strict9 xmlrt; do
  g++ -std=c++17 -w -O1 $INC "$HERE/$t.cpp" $SRC -lpthread -o "$B/$t" || exit 1
  echo "##### $t"; "$B/$t"
done
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined $INC "$HERE/fuzz9.cpp" $SRC -lpthread -o "$B/fuzz9" || exit 1
echo "##### fuzz9"; "$B/fuzz9" "${1:-20}"
