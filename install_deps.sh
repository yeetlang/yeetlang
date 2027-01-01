#!/usr/bin/env bash
# install_deps.sh — put every Yeet platform dependency in place on a
# Debian / Ubuntu / Mint box, then verify with check_deps.sh.
#
# What it installs follows the module selection (platform/modules.local.json,
# module selection design §3.6): python3 first, then the packages
# `platform/transpiler/yeetp.py deps --apt` lists for the toolchain and the
# SELECTED modules. Blend2D, which no package carries in a usable build, is
# built from source only when `deps --source` lists it (Yeet.Graphics.UI is
# selected). The script is idempotent: apt packages already present are no-ops,
# and Blend2D is only built when its header is missing.
#
# Usage:
#   sudo ./install_deps.sh                    # install what the selection needs, verify
#   sudo ./install_deps.sh --exclude M[,M...] # first exclude modules (yeetp.py modules --exclude)
#   sudo ./install_deps.sh --rebuild-blend2d  # force a fresh Blend2D build
#   sudo ./install_deps.sh --skip-verify      # don't run check_deps.sh at the end
#
# Excluding writes platform/modules.local.json as the user who ran sudo; a module
# excluded there stays excluded until `yeetp.py modules --include M` (or
# --include-all). Installed packages are never removed.
#
# Companion to check_deps.sh (which detects); this one installs.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
YEETP="$HERE/platform/transpiler/yeetp.py"
REBUILD_BLEND2D=0
SKIP_VERIFY=0
EXCLUDE=""
ARGS=("$@")
while [ $# -gt 0 ]; do
    case "$1" in
        --rebuild-blend2d) REBUILD_BLEND2D=1 ;;
        --skip-verify)     SKIP_VERIFY=1 ;;
        --exclude)
            [ $# -ge 2 ] || { printf 'install_deps.sh: --exclude needs a module list\n' >&2; exit 2; }
            EXCLUDE="${EXCLUDE:+$EXCLUDE,}$2"; shift ;;
        --exclude=*)       EXCLUDE="${EXCLUDE:+$EXCLUDE,}${1#--exclude=}" ;;
        -h|--help)         sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) printf 'unknown option: %s\n' "$1" >&2; exit 2 ;;
    esac
    shift
done

# ── colours ─────────────────────────────────────────────────────────────────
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

# ── preconditions ───────────────────────────────────────────────────────────
if ! command -v apt-get >/dev/null 2>&1; then
    red "apt-get not found — this installer targets Debian / Ubuntu / Mint."
    dim "Elsewhere: install the packages ./check_deps.sh lists, and build Blend2D"
    dim "from source (https://blend2d.com/download.html) if Yeet.Graphics.UI is selected."
    exit 1
fi
if [ ! -f "$YEETP" ]; then
    red "platform/transpiler/yeetp.py not found next to this script — run it from the Yeet source tree."
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    if command -v sudo >/dev/null 2>&1; then exec sudo -E bash "$0" "${ARGS[@]+"${ARGS[@]}"}"; fi
    red "Please run as root:  sudo ./install_deps.sh"
    exit 1
fi

# as_user <cmd...> : run as the user who invoked sudo, so files written in the tree
# (platform/modules.local.json) belong to them, not to root.
as_user() {
    if [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != "root" ]; then
        sudo -u "$SUDO_USER" -- "$@"
    else
        "$@"
    fi
}

# ── python3 first: yeetp.py says what the selection needs ──────────────────
apt-get update -qq
if ! command -v python3 >/dev/null 2>&1; then
    bold "Installing python3…"
    DEBIAN_FRONTEND=noninteractive apt-get install -y python3
fi

# ── the module selection ────────────────────────────────────────────────────
if [ -n "$EXCLUDE" ]; then
    bold "Excluding modules: $EXCLUDE"
    as_user python3 "$YEETP" modules --exclude "$EXCLUDE"
fi
as_user python3 "$YEETP" modules | head -1 | sed 's/^ */  /'

# ── apt dependencies ────────────────────────────────────────────────────────
# The toolchain and every selected module's system libraries (yeetp.py deps --apt,
# the table in platform/transpiler/module_selection.py). A selection that cannot be
# read stops here with its message.
if ! APT_OUT="$(as_user python3 "$YEETP" deps --apt)"; then
    red "The module selection cannot be used (see above) — fix platform/modules.local.json and rerun."
    exit 1
