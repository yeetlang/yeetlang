#!/usr/bin/env bash
# Fourth adversarial review (2026-12-04): probes against the in-tree sources.
# Needs g++, libcurl, OpenSSL and libargon2 dev headers, python3.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'kill $S 2>/dev/null; rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Net.HTTP/extern -I$M/Yeet.Foundation.EventLoop/extern -I$M/Yeet.Foundation.Crypto/extern"
g++ -std=c++17 -w -O1 $INC "$HERE/http4.cpp" "$M/Yeet.Net.HTTP/extern/yeet_net_http.cpp" "$M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lcurl -lpthread -o "$B/http4" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/crypto4.cpp" "$M/Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp" "$M/Yeet.Core/extern/yeet_core.cpp" -lcrypto -largon2 -lpthread -o "$B/crypto4" || exit 1
python3 "$HERE/server4.py" 18801 >/dev/null 2>&1 & S=$!
sleep 1
for t in nil ows; do "$B/http4" 18801 $t; done
for t in selfsigned notca argon; do "$B/crypto4" $t; done
