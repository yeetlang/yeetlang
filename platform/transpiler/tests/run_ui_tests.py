#!/usr/bin/env python3
"""
run_ui_tests.py — Headless UI regression test harness for Yeet

Usage:
    python3 run_ui_tests.py                  # run all UI tests
    python3 run_ui_tests.py --update         # regenerate all baselines
    python3 run_ui_tests.py test_button_render.yeet  # run one test

Each test_*.yeet file is compiled with `yeetc build --headless` — the
offscreen Blend2D Window, linked from the configured SDK's headless UI
library when there is one (COMPILE_REUSE W3) and otherwise emitted into a
self-contained binary — then run. Tests write PNG snapshots to test_snapshots/.
On first run (--update or no baseline), PNGs are saved as baselines.
On subsequent runs, PNGs are compared pixel-by-pixel against baselines
with a configurable tolerance.

Requirements:
    - A working C++ toolchain and Blend2D (the same deps any UI build needs).
    - No SDK and no display required — without an SDK the headless build is
      self-contained.
"""

import sys, os, argparse, subprocess, tempfile, glob, struct, zlib

# ── Config ──────────────────────────────────────────────────────────────────
SNAPSHOT_DIR  = "test_snapshots"
BASELINE_DIR  = "test_baselines"
MAX_DIFF_PCT  = 0.5    # allow up to 0.5% of pixels to differ
MAX_DIFF_VAL  = 15     # per-channel difference threshold (0-255)

# ── Colour helpers ───────────────────────────────────────────────────────────
def _c(code, t): return f"\033[{code}m{t}\033[0m" if sys.stderr.isatty() else t
def green(t):    return _c("1;32", t)
def red(t):      return _c("1;31", t)
def dim(t):      return _c("2", t)
def bold(t):     return _c("1", t)

# ── PNG comparison (no dependencies) ────────────────────────────────────────

