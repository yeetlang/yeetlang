#!/usr/bin/env bash
# Second pass on Yeet.Net.Sockets / Yeet.Foundation.TLS (2026-12-04). Needs g++, OpenSSL
# and libargon2 dev headers, and `script` (util-linux) for the terminal case.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; SRC=""
for m in Yeet.Core Yeet.Net.Sockets Yeet.Foundation.TLS Yeet.Foundation.Crypto Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus; do INC="$INC -I$M/$m/extern"; done
for f in Yeet.Net.Sockets/extern/yeet_net_sockets.cpp Yeet.Foundation.TLS/extern/yeet_foundation_tls.cpp Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp Yeet.Core/extern/yeet_core.cpp; do SRC="$SRC $M/$f"; done
g++ -std=c++17 -w -O1 $INC "$HERE/net6.cpp" $SRC -lssl -lcrypto -largon2 -lpthread -o "$B/net6" || exit 1
(ulimit -n 256; "$B/net6" emfile)
echo "== an encrypted key file, run from a terminal (a pty), nobody typing"
timeout 8 script -qec "$B/net6 passphrase" /dev/null < /dev/null | tr -d '\r' | head -3
echo "   exit ${PIPESTATUS[0]} (124 = it was still waiting for a passphrase after 8 s)"
