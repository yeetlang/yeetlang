# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: concurrency — the headline.

Metric: what a cross-lane call costs (a hop), how it behaves when several units queue at one
lane, how throughput scales with the number of units running at once, and the copy-versus-hop
crossover: how many reads of an object it takes before copying it is cheaper than hopping to it.
Fixtures: platform/bench/scorecard/workloads/concurrency/.

Everything here is built on the Coordinator (units on the worker pool, joined from the main
lane in the documented loop-driven form). `ControlBus offload:`, which the first copy-vs-hop
program used, was removed from the language.

Wall-clock only, and never pinned to one core: latency is a wall-clock quantity, and a
program with two threads executes a different number of instructions on every run.

`mutablestring_worker` exists because of a real program
that ran at half the frame rate of its single-file twin. The only difference was MutableString
where the twin used StringBuilder. A MutableString was then homed on the MAIN lane whenever the
thread that created it had no lane — which is every worker-pool thread — so each append from
the worker was a waited round trip to the main lane (~30 µs). The runtime fix of the same day
puts MutableString on the rt::Homed protocol (unhomed on the pool, adopted when handed to a
lane), and the append is ~50 ns. This workload is the guard: if `vs a hop` climbs back towards
1×, the homing has regressed.

What these do not cover: the reactor worker lanes that YEET_LANES creates. The worker pool
the Coordinator runs on is sized by the machine's core count and has no environment knob, so
scaling is driven by the Coordinator's own `setMaxParallel:`.
"""
from ..registry import IterWorkload
from .arithmetic import int_loop_sum

_HOP = "concurrency.hop_main"


def workloads():
    d = "concurrency/"
    wall = ("wall",)
    even = {"break-even reads": _HOP}
    out = [
        IterWorkload(_HOP, d + "hop_to_main.yeet.in",
                     "Hop latency: a waited-for call from a worker unit to an object on the main lane.",
                     lambda n: 3 * n, parse=int, wall_n=20_000, modes=wall, pin=False),
        IterWorkload("concurrency.hop_main_spin50", d + "hop_to_main.yeet.in",
                     "The same hop with YEET_SPIN_US=50, so the spin knob's effect is visible.",
                     lambda n: 3 * n, parse=int, wall_n=20_000, modes=wall, pin=False,
                     env={"YEET_SPIN_US": "50"}, compare={"vs no spin": _HOP}),
        IterWorkload("concurrency.void_send_main", d + "tell_to_main.yeet.in",
                     "A void send to an object on the main lane: what a call that returns nothing costs.",
                     lambda n: n, parse=int, wall_n=20_000, modes=wall, pin=False,
                     compare={"vs waited hop": _HOP}),
        IterWorkload("concurrency.contention_4", d + "contention.yeet.in",
                     "Contention: four units hopping to one main-lane object; cost per hop.",
                     lambda n: 4 * n, parse=int, wall_n=10_000, modes=wall, pin=False, units_per_iter=4,
                     compare={"vs one unit": _HOP}),
    ]
    out += [
        # n is sized for the fixed runtime (~50 ns an append). Should the homing regress, each
        # append is a ~30 µs hop again and a run takes half a minute — hence the short plan.
        IterWorkload("concurrency.mutablestring_worker", d + "mutablestring_worker.yeet.in",
                     "A worker unit appending to a MutableString it created: must run in place, not hop.",
                     lambda n: n, parse=int, wall_n=1_000_000, modes=wall, pin=False,
                     wall_warmup=1, wall_repeats=5,
                     compare={"vs StringBuilder": "concurrency.stringbuilder_worker", "vs a hop": _HOP}),
        IterWorkload("concurrency.stringbuilder_worker", d + "stringbuilder_worker.yeet.in",
                     "The same loop with a StringBuilder, a plain local value: what the append itself costs.",
                     lambda n: n, parse=int, wall_n=20_000_000, modes=wall, pin=False),
    ]
    for p in (1, 2, 4, 8):
        out.append(IterWorkload(
            f"concurrency.scaling_p{p}", d + "lane_scaling.yeet.in",
            f"Scaling: eight independent CPU-bound units, at most {p} running at once; cost per loop iteration.",
            lambda n: 8 * int_loop_sum(n), parse=int, wall_n=20_000_000, modes=wall, pin=False,
            units_per_iter=8, defines={"@P@": p},
            compare={} if p == 1 else {"vs 1 at a time": "concurrency.scaling_p1"},
            versus={"C++ threads": "cpp.scaling_threads", "Python threads": "python.scaling_threads",
                    "Python processes": "python.scaling_processes"} if p == 8 else {}))
    out += [
        IterWorkload("concurrency.copy_box", d + "copy_box.yeet.in",
                     "Copy-vs-hop crossover, small object: copying a four-field object on its own lane.",
                     lambda n: 3 * n, parse=int, wall_n=30_000_000, compare=even),
        IterWorkload("concurrency.copy_tree16", "memory/datatree_copy.yeet.in",
                     "Copy-vs-hop crossover, 16-key DataTree: a deep copy by copy capture.",
                     lambda n: 8 * n, parse=int, icount_n=20_000, wall_n=200_000, compare=even),
        IterWorkload("concurrency.copy_tree256", d + "copy_tree256.yeet.in",
                     "Copy-vs-hop crossover, 256-key DataTree: a deep copy by copy capture.",
                     lambda n: 8 * n, parse=int, icount_n=2_000, wall_n=10_000, compare=even),
    ]
    return out
