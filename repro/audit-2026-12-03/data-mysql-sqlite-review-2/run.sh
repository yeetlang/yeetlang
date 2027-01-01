#!/usr/bin/env bash
# Second pass on Yeet.Foundation.Data and Yeet.Database.MySQL (2026-12-05).
#   rt2    — which values change in an encode→decode round trip, per format      (R-1 … R-3)
#   rt     — the same over random typed trees, compared by value ($1 trees, default 20000)
#   myfuzz — ASan/UBSan fuzz of the MySQL handshake and result parsing ($2 seconds per stream, default 15)   (Q-8)
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
M="${YEET_MODULES:-$HERE/../../../platform/modules}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
INC="-I$M/Yeet.Core/extern -I$M/Yeet.Foundation.Data/extern"
SRC="$M/Yeet.Foundation.Data/extern/yeet_foundation_data.cpp $M/Yeet.Core/extern/yeet_core.cpp"
for t in rt2 rt; do g++ -std=c++17 -w -O1 -g -fsanitize=address,undefined $INC "$HERE/$t.cpp" $SRC -lpthread -o "$B/$t" || exit 1; done
echo "##### rt2"; "$B/rt2"
echo "##### rt";  "$B/rt" "${1:-20000}"
for m in Yeet.Foundation.TLS Yeet.Foundation.Crypto Yeet.Database.MySQL; do INC="$INC -I$M/$m/extern"; done
SRC="$SRC $M/Yeet.Foundation.TLS/extern/yeet_foundation_tls.cpp $M/Yeet.Foundation.Crypto/extern/yeet_foundation_crypto.cpp $M/Yeet.Database.MySQL/extern/yeet_database_mysql.cpp"
g++ -std=c++20 -w -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined $INC "$HERE/myfuzz.cpp" $SRC -lssl -lcrypto -largon2 -lpthread -o "$B/myfuzz" || exit 1
echo "##### myfuzz"; "$B/myfuzz" "${2:-15}"
