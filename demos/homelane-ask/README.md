# homelane-ask

The Homelane **synchronous cross-lane call** (HOMELANE-design §14, the 2026-11-15 amendment), from a
body that runs off main: a `subscribe:…async:` body, which under `YEET_LANES>1` runs on a reactor
lane. The same body runs twice — a first publish kicks it off, and it re-publishes to run again.

`stats` (a user class) and `tree` (a `DataTree`, a `data` native) live on main. Inside each body
the code is ordinary Yeet — nothing names a lane:

- a void send (`[stats bump]`) is queued to main and **waited for**;
- a value send (`[stats total]`), a send with an argument, a property read (`stats.count`) are the
  same call with an answer. Four bumps then `[stats total]` reads 4 (then 8, the second time);
- the same on a `data` native, and on the reference it hands back (`[tree at:"n"]`);
- an exception thrown on main comes back on the caller (`caught=boom on main`).

The first run's last line publishes, which drives the second run. Before
bundle 4 the second body was a compile error (H5, "a lane never waits"). Now a lane that is waiting
for an answer serves the calls that reach it — so `A→B→A` across lanes closes instead of
deadlocking — and it may wait like any other thread. Its queued *messages* (the next packets) stay
queued until the call returns.

Expected output at `YEET_LANES=1` and `2`:

```
first saw total=4 first:4 prop=4 tree=40 caught=boom on main
second saw total=8 second:8 prop=8 tree=44 caught=boom on main
done total=8 tree=52
```

```
yeet build && YEET_LANES=2 ./homelane-ask
```

`YEET_LANE_STATS=1` prints the number of cross-lane round trips at exit; `yeet check --explain-lanes`
lists the sites.
