#!/usr/bin/env bash
# handoff-2026-12-09-case: letter case leaves the grammar (2026-12-15).
#   names.yeet     must build and print 86, 7, 14
#   found/f*.yeet  seven shapes found while testing this change that reached the C++
#                  compiler on the tree it started from; each must now build (f2) or be
#                  refused by Yeet, never by g++
# YEETC=<path to yeetc.py> runs another tree. Takes about a minute.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
YEETC="${YEETC:-$HERE/../../platform/transpiler/yeetc.py}"
export YEET_NO_SDK=1
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
strip() { sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n'; }
cd "$HERE"
echo "== names.yeet"
if python3 "$YEETC" build names.yeet -o "$T/names" >"$T/log" 2>&1; then "$T/names" | tr '\n' ' '; echo "(exit $?)"; else strip <"$T/log" | grep -m2 "✖"; fi
for f in found/f*.yeet; do
    echo "== $f"
    if python3 "$YEETC" build "$f" -o "$T/out" >"$T/log" 2>&1; then "$T/out"; echo "   builds (exit $?)"; else strip <"$T/log" | grep -m1 "✖" | cut -c1-170; fi
    rm -f "$T/out"
done
