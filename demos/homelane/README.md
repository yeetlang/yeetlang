# homelane — the audit-A5 repro, as a gate fixture

`HOMELANE-design.md` §2: two `subscribeAsync:` bodies both call `[tree setInt:…]` on one `DataTree`
created on main. Before Homelane the capture check admitted any native reference "grandfathered",
this compiled, and ThreadSanitizer reported the race (two pool threads in one `std::map`). With
bundle 2 the check admits `DataTree` as a `/// @lane data` native, and since bundle 4 (the
2026-11-15 amendment) a send to it from a cross-lane body compiles to the synchronous cross-lane
call — `rt::yeet_run_on(tree, "setInt:to:", "DataTree", [=](const auto& r){ r->setInt("a", i); })`
— inline on the tree's home lane, queued to it and **waited for** from any other. Both subscribers'
200 000 sets land on main's lane, FIFO; the Stopper (a main-lane timer) reads the tree where it lives.

Each cross-lane call is a round trip, and this demo makes 400 000 of them through main's event-loop
wake: about 25 s at `YEET_LANES=1` and 18 s at `2` on the build box (recorded in `HOMELANE-design.md`
§14 as the cost of D18; `YEET_LANE_STATS=1` prints the count). Correct first; the wake path is the
first thing to make cheaper.

    yeet build && YEET_LANES=2 ./homelane          # → done a=200000 b=200000
    YEET_TSAN=1 yeet build && YEET_LANES=2 setarch -R ./homelane    # → 0 ThreadSanitizer reports

The demo gate runs it at `YEET_LANES=1` and `2`, and under TSan with `YEET_GATE_DEMO_TSAN=1`.
