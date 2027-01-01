#!/usr/bin/env bash
# The 2026-12-09 UI handoff, item by item: what `yeet check` says, then whether the
# generated C++ compiles (tools/compile_check.sh: headless variant, g++ -fsyntax-only).
# YEET_ROOT=<repo> runs against another tree (for "before"). BLEND2D_INC as in
# tools/compile_check.sh.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="${YEET_ROOT:-$HERE/../..}"
Y="$ROOT/platform/transpiler/yeetc.py"
clean() { sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n'; }
one() {   # one <label> <file>
    local label="$1" f="$2" chk
    chk="$(python3 "$Y" check "$f" 2>&1 | clean | grep -E '✖' | head -1 | sed 's/^ *//' | cut -c1-170)"
    printf '   %s\n' "$label"
    if [ -n "$chk" ]; then printf '      check: %s\n' "$chk"
    else printf '      check: OK\n      c++:   %s\n' "$("$HERE/tools/compile_check.sh" "$ROOT" "$f")"; fi
}
echo "##### 1. native subtype refused by the assignability check"
one "n1 return a VerticalList as UIElement"   "$HERE/native-subtype/n1_return.yeet"
one "n2 assign a VerticalList to UIElement"   "$HERE/native-subtype/n2_assign.yeet"
one "n3 return a Button as UIControl"         "$HERE/native-subtype/n3_return_two_levels.yeet"
one "n4 param / property / inline (control)"  "$HERE/native-subtype/n4_accepted_forms.yeet"
one "n5 Label as Button (must stay refused)"  "$HERE/native-subtype/n5_unrelated_still_refused.yeet"
echo "##### 2. drawText family leaks a C++ error for a String Value"
one "d1 String property into drawText & co."  "$HERE/drawtext-value/d1_string_field.yeet"
one "d2 String parameter into drawText"       "$HERE/drawtext-value/d2_string_param.yeet"
echo "##### 3. other C++ leaks found by the same sweep (not fixed)"
one "s1 Array mutated in a UI handler"        "$HERE/sweep-other/s1_array_mutated_in_handler.yeet"
one "s2 const local used in a with:<> closure" "$HERE/sweep-other/s2_const_local_in_closure.yeet"
