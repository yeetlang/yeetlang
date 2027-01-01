# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: C++ twins.

Why: every compiled language is measured against C and C++. A developer choosing a tool
weighs how hard a language is to write against how fast its programs run, and Python and C++
are the two ends of that scale. These twins put Yeet between them, workload by workload.

They are the same workloads as the Yeet ones they are named after — the same work, the same
checksum — written as a C++ programmer would write them with the standard library:
std::vector, std::unordered_map, std::string, std::regex, std::make_unique, std::thread.
They are NOT given Yeet's protections: no overflow checks, no bounds checks, no keyed hash.
Where Yeet is slower than its twin, that difference is what those protections and the
runtime cost, and the report shows it.

(The two baselines in arithmetic/ are a different instrument: they add Yeet's checked
arithmetic so that the only difference left is the carrier, and they hold the standing
"vs C++" target. They stay as they are.)

Metric: time only, built with the flag set a Yeet release build uses (fingerprint.
release_flags). Fixtures: platform/bench/scorecard/workloads/cpp/. Each twin's `expected` is
the Yeet workload's own function.
"""
from ..registry import IterWorkload, RssWorkload
from .arithmetic import char_loop_hits, int_loop_sum
from .collections import cyclic_sum
from .strings import interpolation_total


def workloads():
    d = "cpp/"
    C = lambda name, fixture, why, expected, n, **kw: IterWorkload(     # noqa: E731
        "cpp." + name, d + fixture + ".cpp.in", why, expected, parse=int, lang="cpp", wall_n=n,
        modes=("wall",), **kw)
    return [
        C("scalar_int_loop", "scalar_int_loop", "C++ twin of arithmetic.scalar_int_loop: plain int64_t arithmetic, unchecked.",
          int_loop_sum, 100_000_000),
        C("scalar_call_loop", "scalar_call_loop", "C++ twin of arithmetic.scalar_call_loop: one function call per iteration.",
          int_loop_sum, 100_000_000),
        C("string_char_loop", "string_char_loop", "C++ twin of arithmetic.string_char_loop: index a std::string, compare a character.",
          char_loop_hits, 100_000_000),
        C("vector_foreach", "vector_foreach", "C++ twin of collections.array_foreach: one pass over a 1 024-element std::vector.",
          lambda n: 523776 * n, 1_000_000),
        C("vector_append", "vector_append", "C++ twin of collections.array_append: push_back, growth included.",
          lambda n: n, 20_000_000),
        C("map_get", "map_get", "C++ twin of collections.map_string_get: std::unordered_map lookup by std::string key.",
          lambda n: cyclic_sum(n, 64), 20_000_000),
        C("interpolation", "interpolation", "C++ twin of strings.interpolation: a std::string from two integers.",
          interpolation_total, 5_000_000),
        C("regex_scan_miss", "regex_scan_miss", "C++ twin of strings.regex_scan_miss: std::regex over 220 KB, pattern absent.",
          lambda n: n, 100, revisions={"wall": 2}),
        C("regex_scan_dense", "regex_scan_dense", "C++ twin of strings.regex_scan_dense: std::regex over 220 KB, a match could begin at almost every byte.",
          lambda n: n, 20),
        C("regex_short_call", "regex_short_call", "C++ twin of strings.regex_short_call: std::regex, compiled once, on a 23-byte line.",
          lambda n: 2 * n, 500_000),
        C("regex_many_matches", "regex_many_matches", "C++ twin of strings.regex_many_matches: all 2 000 std::regex matches of a 22 KB subject.",
          lambda n: 2000 * n, 1_000, revisions={"wall": 2}),
        C("alloc_object", "alloc_object", "C++ twin of memory.alloc_object: one std::make_unique per iteration.",
          lambda n: n * (n - 1) // 2, 30_000_000),
        C("scaling_threads", "scaling_threads", "C++ twin of concurrency.scaling_p8: eight CPU-bound units on eight std::threads.",
          lambda n: 8 * int_loop_sum(n), 20_000_000, pin=False, units_per_iter=8),
        C("startup", "startup", "C++ twin of native.startup: a program that prints one line and exits.",
          lambda n: n, 1, whole_run=True, wall_warmup=3, wall_repeats=31, revisions={"wall": 2}),
        RssWorkload("cpp.rss_floor", d + "rss_vector.cpp.in",
                    "C++ twin of memory.rss_floor: peak RSS of a program that does nothing.",
                    lambda n: n, n=0, lang="cpp"),
        RssWorkload("cpp.rss_vector_4m", d + "rss_vector.cpp.in",
                    "C++ twin of memory.rss_array_4m: peak RSS holding 4 M int64_t in a std::vector.",
                    lambda n: n, n=4_000_000, lang="cpp"),
    ]
