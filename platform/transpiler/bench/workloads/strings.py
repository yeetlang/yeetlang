# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: strings.

Metric: regex scan rate (MB/s), the cost of a by-value String copy by size, interpolation,
and an encoding. Fixtures: platform/bench/scorecard/workloads/strings/.

The regex subjects are the shapes RegexAdversarialTests::testVeryLargeSubjectsAndManyMatches
uses. That test keeps its correctness and linearity assertions in the gate; this is only the
throughput number, which a gate must never assert.
"""
from ..registry import IterWorkload

_SUBJECT_UNIT = len("0123456789 ")          # the regex subjects repeat this 11-byte unit


def interpolation_total(n):
    """Sum over i in [0, n) of len(f"{i}-{i}") = 2 * digits(i) + 1."""
    total, lo, digits = 0, 0, 1
    while lo < n:
        hi = min(n, 10 ** digits)
        total += (hi - lo) * (2 * digits + 1)
        lo, digits = hi, digits + 1
    return total


def workloads():
    d = "strings/"
    return [
        IterWorkload("strings.regex_scan_miss", d + "regex_scan_miss.yeet.in",
                     "Regex scan rate: a 220 KB subject searched for a pattern that never matches.",
                     lambda n: n, parse=int, icount_n=10, wall_n=100_000,    # a scan is a few µs
                     revisions={"wall": 2},                                  # was 50 scans: a 3 ms run, mostly start-up
                     # A10: no MB/s note — the 220 KB subject fits in cache, so the rate (tens of GB/s)
                     # measures cache bandwidth, not scan throughput. The time-per-scan row stands.
                     versus={"C++": "cpp.regex_scan_miss", "Python": "python.regex_scan_miss"}),
        IterWorkload("strings.regex_scan_dense", d + "regex_scan_dense.yeet.in",
                     "Regex scan rate with live threads: a 220 KB subject where a match could begin at almost every byte and never does.",
                     lambda n: n, parse=int, icount_n=10, wall_n=50,
                     rate=(20000 * _SUBJECT_UNIT / 1e6, "MB"),
                     versus={"C++": "cpp.regex_scan_dense", "Python": "python.regex_scan_dense"}),
        IterWorkload("strings.regex_short_call", d + "regex_short_call.yeet.in",
                     "Regex call cost: one matches: on a 23-byte line, the pattern written inline.",
                     lambda n: 2 * n, parse=int, icount_n=20_000, wall_n=1_000_000,
                     versus={"C++": "cpp.regex_short_call", "Python": "python.regex_short_call"}),
        IterWorkload("strings.regex_many_matches", d + "regex_many_matches.yeet.in",
                     "Regex match marshalling: all 2 000 matches of a 22 KB subject.",
                     lambda n: 2000 * n, parse=int, icount_n=50, wall_n=250,
                     rate=(2000 * _SUBJECT_UNIT / 1e6, "MB"),
                     versus={"C++": "cpp.regex_many_matches", "Python": "python.regex_many_matches"}),
        IterWorkload("strings.interpolation", d + "interpolation.yeet.in",
                     "Interpolation cost: one short string built from two Ints.",
                     interpolation_total, parse=int, icount_n=200_000, wall_n=5_000_000,
                     versus={"C++": "cpp.interpolation", "Python": "python.interpolation"}),
        IterWorkload("strings.copy_8", d + "copy_8.yeet.in",
                     "By-value copy of a small String (8 bytes, the inline form).",
                     lambda n: 8 * n, parse=int, wall_n=100_000_000),
        IterWorkload("strings.copy_256", d + "copy_256.yeet.in",
                     "By-value copy of a heap String (256 bytes): the copy ratio against the small form.",
                     lambda n: 256 * n, parse=int, wall_n=10_000_000,
                     compare={"vs 8-byte copy": "strings.copy_8"}),
        IterWorkload("strings.base64", d + "base64.yeet.in",
                     "Encoding cost: base64 of a 48-byte String.",
                     lambda n: 64 * n, parse=int, icount_n=200_000, wall_n=2_000_000),
    ]
