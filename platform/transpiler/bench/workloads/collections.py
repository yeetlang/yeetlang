# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: collections.

Metric: cost per element operation on Array, Map and Set, and the typed/untyped Array ratio
(`Array#Int` is a vector<int64_t>; an untyped Array is a vector<Value>).
Fixtures: platform/bench/scorecard/workloads/collections/.

A Map's keys are Strings in this language, so there is no Int-keyed Map case.
"""
from ..registry import IterWorkload


def cyclic_sum(n, period):
    """Sum of (i % period) for i in [0, n)."""
    full, rest = divmod(n, period)
    return full * (period * (period - 1) // 2) + rest * (rest - 1) // 2


def map_set_total(n, keys=64):
    """Sum of the 64 values after n writes of `i` to key i % 64, each key starting at its index."""
    values = list(range(keys))
    for i in range(max(0, n - keys), n):
        values[i % keys] = i
    return sum(values)


def set_hits(n, period=2048):
    """How many of (i % 2048) for i in [0, n) are even."""
    full, rest = divmod(n, period)
    return full * (period // 2) + (rest + 1) // 2


def workloads():
    d = "collections/"
    return [
        IterWorkload("collections.array_typed_at", d + "array_typed_at.yeet.in",
                     "Element read from a typed Array (Array#Int).",
                     lambda n: cyclic_sum(n, 1024), parse=int),
        IterWorkload("collections.array_untyped_at", d + "array_untyped_at.yeet.in",
                     "Element read from an untyped Array: the typed/untyped ratio.",
                     lambda n: cyclic_sum(n, 1024), parse=int,
                     compare={"vs typed": "collections.array_typed_at"}),
        IterWorkload("collections.array_append", d + "array_append.yeet.in",
                     "Insert: append to a typed Array, growth included.",
                     lambda n: n, parse=int, wall_n=10_000_000, versus={"C++": "cpp.vector_append", "Python": "python.list_append"}),
        IterWorkload("collections.array_foreach", d + "array_foreach.yeet.in",
                     "Iterate: one forEach pass over 1 024 elements with a capturing closure.",
                     lambda n: 523776 * n, parse=int, icount_n=2_000, wall_n=1_000_000,
                     revisions={"wall": 2},                                  # was 50 000 passes: a 20 ms run
                     versus={"C++": "cpp.vector_foreach", "Python": "python.list_foreach", "Python sum()": "python.list_sum"}),
        IterWorkload("collections.map_string_get", d + "map_string_get.yeet.in",
                     "Map lookup by String key.",
                     lambda n: cyclic_sum(n, 64), parse=int, wall_n=20_000_000, versus={"C++": "cpp.map_get", "Python": "python.dict_get"}),
        IterWorkload("collections.map_string_set", d + "map_string_set.yeet.in",
                     "Map overwrite by String key.",
                     map_set_total, parse=int, wall_n=20_000_000),
        IterWorkload("collections.set_contains", d + "set_contains.yeet.in",
                     "Set membership test on Ints.",
                     set_hits, parse=int, wall_n=40_000_000),
    ]
