#!/usr/bin/env bash
#
# check_deps.sh — Dependency checker for the Yeet language platform.
#
# The Yeet CLI is distributed as source and built the first time via yeetc.py,
# so this checker is written in bash (not Python): python3 itself may be
# missing on a fresh box, and it is one of the things we need to detect.
#
# Detects the toolchain and native libraries the transpiler/SDK rely on and
# prints a per-item status plus a copy-paste "call to action" for anything
# missing on a Debian / Ubuntu / Mint system.
#
# Which feature libraries are checked follows the module selection
# (platform/modules.local.json, module selection design §3.6): with python3
# present this asks `yeetp.py deps --apt` (the same table install_deps.sh uses)
# and checks only what a SELECTED module needs; a library only an excluded module
# needs is listed as not needed. Without python3 every module's libraries are
# checked. The toolchain is always checked, the gate's test tools included.
#
# Usage:
#   ./check_deps.sh            # report; exit 0 unless a REQUIRED dep is missing
#   ./check_deps.sh --strict   # exit non-zero if ANY dep the selection needs is missing
#   ./check_deps.sh --no-color # disable ANSI colour
#
# Exit codes:
#   0  required deps present (and, with --strict, every dep the selection needs)
#   1  one or more required deps missing, or the module selection cannot be read

# Intentionally NOT using `set -e`: a failing probe is normal and must not abort.
set -u
shopt -s nullglob 2>/dev/null || true   # unmatched globs expand to nothing

PY_MIN_MAJOR=3
PY_MIN_MINOR=7

STRICT=0
NO_COLOR_FLAG=0
for arg in "$@"; do
    case "$arg" in
        --strict)   STRICT=1 ;;
        --no-color) NO_COLOR_FLAG=1 ;;
        -h|--help)
            sed -n '3,27p' "$0" | sed 's/^# \{0,1\}//'
            exit 0 ;;
    esac
done

# ── colour ────────────────────────────────────────────────────────────────────
# Disabled by --no-color, a non-empty NO_COLOR env var, or non-tty stdout.
if [ "$NO_COLOR_FLAG" -eq 1 ] || [ -n "${NO_COLOR:-}" ] || [ ! -t 1 ]; then
    USE_COLOUR=0
else
    USE_COLOUR=1
fi

c() { # c <ansi-code> <text>
    if [ "$USE_COLOUR" -eq 1 ]; then printf '\033[%sm%s\033[0m' "$1" "$2"
    else printf '%s' "$2"; fi
}
green()  { c "1;32" "$1"; }
red()    { c "1;31" "$1"; }
yellow() { c "1;33" "$1"; }
dim()    { c "2"    "$1"; }
bold()   { c "1"    "$1"; }

# ── detection helpers ──────────────────────────────────────────────────────────
have_cmd() { command -v "$1" >/dev/null 2>&1; }

# have_path <glob> [<glob> ...] : success if any glob matches an existing path
have_path() {
    local g m
    for g in "$@"; do
        for m in $g; do
            [ -e "$m" ] && return 0
        done
    done
    return 1
}

check_python3() {
    # Presence + version >= 3.7. Sets PY_DETAIL.
    PY_DETAIL=""
    have_cmd python3 || return 1
    # Ask python for its own version tuple; avoids parsing version strings in sh.
    if python3 -c "import sys; raise SystemExit(0 if sys.version_info[:2] >= ($PY_MIN_MAJOR,$PY_MIN_MINOR) else 1)" 2>/dev/null; then
        PY_DETAIL="$(python3 -c 'import sys;print("%d.%d.%d"%sys.version_info[:3])' 2>/dev/null)"
        return 0
    fi
    PY_DETAIL="$(python3 -c 'import sys;print("%d.%d.%d"%sys.version_info[:3])' 2>/dev/null)"
    return 1   # present but too old
}

check_gpp_cxx17() {
    have_cmd g++ || return 1
    printf 'int main(){return 0;}\n' | g++ -std=c++17 -x c++ -E - >/dev/null 2>&1
}

