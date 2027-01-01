#!/bin/bash
# Reruns the Yeet-level repros of the 2026-12-16 audit and prints one result per file.
# Usage: ./run.sh /path/to/yeetlang        (needs g++; the OTLP and C++ ones are in otlp/ and harness/)
root="${1:?path to the repository root}"; here="$(cd "$(dirname "$0")" && pwd)"
Y="python3 $root/platform/transpiler/yeetc.py"
strip() { sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n'; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
one() {   # <file>: the checker's verdict, then (if it builds) what the program prints
  f="$1"; name="${f#$here/}"
  c=$($Y check "$f" 2>&1 | strip | grep -E '✖|✓|Traceback|Error' | head -1 | cut -c1-150)
  echo "== $name"; echo "   check: ${c:-(nothing)}"
  if echo "$c" | grep -q '✓'; then
    b=$($Y build "$f" -o "$work/a.out" 2>&1 | strip | grep '✖' | head -1 | cut -c1-150)
    if [ -x "$work/a.out" ]; then (cd "$work" && timeout 30 ./a.out 2>&1 | head -12 | sed 's/^/   | /'); rm -f "$work/a.out"
    else echo "   build: ${b:-failed}"; fi
  fi
}
for f in "$here"/language/*.yeet "$here"/observe/*.yeet; do one "$f"; done
echo "== language/type_as_value.sh"; (cd "$work" && bash "$here/language/type_as_value.sh" "$root" | sed 's/^/   /')
echo "== testing/RunnerTests.yeet  (seeds 1 and 2: the order the tests RUN in, and what a failure says)"
mkdir -p "$work/proj/src" "$work/proj/tests"
printf '{ "name": "Demo", "namespace": "Demo", "version": "0.1.0", "src": "src", "tests": "tests", "entry": "src/main.yeet" }\n' > "$work/proj/yeet.json"
printf 'class Main { + (void) main { } }\n' > "$work/proj/src/main.yeet"
cp "$here/testing/RunnerTests.yeet" "$work/proj/tests/RunnerTests.yeet"
for s in 1 2; do (cd "$work/proj" && $Y test --seed $s 2>&1 | strip | grep -E '✓|✗|passed|at |threw|seed|teardown' | sed "s/^/   seed $s| /"); done
