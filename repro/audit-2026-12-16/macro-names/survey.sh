#!/bin/bash
# For each C-macro-like name, in each position, does the build give a Yeet diagnostic, a leaked C++ error, or success?
names="EOF NULL errno stdout stdin stderr linux unix NAN INFINITY INT64_MAX major minor assert SIGINT EINTR RAND_MAX M_PI BUFSIZ CHAR_BIT"
for n in $names; do
  for pos in local enumcase property selector classname param; do
    f="T_${n}_${pos}.yeet"
    case $pos in
      local)     body="class Main { + (void) main { Int $n = 3; [[Console stdout] writeLine:\$\"{$n}\"]; } }";;
      enumcase)  body="enum Kind { $n Other } class Main { + (void) main { Kind k = Kind.$n; match k { .$n : { [[Console stdout] writeLine:\"a\"]; }, .Other : { [[Console stdout] writeLine:\"b\"]; } } } }";;
      property)  body="class Box { Int $n = 3; } class Main { + (void) main { Box b = [Box init]; [[Console stdout] writeLine:\$\"{b.$n}\"]; } }";;
      selector)  body="class Box { - (Int) $n { return 3; } } class Main { + (void) main { Box b = [Box init]; [[Console stdout] writeLine:\$\"{[b $n]}\"]; } }";;
      classname) body="class $n { - (Int) v { return 3; } } class Main { + (void) main { $n b = [$n init]; [[Console stdout] writeLine:\$\"{[b v]}\"]; } }";;
      param)     body="class Box { - (Int) twice:(Int)$n { return $n * 2; } } class Main { + (void) main { Box b = [Box init]; [[Console stdout] writeLine:\$\"{[b twice:3]}\"]; } }";;
    esac
    echo "$body" > "$f"
    out=$(python3 ${YEET_ROOT:?set YEET_ROOT to the repository root}/platform/transpiler/yeetc.py build "$f" -o t.bin 2>&1 | sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n')
    if [ -x t.bin ]; then r="ok($(./t.bin 2>&1 | head -1))"; rm -f t.bin
    elif echo "$out" | grep -q 'expected\|numeric constant\|before\|declaration\|redeclared\|conflicting\|was not declared\|cannot convert\|invalid'; then r="CXX-LEAK: $(echo "$out" | grep '✖' | head -1 | cut -c1-90)"
    else r="yeet-diag: $(echo "$out" | grep '✖' | head -1 | cut -c1-90)"; fi
    echo "$n $pos $r"
  done
done
