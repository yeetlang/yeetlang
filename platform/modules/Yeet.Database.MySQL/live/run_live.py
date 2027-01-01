#!/usr/bin/env python3
"""run_live.py — the MySQL adapter against a real local server, run only when the
developer opts in (module selection design §6).

The build gate runs this after the SDK is installed, when Yeet.Database.MySQL is
selected. With no credentials file at live/mysql.local.json (next to this
script) it prints a warning and exits 0: the one dependency the gate may go
without is a server the developer has not pointed it at. With that file present
the developer has asked for the test, so EVERY failure fails, exit 1: the app not
building, a failing check, and a config the app's own safety rails refuse (the
host must be loopback or a unix socket; the user must not be root/admin/mysql/sa).

    python3 run_live.py      # needs a configured SDK (yeet-platform install), or YEET_SDK_OVERRIDE

Exit codes: 0 passed, or skipped for want of mysql.local.json; 1 failed.
"""
import os
import shutil
import subprocess
import sys
import tempfile

LIVE = os.path.dirname(os.path.abspath(__file__))
CONFIG = os.path.join(LIVE, "mysql.local.json")
_PLATFORM = os.path.dirname(os.path.dirname(os.path.dirname(LIVE)))   # live/ → module → modules/ → platform/
YEETC = os.path.join(_PLATFORM, "transpiler", "yeetc.py")
SKIP_NO_CONFIG = "no mysql.local.json"        # the gate's driver reads this line


def _y(s): return f"\033[33m{s}\033[0m"
def _g(s): return f"\033[32m{s}\033[0m"
def _r(s): return f"\033[31m{s}\033[0m"


def main():
    if not os.path.exists(CONFIG):
        print(_y(f"  ⚠ MySQL live test skipped: {SKIP_NO_CONFIG}"), file=sys.stderr)
        print(f"    (copy {os.path.relpath(CONFIG + '.example', _PLATFORM)} to mysql.local.json there", file=sys.stderr)
        print("     and point it at a LOCAL test server to run it)", file=sys.stderr)
        return 0

    env = dict(os.environ)
    env.pop("YEET_NO_SDK", None)          # exercise the INSTALLED SDK
    env.pop("YEET_SDK_OVERRIDE", None)

    work = tempfile.mkdtemp(prefix="yeet_mysql_live_")
    try:
        proj = os.path.join(work, "live")
        shutil.copytree(LIVE, proj, ignore=shutil.ignore_patterns("*.py", "__pycache__"))
        exe = os.path.join(work, "mysql-live.bin")
        b = subprocess.run([sys.executable, YEETC, "build", "main.yeet", "-o", exe],
                           cwd=proj, env=env, capture_output=True, text=True, timeout=600)
        if b.returncode != 0 or not os.path.exists(exe):
            print(_r("  ✗ MySQL live test: the app did not build"), file=sys.stderr)
            print((b.stdout + b.stderr)[-2000:], file=sys.stderr)
            return 1
        # run from proj so the app reads mysql.local.json next to itself
        r = subprocess.run([exe], cwd=proj, env=env, capture_output=True, text=True, timeout=300)
        out = r.stdout + r.stderr
        sys.stdout.write(out)
        if r.returncode != 0:
            print(_r("  ✗ MySQL live test failed (above)"), file=sys.stderr)
            return 1
        if "SKIP:" in out:
            print(_r("  ✗ MySQL live test: mysql.local.json is present but the app refused it (above) — "
                     "a credentials file asks for the test, so this fails"), file=sys.stderr)
            return 1
        print(_g("  ✓ MySQL live test passed"), file=sys.stderr)
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