fi
mapfile -t APT_PKGS <<< "$APT_OUT"
SOURCE_OUT="$(as_user python3 "$YEETP" deps --source)"

bold "Installing apt dependencies (${#APT_PKGS[@]} packages)…"
DEBIAN_FRONTEND=noninteractive apt-get install -y "${APT_PKGS[@]}"
green "apt dependencies installed."

# ── Blend2D (source build → /usr/local), only when the selection needs it ───
# The platform compiles UI with  -I/usr/local/include/blend2d  and
# #include <blend2d/blend2d.h>, so headers must resolve at
# /usr/local/include/blend2d/blend2d/… ; check_deps.sh also wants the marker
# /usr/local/include/blend2d/blend2d.h.
if ! printf '%s\n' "$SOURCE_OUT" | grep -qx 'blend2d'; then
    dim "Blend2D not needed: no selected module uses it."
else
    B2D_MARKER=/usr/local/include/blend2d/blend2d.h
    B2D_NESTED=/usr/local/include/blend2d/blend2d/blend2d.h
    if [ "$REBUILD_BLEND2D" -eq 0 ] && [ -f "$B2D_NESTED" ] && ls /usr/local/lib/libblend2d* >/dev/null 2>&1; then
        green "Blend2D already installed — skipping (use --rebuild-blend2d to force)."
    else
        bold "Building Blend2D from source…"
        # Pinned to specific commits, NOT HEAD: Blend2D and asmjit have no release tags and
        # their master branches move daily. HEAD broke fresh installs when Blend2D 0.22.0
        # (2026-12-30) raised cmake_minimum_required to 3.30, above Ubuntu 24.04's 3.28.
        #   Blend2D 58ca946 — "v0.21.3" (2026-09-05), last release before that; needs cmake 3.24.
        #   asmjit   4d46552 — contemporaneous (2026-09-06); HEAD has since renamed APIs.
        # Bump these deliberately (and re-test the UI module) rather than tracking HEAD.
        B2D_COMMIT=58ca9460b4138af6e793184682e9324e0a8053b2
        ASMJIT_COMMIT=4d46552dac1ae082eef4b3b6c205899556c023f7
        B2D_SRC="$(mktemp -d)"
        trap 'rm -rf "$B2D_SRC"' EXIT
        # Fetch exactly the pinned commit (shallow): GitHub allows fetching an arbitrary SHA.
        fetch_commit() { # fetch_commit <dir> <url> <sha>
            git init -q "$1"
            git -C "$1" remote add origin "$2"
            git -C "$1" fetch -q --depth 1 origin "$3"
            git -C "$1" -c advice.detachedHead=false checkout -q FETCH_HEAD
        }
        fetch_commit "$B2D_SRC/blend2d"                 https://github.com/blend2d/blend2d.git "$B2D_COMMIT"
        fetch_commit "$B2D_SRC/blend2d/3rdparty/asmjit" https://github.com/asmjit/asmjit.git   "$ASMJIT_COMMIT"
        cmake -S "$B2D_SRC/blend2d" -B "$B2D_SRC/blend2d/build" \
            -DCMAKE_BUILD_TYPE=Release -DBLEND2D_STATIC=FALSE -DBLEND2D_TEST=FALSE >/dev/null
        cmake --build "$B2D_SRC/blend2d/build" -j"$(nproc)"
        install -d /usr/local/include/blend2d /usr/local/lib
        cp -r "$B2D_SRC/blend2d/blend2d" /usr/local/include/blend2d/     # nested tree for compile
        cp "$B2D_SRC/blend2d/blend2d/blend2d.h" "$B2D_MARKER"            # marker for check_deps
        cp -P "$B2D_SRC"/blend2d/build/libblend2d.so* /usr/local/lib/
        ldconfig
        green "Blend2D built and installed to /usr/local."
    fi
fi

# ── verify ──────────────────────────────────────────────────────────────────
if [ "$SKIP_VERIFY" -eq 1 ]; then
    dim "--skip-verify: not running check_deps.sh."
    exit 0
fi
if [ ! -x "$HERE/check_deps.sh" ]; then
    dim "check_deps.sh not found next to installer — skipping verification."
    exit 0
fi
bold "Verifying with check_deps.sh --strict…"
if as_user "$HERE/check_deps.sh" --strict; then
    green "All dependencies present — yeet-platform test all can run headless."
else
    red "check_deps.sh still reports missing dependencies (see above)."
    exit 1
fi
