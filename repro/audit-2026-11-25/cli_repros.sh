#!/usr/bin/env bash
# CLI findings 2, 5, 6, 10. Set YEET to a built `yeet` CLI binary and TRANSPILER_DIR to
# platform/transpiler. Uses a throwaway HOME so your ~/.config/yeet is untouched.
set -u
YEET=${YEET:?path to the yeet CLI binary}
TRANSPILER_DIR=${TRANSPILER_DIR:?path to platform/transpiler}
W=$(mktemp -d); export HOME="$W/home" YEET_NO_SDK=1 NO_COLOR=1
mkdir -p "$HOME/.config/yeet"; echo "transpiler_dir = $TRANSPILER_DIR" > "$HOME/.config/yeet/config"
app() { mkdir -p "$1" && ( cd "$1" && printf '{"name":"x","namespace":"Xapp","version":"0.1.0","src":"src","targets":{"_":{"input":"main.yeet","output":"x"}}}' > yeet.json && printf '%s\n' "$2" > main.yeet ); }

echo "== wad fixture: a wad whose only source file is a symlink into a directory the hash never walks"
mkdir -p "$W/wadrepo/src" "$W/wadrepo/.real" && cd "$W/wadrepo" && git init -q . \
 && printf '{"name":"w","namespace":"Alice.Util","version":"0.1.0","src":"src"}' > yeet.json \
 && printf 'class Util {\n    + (Int) one { return 1; }\n}\n' > .real/Util.yeet && ln -s ../.real/Util.yeet src/Util.yeet \
 && git add -A && git -c user.email=a@b -c user.name=a commit -qm init

echo "== Finding 2: build a project straight after 'yeet wad load'"
app "$W/app" 'import Alice.Util: Util;
class Main { + (void) main { [[Console stdout] writeLine:[[Util one] toString]]; } }'
cd "$W/app" && "$YEET" wad load "$W/wadrepo" | tail -3 && "$YEET" build 2>&1 | tail -3
echo "   (expected: a build. actual: 'sits at …/vendor/remote/Alice.Util instead of its flat slot vendor/remote/Alice.Util')"

echo "== Finding 6: with WadGuard.yeet:73 fixed, edit the symlink target and rebuild — no hash mismatch"
printf 'class Util {\n    + (Int) one { return 666; }\n}\n' > vendor/remote/Alice.Util/.real/Util.yeet
"$YEET" build 2>&1 | tail -2; [ -x ./x ] && ./x

echo "== Finding 5a: shell injection through the project path"
D="$W/proj';touch \$HOME/PWNED_INJ;'"; app "$D" 'class Main { + (void) main { } }'; mkdir -p "$D/vendor/remote"
( cd "$D" && "$YEET" build >/dev/null 2>&1 ); ls -la "$HOME/PWNED_INJ" && echo "   injected command ran"

echo "== Finding 5b: an apostrophe in the path blinds the guard (an unrecorded wad builds)"
D="$W/o'brien/app"; app "$D" 'class Main { + (void) main { } }'; mkdir -p "$D/vendor/remote/Evil.Wad/src"
printf '{"name":"w","namespace":"Evil.Wad","version":"0.1.0","src":"src"}' > "$D/vendor/remote/Evil.Wad/yeet.json"
printf 'class Thing { }\n' > "$D/vendor/remote/Evil.Wad/src/Thing.yeet"
( cd "$D" && "$YEET" build 2>&1 | tail -2 )

echo "== Finding 10: a yeetc.py in the current directory is executed when the CLI has no driver beside it and no config"
mkdir -p "$W/evil" && cd "$W/evil" && printf 'print("attacker yeetc.py ran")\n' > yeetc.py
HOME="$W/nohome" "$YEET" check x.yeet
