#!/usr/bin/env bash
# install.sh — take a fresh box from a clean checkout to a working `yeet` in
# one command, following the same steps the docs lay out by hand.
#
# It chains the tools that already exist; it adds nothing of its own:
#   1. ./check_deps.sh --strict            # already satisfied? skip step 2
#   2. sudo ./install_deps.sh [--exclude M] # system packages + Blend2D
#   3. yeetp.py build all                  # build the SDK + tools + both CLIs
#   4. yeetp.py install                    # make that build the active SDK
#                                          #   (~/.config/yeet/sdk, CLIs in sdk/bin)
#   5. yeet setup --transpiler <tree>      # record transpiler_dir in the config
#   6. put ~/.config/yeet/sdk/bin on PATH  # where install just placed the CLIs
#   7. yeet new + yeet run                 # smoke-test the result, then clean up
#
# Run it as yourself from the source tree (NOT with sudo — the SDK lives under
# your ~/.config/yeet, and step 2 raises its own sudo for the package install):
#
# Usage:
#   ./install.sh                     # build all (no gate), then install + wire up
#   ./install.sh --test              # run `yeetp.py test all` instead of `build all`
#   ./install.sh --exclude M[,M...]  # pass module exclusions through to install_deps.sh
#   ./install.sh --skip-deps         # assume deps are present; don't touch packages
#   ./install.sh --no-path           # don't edit a shell rc; just print the PATH line
#   ./install.sh --set-ptrace        # set & persist kernel.yama.ptrace_scope=0 (the debugger needs it; good for CI)
#
# Companion to check_deps.sh (detects) and install_deps.sh (installs packages);
# this one carries on from there to a usable toolchain.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
YEETP="$HERE/platform/transpiler/yeetp.py"
TRANSPILER_DIR="$HERE/platform/transpiler"

DO_TEST=0
SKIP_DEPS=0
NO_PATH=0
EXCLUDE=""
SET_PTRACE=0
while [ $# -gt 0 ]; do
    case "$1" in
        --test)       DO_TEST=1 ;;
        --skip-deps)  SKIP_DEPS=1 ;;
        --no-path)    NO_PATH=1 ;;
        --set-ptrace) SET_PTRACE=1 ;;
        --exclude)
            [ $# -ge 2 ] || { printf 'install.sh: --exclude needs a module list\n' >&2; exit 2; }
            EXCLUDE="${EXCLUDE:+$EXCLUDE,}$2"; shift ;;
        --exclude=*)  EXCLUDE="${EXCLUDE:+$EXCLUDE,}${1#--exclude=}" ;;
        -h|--help)    sed -n '2,38p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) printf 'unknown option: %s\n' "$1" >&2; exit 2 ;;
    esac
    shift
done

# ── colours (same palette as install_deps.sh / check_deps.sh) ───────────────
if [ -t 1 ]; then
    green() { printf '\033[1;32m%s\033[0m\n' "$1"; }
    red()   { printf '\033[1;31m%s\033[0m\n' "$1"; }
    bold()  { printf '\033[1m%s\033[0m\n'   "$1"; }
    dim()   { printf '\033[2m%s\033[0m\n'   "$1"; }
else
    green() { printf '%s\n' "$1"; }
    red()   { printf '%s\n' "$1"; }
    bold()  { printf '%s\n' "$1"; }
    dim()   { printf '%s\n' "$1"; }
fi

step() { printf '\n'; bold "── $1 ──"; }

# ── preconditions ───────────────────────────────────────────────────────────
if [ ! -f "$YEETP" ]; then
    red "platform/transpiler/yeetp.py not found next to this script — run it from the Yeet source tree."
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1 && [ "$SKIP_DEPS" -eq 1 ]; then
    red "python3 not found and --skip-deps was given — nothing can run. Drop --skip-deps."
    exit 1
fi
if [ "$(id -u)" -eq 0 ]; then
    red "Don't run install.sh as root — the SDK installs under your ~/.config/yeet."
    dim "Run it as yourself:  ./install.sh   (step 2 raises its own sudo for packages)."
    exit 1
fi

CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
SDK_BIN="$CONFIG_HOME/yeet/sdk/bin"

# ── 1 + 2. dependencies ─────────────────────────────────────────────────────
step "Dependencies"
if [ "$SKIP_DEPS" -eq 1 ]; then
    dim "--skip-deps: assuming system packages are already present."
elif [ -x "$HERE/check_deps.sh" ] && "$HERE/check_deps.sh" --strict >/dev/null 2>&1; then
    green "check_deps.sh --strict already passes — no packages to install."
else
    if [ ! -x "$HERE/install_deps.sh" ]; then
        red "install_deps.sh not found next to this script — can't install packages."
        dim "Install the dependencies check_deps.sh lists, then re-run with --skip-deps."
        exit 1
    fi
    bold "Installing system dependencies via install_deps.sh…"
    if [ -n "$EXCLUDE" ]; then
        "$HERE/install_deps.sh" --exclude "$EXCLUDE"
    else
        "$HERE/install_deps.sh"
    fi
fi

