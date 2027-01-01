#!/usr/bin/env bash
# Review of Yeet.Foundation.Store and Yeet.Foundation.Coordinator (2026-12-06), and what it
# turned up in Yeet.Foundation.Data's DataTree.
#   st1 — the Store's atomic members and tree copies with edge inputs          (T-1, T-2, T-4..T-6)
#   st2 — a tree nested 200,000 deep / one that contains itself: release, copy,
#         Store, lane hand-off, JSON                                            (T-5, T-6)
#   st3 — every Data encoder and walker against the same two trees              (T-7)
#   co1 — Coordinator: huge timeouts, claims after a dropped Coordinator,
#         refused registers, descriptors                                        (C-1..C-3)
#   co2 — Coordinator mixed stress under ThreadSanitizer, then AddressSanitizer
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
inc() { local o=""; for m in "$@"; do o="$o -I$M/$m/extern"; done; echo "$o"; }
CORE="$M/Yeet.Core/extern/yeet_core.cpp"
DATA="$M/Yeet.Foundation.Data/extern/yeet_foundation_data.cpp $M/Yeet.Foundation.Store/extern/yeet_foundation_store.cpp"
BUS="$M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp $M/Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp $M/Yeet.Foundation.Coordinator/extern/yeet_foundation_coordinator.cpp"
SI="$(inc Yeet.Core Yeet.Foundation.Data Yeet.Foundation.Store)"
CI="$(inc Yeet.Core Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus Yeet.Foundation.Coordinator)"
ub() { sed 's/^.*\(runtime error: [^:]*\).*$/   UBSan: \1/' | awk '!seen[$0]++'; }
g++ -std=c++17 -w -O1 -fsanitize=undefined $SI "$HERE/st1.cpp" $CORE $DATA -lpthread -o "$B/st1" || exit 1
echo "##### st1"; timeout 120 "$B/st1" 2>&1 | ub
g++ -std=c++17 -w -O1 $SI "$HERE/st2.cpp" $CORE $DATA -lpthread -o "$B/st2" || exit 1
echo "##### st2"; timeout 200 "$B/st2" 2>&1
g++ -std=c++17 -w -O1 $SI "$HERE/st3.cpp" $CORE $DATA -lpthread -o "$B/st3" || exit 1
echo "##### st3"; timeout 300 "$B/st3" 2>&1
g++ -std=c++17 -w -O1 -fsanitize=undefined $CI "$HERE/co1.cpp" $CORE $BUS -lpthread -o "$B/co1" || exit 1
echo "##### co1"; timeout 200 "$B/co1" 2>&1 | ub
g++ -std=c++17 -w -O1 -g -fsanitize=thread $CI "$HERE/co2.cpp" $CORE $BUS -lpthread -o "$B/co2_tsan" || exit 1
echo "##### co2 (ThreadSanitizer)"
timeout 180 setarch -R "$B/co2_tsan" 2>&1 | grep -v "uncaught exception" | grep "WARNING: ThreadSanitizer\|stress finished" | sed 's/finished: .*; units still claimed/finished; units still claimed/' | sort | uniq -c
g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined $CI "$HERE/co2.cpp" $CORE $BUS -lpthread -o "$B/co2_asan" || exit 1
echo "##### co2 (AddressSanitizer)"
timeout 180 "$B/co2_asan" 2>&1 | grep -v "uncaught exception" | grep "ERROR: AddressSanitizer\|stress finished" | sed 's/finished: .*; units still claimed/finished; units still claimed/' | sort | uniq -c
