#!/usr/bin/env bash
# Gate: every wrong program must fail with a Yeet diagnostic containing its expected
# substring, and must NOT leak a raw g++ error. Set YEETC to platform/transpiler/yeetc.py.
set -u
YEETC=${YEETC:?path to platform/transpiler/yeetc.py}
here=$(cd "$(dirname "$0")" && pwd); fail=0
while IFS=$'\t' read -r f want; do
  case "$f" in ''|\#*) continue;; esac
  err=$(python3 -I "$YEETC" emit "$here/$f" -o /dev/null 2>&1)
  if echo "$err" | grep -qF "$want"; then echo "PASS $f"; else echo "FAIL $f (wanted: $want)"; fail=1; fi
  if echo "$err" | grep -qiE "g\+\+|collect2|in function|no matching function|has not been declared"; then
    echo "  LEAK $f: a raw g++ error reached the user"; fail=1; fi
done < "$here/EXPECTED.txt"
exit $fail