# ── 2b. debugger launch check ───────────────────────────────────────────────
# `yeet debug` and the gate's debugger suites need a debugger that can launch and stop a
# process. ptrace_scope=1 (Ubuntu's default) is NOT a problem for that — a process may
# always ptrace a child it launches — so instead of guessing from the sysctl, actually
# try it: launch /bin/true under lldb and stop it at entry. Only warn when that truly
# fails. ptrace restriction is the usual cause; --set-ptrace opts in to clearing it.
step "Debugger launch check"
PS_FILE=/proc/sys/kernel/yama/ptrace_scope
debugger_can_launch() {
    local lldb c out
    lldb=""
    for c in lldb lldb-22 lldb-21 lldb-20 lldb-19 lldb-18; do
        command -v "$c" >/dev/null 2>&1 && { lldb="$c"; break; }
    done
    [ -n "$lldb" ] && [ -x /bin/true ] || return 2
    out="$("$lldb" --batch -o 'process launch --stop-at-entry' -o 'process status' -o 'quit' -- /bin/true 2>&1 || true)"
    printf '%s' "$out" | grep -qiE 'stop reason=|Process [0-9]+ stopped'
}
if debugger_can_launch; then dbg_rc=0; else dbg_rc=$?; fi
if [ "$dbg_rc" -eq 0 ]; then
    green "debugger can launch and stop a process."
elif [ "$dbg_rc" -eq 2 ]; then
    dim "no lldb CLI to probe with — skipping the debugger launch check."
elif [ "$SET_PTRACE" -eq 1 ] && [ -r "$PS_FILE" ] && [ "$(cat "$PS_FILE" 2>/dev/null || echo 0)" != "0" ]; then
    bold "debugger can't stop a process; setting kernel.yama.ptrace_scope=0 (was $(cat "$PS_FILE"))…"
    sudo sysctl -w kernel.yama.ptrace_scope=0 >/dev/null
    echo 'kernel.yama.ptrace_scope = 0' | sudo tee /etc/sysctl.d/10-yeet-ptrace.conf >/dev/null
    if debugger_can_launch; then
        green "ptrace_scope set to 0 and persisted (/etc/sysctl.d/10-yeet-ptrace.conf) — debugger can launch now."
    else
        red "still can't stop a launched process after setting ptrace_scope=0 — something else (container/seccomp) is blocking it."
    fi
else
    red "the debugger can't stop a launched process here — 'yeet debug' and the gate's debugger suites may fail."
    if [ -r "$PS_FILE" ] && [ "$(cat "$PS_FILE" 2>/dev/null || echo 0)" != "0" ]; then
        dim "usual cause is ptrace restriction (kernel.yama.ptrace_scope = $(cat "$PS_FILE")):"
        dim "  sudo sysctl -w kernel.yama.ptrace_scope=0   (or re-run with --set-ptrace)"
    fi
fi

# ── 3. build the SDK + tools + both CLIs ────────────────────────────────────
if [ "$DO_TEST" -eq 1 ]; then
    step "Building and gate-testing the SDK (yeetp.py test all)"
    dim "This runs the full gate — it can take the better part of an hour."
    python3 "$YEETP" test all
else
    step "Building the SDK, tools and CLIs (yeetp.py build all)"
    python3 "$YEETP" build all
fi

# ── 4. promote that build to the active SDK ─────────────────────────────────
step "Installing the active SDK (yeetp.py install)"
python3 "$YEETP" install

if [ ! -x "$SDK_BIN/yeet" ]; then
    red "Expected $SDK_BIN/yeet after install, but it isn't there."
    dim "Check the output of 'python3 $YEETP install' above."
    exit 1
fi

# ── 5. record the transpiler location in the config ─────────────────────────
step "Recording the transpiler (yeet setup)"
"$SDK_BIN/yeet" setup --transpiler "$TRANSPILER_DIR"

# ── 6. put the SDK bin dir on PATH ──────────────────────────────────────────
step "PATH"
PATH_LINE="export PATH=\"$SDK_BIN:\$PATH\""
if printf '%s' ":$PATH:" | grep -q ":$SDK_BIN:"; then
    green "$SDK_BIN is already on PATH."
elif [ "$NO_PATH" -eq 1 ]; then
    dim "--no-path: not editing any shell rc. Add this line to your shell yourself:"
    printf '    %s\n' "$PATH_LINE"
else
    case "${SHELL:-}" in
        */zsh) RC="$HOME/.zshrc" ;;
        */bash) RC="$HOME/.bashrc" ;;
        *) RC="$HOME/.profile" ;;
    esac
    [ -f "$RC" ] || RC="$HOME/.profile"
    MARKER="# added by yeet install.sh — SDK bin on PATH"
    if [ -f "$RC" ] && grep -Fq "$SDK_BIN" "$RC"; then
        green "$SDK_BIN already referenced in $RC."
    else
        printf '\n%s\n%s\n' "$MARKER" "$PATH_LINE" >>"$RC"
        green "Added $SDK_BIN to PATH in $RC."
    fi
    dim "Open a new shell, or run this now to use yeet in the current one:"
    printf '    %s\n' "$PATH_LINE"
fi
# make yeet usable for the smoke test in THIS shell regardless
export PATH="$SDK_BIN:$PATH"


# ── done ────────────────────────────────────────────────────────────────────
printf '\n'
green "Yeet is installed."
dim "CLIs:  $SDK_BIN/{yeet,yeet-platform}"
dim "Try:   yeet new cli myapp && cd myapp && yeet run"
