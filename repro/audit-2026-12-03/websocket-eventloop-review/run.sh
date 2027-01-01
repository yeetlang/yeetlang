#!/usr/bin/env bash
# Review of Yeet.Net.WebSocket and Yeet.Foundation.EventLoop (2026-12-04): probes against
# the in-tree sources. Needs g++, OpenSSL and libargon2 dev headers. Takes about two
# minutes: the "silent" cases wait out the 30 s handshake limit, and idle7 sits through
# a 34 s silence on purpose.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; SRC=""
for m in Yeet.Core Yeet.Net.WebSocket Yeet.Net.Sockets Yeet.Foundation.TLS Yeet.Foundation.Crypto Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus; do INC="$INC -I$M/$m/extern"; done
for f in Yeet.Net.WebSocket/extern/yeet_net_websocket.cpp Yeet.Net.Sockets/extern/yeet_net_sockets.cpp Yeet.Foundation.TLS/extern/yeet_foundation_tls.cpp Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp Yeet.Core/extern/yeet_core.cpp; do SRC="$SRC $M/$f"; done
g++ -std=c++17 -w -O1 $INC "$HERE/ws7.cpp" $SRC -lssl -lcrypto -largon2 -lpthread -o "$B/ws7" || exit 1
g++ -std=c++17 -w -O1 $INC "$HERE/idle7.cpp" $SRC -lssl -lcrypto -largon2 -lpthread -o "$B/idle7" || exit 1
for t in inject silent close frames reuse onclose; do "$B/ws7" $t; done
"$B/idle7"
