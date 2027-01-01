#!/bin/bash
# Runs the C++ tests of Observe, Logging and OTLP on a machine WITHOUT Catch2 or libcurl
# headers, against two stand-ins kept here:
#   catch2/catch_all.hpp     the handful of Catch2 macros those tests use
#   fakenet/yeet_net_http.h  a small blocking socket HTTP client with the libcurl client's
#                            interface as far as the OTLP exporter uses it (timeout, CancelToken)
# This is how the 2026-12-16 fixes were checked on the audit box. It is NOT a substitute for
# the real gate (`yeet-platform test …` with Catch2 and libcurl): run that too.
#
# Usage: ./run_cpp_tests.sh /path/to/yeetlang
root="${1:?path to the repository root}"; here="$(cd "$(dirname "$0")" && pwd)"
M="$root/platform/modules"
inc=""; for d in "$M"/*/extern; do inc="$inc -I$d"; done
build_run() {   # <label> <extra -I first> <sources…>
  label="$1"; first="$2"; shift 2
  out=$(mktemp)
  g++ -std=c++17 -O1 -w $first -I"$here" $inc "$@" "$here/catch_main.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lpthread -o "$out" 2>&1 | grep -E 'error|undefined reference' | head -5
  printf "%-34s " "$label"; timeout 600 "$out" 2>/dev/null | tail -1; rm -f "$out"
}
O="$M/Yeet.Foundation.Observe"; L="$M/Yeet.Foundation.Logging"; S="$M/Yeet.Foundation.Stream"; X="$M/Yeet.Net.OTLP"
build_run test_observe.cpp "" "$O/tests/cpp/test_observe.cpp" "$O/extern/yeet_foundation_observe.cpp"
build_run test_observe_trace.cpp "" "$O/tests/cpp/test_observe_trace.cpp" "$O/extern/yeet_foundation_observe.cpp"
for t in "$L"/tests/cpp/*.cpp; do
  build_run "$(basename "$t")" "" "$t" "$L/extern/yeet_foundation_logging.cpp" "$O/extern/yeet_foundation_observe.cpp" "$S"/extern/*.cpp
done
build_run "test_otlp.cpp (socket client)" "-I$here/fakenet" "$X/tests/cpp/test_otlp.cpp" "$X/extern/yeet_net_otlp.cpp" "$O/extern/yeet_foundation_observe.cpp"
