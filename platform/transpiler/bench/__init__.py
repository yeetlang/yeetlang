# SPDX-License-Identifier: GPL-3.0-or-later
"""Scorecard — the platform profiling suite.

Scores a platform build on a machine: numbers and trends, never pass/fail. The engine is
five small layers, none of which knows a category:

    fingerprint.py   what was measured, on what, with what toolchain
    runner.py        L1  build a workload, verify its checksum, measure it (wall | icount)
    stats.py         L2  distribution, noise band, the regression decision
    baseline.py      L3  the baseline stores and the run history
    report.py        L4  the scorecard, text and JSON, and the optional index
    cli.py           L5  `yeetp bench …`

    registry.py      the workload contract and the fixed workload set (D8)
    workloads/       one module per category: data plus a small adapter

Fixtures and checked-in baselines are data and live in platform/bench/scorecard/.
"""
