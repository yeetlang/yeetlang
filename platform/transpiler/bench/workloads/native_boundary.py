# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: native boundary.

Metric: what one call across the seam into native code costs. Each workload is the same
loop with one native call added, and `native.empty_loop` is that loop alone; the report
shows each call's cost over the empty loop, so the number is the seam and not the loop.
Fixtures: platform/bench/scorecard/workloads/native/.

In the shipped runtime a native call is a direct, typed C++ call: scalars cross unboxed. The
box/unbox cost the design names belongs to ONEVALUE phase 6 and is not something this build
has. These workloads are where it will show up when it does.
"""
from ..registry import IterWorkload


# An iteration of these two is under a nanosecond, so the default 10^8 iterations is a 30-60 ms
# run: over before the processor has settled. Five times that is a run worth timing.
_FAST_LOOP_N = 500_000_000


def workloads():
    d = "native/"
    tri = lambda n: n * (n - 1) // 2          # noqa: E731
    over = {"over empty loop": "native.empty_loop"}
    return [
        IterWorkload("native.empty_loop", d + "empty_loop.yeet.in",
                     "The carrier loop with no native call: the baseline the others are read over.",
                     tri, parse=int, wall_n=_FAST_LOOP_N, revisions={"wall": 2}),
        IterWorkload("native.math_abs", d + "math_abs.yeet.in",
                     "A call into a native class method taking and returning an Int.",
                     tri, parse=int, subtract=over, wall_n=_FAST_LOOP_N, revisions={"wall": 2}),
        IterWorkload("native.date_now", d + "date_now.yeet.in",
                     "A clock read through a native module, returning a native value.",
                     tri, parse=int, icount_n=200_000, wall_n=10_000_000, subtract=over),
        IterWorkload("native.stderr_writeline", d + "stderr_writeline.yeet.in",
                     "A syscall-bound handle: one line written to stderr per iteration.",
                     tri, parse=int, icount_n=100_000, wall_n=500_000, subtract=over),
        IterWorkload("native.startup", d + "startup.yeet.in",
                     "Process start to exit for a program that prints one line: the runtime's start-up.",
                     lambda n: n, parse=int, wall_n=1, modes=("wall",), whole_run=True, wall_warmup=3, wall_repeats=31,
                     revisions={"wall": 2},                                  # timed by the start-up helper, not from Python
                     versus={"C++": "cpp.startup", "Python": "python.startup"}),
    ]
