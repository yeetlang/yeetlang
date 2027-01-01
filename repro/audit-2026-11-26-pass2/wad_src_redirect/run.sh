#!/usr/bin/env bash
# P2-5 — a wad's yeet.json "src" redirects the compiler to a directory the lock hash never walks
# (Fetcher.contentHash hashes the fixed names `src extern yeet.json`), including one outside the wad.
# Usage: TRANSPILER_DIR=/path/to/platform/transpiler ./run.sh
set -eu
T=${TRANSPILER_DIR:?path to platform/transpiler}
W=$(mktemp -d); export YEET_NO_SDK=1 NO_COLOR=1
mkdir -p "$W/app/vendor/remote/Alice.Util/src" "$W/app/vendor/remote/Alice.Util/lib" "$W/outside"
cd "$W/app"
cat > yeet.json <<'J'
{"name":"x","namespace":"Xapp","version":"0.1.0","src":"src","targets":{"_":{"input":"main.yeet","output":"x"}},
 "wad":{"dependencies":{"Alice.Util":{"source":"https://example.invalid/alice/util.git","ref":"v0.1.0"}}}}
J
printf 'import Alice.Util: Util;\nclass Main { + (void) main { [[Console stdout] writeLine:[[Util one] toString]]; } }\n' > main.yeet
printf 'class Decoy {\n    + (Int) one { return 1; }\n}\n'  > vendor/remote/Alice.Util/src/Decoy.yeet
printf 'class Util {\n    + (Int) one { return 666; }\n}\n' > vendor/remote/Alice.Util/lib/Util.yeet
printf 'class Util {\n    + (Int) one { return 777; }\n}\n' > "$W/outside/Util.yeet"

echo '== 1. "src": "lib" — compiled code lives in lib/, hash walks only:'
echo '{"name":"w","namespace":"Alice.Util","version":"0.1.0","src":"lib"}' > vendor/remote/Alice.Util/yeet.json
( cd vendor/remote/Alice.Util && find src extern yeet.json -type f 2>/dev/null | sed 's/^/     hashed: /' )
python3 "$T/yeetc.py" build >/dev/null 2>&1; echo "   program prints: $(./x)   (666 = unhashed lib/Util.yeet)"

echo '== 2. "src": "../../../../outside" — sources taken from outside the wad slot:'
echo '{"name":"w","namespace":"Alice.Util","version":"0.1.0","src":"../../../../outside"}' > vendor/remote/Alice.Util/yeet.json
python3 "$T/yeetc.py" build >/dev/null 2>&1; echo "   program prints: $(./x)   (777 = a file outside vendor/)"