check_curl() {
    # HTTP's native code includes <curl/curl.h> (yeet_net_http.cpp), so gate on the
    # -dev HEADER, as check_openssl does: the runtime library alone (libcurl4,
    # libcurl.so.N) cannot build it. yeetc.py:_curl_link_flag() may fall back to a
    # versioned library, but that is a LINK helper; compiling needs the header first.
    # [ -f ] for the literal path, have_path for the globs (see check_openssl).
    [ -f /usr/include/curl/curl.h ] \
        || have_path '/usr/include/*/curl/curl.h' '/usr/local/include/curl/curl.h' \
        || return 1
    have_cmd curl-config && return 0
    have_path \
        '/usr/lib/libcurl.so*' \
        '/usr/lib/*/libcurl.so*' \
        '/usr/local/lib/libcurl.so*'
}

check_sqlite() {
    have_path /usr/include/sqlite3.h || return 1
    have_path '/usr/lib/*/libsqlite3.so*' '/usr/lib/libsqlite3.so*'
}

check_openssl() {
    # net.cpp links OpenSSL (TLSSocket/TLSContext, NET-5) and the C++ test build
    # does find_package(OpenSSL REQUIRED). Gate on the -dev HEADER (only libssl-dev
    # installs it; runtime libssl.so alone is not enough to build), then confirm
    # the shared libs. NB: use [ -f ] not have_path for the header — have_path only
    # truly tests existence for glob patterns, not literal paths.
    [ -f /usr/include/openssl/ssl.h ] || return 1
    have_path '/usr/lib/*/libssl.so*' '/usr/lib/libssl.so*' '/usr/local/lib/libssl.so*' || return 1
    have_path '/usr/lib/*/libcrypto.so*' '/usr/lib/libcrypto.so*' '/usr/local/lib/libcrypto.so*'
}

check_argon2() {
    # Crypto (a Foundation module, always selected) links libargon2 for
    # Password.hash argon2id (module selection design §5). Gate on the -dev
    # header, which only libargon2-dev installs, then the shared library.
    [ -f /usr/include/argon2.h ] || return 1
    have_path '/usr/lib/*/libargon2.so*' '/usr/lib/libargon2.so*' '/usr/local/lib/libargon2.so*'
}

check_alsa() {
    # audio.cpp links libasound (ALSA): Audio playback. Gate on the -dev HEADER (only libasound2-dev installs it), then the libs.
    [ -f /usr/include/alsa/asoundlib.h ] || return 1
    have_path '/usr/lib/*/libasound.so*' '/usr/lib/libasound.so*' '/usr/local/lib/libasound.so*'
}

check_catch2() {
    # v3 ships catch_all.hpp / catch_test_macros.hpp; the CMake config is what
    # find_package(Catch2 3) actually consumes.
    have_path \
        /usr/include/catch2/catch_all.hpp \
        /usr/include/catch2/catch_test_macros.hpp \
        /usr/local/include/catch2/catch_all.hpp \
        /usr/local/include/catch2/catch_test_macros.hpp && return 0
    have_path \
        '/usr/lib/'*'/cmake/Catch2/Catch2Config.cmake' \
        /usr/lib/cmake/Catch2/Catch2Config.cmake \
        /usr/local/lib/cmake/Catch2/Catch2Config.cmake
}

check_blend2d() {
    have_path /usr/local/include/blend2d/blend2d.h /usr/include/blend2d/blend2d.h \
        || return 1
    have_path \
        '/usr/local/lib/libblend2d*' \
        '/usr/lib/libblend2d*' \
        '/usr/local/lib64/libblend2d*' \
        '/usr/lib/x86_64-linux-gnu/libblend2d*'
}

check_lldb_dap() {
    # Mirrors transpiler/debug_dap.py:find_adapter(). `yeet debug` drives LLDB through
    # its Debug Adapter Protocol server. The `lldb` package ships it, but under a name
    # that depends on the LLVM version: lldb-dap from LLVM 18 (often installed only as
    # lldb-dap-NN), lldb-vscode before that. $YEET_LLDB_DAP names one explicitly.
    # Sets LLDB_DAP_DETAIL to the adapter found.
    LLDB_DAP_DETAIL=""
    local n v
    if [ -n "${YEET_LLDB_DAP:-}" ]; then
        if have_cmd "$YEET_LLDB_DAP" || [ -x "$YEET_LLDB_DAP" ]; then
            LLDB_DAP_DETAIL="$YEET_LLDB_DAP"; return 0
        fi
        return 1
    fi
    for n in lldb-dap; do
        have_cmd "$n" && { LLDB_DAP_DETAIL="$n"; return 0; }
    done
    for v in 22 21 20 19 18; do
        have_cmd "lldb-dap-$v" && { LLDB_DAP_DETAIL="lldb-dap-$v"; return 0; }
    done
    have_cmd lldb-vscode && { LLDB_DAP_DETAIL="lldb-vscode"; return 0; }
    for v in 17 16 15 14; do
        have_cmd "lldb-vscode-$v" && { LLDB_DAP_DETAIL="lldb-vscode-$v"; return 0; }
    done
    return 1
}