def _read_png_pixels(path):
    """Read a PNG file, return (width, height, list-of-RGBA-tuples)."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError(f"Not a PNG: {path}")
    pos = 8
    chunks = {}
    while pos < len(data):
        length = struct.unpack('>I', data[pos:pos+4])[0]
        ctype  = data[pos+4:pos+8].decode('ascii')
        cdata  = data[pos+8:pos+8+length]
        chunks.setdefault(ctype, []).append(cdata)
        pos += 12 + length

    ihdr = chunks['IHDR'][0]
    w, h, bit_depth, color_type = struct.unpack('>IIBB', ihdr[:10])
    if bit_depth != 8 or color_type not in (2, 6):
        raise ValueError(f"Unsupported PNG format: depth={bit_depth} color={color_type}")
    has_alpha = (color_type == 6)
    n_ch = 4 if has_alpha else 3

    raw = zlib.decompress(b''.join(chunks['IDAT']))
    stride = w * n_ch + 1  # +1 for filter byte
    pixels = []
    prev_row = bytes(w * n_ch)
    for y in range(h):
        filt = raw[y * stride]
        row  = bytearray(raw[y*stride+1 : y*stride+1+w*n_ch])
        # Reconstruct filtered row
        if filt == 1:    # Sub
            for i in range(n_ch, len(row)):
                row[i] = (row[i] + row[i-n_ch]) & 0xFF
        elif filt == 2:  # Up
            for i in range(len(row)):
                row[i] = (row[i] + prev_row[i]) & 0xFF
        elif filt == 3:  # Average
            for i in range(len(row)):
                a = row[i-n_ch] if i >= n_ch else 0
                b = prev_row[i]
                row[i] = (row[i] + (a+b)//2) & 0xFF
        elif filt == 4:  # Paeth
            for i in range(len(row)):
                a = row[i-n_ch] if i >= n_ch else 0
                b = prev_row[i]
                c = prev_row[i-n_ch] if i >= n_ch else 0
                pa, pb, pc = abs(b-c), abs(a-c), abs(a+b-2*c)
                pr = a if pa<=pb and pa<=pc else (b if pb<=pc else c)
                row[i] = (row[i] + pr) & 0xFF
        prev_row = bytes(row)
        for x in range(w):
            base = x * n_ch
            r, g, b2 = row[base], row[base+1], row[base+2]
            a = row[base+3] if has_alpha else 255
            pixels.append((r, g, b2, a))
    return w, h, pixels

def compare_pngs(actual_path, baseline_path):
    """Compare two PNGs. Returns (passed, diff_pct, max_channel_diff)."""
    aw, ah, ap = _read_png_pixels(actual_path)
    bw, bh, bp = _read_png_pixels(baseline_path)
    if aw != bw or ah != bh:
        return False, 100.0, 255
    total = len(ap)
    diff_pixels = 0
    max_diff = 0
    for (r1,g1,b1,a1), (r2,g2,b2,a2) in zip(ap, bp):
        d = max(abs(r1-r2), abs(g1-g2), abs(b1-b2), abs(a1-a2))
        if d > MAX_DIFF_VAL:
            diff_pixels += 1
        max_diff = max(max_diff, d)
    pct = diff_pixels / total * 100
    return pct <= MAX_DIFF_PCT, pct, max_diff

# ── Build helper ──────────────────────────────────────────────────────────────

def _build_headless(yeet_file, bin_path):
    """Compile a .yeet UI test file via `yeetc build --headless`.

    With an SDK configured the program links its headless UI library
    (COMPILE_REUSE W3); without one the transpiler emits the offscreen
    Blend2D Window into a self-contained C++ file and compiles it. No
    display required either way.
    """
    yeetc = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "yeetc.py")
    result = subprocess.run(
        [sys.executable, yeetc, "build", yeet_file, "--headless", "-o", bin_path],
        capture_output=True, text=True
    )
    return result.returncode == 0, (result.stderr or result.stdout or "")

# ── Main test runner ──────────────────────────────────────────────────────────

def run_test(yeet_file, update_baselines):
    name = os.path.basename(yeet_file).replace('.yeet', '')
    os.makedirs(SNAPSHOT_DIR, exist_ok=True)
    os.makedirs(BASELINE_DIR, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmpdir:
        bin_path = os.path.join(tmpdir, "test_bin")

        ok, stderr = _build_headless(yeet_file, bin_path)
        if not ok:
            print(f"  {red('✗')}  {name}  — compile error")
            print(dim(f"    {stderr[:300]}"))
            return False

        # Run the test binary
        result = subprocess.run(
            [bin_path], capture_output=True, text=True,
            timeout=10, cwd=os.path.dirname(os.path.abspath(yeet_file))
        )
        output = result.stdout.strip()
        lines  = output.splitlines() if output else []

        # Check for FAIL lines in output
        fail_lines = [l for l in lines if l.startswith("FAIL")]
        pass_lines = [l for l in lines if l.startswith("PASS")]

        if fail_lines:
            print(f"  {red('✗')}  {name}")
            for l in fail_lines:
                print(f"    {red(l)}")
            return False

        # Compare / update PNG snapshots
        snapshots = glob.glob(os.path.join(SNAPSHOT_DIR, f"*.png"))
        png_failures = []
        for snap in sorted(snapshots):
            snap_name = os.path.basename(snap)
            baseline  = os.path.join(BASELINE_DIR, snap_name)
            if update_baselines or not os.path.exists(baseline):
                import shutil
                shutil.copy2(snap, baseline)
                continue
            passed, pct, max_diff = compare_pngs(snap, baseline)
            if not passed:
                png_failures.append(f"{snap_name}: {pct:.1f}% pixels differ (max_ch={max_diff})")

        if png_failures:
            print(f"  {red('✗')}  {name}  — visual regression")
            for f in png_failures:
                print(f"    {red(f)}")
            return False

        detail = f"  {dim(repr(pass_lines[0]) if pass_lines else '')}"
        print(f"  {green('✓')}  {name}{detail}")
        return True


def main():
    parser = argparse.ArgumentParser(description="Yeet headless UI test runner")
    parser.add_argument("tests", nargs="*", help="specific .yeet test files (default: all test_*.yeet)")
    parser.add_argument("--update", action="store_true", help="regenerate baselines")
    args = parser.parse_args()

    test_files = args.tests or sorted(glob.glob(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "demos", "test_*.yeet")))
    if not test_files:
        print("  No test_*.yeet files found.")
        sys.exit(0)

    if args.update:
        # Baseline regeneration is a maintenance action, not a test run.
        for f in test_files:
            run_test(f, True)
        sys.exit(0)

    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from _report import Reporter
    R = Reporter("UI snapshot tests   (headless PNG regression)")

    for f in test_files:
        name = os.path.basename(f)
        R.record(name, bool(run_test(f, False)))

    sys.exit(R.finish())

if __name__ == "__main__":
    main()
