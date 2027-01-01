#!/usr/bin/env bash
# run.sh — build and run the Onevalue phase-0 benchmark with the project's release flags.
# NOT SHIPPED; not part of the gate. Usage: ./run.sh [fib|lexer|strings|arrays]...
set -euo pipefail
cd "$(dirname "$0")"

# Mirrors yeetc.py: g++ -std=c++17 -fwrapv + HARDEN_COMPILE_FLAGS + release (-O2 + FORTIFY).
HARDEN=(-fstack-protector-strong -fstack-clash-protection -fPIE)
case "$(uname -m)" in x86_64|i686) HARDEN+=(-fcf-protection);; esac
RELEASE=(-O2 -D_FORTIFY_SOURCE=2)

g++ -std=c++17 -fwrapv "${HARDEN[@]}" "${RELEASE[@]}" -o bench bench.cpp
echo "g++ $(g++ -dumpfullversion), $(uname -m), $(nproc) cores" >&2
./bench "$@"
