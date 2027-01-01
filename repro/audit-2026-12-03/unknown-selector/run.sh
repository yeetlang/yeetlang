#!/usr/bin/env bash
# N-3 (2026-12-08): a send that names a method the receiver does not have.
# For each program: what `yeet check` says, then what `yeet build` says.
#   user_class.yeet          [c bumpTwice]      on a class of the program's own
#   file.yeet                [f flushAndSync]   on a File
#   widget.yeet              [b setLable:"OK"]  on a Button
#   too_few_arguments.yeet   [b setTooltip]     (setTooltip: takes one argument)
#   too_many_arguments.yeet  [b markDirty:5]    (markDirty takes none)
# YEET_PLATFORM=<dir> uses another tree's transpiler (for "before").
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
P="${YEET_PLATFORM:-$HERE/../../../platform}"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
clean() { sed 's/\x1b\[[0-9;]*m//g' | grep -v '^\[lexer\|^\[parser\|Compiling\|warning:' ; }
for f in user_class file widget too_few_arguments too_many_arguments; do
    echo "##### $f.yeet: $(grep -o '\[[a-z] [a-zA-Z:"0-9]*\];' "$HERE/$f.yeet" | tail -2 | head -1)"
    echo "--- yeet check"
    python3 "$P/transpiler/yeetc.py" check "$HERE/$f.yeet" 2>&1 | clean | grep '✖\|→\|✓\|Error\|Traceback' | cut -c1-230
    echo "--- yeet build"
    YEET_NO_SDK=1 python3 "$P/transpiler/yeetc.py" build "$HERE/$f.yeet" -o "$B/$f" 2>&1 | clean | grep '✖\|→\|Error\|Traceback\|compile error\|Built' | cut -c1-230
done
