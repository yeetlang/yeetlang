#!/usr/bin/env bash
# Review of Yeet.Foundation.ControlBus and Core's lane runtime (2026-12-06).
#   cb1   — Broker cells, the event-log reader, the worker pool                      (B-1..B-5)
#           (runs as user "nobody" when started as root: the thread-limit case needs a
#            non-root user)
#   cb2   — memory held after subscriptions end; dispatch edge cases                 (B-6..B-8, B-10)
#           The "handler publishes its own topic" case ends in a stack overflow HERE because
#           the handler is plain C++; Yeet code has the call-depth guard (see the Yeet test
#           testHandlerPublishingItsOwnTopicDoesNotKillTheProcess).
#   lane1 — pump / sleep / timed wait with very large and negative durations         (B-9)
#   race1 — mixed stress under ThreadSanitizer, then AddressSanitizer                (sound)
#   life1 — Brokers destroyed with queued messages, under AddressSanitizer           (sound)
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; chmod 755 "$B"; trap 'rm -rf "$B"' EXIT
INC=""; for m in Yeet.Core Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus; do INC="$INC -I$M/$m/extern"; done
SRC="$M/Yeet.Core/extern/yeet_core.cpp $M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp $M/Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp"
cc() { g++ -std=c++17 -w -O1 -g "$@" $INC $SRC -lpthread || exit 1; }
cc -fsanitize=undefined "$HERE/cb1.cpp" -o "$B/cb1"; chmod 755 "$B/cb1"
echo "##### cb1"
if [ "$(id -u)" = 0 ]; then timeout 60 su -s /bin/sh nobody -c "$B/cb1" 2>&1; else timeout 60 "$B/cb1" 2>&1; fi | sed 's/^.*\(runtime error: [^:]*\).*$/   UBSan: \1/'
LIM=""; grep -q setLogPayloadLimit "$M/Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.h" && LIM="-DHAVE_LOG_LIMIT"
cc $LIM "$HERE/cb2.cpp" -o "$B/cb2";  echo "##### cb2";  timeout 120 "$B/cb2" 2>&1
cc -fsanitize=undefined "$HERE/lane1.cpp" -o "$B/lane1"; echo "##### lane1"
timeout 120 "$B/lane1" 2>&1 | sed 's/^.*\(runtime error: [^:]*\).*$/   UBSan: \1/' | awk '!seen[$0]++'
cc -fsanitize=thread "$HERE/race1.cpp" -o "$B/race1_tsan"; echo "##### race1 (ThreadSanitizer)"
timeout 180 setarch -R "$B/race1_tsan" 2>&1 | grep -v "uncaught exception" | grep "WARNING: ThreadSanitizer\|stress finished" | sort | uniq -c
cc -fsanitize=address,undefined "$HERE/race1.cpp" -o "$B/race1_asan"; echo "##### race1 (AddressSanitizer)"
timeout 180 "$B/race1_asan" 2>&1 | grep -v "uncaught exception" | grep "ERROR: AddressSanitizer\|runtime error\|stress finished" | sort | uniq -c
cc -fsanitize=address,undefined "$HERE/life1.cpp" -o "$B/life1"; echo "##### life1 (AddressSanitizer)"
timeout 180 "$B/life1" 2>&1 | grep -v "uncaught exception" | grep "ERROR: AddressSanitizer\|runtime error\|lifetimes finished" | sort | uniq -c
