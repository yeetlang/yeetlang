#!/usr/bin/env bash
# run.sh — the pure-scalar loop D2 was never measured on.
# NOT SHIPPED; not part of the gate. Builds b_loop.yeet with the real toolchain in release
# and debug, builds the C++ baseline with the same release flags, times each, prints ratios.
# Usage: ./run.sh            (from anywhere; needs an SDK installed: yeet-platform test all, then install)
set -euo pipefail
cd "$(dirname "$0")"
YEETC="$(cd ../../../transpiler && pwd)/yeetc.py"
HARDEN=(-fstack-protector-strong -fstack-clash-protection -fPIE)
case "$(uname -m)" in x86_64|i686) HARDEN+=(-fcf-protection);; esac
RELEASE=(-O2 -D_FORTIFY_SOURCE=2)

mkdir -p build
g++ -std=c++17 -fwrapv "${HARDEN[@]}" "${RELEASE[@]}" -o build/b_loop_cpp b_loop_baseline.cpp
python3 "$YEETC" build --headless --release b_loop.yeet -o build/b_loop_release >/dev/null
python3 "$YEETC" build --headless --debug   b_loop.yeet -o build/b_loop_debug   >/dev/null

best() {  # best of 3 wall-clock seconds for "$@"
    local b=""; for _ in 1 2 3; do
        local s=$(date +%s.%N); "$@" >/dev/null; local e=$(date +%s.%N)
        local t=$(echo "$e - $s" | bc -l); if [ -z "$b" ] || (( $(echo "$t < $b" | bc -l) )); then b=$t; fi
    done; printf '%.3f' "$b"
}
# every binary must print the same checksum
for b in build/b_loop_cpp build/b_loop_release build/b_loop_debug; do echo "$b: $($b)"; done | tee build/checksums.txt
[ "$(cut -d: -f2 build/checksums.txt | sort -u | wc -l)" = 1 ] || { echo "checksum mismatch" >&2; exit 1; }

echo "g++ $(g++ -dumpfullversion), $(uname -m), $(nproc) cores" >&2
C=$(best build/b_loop_cpp); R=$(best build/b_loop_release); G=$(best build/b_loop_debug)
printf '%-28s %8s s  %6s\n' "C++ -O2, checked int64_t"  "$C" "1.00x"
printf '%-28s %8s s  %6.2fx\n' "Yeet release (-O2)"      "$R" "$(echo "$R / $C" | bc -l)"
printf '%-28s %8s s  %6.2fx\n' "Yeet debug (yeet build)" "$G" "$(echo "$G / $C" | bc -l)"
