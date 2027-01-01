# Lighthouse — a service monitor (the second demo-as-bug-finder)

Five fake TCP services on 127.0.0.1 (healthy, healthy, slow, flaky, dying) are probed once a round
by a Coordinator; the results go to SQLite, a JSON status file, a log, and a HUD. Where Zombie Town is
loop-DRIVEN (a busy tick loop polling `isDone`), Lighthouse is loop-PUMPED: `main` wires everything up
and returns; the generated main's EventLoop drain runs the whole program until the last round stops
the timer and the listeners and the loop empties.

```
cd demos/lighthouse
yeet run                                                  # 10 rounds, one every 400 ms
yeet run -- --rounds 20 --every 250 --parallel 3 --deadline 300
yeet run -- --deadline 100 --parallel 1                   # the slow service hogs the only slot: DROPS + TIMED OUT
YEET_LANES=2 yeet run                                     # the watch Broker's lane is a worker lane: continuations run there
yeet test                                                 # the units against real loopback Services (tests/ProbeTests.yeet)
```

```
  LIGHTHOUSE   round 5 of 6   overall: degraded   lanes: 1
  probes: 5 services + the status file   maxParallel 2   deadline 450 ms

  last round: 3 ok, 3 failed, 0 dropped   154 ms
  api: ok:11:412
  db-proxy: ok:48:388
  search: Socket.readLine: read timed out
  cache: garbage from cache: <<<not json at all>>>
  legacy: Socket.connect: 127.0.0.1:47114: Connection refused
  status-file: ok:239:0

  6 rounds. Uptime from the history (SQLite):
  api: 100% up (6/6), avg reply 658 µs
  ...
  status file: /tmp/yeet_mapJiJ/status.json
```

A unit's value is `ok:<load>:<µs>`; its error is the exception's message. The scratch directory holds
`status.json` (written atomically each round — and probed by the NEXT round's `FileProbe`, which fails
on round 1 because the file does not exist yet), `lighthouse.log` and `history.sqlite`.

## What it exercises, on purpose, in one program

| Feature | Where |
|---|---|
| **Coordinator per round** with `setMaxParallel:` and `executeWithTimeout:then:` | `Round#onTick`. The continuation runs once after the join, on the watch Broker's lane, and only void-sends the `InvocationResultSet` (a value) to the serialized `Ledger` — under `YEET_LANES` that send crosses a lane. A deadline cancels the queued probes (DROPPED) while the running one finishes and keeps its outcome; `results.timedOut` reads true. |
| **Invocation subclasses** as units | `Probe` (connect with timeout, `PING`, `readLine` under a read timeout, JSON parse) and `FileProbe`. Fields are values only (§4.8). A failed probe is a thrown exception: recorded as the unit's error AND routed to the watch Broker's fault handler as `coordinator:<service>`. |
| **Sockets on the loop** | `Service`: a listener whose `onConnection:` / `onReadable:` handlers run on main; `self` in a handler is the socket (I-3). The slow service accepts, reads and never answers — the probe's read timeout ends it. |
| **BackgroundTimer** handler | `Round : TimerHandler`; `register:withInterval:` only RECORDS the handler — `start:` arms it. `[BackgroundTimer cancel:self]` at the last round. |
| **Serialized owner** | `Ledger`: written from the continuation (void sends queued to main), read by the HUD on main. |
| Broker **cells**, a bounded **mailbox** (`DropNewest`, capacity 2 for the alerts), `onError:handler:` | `Ledger` publishes `alerts`; the alert handler throws on the status-file noise and its own fault route swallows it. |
| SQLite, JSON + atomic file write, Logging to a FileStream, Date, Args, typed collections, optionals, interpolation with escapes | throughout |

## What it found (2026-10-26) — see PLATFORM-BACKLOG §3h

1. **`self` as a message argument lowered to `this`** (`[BackgroundTimer cancel:self]`, and `[k take:self]` for any
   program class): g++ "cannot convert 'Round*'". Fixed: an argument `self` is a shared owner like `return self` /
   `obj.p = self` / `with:<self as me>` (`codegen_messages._gen_arg`).
2. **A class on a module interface base never derived `enable_shared_from_this`** (`Round : TimerHandler` with
   `with:<self as me>`): "'shared_from_this' was not declared". Fixed in `codegen_classes`.
3. **`Socket readLine` returned `""` on a read timeout** as if the peer had sent an empty line (the header promised a
   throw), and `readBytes:` reported "Connection closed" for a stall. Fixed: a stalled read throws
   `SocketException "...: read timed out"` and leaves `isConnected` true; EOF keeps the "line so far / `""`" convention.
4. `with:<weak self as svc>` was reserved and refused on a socket handler — the service had to be captured
   strongly (a cycle). **Ruled and built 2026-10-27:** the handler holds the service weakly and `svc` is
   nullable in the body (`[?svc replyFor:temper] ?? ""`); `Service.yeet` uses it.
5. Documented limitation re-hit: no nested string literal inside an interpolation slot (`{cond ? "a" : ""}`) —
   compute the string into a local first.

Whole-program ThreadSanitizer: clean at `YEET_LANES=1/2/3` (`YEET_TSAN=1 yeet build`, run with `setarch -R`).
