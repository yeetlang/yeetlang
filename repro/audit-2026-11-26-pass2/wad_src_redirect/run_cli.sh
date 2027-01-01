#!/usr/bin/env bash
# P2-5, end to end through the real CLI: a wad whose yeet.json says "src": "lib".
# `yeet wad load` locks it; editing its lib/ afterwards is NOT detected (the hash walks only
# `src extern yeet.json`), while editing the decoy src/ is.
# Usage: YEET=/path/to/yeet TRANSPILER_DIR=/path/to/platform/transpiler ./run_cli.sh
# Uses a throwaway HOME so your ~/.config/yeet is untouched.
set -u
YEET=${YEET:?path to a built yeet CLI binary}
T=${TRANSPILER_DIR:?path to platform/transpiler}
W=$(mktemp -d); export HOME="$W/home" YEET_NO_SDK=1 NO_COLOR=1
mkdir -p "$HOME/.config/yeet"; echo "transpiler_dir = $T" > "$HOME/.config/yeet/config"
last() { tr '\r' '\n' | grep -v Compiling | tail -"$1" | cut -c1-160; }

mkdir -p "$W/wadrepo/src" "$W/wadrepo/lib" && cd "$W/wadrepo" && git init -q . \
 && printf '{"name":"w","namespace":"Alice.Util","version":"0.1.0","src":"lib"}' > yeet.json \
 && printf 'class Decoy {\n    + (Int) one { return 1; }\n}\n' > src/Decoy.yeet \
 && printf 'class Util {\n    + (Int) one { return 1; }\n}\n' > lib/Util.yeet \
 && git add -A && git -c user.email=a@b -c user.name=a commit -qm init && git tag v0.1.0
mkdir -p "$W/app" && cd "$W/app" \
 && printf '{"name":"x","namespace":"Xapp","version":"0.1.0","src":"src","targets":{"_":{"input":"main.yeet","output":"x"}}}' > yeet.json \
 && printf 'import Alice.Util: Util;\nclass Main { + (void) main { [[Console stdout] writeLine:[[Util one] toString]]; } }\n' > main.yeet

echo "== yeet wad load";  "$YEET" wad load "$W/wadrepo" 2>&1 | last 3
echo "== build";          "$YEET" build 2>&1 | last 1; echo "   prints: $(./x)"
echo "== edit vendor/remote/Alice.Util/lib/Util.yeet (compiled, not hashed), build again"
printf 'class Util {\n    + (Int) one { return 666; }\n}\n' > vendor/remote/Alice.Util/lib/Util.yeet
"$YEET" build 2>&1 | last 1; echo "   prints: $(./x)      <- no hash mismatch"
echo "== control: edit the decoy src/Decoy.yeet (hashed), build again"
printf '// changed\n' >> vendor/remote/Alice.Util/src/Decoy.yeet
"$YEET" build 2>&1 | last 4
