"""
native_divergence.py — shared failure signalling for native (Yeet-compiled)
accelerator stages.

A native stage (today: the ownership-analysis binary, yeet_ownership/ownership_app)
is the source of truth when present. If it *malfunctions* — crashes, emits
unusable output — the Python implementation completes the job so the build still
produces an artifact, but the failure is recorded here and the process is made to
exit non-zero at teardown, so a native regression is never silently absorbed.

Set YEET_PARSER_STRICT=0 (or false/no/off) to opt out and get a plain silent
fallback with a clean exit. The variable keeps its historical name (it predates
the removal of the native parser) so existing scripts keep working.
"""

import os as _os
import sys as _sys
import atexit as _atexit

# Native-stage failures recorded during this process: reason -> count.
_native_divergences = {}
_exit_hook_registered = False

# Exit code used when a native stage failed but Python completed the work.
NATIVE_DIVERGENCE_EXIT_CODE = 3


def _strict_signaling_enabled() -> bool:
    """Strict signaling is assumed on. Set YEET_PARSER_STRICT=0 (or false/no/off)
    to opt out and get a plain silent fallback with a clean exit."""
    v = _os.environ.get("YEET_PARSER_STRICT")
    if v is None:
        return True
    return v.strip().lower() not in ("0", "false", "no", "off", "")


def _audit_signaling_enabled() -> bool:
    """OPT-IN audit signalling for the lexer and parser (adversarial handoff §1.2).

    Unlike ownership — whose native binary is the source of truth and whose
    fallback is always a malfunction — the lexer and parser fall back to Python
    *by design* for some inputs (e.g. interpolated strings the native stages
    don't handle), so flagging every lexer/parser fallback by default would fail
    normal builds. This signal is therefore OFF unless YEET_NATIVE_AUDIT is set to
    a truthy value: a CI/audit run turns it on to surface native lexer/parser
    fallbacks (crashes, timeouts, protocol errors, and the by-design ones alike)
    that are otherwise only an stderr note, making a native regression a non-zero
    exit. The handoff's "at least under a CI/audit env var"."""
    v = _os.environ.get("YEET_NATIVE_AUDIT")
    if v is None:
        return False
    return v.strip().lower() not in ("0", "false", "no", "off", "")


def _native_divergence_exit_hook():
    if not _native_divergences:
        return
    try:
        _sys.stdout.flush()
    except Exception:
        pass
    _sys.stderr.write(
        "error: a native Yeet stage failed; the Python implementation completed "
        "the job, but this run is marked unsuccessful so the regression is not "
        "silently absorbed.\n")
    for reason, count in _native_divergences.items():
        suffix = f" (x{count})" if count > 1 else ""
        _sys.stderr.write(f"  - {reason}{suffix}\n")
    try:
        _sys.stderr.flush()
    except Exception:
        pass
    # Force a definitive non-zero status now that the program has otherwise
    # finished. os._exit avoids re-entering atexit and reliably sets the code.
    _os._exit(NATIVE_DIVERGENCE_EXIT_CODE)


def _flag_native_divergence(reason) -> None:
    global _exit_hook_registered
    key = str(reason)
    _native_divergences[key] = _native_divergences.get(key, 0) + 1
    if not _exit_hook_registered:
        _exit_hook_registered = True
        _atexit.register(_native_divergence_exit_hook)
