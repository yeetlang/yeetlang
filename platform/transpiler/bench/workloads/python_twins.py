# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: Python twins.

Why: a reader deciding whether a typed, compiled language is worth learning will compare it
with the scripting language already on the machine. These are the same workloads as the Yeet
ones they are named after — the same work, the same checksum — written the way a Python
programmer would write them: inside a function, `for … in range`, a compiled regex, an
f-string. Where Python has a built-in that runs the loop in C (`sum`), there is a second twin
that uses it, because that is what a Python programmer would reach for and leaving it out
would flatter Yeet. The report sets each Yeet workload beside its twins — these and the C++
ones (cpp_twins.py): faster, slower or about the same, as measured.

Metric: time only, on this machine, under the interpreter recorded in the run (the one
running the Scorecard unless YEET_BENCH_PYTHON names another). Start-up is cancelled the way
an instruction count cancels it (registry.PyWorkload), so a twin's number is the cost of the
work, not of starting Python. Start-up and memory have twins of their own.

Fixtures: platform/bench/scorecard/workloads/python/. Each twin's `expected` is the Yeet
workload's own function, so the two cannot drift apart unnoticed.
"""
from ..registry import PyWorkload, RssWorkload
from .arithmetic import char_loop_hits, float_loop_acc, int_loop_sum
from .collections import cyclic_sum
from .strings import interpolation_total


def workloads():
    d = "python/"
    P = lambda name, fixture, why, expected, n, **kw: PyWorkload(     # noqa: E731
        "python." + name, d + fixture + ".py.in", why, expected, n, **kw)
    return [
        P("scalar_int_loop", "scalar_int_loop", "Python twin of arithmetic.scalar_int_loop: the Int loop.",
          int_loop_sum, 5_000_000, parse=int),
        P("scalar_call_loop", "scalar_call_loop", "Python twin of arithmetic.scalar_call_loop: one call per iteration.",
          int_loop_sum, 3_000_000, parse=int),
        P("scalar_float_loop", "scalar_float_loop", "Python twin of arithmetic.scalar_float_loop: the Float loop, written as a loop.",
          float_loop_acc, 5_000_000, parse=float),
        P("scalar_float_sum", "scalar_float_sum", "The same Float sum with the built-in sum(): the loop runs in C.",
          float_loop_acc, 5_000_000, parse=float),
        P("string_char_loop", "string_char_loop", "Python twin of arithmetic.string_char_loop: index a string, compare a character.",
          char_loop_hits, 5_000_000, parse=int),
        P("list_foreach", "list_foreach", "Python twin of collections.array_foreach: one pass over 1 024 elements, as a loop.",
          lambda n: 523776 * n, 5_000, parse=int),
        P("list_sum", "list_sum", "The same pass with the built-in sum(): the loop runs in C.",
          lambda n: 523776 * n, 100_000, parse=int),
        P("list_append", "list_append", "Python twin of collections.array_append: append to a list, growth included.",
          lambda n: n, 2_000_000, parse=int),
        P("dict_get", "dict_get", "Python twin of collections.map_string_get: a dict lookup by string key.",
          lambda n: cyclic_sum(n, 64), 5_000_000, parse=int),
        P("interpolation", "interpolation", "Python twin of strings.interpolation: an f-string from two ints.",
          interpolation_total, 2_000_000, parse=int),
        P("regex_scan_miss", "regex_scan_miss", "Python twin of strings.regex_scan_miss: 220 KB searched for a pattern that is not there.",
          lambda n: n, 20_000, parse=int),
        P("regex_scan_dense", "regex_scan_dense", "Python twin of strings.regex_scan_dense: 220 KB where a match could begin at almost every byte.",
          lambda n: n, 20, parse=int),
        P("regex_short_call", "regex_short_call", "Python twin of strings.regex_short_call: one findall on a 23-byte line.",
          lambda n: 2 * n, 500_000, parse=int),
        P("regex_many_matches", "regex_many_matches", "Python twin of strings.regex_many_matches: all 2 000 matches of a 22 KB subject.",
          lambda n: 2000 * n, 2_000, parse=int),
        P("alloc_object", "alloc_object", "Python twin of memory.alloc_object: one small object per iteration.",
          lambda n: n * (n - 1) // 2, 3_000_000, parse=int),
        P("scaling_threads", "scaling_threads", "Python twin of concurrency.scaling_p8: eight CPU-bound units on eight threads.",
          lambda n: 8 * int_loop_sum(n), 1_000_000, parse=int, pin=False, units_per_iter=8),
        P("scaling_processes", "scaling_processes", "The same eight units on eight processes: Python's usual route to several cores.",
          lambda n: 8 * int_loop_sum(n), 1_000_000, parse=int, pin=False, units_per_iter=8),
        P("startup", "startup", "Python twin of native.startup: a program that prints one line and exits.",
          lambda n: n, 1, parse=int, whole_run=True, repeats=31, revisions={"wall": 2}),
        RssWorkload("python.rss_floor", d + "rss_list.py.in",
                    "Python twin of memory.rss_floor: peak RSS of a program that does nothing.",
                    lambda n: n, n=0, lang="py"),
        RssWorkload("python.rss_list_4m", d + "rss_list.py.in",
                    "Python twin of memory.rss_array_4m: peak RSS holding 4 M ints in a list.",
                    lambda n: n, n=4_000_000, lang="py"),
    ]
