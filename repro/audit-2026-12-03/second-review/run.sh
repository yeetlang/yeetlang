#!/usr/bin/env bash
# Second adversarial review (2026-12-03, after the fixes): probes against the in-tree sources.
# Needs g++, libcurl and OpenSSL dev headers, python3. The "cap" case moves 2 x 135 MiB over loopback.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'kill $S1 $S2 2>/dev/null; rm -rf "$B"' EXIT
ARGON=""; [ -f /usr/include/argon2.h ] && ARGON="-largon2"
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Net.HTTP/extern -I$M/Yeet.Foundation.EventLoop/extern -I$M/Yeet.Foundation.Crypto/extern"
g++ -std=c++17 -w -O1 $INC "$HERE/http2.cpp" "$M/Yeet.Net.HTTP/extern/yeet_net_http.cpp" "$M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lcurl -lpthread -o "$B/http2" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/crypto2.cpp" "$M/Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lcrypto $ARGON -lpthread -o "$B/crypto2" || exit 1
python3 "$HERE/server2.py" 18601 18602 >/dev/null 2>&1 & S1=$!
python3 "$HERE/server2.py" 18602 18601 >/dev/null 2>&1 & S2=$!
sleep 1
for t in case redir url retries cap; do "$B/http2" 18601 18602 $t; done
for t in shorthash misc; do "$B/crypto2" $t; done
