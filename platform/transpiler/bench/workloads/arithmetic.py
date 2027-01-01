# SPDX-License-Identifier: GPL-3.0-or-later
"""Category: primitive arithmetic.

Metric: cost per operation of Int / Float / String primitives; the Value-vs-raw ratio; the
ratio to a C++ baseline built with identical flags. Instruction count is the primary metric —
wall-clock could not resolve the scalar passes.

Fixtures: platform/bench/scorecard/workloads/arithmetic/. The Int loop is the ONEVALUE scalar
loop (platform/bench/onevalue/scalar/b_loop.yeet) with its iteration count made a parameter.

Each `expected` is the closed form of what the fixture prints, so a checksum exists for any n.
"""
from ..registry import IterWorkload

_M = 1000003

# The standing goal for raw scalars (ONEVALUE D2): the same cost as the C++ baseline. A ratio
# above this is flagged in every report, whatever the baseline says. The margin allows for
# one extra instruction in a short loop and for timing noise.
_PARITY = {"vs C++": 1.25}
_TEXT = "the quick brown fox jumps over the lazy dog\n"


def int_loop_sum(n):
    """sum = (sum + i*7) % M for i in [0, n)  ==  7 * (0 + 1 + … + n-1) mod M."""
    return (7 * (n * (n - 1) // 2)) % _M


# A2: the float loop runs in batches of this many iterations, resetting its accumulator each
# batch, so a run of any length stays exact in a double (every partial sum a multiple of 0.5 below
# 2^52). It must divide every n the loop is timed at — icount 1M/2M and wall 150M/300M below.
_FLOAT_BATCH = 1_000_000


def float_loop_acc(n):
    """A2: acc = acc + i*0.5 in batches of _FLOAT_BATCH, with one batch's sum subtracted back off
    after each batch so the accumulator stays exact in a double for any run length (was
    0.25*n*(n-1), capped at n = 134 M). The adds and the subtract cancel exactly, so the checksum
    is 0 at every n; subtracting rather than resetting keeps every batch's work live (a reset would
    be dead-store-eliminated down to one batch)."""
    return 0.0


# The Float loop's timed size (timed here and at twice this). With A2's batched accumulator the
# checksum no longer caps the run, so this is set well past the old 65 M ceiling to clear the
# short-run threshold on fast machines (65 M was ~36 ms in the sandbox). A multiple of _FLOAT_BATCH.
_FLOAT_WALL_N = 150_000_000


def char_loop_hits(n):
    """How many of text[i % len] for i in [0, n) are 'o'."""
    full, rest = divmod(n, len(_TEXT))
    return full * _TEXT.count("o") + _TEXT[:rest].count("o")


def workloads():
    d = "arithmetic/"
    return [
        IterWorkload("arithmetic.scalar_int_loop", d + "scalar_int_loop.yeet.in",
                     "Int op cost on the raw carrier; the ONEVALUE scalar loop (D2).",
                     int_loop_sum, parse=int, compare={"vs C++": "arithmetic.scalar_int_loop_cpp"}, targets=_PARITY,
                     versus={"C++": "cpp.scalar_int_loop", "Python": "python.scalar_int_loop"}),
        IterWorkload("arithmetic.scalar_int_loop_value", d + "scalar_int_loop.yeet.in",
                     "The same loop with every slot a Value (YEET_RAW_SCALARS=0): the Value-vs-raw ratio.",
                     int_loop_sum, parse=int, wall_n=50_000_000, build_env={"YEET_RAW_SCALARS": "0"},
                     compare={"Value vs raw": "arithmetic.scalar_int_loop"}),
        IterWorkload("arithmetic.scalar_int_loop_cpp", d + "scalar_int_loop.cpp.in",
                     "C++ baseline of the Int loop, identical flags and checked arithmetic.",
                     int_loop_sum, parse=int, lang="cpp"),
        IterWorkload("arithmetic.scalar_call_loop", d + "scalar_call_loop.yeet.in",
                     "Int op cost across one class-method call per iteration (parameter carrier).",
                     int_loop_sum, parse=int, compare={"vs C++": "arithmetic.scalar_int_loop_cpp"}, targets=_PARITY,
                     versus={"C++": "cpp.scalar_call_loop", "Python": "python.scalar_call_loop"}),
        IterWorkload("arithmetic.scalar_float_loop", d + "scalar_float_loop.yeet.in",
                     "Float op cost on the raw carrier.",
                     float_loop_acc, parse=float, compare={"vs C++": "arithmetic.scalar_float_loop_cpp"},
                     targets=_PARITY, wall_n=_FLOAT_WALL_N, revisions={"wall": 3},  # A2: batched fixture
                     versus={"C++": "arithmetic.scalar_float_loop_cpp", "Python": "python.scalar_float_loop",
                             "Python sum()": "python.scalar_float_sum"}),
        IterWorkload("arithmetic.scalar_float_loop_cpp", d + "scalar_float_loop.cpp.in",
                     "C++ baseline of the Float loop, identical flags.",
                     float_loop_acc, parse=float, lang="cpp", wall_n=_FLOAT_WALL_N, revisions={"wall": 3}),
        IterWorkload("arithmetic.string_char_loop", d + "string_char_loop.yeet.in",
                     "String op cost: charAt: plus a one-character compare (the lexer-shaped ops).",
                     char_loop_hits, parse=int, wall_n=20_000_000, versus={"C++": "cpp.string_char_loop", "Python": "python.string_char_loop"}),
    ]
