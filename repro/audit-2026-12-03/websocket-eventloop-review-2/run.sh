#!/usr/bin/env bash
# Second pass on Yeet.Net.WebSocket and Yeet.Foundation.EventLoop (2026-12-05): probes
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; SRC=""
for m in Yeet.Core Yeet.Net.WebSocket Yeet.Net.Sockets Yeet.Foundation.TLS Yeet.Foundation.Crypto Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus; do INC="$INC -I$M/$m/extern"; done
for f in Yeet.Net.WebSocket/extern/yeet_net_websocket.cpp Yeet.Net.Sockets/extern/yeet_net_sockets.cpp Yeet.Foundation.TLS/extern/yeet_foundation_tls.cpp Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp Yeet.Core/extern/yeet_core.cpp; do SRC="$SRC $M/$f"; done
g++ -std=c++17 -w -O1 $INC "$HERE/ws8.cpp" $SRC -lssl -lcrypto -largon2 -lpthread -o "$B/ws8" || exit 1
for t in upgrade stale; do "$B/ws8" $t; done
