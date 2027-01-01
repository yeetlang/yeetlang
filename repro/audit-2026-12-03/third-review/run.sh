#!/usr/bin/env bash
# Third adversarial review (2026-12-04): probes against the in-tree sources.
# Needs g++, libcurl, OpenSSL and libargon2 dev headers, python3. The "argon" case
# allocates about 2 GiB: that finding (T-6) is open, awaiting a decision on the limit.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'kill $S 2>/dev/null; rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Net.HTTP/extern -I$M/Yeet.Foundation.EventLoop/extern -I$M/Yeet.Foundation.Crypto/extern"
HTTP="$M/Yeet.Net.HTTP/extern/yeet_net_http.cpp $M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp $M/Yeet.Core/extern/yeet_core.cpp"
CRY="$M/Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp"
g++ -std=c++17 -w -O1 $INC "$HERE/http3.cpp" $HTTP -lcurl -lpthread -o "$B/http3" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/host3.cpp" $HTTP -lcurl -lpthread -o "$B/host3" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/before3.cpp" $HTTP $CRY -lcurl -lcrypto -largon2 -lpthread -o "$B/before3" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/crypto3.cpp" $CRY "$M/Yeet.Core/extern/yeet_core.cpp" -lcrypto -largon2 -lpthread -o "$B/crypto3" || exit 1
python3 "$HERE/server3.py" 18701 >/dev/null 2>&1 & S=$!
sleep 1
for t in userinfo location redact mode chain; do "$B/http3" 18701 $t; done
"$B/host3" 18701
"$B/before3" 18701
for t in pbkdf2 misc argon; do "$B/crypto3" $t; done
