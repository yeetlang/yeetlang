#!/usr/bin/env bash
# Review of Yeet.Foundation.OS, Yeet.System.Sandbox, Yeet.Foundation.Time (2026-12-06).
#   os1    — every file/path call with hostile paths: who lets a native exception out?   (F-1, F-2)
#   os2    — writes that fail, awkward deletes, oversized reads                            (F-3, F-4, F-5)
#   os3    — programs that cannot be started; shell exit statuses                          (F-6, F-7)
#   sb1    — do the Sandbox calls reach a thread that already exists?                      (S-1, S-2)
#   tm1    — impossible dates, far dates, overflow, a zone conversion racing another thread (M-1 … M-4)
#   tzdiff — the module's tz-database reader against the C library, every zone ($1 instants per zone, default 400)
# os1 shows the permission cases only when NOT run as root.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; chmod 755 "$B"; trap 'rm -rf "$B"' EXIT
STD="${YEET_STD:-c++17}"
INC=""; for m in Yeet.Core Yeet.Foundation.OS Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus Yeet.System.Sandbox Yeet.Foundation.Time; do INC="$INC -I$M/$m/extern"; done
OSSRC="$M/Yeet.Core/extern/yeet_core.cpp $M/Yeet.Foundation.OS/extern/yeet_foundation_os.cpp $M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp $M/Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp"
for t in os1 os2 os3; do g++ -std=$STD -w -O1 $INC "$HERE/$t.cpp" $OSSRC -lpthread -o "$B/$t" || exit 1; echo "##### $t"; "$B/$t"; done
g++ -std=$STD -w -O1 $INC "$HERE/sb1.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" "$M/Yeet.System.Sandbox/extern/yeet_system_sandbox.cpp" -lpthread -o "$B/sb1" || exit 1
echo "##### sb1"; "$B/sb1"
TSRC="$M/Yeet.Core/extern/yeet_core.cpp $M/Yeet.Foundation.Time/extern/yeet_foundation_time.cpp"
g++ -std=$STD -w -O1 $INC "$HERE/tm1.cpp" $TSRC -lpthread -o "$B/tm1" || exit 1
echo "##### tm1"; "$B/tm1"
# tzdiff exercises the module's own tz-database reader, which exists only after the fix
echo "##### tzdiff"
if g++ -std=$STD -w -O1 $INC "$HERE/tzdiff.cpp" $TSRC -lpthread -o "$B/tzdiff" 2>/dev/null; then "$B/tzdiff" "${1:-400}"; else echo "   (not built: these sources predate the fix)"; fi
