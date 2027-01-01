#!/bin/bash
# Builds the real exporter against a stub HTTP client (fake/yeet_net_http.h), so no libcurl is needed.
# Usage: ./run.sh /path/to/yeetlang
M="${1:?path to the repository root}/platform/modules"
for t in interval_overflow start_stop_race destructor_blocks drop_path_cost; do
  g++ -std=c++17 -O1 -w -Ifake -I$M/Yeet.Net.OTLP/extern -I$M/Yeet.Foundation.Observe/extern -I$M/Yeet.Core/extern \
      $t.cpp $M/Yeet.Net.OTLP/extern/yeet_net_otlp.cpp $M/Yeet.Foundation.Observe/extern/yeet_foundation_observe.cpp \
      $M/Yeet.Core/extern/yeet_core.cpp -lpthread -o $t || exit 1
  echo "== $t"; timeout 120 ./$t
done
