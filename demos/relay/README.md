# Relay — a chat relay with a slow reader (the fourth demo-as-bug-finder)

A TCP server on the loop fans every line out to every member. N chatty clients in the same process
say a padded line every tick; ONE client joins and never reads. Its buffers fill, and the server's
next write to it asks the socket layer the backpressure question the backlog called **B3's network
half**: block the loop? throw? drop? shed the client? This demo existed to force the answer — and did.

```
cd demos/relay
yeet run                                                 # 8 clients + 1 slow, 8 KB lines, a tick every 25 ms, 120 ticks:
                                                         #   ~7.7 MB to the slow peer; its buffers fill around tick 60 and
                                                         #   the server's queue for it climbs to ~3.6 MB (the unbounded default)
yeet run -- --limit 262144 --policy disconnect           # bound each peer's outbound buffer to 256 KB; shed a slow one
yeet run -- ... --limit 262144 --policy drop-oldest      # ...or let the slow one lose its oldest queued lines
yeet run -- ... --limit 262144 --policy drop-newest      # ...or the newest
yeet run -- --slow 0                                     # no slow reader: a plain fan-out
YEET_LANES=2 yeet run                                    # connections are sharded to a worker lane; the Hub writes to them from main
yeet test                                                # the wire format (pure)
```

```
  RELAY   tick 118 of 120   members 9   lanes: 1
  broadcasts 944   lines out 10384   bytes out 82191 KB   write failures 0   shed 0
  outbound bound per connection: 256 KB, drop-oldest

  slow0: 252 KB queued for it, 427 dropped
  c0: 0 KB queued for it, 0 dropped
  ...
  c0  reads  up  940 lines  7452 KB
  slow0  SLOW (never reads)  up  0 lines  0 KB
```

The `Hub` (serialized, on main) owns the room and broadcasts; connections are keyed by fd; a write
that throws sheds the member. `Server` is the listener; `Client` a simulated peer; `Ticker` the clock
and the program's root; `Protocol` the wire format (pure, tested).

## What it exercises

| Feature | Where |
|---|---|
| **B3, network half** — the socket layer's bounded outbound buffer with the Broker's overflow policies | `Hub#attach:socket:` sets `setOutboundLimit:policy:`; the HUD shows each peer's `outboundPending` / `outboundDropped` |
| A loop-pumped program with no bus and no Coordinator, but a **serialized** class | `Hub` — see finding 1 |
| Sockets: a listener, N connections, line reassembly across chunks, `onClose:` | `Server`, `Hub#received:chunk:` |
| Connection sharding under `YEET_LANES` with a main-homed owner writing to worker-watched sockets | `Hub#broadcast:` |
| A `TimerHandler` whose tick is heavier than its interval | `Ticker` — see finding 4 |

## What it found (2026-10-27) — see PLATFORM-BACKLOG §3j

1. **A program with a `serialized` class but no bus import never ran one serialized method.** The
   generated main binds the main lane only for ControlBus/Coordinator/UI programs; with lane 0 unbound,
   every trampoline posted its send into a mailbox nobody drained — the Hub was silent and the HUD
   showed zero forever. Fixed twice over: the trampoline now takes Core's `marshal` fast path
   (inline while the home lane has no thread), and the generated main binds/wakes/drains the main
   lane for any program that declares a serialized class (`_uses_lanes`).
2. **`SocketException` was thrown but not exported** — `catch:(SocketException)e` was an import error.
   Now a bare value export, like HTTP's exception family.
3. **`Socket? s = [map get:key]` on a `Map#Socket` did not compile** — `Map get:`/`remove:` return
   `optional<V>` and a nullable object is a bare `shared_ptr`. Codegen collapses the optional for an
   object `V` (`.value_or(nullptr)`); a value `V` keeps its optional.
4. **A timer handler that cancelled its own timer kept being called** for the expirations that had
   piled up while it ran ("tick 107 of 100", six finishes). The catch-up loop now stops at the cancel.
5. **B3 itself:** a write to a full peer sent part of the message, threw "Write failed" and marked the
   socket disconnected. Now: queued and flushed on writable, unbounded by default; bounded with the
   Broker's `BrokerOverflow` policies (Block refused). Sockets now depends on ControlBus for the enum —
   a deliberate reuse of one vocabulary rather than a `SocketOverflow` twin (owner's call to reverse).
6. **The timer's catch-up starved the loop** ("fire once per expiration so a slow consumer doesn't lose
   ticks"): with 64 KB lines and a 10 ms tick, 120 ticks ran through **10** `epoll_wait`s; the clients' SAY
   lines sat in the kernel and were processed in a burst that put every peer over its bound at once.
   **Ruled and built 2026-10-27: ticks are coalesced** — one `onTick` per readiness.

Whole-program ThreadSanitizer: clean at `YEET_LANES=1/2/3` for every policy, including the cross-lane
writes from the Hub on main to connections watched on a worker lane.
