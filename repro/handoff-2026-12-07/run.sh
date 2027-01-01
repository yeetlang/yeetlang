#!/usr/bin/env bash
# The yeetcal and YeetCast handoffs of 2026-12-07, item by item: what `yeet check` says,
# and whether the program then builds and runs. YEET_ROOT=<repo> runs against another
# tree (for "before"). Builds are monolithic (YEET_NO_SDK=1) so they use that tree's
# runtime, not an installed SDK.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="${YEET_ROOT:-$HERE/../..}"
Y="$ROOT/platform/transpiler/yeetc.py"
B="$(mktemp -d)"; trap 'rm -rf "$B"' EXIT
export YEET_NO_SDK=1
clean() { sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n'; }
one() {   # one <label> <file> [args…]
    local label="$1" f="$2"; shift 2
    local chk bld
    chk="$(python3 "$Y" check "$f" 2>&1 | clean | grep -E '✖|→|warning: .*(SQL|/bin/sh)' | grep -v multiclass | head -3 | sed 's/^ *//' | cut -c1-170)"
    printf '   %s\n' "$label"
    if [ -n "$chk" ]; then printf '      check: %s\n' "$(echo "$chk" | head -1)"; echo "$chk" | sed -n '2,3p' | sed 's/^/             /'
    else printf '      check: OK\n'; fi
    if ! echo "$chk" | grep -q '✖'; then
        bld="$(python3 "$Y" build "$f" -o "$B/out" 2>&1 | clean | grep '✖' | head -1 | sed 's/^ *//' | cut -c1-150)"
        if [ -n "$bld" ]; then printf '      build: FAILS IN C++: %s\n' "$bld"
        else printf '      build: OK;  runs: %s\n' "$("$B/out" "$@" 2>&1 | grep -v '^YEET_\|^/\|^$' | head -2 | tr '\n' ' ' | cut -c1-150)"; fi
        rm -f "$B/out"
    fi
}
echo "##### yeetcal"
one "#1 narrowing after continue"             "$HERE/yeetcal/narrow_after_continue.yeet"
one "#1 narrowing after break"                "$HERE/yeetcal/narrow_after_break.yeet"
one "#2 a reserved word as a name"            "$HERE/yeetcal/keyword_as_identifier.yeet"
one "#3 Args: --db x.db --quiet"              "$HERE/yeetcal/args_has_option.yeet" serve --db x.db --quiet
one "#5 SQL lint, ternary of two literals"    "$HERE/yeetcal/sql_lint_ternary_literals.yeet"
echo "##### YeetCast"
one "#1 null in a Bytes? method"              "$HERE/yeetcast/r1_null_in_optional_bytes_method.yeet"
one "#2 dot form of a user method"            "$HERE/yeetcast/r2_dot_form_user_method.yeet"
one "#3 [ConsoleStream write:String]"         "$HERE/yeetcast/r3_consolestream_write_string.yeet"
printf '   %s\n' "#4 assertNot:message: (yeet test)"
( cd "$HERE/yeetcast/r4_assertnot_message" && python3 "$Y" test 2>&1 | clean | grep -E '✖|tests passed|test passed' | head -1 | sed 's/^ */      /' | cut -c1-160 )
echo "##### found on the way"
one "a ternary with a null arm into a non-optional" "$HERE/extra/ternary_null_into_non_optional.yeet"
one "\`if (a or b)\`"                          "$HERE/extra/and_or.yeet"
printf '   %s\n' "SQL and shell lints: lines warned about (12, 14, 15, 17, 18 splice a value into SQL; 20 is the shell lint, literal-only)"
printf '      %s\n' "$(python3 "$Y" check "$HERE/extra/sql_lint_cases.yeet" 2>&1 | clean | grep -o 'sql_lint_cases.yeet:[0-9]*' | cut -d: -f2 | tr '\n' ' ')"
printf '   %s\n' "#7 output redirected to a file, program stopped with SIGTERM after 1 s"
python3 "$Y" build "$HERE/extra/redirected_output.yeet" -o "$B/ll" >/dev/null 2>&1
"$B/ll" > "$B/ll.out" & P=$!; sleep 1; RUNNING=$(wc -l < "$B/ll.out"); kill -TERM $P; wait $P 2>/dev/null
printf '      the log holds %s line(s) while running, %s after the signal (2 were written)\n' "$RUNNING" "$(wc -l < "$B/ll.out")"
