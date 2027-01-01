#!/usr/bin/env bash
# Review of Yeet.Net.Sockets and Yeet.Foundation.TLS (2026-12-04): probes against the
# in-tree sources. Needs g++, OpenSSL and libargon2 dev headers. The "fdset" case raises
# its own descriptor limit to 4096.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="$HERE/../../../platform/modules"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC=""; SRC=""
for m in Yeet.Core Yeet.Net.Sockets Yeet.Foundation.TLS Yeet.Foundation.Crypto Yeet.Foundation.EventLoop Yeet.Foundation.ControlBus; do INC="$INC -I$M/$m/extern"; done
for f in Yeet.Net.Sockets/extern/yeet_net_sockets.cpp Yeet.Foundation.TLS/extern/yeet_foundation_tls.cpp Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp Yeet.Foundation.EventLoop/extern/yeet_foundation_eventloop.cpp Yeet.Foundation.ControlBus/extern/yeet_foundation_controlbus.cpp Yeet.Core/extern/yeet_core.cpp; do SRC="$SRC $M/$f"; done
g++ -std=c++17 -w -O1 $INC "$HERE/net5.cpp" $SRC -lssl -lcrypto -largon2 -lpthread -o "$B/net5" || exit 1
for t in ipverify closed truncate fdset; do "$B/net5" $t; done
