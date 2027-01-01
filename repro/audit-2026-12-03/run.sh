#!/usr/bin/env bash
# Builds and runs the audit harnesses against the in-tree module sources, so the
# output shows what the tree does now.
#
# Needs: g++ (C++20), OpenSSL 3 headers, libcurl (the runtime .so is enough), python3.
# Usage: ./run.sh            everything except the Retry-After timing case
#        ./run.sh --slow     also time the Retry-After case in an optimised build. On the
#                            fixed tree it takes the 2-minute cap; on the audited tree it
#                            did not return (stop it with Ctrl-C).
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../platform/modules"
SRV=""
B="$(mktemp -d)"; trap '[ -n "$SRV" ] && kill $SRV 2>/dev/null; rm -rf "$B"' EXIT
CURL="$(ls /usr/lib/*/libcurl.so.4 2>/dev/null | head -1)"; CURL="${CURL:--lcurl}"
ARGON=""; [ -f /usr/include/argon2.h ] && ARGON="-largon2"     # the module uses it when the header is there
CORE="$M/Yeet.Core/extern/yeet_core.cpp"
CRY="$M/Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp"
TLS="$M/Yeet.Foundation.TLS/extern/yeet_foundation_tls.cpp"
HTTP="$M/Yeet.Net.HTTP/extern/yeet_net_http.cpp $M/Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp"
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Foundation.Crypto/extern -I$M/Yeet.Foundation.TLS/extern -I$M/Yeet.Net.HTTP/extern -I$M/Yeet.Foundation.EventLoop/extern"
SAN="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
CXX="g++ -std=c++20 -w"
echo "building…" >&2
$CXX -O2  $INC "$HERE/crypto_review.cpp" $CRY $CORE -lcrypto $ARGON -lpthread -o "$B/crypto"      || exit 1
$CXX $SAN $INC "$HERE/crypto_review.cpp" $CRY $CORE -lcrypto $ARGON -lpthread -o "$B/crypto_san"  || exit 1
$CXX -O2  $INC "$HERE/crypto_diff.cpp"   $CRY $CORE -lcrypto $ARGON -lpthread -o "$B/cdiff"       || exit 1
$CXX -O2  $INC "$HERE/tls_errq.cpp" $TLS $CRY $CORE -lssl -lcrypto $ARGON -lpthread -o "$B/tls"   || exit 1
$CXX -O2  $INC "$HERE/http_review.cpp" $HTTP $CORE $CURL -lpthread -o "$B/http"                   || exit 1
$CXX $SAN $INC "$HERE/http_review.cpp" $HTTP $CORE $CURL -lpthread -o "$B/http_san"               || exit 1

echo; echo "######## Yeet.Foundation.Crypto (optimised build)"
for t in perf trunc claims b64 errq subject; do "$B/crypto" $t; done
echo; echo "######## Yeet.Foundation.Crypto (UBSan; no lines here means no reports)"
for t in claims days; do "$B/crypto_san" $t 2>&1 | grep -E "runtime error|threw"; done
echo; echo "######## Crypto outputs against the vectors recorded from the hand-written code"
if "$B/cdiff" vectors | cmp -s - "$HERE/crypto_vectors_original.txt"; then
    echo "   692 digest / HMAC / PBKDF2 / HS256 / Base64 lines: identical"
else
    echo "   DIFFERENT from crypto_vectors_original.txt"
fi
echo -n "   blobs and a password hash made by the hand-written code: "; "$B/cdiff" open "$HERE/crypto_blobs_original.txt"
echo; echo "######## Crypto -> TLS error-queue interaction"
"$B/tls"

PORT=18480; python3 "$HERE/server.py" $PORT >/dev/null 2>&1 & SRV=$!; sleep 1
echo; echo "######## Yeet.Net.HTTP (optimised build)"
for t in async redir download sink sse post-retry url; do "$B/http" $PORT $t; done
echo; echo "######## Yeet.Net.HTTP (ASan / LSan / UBSan; no lines after a heading means no reports)"
export ASAN_OPTIONS=detect_leaks=1
echo "-- async POST"
"$B/http_san" $PORT async 2>&1 | grep -E "ERROR: AddressSanitizer|READ of size|curl_multi_socket_action|server received" | head -3
echo "-- 100 rejected requests"
"$B/http_san" $PORT leak  2>&1 | grep -E "rejected|SUMMARY"
echo "-- throwing StreamSink"
"$B/http_san" $PORT sink  2>&1 | grep -E "reached the caller|SUMMARY"
if [ "${1:-}" = "--slow" ]; then
  kill $SRV; python3 "$HERE/server.py" $PORT >/dev/null 2>&1 & SRV=$!; sleep 1
  echo "-- Retry-After: 9223372036854775807, optimised build, caller timeout the 30 s default"
  ( time "$B/http" $PORT retryafter ) 2>&1 | grep -E "final status|real"
fi