# ── accumulators ────────────────────────────────────────────────────────────--
APT_PKGS=""           # space-separated, deduped
REQUIRED_MISSING=0
ANY_MISSING=0
declare -a MANUAL_LABELS=()
declare -a MANUAL_NOTES=()

add_apt() { # add_apt <pkg>
    case " $APT_PKGS " in
        *" $1 "*) : ;;            # already present
        *) APT_PKGS="${APT_PKGS:+$APT_PKGS }$1" ;;
    esac
}

# report <ok 0|1> <kind required|test|feature|optional> <label> <trigger> <apt|-> <note>
report() {
    local ok="$1" kind="$2" label="$3" trigger="$4" apt="$5" note="$6"
    local mark
    if [ "$ok" -eq 0 ]; then
        mark="$(green '✓')"
    else
        if [ "$kind" = "optional" ]; then mark="$(yellow '○')"
        else mark="$(red '✗')"; fi
    fi
    local line="    $mark $label"
    [ -n "$trigger" ] && line="$line $(dim "[$trigger]")"
    printf '%s\n' "$line"
    if [ "$ok" -ne 0 ]; then
        printf '        %s\n' "$(dim "$note")"
        ANY_MISSING=1
        [ "$kind" = "required" ] && REQUIRED_MISSING=$((REQUIRED_MISSING + 1))
        if [ "$apt" = "-" ]; then
            MANUAL_LABELS+=( "$label" )
            MANUAL_NOTES+=( "$note" )
        else
            add_apt "$apt"
        fi
    fi
}

# ── the module selection (module selection design §3.6) ─────────────────────--
# SEL_KNOWN=1: SEL_APT holds the packages the selected modules need (deps --apt), so
# a feature check runs only when one of its packages is in it. SEL_KNOWN=0 (no
# python3, or no platform tree next to this script): every feature check runs.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
YEETP="$HERE/platform/transpiler/yeetp.py"
SEL_KNOWN=0
SEL_APT=" "
SEL_SOURCE=""
SEL_ERROR=""
SEL_LINE=""

load_selection() {
    local out
    [ -f "$YEETP" ] || { SEL_LINE="no platform tree next to this script: checking every module's libraries"; return; }
    have_cmd python3 || { SEL_LINE="python3 missing: checking every module's libraries"; return; }
    if ! out="$(python3 "$YEETP" deps --apt 2>&1)"; then
        SEL_ERROR="$out"
        return
    fi
    SEL_APT=" $(printf '%s' "$out" | tr '\n' ' ') "
    SEL_SOURCE="$(python3 "$YEETP" deps --source 2>/dev/null | tr '\n' ' ')"
    SEL_KNOWN=1
    SEL_LINE="$(python3 "$YEETP" modules 2>/dev/null | head -1 | sed 's/^ *//')"
}

# needs <pkg> [<pkg> ...] : does the selection need any of these packages?
needs() {
    [ "$SEL_KNOWN" -eq 1 ] || return 0
    local p
    for p in "$@"; do
        case "$SEL_APT" in *" $p "*) return 0 ;; esac
    done
    return 1
}

# needs_source <name> : is <name> built from source for the selection (deps --source)?
needs_source() {
    [ "$SEL_KNOWN" -eq 1 ] || return 0
    case " $SEL_SOURCE " in *" $1 "*) return 0 ;; esac
    return 1
}

# not_needed <label> <trigger> : a library only excluded modules need
not_needed() {
    printf '    %s %s %s\n' "$(dim '–')" "$(dim "$1")" "$(dim "[$2] not needed: excluded from this platform build")"
}

# ── run checks ──────────────────────────────────────────────────────────────--
printf '\n  %s\n\n' "$(bold 'Yeet platform — dependency check')"

load_selection
if [ -n "$SEL_ERROR" ]; then
    printf '  %s\n' "$(red '✗ The module selection cannot be used:')"
    printf '%s\n' "$SEL_ERROR" | sed 's/^/      /'
    printf '\n  %s\n\n' "$(dim 'Fix platform/modules.local.json (or run: platform/transpiler/yeetp.py modules --include-all), then rerun.')"
    exit 1
