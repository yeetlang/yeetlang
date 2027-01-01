#!/usr/bin/env bash
# Review of Yeet.System.DBus (2026-12-06). Needs dbus-daemon and dbus-run-session for db2.
#   db1    — the client against a scripted peer: a message split by a timeout, a big-endian
#            message, hostile bodies, timeouts, a peer that goes away        (D-1..D-5, D-7, D-8)
#   db2    — the client against a real bus: arguments the bus refuses, and a call that
#            arrives while its target is waiting for something else          (D-6, D-10)
#   dbfuzz — random and mutated messages through the receive path under ASan + UBSan
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.System.DBus/extern -I$HERE"
SRC="$M/Yeet.Core/extern/yeet_core.cpp $M/Yeet.System.DBus/extern/yeet_system_dbus.cpp"
g++ -std=c++17 -w -O1 $INC "$HERE/db1.cpp" $SRC -lpthread -o "$B/db1" || exit 1
echo "##### db1"; "$B/db1" 2>&1
g++ -std=c++17 -w -O1 $INC "$HERE/db2.cpp" $SRC -lpthread -o "$B/db2" || exit 1
echo "##### db2"; dbus-run-session -- "$B/db2" 2>&1 | grep -v "^dbus-daemon"
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined $INC "$HERE/dbfuzz.cpp" $SRC -lpthread -o "$B/dbfuzz" || exit 1
echo "##### dbfuzz"; (ulimit -v unlimited; timeout 900 "$B/dbfuzz" "${FUZZ_N:-100000}" 2>&1 | grep "messages:\|ERROR: AddressSanitizer\|runtime error\|allocation-size" | head -5); echo "   exit status ${PIPESTATUS[0]}"
