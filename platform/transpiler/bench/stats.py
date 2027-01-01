# SPDX-License-Identifier: GPL-3.0-or-later
"""L2 — distribution, noise band, the regression decision.

Every metric here is a cost: lower is better. Two kinds of decision:

    exact (icount, bytes)   deterministic, so any move beyond a small epsilon is a signal
    wall                    a regression only when the new median clears the baseline's noise
                            band, and never when either side is too noisy to trust

The wall thresholds below are PROVISIONAL. They are sensible starting values, not calibrated
ones: milestone M2 replaces them with widths taken from repeat data on the canonical machines.
"""
import math

EPSILON_PCT = 0.5        # exact metrics: a move within this is 'ok'
NOISY_CV = 0.10          # wall: coefficient of variation above this → 'noisy', never a verdict
WALL_BAND_K = 3.0        # wall: the band is K robust standard deviations of the baseline …
WALL_MIN_PCT = 5.0       # … and never narrower than this share of the baseline median
MAD_TO_SIGMA = 1.4826    # MAD of a normal distribution × this = its standard deviation
DRIFT_PCT = 15.0         # wall: a move smaller than this, with the exact cost unchanged, is drift

OK, IMPROVED, REGRESSED, NOISY, NEW, DRIFT = "ok", "improved", "regressed", "noisy", "new", "drift"


def median(xs):
    s = sorted(xs)
    n = len(s)
    if n == 0:
        raise ValueError("median of no samples")
    return s[n // 2] if n % 2 else (s[n // 2 - 1] + s[n // 2]) / 2.0


def percentile(xs, p):
    """Nearest-rank percentile, p in (0, 100]."""
    s = sorted(xs)
    if not s:
        raise ValueError("percentile of no samples")
    return s[max(0, min(len(s) - 1, math.ceil(p / 100.0 * len(s)) - 1))]


def mad(xs):
    """Median absolute deviation: a spread that one scheduler blip does not move."""
    m = median(xs)
    return median([abs(x - m) for x in xs])


def summarize(raw):
    """The distribution of a set of repeats. `cv` is the robust one (scaled MAD / median)."""
    raw = list(raw)
    med = median(raw)
    spread = mad(raw)
    return {
        "n": len(raw),
        "median": med,
        "min": min(raw),
        "p95": percentile(raw, 95),
        "mad": spread,
        # relative to the SIZE of the median: a difference of two timings can come out at or
        # below zero when the noise is larger than the work, and that must read as noisy
        # (a median of exactly zero with any spread is all noise: a large finite number says so
        # and stays valid JSON, which infinity is not)
        "cv": (MAD_TO_SIGMA * spread / abs(med)) if med else (1e9 if spread else 0.0),
        "raw": raw,
    }


def slope(count_n, count_2n, n):
    """Cost per iteration from two runs of the same program at n and 2n iterations.

    A single run divides the program's fixed start-up cost into the answer (2.1M instructions
    of runtime start-up make a 10⁶-iteration loop read 16.1 instr/iter and a 10⁸ one 14.02,
    for a loop that costs exactly 14). The difference of two runs cancels it."""
    if n <= 0:
        raise ValueError("n must be positive")
    return (count_2n - count_n) / float(n)


def fixed_cost(count_n, count_2n):
    """The start-up cost the slope cancelled: what the program spends before and after the loop."""
    return 2 * count_n - count_2n


def delta_pct(current, base):
    if not base:
        return None
    return (current - base) / float(base) * 100.0


def decide_exact(current, base, epsilon_pct=EPSILON_PCT):
    """Verdict for a deterministic metric against its baseline value."""
    if base is None:
        return NEW, None
    d = delta_pct(current, base)
    if d is None or abs(d) <= epsilon_pct:
        return OK, d
    return (REGRESSED if d > 0 else IMPROVED), d


def wall_band(base_summary):
    """Half-width of the baseline's noise band, in the metric's own unit."""
    med = base_summary["median"]
    return max(WALL_BAND_K * MAD_TO_SIGMA * base_summary.get("mad", 0.0), WALL_MIN_PCT / 100.0 * med)


def decide_wall(cur_summary, base_summary):
    """Verdict for a wall-clock distribution against the baseline distribution."""
    if base_summary is None:
        return (NOISY if cur_summary.get("cv", 0.0) > NOISY_CV else NEW), None
    d = delta_pct(cur_summary["median"], base_summary["median"])
    if cur_summary.get("cv", 0.0) > NOISY_CV or base_summary.get("cv", 0.0) > NOISY_CV:
        return NOISY, d
    diff = cur_summary["median"] - base_summary["median"]
    band = wall_band(base_summary)
    if abs(diff) <= band:
        return OK, d
    return (REGRESSED if diff > 0 else IMPROVED), d


def corroborate(wall_verdict, wall_delta_pct, exact_verdict):
    """A timing verdict read against the same workload's exact metric.

    When a workload's instruction count is unchanged against the same reference, the code that
    ran is the same code. A timing that then moves a few percent is the machine — a different
    session, thermal state, what else was running — not the build: `drift`. It is still called
    regressed or improved when the move is large (DRIFT_PCT), because time can change without
    the instruction count changing: a cache or alignment effect, a slower instruction, a wait.
    With no exact metric to consult (concurrency, memory size), the timing verdict stands."""
    if wall_verdict not in (REGRESSED, IMPROVED) or exact_verdict != OK:
        return wall_verdict
    if wall_delta_pct is not None and abs(wall_delta_pct) >= DRIFT_PCT:
        return wall_verdict
    return DRIFT


def weighted_index(rows, weights):
    """The optional single number (D3): 100 × the weighted geometric mean of baseline/current
    over the exact metrics that have a baseline. 100 = at baseline; above = faster/smaller.
    Returns None when nothing qualifies. Only exact metrics count, so the index cannot flake."""
    num = den = 0.0
    for r in rows:
        if r.get("mode") == "wall" or not r.get("baseline") or not r.get("value"):
            continue
        w = float(weights.get(r.get("category"), 1.0))
        if w <= 0:
            continue
        num += w * math.log(r["baseline"] / r["value"])
        den += w
    return 100.0 * math.exp(num / den) if den else None