fi
[ -n "$SEL_LINE" ] && printf '  %s\n\n' "$(dim "Modules: $SEL_LINE")"

printf '  %s\n' "$(bold 'Required toolchain')"

check_python3; PY_OK=$?
if [ "$PY_OK" -eq 0 ]; then
    report 0 required "python3 ${PY_DETAIL:+($PY_DETAIL)}" "" python3 ""
else
    if [ -n "${PY_DETAIL:-}" ]; then
        report 1 required "python3 (found $PY_DETAIL, need >= ${PY_MIN_MAJOR}.${PY_MIN_MINOR})" "" python3 \
            "The transpiler (yeetc.py) needs Python >= ${PY_MIN_MAJOR}.${PY_MIN_MINOR} (uses dataclasses). Upgrade python3."
    else
        report 1 required "python3 (>= ${PY_MIN_MAJOR}.${PY_MIN_MINOR})" "" python3 \
            "Runs the transpiler (yeetc.py). Pure stdlib — no pip packages needed."
    fi
fi

if check_gpp_cxx17; then report 0 required "g++ (C++17)" "" build-essential "";
else report 1 required "g++ (C++17)" "" build-essential \
    "C++17 compiler — the transpiler invokes \`g++ -std=c++17\`."; fi

if have_cmd make; then report 0 required "make" "" build-essential "";
else report 1 required "make" "" build-essential \
    "Used by the cmake build of the SDK and tests."; fi

if have_cmd cmake; then report 0 required "cmake (>= 3.16)" "" cmake "";
else report 1 required "cmake (>= 3.16)" "" cmake \
    "Builds the SDK (yeet-platform build / test) and the modules' C++ tests."; fi

if have_cmd git; then report 0 required "git" "" git "";
else report 1 required "git" "" git \
    "Fetches wads, and Blend2D's source when the selection needs it."; fi

printf '\n  %s\n' "$(bold 'Testing (the platform gate)')"
if check_catch2; then report 0 test "Catch2 v3" "" catch2 "";
else report 1 test "Catch2 v3" "" catch2 \
    "Required by the modules' C++ unit tests (find_package(Catch2 3)). Needs v3 — older distros may ship v2; build from source if so: https://github.com/catchorg/Catch2"; fi

if have_cmd clang++; then report 0 test "clang++" "" clang "";
else report 1 test "clang++" "" clang \
    "The gate regenerates each module's manifest from its header with clang (O6) and compares."; fi

if have_cmd valgrind; then report 0 test "valgrind" "" valgrind "";
else report 1 test "valgrind" "" valgrind \
    "The memory checks in the transpiler suites."; fi

if python3 -c 'import jsonschema' >/dev/null 2>&1; then report 0 test "jsonschema (Python)" "" python3-jsonschema "";
else report 1 test "jsonschema (Python)" "" python3-jsonschema \
    "Validates the manifests against their schema."; fi

if have_cmd vim; then report 0 test "vim" "" vim "";
else report 1 test "vim" "" vim \
    "The Vim plugin's test runs it headless (editors/vim)."; fi

printf '\n  %s\n' "$(bold 'Feature libraries (per-import)')"
if ! needs libsqlite3-dev; then not_needed "SQLite3 dev" "import SQLite"
elif check_sqlite; then report 0 feature "SQLite3 dev" "import SQLite" libsqlite3-dev "";
else report 1 feature "SQLite3 dev" "import SQLite" libsqlite3-dev "Links -lsqlite3."; fi

if ! needs libcurl4-openssl-dev; then not_needed "libcurl dev" "import HTTP"
elif check_curl; then report 0 feature "libcurl dev" "import HTTP" libcurl4-openssl-dev "";
else report 1 feature "libcurl dev" "import HTTP" libcurl4-openssl-dev "Links -lcurl."; fi

if ! needs libssl-dev; then not_needed "OpenSSL dev" "import Net / WebSocket / Crypto"
elif check_openssl; then report 0 feature "OpenSSL dev" "import Net / WebSocket / Crypto" libssl-dev "";
else report 1 feature "OpenSSL dev" "import Net / WebSocket / Crypto" libssl-dev \
    "Links -lssl -lcrypto (TLSSocket/TLSContext, NET-5). Also required to configure the C++ stdlib test build: find_package(OpenSSL REQUIRED)."; fi

