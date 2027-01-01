#!/usr/bin/env bash
# The dangling-receiver handoff (2026-12-07): each program is built with AddressSanitizer
# (yeet build --sanitize=asan, monolithic) and run. YEET_ROOT=<repo> uses another tree.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="${YEET_ROOT:-$HERE/../../..}"
Y="$ROOT/platform/transpiler/yeetc.py"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
export YEET_NO_SDK=1 ASAN_OPTIONS=detect_leaks=0
for f in handoff_repro operands_of_fresh_objects owner_closure_over_field owner_evaluated_twice; do
    echo "##### $f.yeet"
    err="$(python3 "$Y" build "$HERE/$f.yeet" --sanitize=asan -o "$B/$f" 2>&1 | sed 's/\x1b\[[0-9;]*m//g' | grep '✖' | head -1)"
    if [ -n "$err" ]; then echo "   does not build: $err"; continue; fi
    out="$("$B/$f" 2>&1)"; status=$?
    if echo "$out" | grep -q 'AddressSanitizer'; then
        echo "$out" | grep 'ERROR: AddressSanitizer' | head -1 | sed 's/ on address.*//; s/^==[0-9]*==/   /'
    else
        echo "$out" | sed -n '1,6p' | cut -c1-150 | sed 's/^/   /'
    fi
    echo "   exit status $status"
done
