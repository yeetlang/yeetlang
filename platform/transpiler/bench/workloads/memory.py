# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: memory.

Metric: the cost of an allocation, of a reference copy (a retain/release pair), of a DataTree
deep copy, and peak resident memory. Fixtures: platform/bench/scorecard/workloads/memory/.

Peak RSS is reported as a band, per machine, and never as an exact verdict: it moves with
the allocator and the kernel.

Not here: the atomic-versus-non-atomic refcount comparison the design names. The runtime has
one refcount (std::shared_ptr's, atomic); there is no second build to measure against.
"""
from ..registry import IterWorkload, RssWorkload

# A7: the DataTree read/copy figures depend on the Map/Set bucket layout, which is keyed by the
# per-process hash seed; measuring under several seeds and reporting the median removes the bias of
# any one seed's layout. An odd count gives a real middle sample. The copy subtracts the read, so
# both use the same seeds to keep the subtraction like-for-like.
_DATATREE_SEEDS = ("1", "7", "19", "43", "101")


def workloads():
    d = "memory/"
    tri = lambda n: n * (n - 1) // 2          # noqa: E731
    return [
        IterWorkload("memory.alloc_object", d + "alloc_object.yeet.in",
                     "Allocation rate: one small object allocated and freed per iteration.",
                     tri, parse=int, wall_n=30_000_000, versus={"C++": "cpp.alloc_object", "Python": "python.alloc_object"}),
        IterWorkload("memory.ref_copy", d + "ref_copy.yeet.in",
                     "Refcount overhead: two reference stores (retain/release pairs) per iteration.",
                     lambda n: 3 * n, parse=int),
        IterWorkload("memory.datatree_read", d + "datatree_read.yeet.in",
                     "The DataTree deep-copy workload without the copy: what is subtracted from it.",
                     lambda n: 8 * n, parse=int, icount_n=200_000, wall_n=10_000_000,
                     seeds=_DATATREE_SEEDS, revisions={"wall": 2, "icount": 2}),      # A7: median over seeds
        IterWorkload("memory.datatree_copy", d + "datatree_copy.yeet.in",
                     "DataTree deep copy: a 16-key tree copied into a closure by a copy capture.",
                     lambda n: 8 * n, parse=int, icount_n=20_000, wall_n=200_000,
                     subtract={"over shared read": "memory.datatree_read"},
                     seeds=_DATATREE_SEEDS, revisions={"wall": 2, "icount": 2}),      # A7: same seeds as the read it subtracts
        RssWorkload("memory.rss_floor", d + "rss_array.yeet.in",
                    "Peak RSS of a program that does nothing: the runtime's floor.",
                    lambda n: n, n=0, versus={"C++": "cpp.rss_floor", "Python": "python.rss_floor"}),
        RssWorkload("memory.rss_array_4m", d + "rss_array.yeet.in",
                    "Peak RSS of a program holding 4 M Ints in an Array#Int (32 MB of payload).",
                    lambda n: n, n=4_000_000, subtract={"over floor": "memory.rss_floor"},
                    versus={"C++": "cpp.rss_vector_4m", "Python": "python.rss_list_4m"}),
    ]