# The H6 blocking-call check (platform/transpiler/check_blocking.py, run by `yeet wad
# check` and by the gate's test_wad_check suite) parses C++ with libclang through its
# Python binding. Without the binding that suite FAILS, so it is a test dependency,
# not an optional one (audit 2026-11-26 pass 2, N-5: this checker said "all present"
# on a box where the gate could not pass).
if python3 -c 'import clang.cindex' >/dev/null 2>&1; then report 0 test "libclang Python binding" "" python3-clang "";
else report 1 test "libclang Python binding" "" python3-clang \
    "Required by the gate's H6 blocking-call check (check_blocking.py). Install python3-clang (or a versioned python3-clang-NN matching your clang), or: pip install libclang"; fi

if ! needs libargon2-dev; then not_needed "libargon2 dev" "Crypto: Password argon2id"
elif check_argon2; then report 0 feature "libargon2 dev" "Crypto: Password argon2id" libargon2-dev "";
else report 1 feature "libargon2 dev" "Crypto: Password argon2id" libargon2-dev \
    "Crypto (Foundation) links -largon2: Password.hash uses argon2id. Without it the platform does not build."; fi

if ! needs libasound2-dev; then not_needed "ALSA dev" "import Audio"
elif check_alsa; then report 0 feature "ALSA dev" "import Audio" libasound2-dev "";
else report 1 feature "ALSA dev" "import Audio" libasound2-dev \
    "Links -lasound (Audio playback)."; fi

if ! needs socat; then not_needed "socat" "import Serial: its tests open real ttys"
elif have_cmd socat; then report 0 feature "socat" "import Serial: its tests open real ttys" socat "";
else report 1 feature "socat" "import Serial: its tests open real ttys" socat \
    "Serial's tests and demos/serial-link join two pseudo-terminals into a virtual null-modem cable with socat."; fi

if ! needs libxcb1-dev; then
    not_needed "XCB dev" "import UI (windowed)"
elif have_path /usr/include/xcb/xcb.h; then
    report 0 feature "XCB dev" "import UI (windowed)" libxcb1-dev "";
else
    report 1 feature "XCB dev" "import UI (windowed)" libxcb1-dev \
        "Links -lxcb. NB: the platform's own message says \`libxcb-dev\`, but the real Debian/Ubuntu package is \`libxcb1-dev\`."
fi

if ! needs libxcb-xinput-dev; then
    not_needed "XCB XInput2 dev" "import UI (windowed)"
elif have_path /usr/include/xcb/xinput.h; then
    report 0 feature "XCB XInput2 dev" "import UI (windowed)" libxcb-xinput-dev "";
else
    report 1 feature "XCB XInput2 dev" "import UI (windowed)" libxcb-xinput-dev \
        "The UI stdlib includes <xcb/xinput.h> unconditionally, so windowed UI will NOT compile without it. Install libxcb-xinput-dev. (It also enables -DHAVE_XCB_XINPUT trackpad scroll.)"
fi

# The windowed UI loads these two at RUN time (dlopen) to read the user's keyboard
# layout; nothing links or includes them. Without them it still works, with a US layout.
if ! needs libxkbcommon0 libxkbcommon-x11-0; then
    not_needed "xkbcommon (run time)" "import UI (windowed): keyboard layouts"
elif have_path '/usr/lib/*/libxkbcommon.so.0' '/usr/lib/libxkbcommon.so.0' '/usr/lib64/libxkbcommon.so.0' \
   && have_path '/usr/lib/*/libxkbcommon-x11.so.0' '/usr/lib/libxkbcommon-x11.so.0' '/usr/lib64/libxkbcommon-x11.so.0'; then
    report 0 feature "xkbcommon (run time)" "import UI (windowed): keyboard layouts" "libxkbcommon0 libxkbcommon-x11-0" "";
else
    report 1 feature "xkbcommon (run time)" "import UI (windowed): keyboard layouts" "libxkbcommon0 libxkbcommon-x11-0" \
        "Optional. The window loads libxkbcommon at run time for the user's keyboard layout (other layouts than US, dead keys, AltGr). Without it every keyboard is read as US QWERTY."
fi

if ! needs_source blend2d; then not_needed "Blend2D" "import UI"
elif check_blend2d; then report 0 feature "Blend2D" "import UI" - "";
else report 1 feature "Blend2D" "import UI" - \
    "Not an apt package — build from source and install to /usr/local/include/blend2d/ and /usr/local/lib/. https://blend2d.com/download.html"; fi

