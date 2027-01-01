#!/bin/bash
# A type name where a value is needed: which positions does `yeet check` accept, and does the C++ then build?
# Usage: ./type_as_value.sh /path/to/yeetlang
Y="python3 ${1:?path to the repository root}/platform/transpiler/yeetc.py"
while IFS= read -r stmt; do cat > TypeVal.yeet <<EOT
class Main {
    + (Int) take:(Int)n { return n; }
    + (String) name { return "x"; }
    + (void) main {
        ConsoleStream o = [Console stdout];
        Array#Int xs = @[1, 2];
        Map#Int m = [Map init];
        $stmt
    }
}
EOT
r=$($Y check TypeVal.yeet 2>&1 | sed 's/\x1b\[[0-9;]*m//g' | grep -E '✖|✓' | head -1 | cut -c1-110)
if echo "$r" | grep -q '✓'; then b=$($Y build TypeVal.yeet -o tv.bin 2>&1 | sed 's/\x1b\[[0-9;]*m//g' | grep '✖' | head -1 | cut -c1-90); if [ -x tv.bin ]; then r="ACCEPTED+BUILT"; rm -f tv.bin; else r="ACCEPTED by check, C++ LEAK: $b"; fi; fi
printf "%-44s %s\n" "$stmt" "$r"; done <<'EOT'
[o writeLine:String];
[o writeLine:$"{[Main take:Int]}"];
Int a = [xs get:Int];
[xs append:Int];
[m set:"k" to:Main];
Array#Int ys = @[Int, Main];
[o writeLine:$"{String}"];
String s = [Main name] ++ String;
Bool b = (xs == Array);
Int c = xs.count + Int;
[o writeLine:[String uppercased]];
Int d = Main ?? 3;
EOT