# The debugger's engine. Nothing links it and no build needs it: `yeet debug` starts
# LLDB's DAP server and talks to it. Without it `yeet debug` stops with an install
# hint, and the gate's two debugger suites (test_line_directives_compile's lldb
# checks, test_debug_session) are skipped rather than run.
printf '\n  %s\n' "$(bold 'Debugger')"
if check_lldb_dap; then report 0 feature "LLDB debug adapter ($LLDB_DAP_DETAIL)" "yeet debug" lldb "";
else report 1 feature "LLDB debug adapter (lldb-dap)" "yeet debug" lldb \
    "\`yeet debug\` drives LLDB through its DAP server: lldb-dap (lldb-vscode before LLVM 18), shipped by the lldb package. If yours is somewhere unusual, set YEET_LLDB_DAP to its path."; fi

# Can a debugger actually launch and stop a process here? `yeet debug` and the gate's
# debugger suites need that, and a container, seccomp policy, or kernel.yama.ptrace_scope
# can block it. ptrace_scope=1 (Ubuntu's default) is NOT itself a problem — a process may
# always ptrace a child it launches — so rather than guess from the sysctl (which cries
# wolf on the default and misses the cases that do break), actually try it: launch a
# trivial program under lldb and stop it at entry. Only when that genuinely fails is there
# something to report. Not counted against --strict (it is not an apt package).
if [ -n "${LLDB_DAP_DETAIL:-}" ]; then
    _lldb=""
    for _c in lldb lldb-22 lldb-21 lldb-20 lldb-19 lldb-18; do
        have_cmd "$_c" && { _lldb="$_c"; break; }
    done
    if [ -n "$_lldb" ] && [ -x /bin/true ]; then
        if "$_lldb" --batch -o 'process launch --stop-at-entry' -o 'process status' -o 'quit' -- /bin/true 2>&1 \
                | grep -qiE 'stop reason=|Process [0-9]+ stopped'; then
            printf '    %s %s\n' "$(green '✓')" "debugger can launch and stop a process"
        else
            printf '    %s\n' "$(yellow '⚠ the debugger could not stop a launched process here — `yeet debug` and the gate'\''s debugger suites may fail.')"
            if [ -r /proc/sys/kernel/yama/ptrace_scope ] \
                    && [ "$(cat /proc/sys/kernel/yama/ptrace_scope 2>/dev/null || echo 0)" != "0" ]; then
                printf '      %s\n' "$(dim "the usual cause is ptrace restriction (kernel.yama.ptrace_scope = $(cat /proc/sys/kernel/yama/ptrace_scope)):")"
                printf '      %s\n' "$(dim 'try: sudo sysctl -w kernel.yama.ptrace_scope=0')"
            fi
        fi
    fi
fi

# ── call to action ─────────────────────────────────────────────────────────--
printf '\n'
if [ "$ANY_MISSING" -eq 0 ]; then
    printf '  %s\n\n' "$(green 'All dependencies present. ✓')"
    exit 0
fi

printf '  %s\n\n' "$(bold 'To install the missing pieces:')"

if [ -n "$APT_PKGS" ]; then
    if ! have_cmd apt && ! have_cmd apt-get; then
        printf '    %s\n' "$(yellow '(apt not found — these names are for Debian / Ubuntu / Mint)')"
    fi
    printf '    %s\n\n' "$(bold "sudo apt update && sudo apt install -y $APT_PKGS")"
fi

i=0
while [ "$i" -lt "${#MANUAL_LABELS[@]}" ]; do
    printf '    %s — manual install:\n' "$(bold "${MANUAL_LABELS[$i]}")"
    printf '        %s\n\n' "$(dim "${MANUAL_NOTES[$i]}")"
    i=$((i + 1))
done

if [ "$REQUIRED_MISSING" -gt 0 ]; then
    printf '  %s\n\n' "$(red "$REQUIRED_MISSING required dependency(ies) missing — the platform cannot build until these are installed.")"
    exit 1
fi

if [ "$STRICT" -eq 1 ]; then
    printf '  %s\n\n' "$(yellow '--strict: treating missing optional/feature deps as failure.')"
    exit 1
fi

printf '  %s\n\n' "$(dim 'Required toolchain is present. Feature libraries above are only needed for the modules listed in [brackets]; exclude a module with platform/transpiler/yeetp.py modules --exclude.')"
exit 0
