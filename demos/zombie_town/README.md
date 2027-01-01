# Zombie Town — a Broker + Coordinator demo (TUI)

`Z` zombies shamble at `@` survivors, who shoot back while the shared ammo lasts. One tick every
150 ms; the game ends when one side is gone (or after `--ticks`).

```
cd demos/zombie_town
yeet run                        # default: 15 zombies, 5 survivors, a tick every 150 ms
yeet run -- --speed 60          # faster ticks (ms)
yeet run -- --ticks 100         # stop after 100 ticks
YEET_LANES=2 yeet run           # the two Brokers each own a worker lane (the radio rides it)
yeet test                       # the demo's own tests (Tactics rules, World resolve rules)
```

```
  ZOMBIE TOWN   tick 41   phase: alert   lanes: 1
  Z zombie   @ survivor   a survivor on 1 hp   x corpse   # wall

  ############################################
  #......Z..............x........a...........#
  #..........Z.........####..x..........@....#
  ...
  survivors 4   zombies 9   ammo 2   kills 6   losses 1
  radio (mailbox 3, drop-newest)  heard: Z7: grrr   shed: 318 groans   static bursts (radio's own fault route): 12
  tick's join: 13 decided, 1 panicked (InvocationResultSet)   camp faults (routed to the camp Broker's handler): 2   last: coordinator:S16: S16 panics

  S16: "CONTACT!"
  S16 shoots Z3
  supply drop: +3 rounds
  !! fault on 'tick': S18 panics
  Z4 bites S18 -- S18 is down
```

## What it demonstrates

### The Coordinator (COORDINATOR-design.md — this demo is the design's acceptance test, §9 item 6)

| Coordinator feature | Where in the demo |
|---|---|
| **The tick as a task group** (§1, §4.3) | Each tick is two Coordinators — `[Coordinator on:horde]` for the zombies, `[Coordinator on:camp]` for the survivors. `World#snapshot` is written once into the town's `Store` (`Yeet.Foundation.Store`, Homelane D20) → every alive agent is registered with its side's group → `execute` both → the loop polls `isDone` (the loop-driven form: the resolve and the frame stay on main) → `[world resolve]`. |
| **Units are Invocations** (§3, §4.8) | `Zombie` and `Survivor` are `Invocation` subclasses; `run` is the decide step and runs on a **worker-pool thread at every lane count**. Their fields are their inputs — the town's `Store` (where `run` reads the tick's snapshot on the pool: a `service`, no hop to main), the `World`, the cells, a Broker — the shapes the compiler allows a unit to hold. |
| **Reuse across rounds** (§4.1) | The same agent objects are registered afresh every tick: a unit's claim is released at its group's join. A dead agent is simply not registered. |
| **Faults are results** (§4.7) | A survivor on 1 hp with a zombie adjacent *panics*: `run` throws. The unit is `failed` in the `InvocationResultSet`, its siblings run on (collect semantics), and the fault is routed to the camp Broker's construction-time handler as `coordinator:S<id>`. No barrier trick: the join counts a failed unit like any other. |
| **Results by value** (§3) | The HUD's "tick's join" line reads the two result sets — `succeeded` and `failed` — straight from the join. |

Before C-Phase 1 this tick was hand-rolled: a `BrokerCounter` barrier (`decided`) polled from the loop, a roster of subscriptions (`Agent`), and the camp's fault handler counting a panicked agent as decided so the barrier could not stall. All three are gone.

### The Broker (BROKER-design.md)

| Broker feature | Where in the demo |
|---|---|
| **Two encapsulated topic spaces** (§9.9) | `horde` owns the radio (`groans`); both Brokers vend the tick's Coordinators and route their units' faults. |
| **Lane ownership** (§9.1) | Each Broker delivers on a lane it owns. With `YEET_LANES=2` the two Brokers take the two worker lanes — the radio is delivered there. (Deciding runs on the worker pool regardless: that is what the Coordinator buys.) |
| **Cells** (§4) | `ammo` is a `BrokerCounter` **quota**: a survivor who wants to shoot must win a round with `tryTake:1` from whatever pool thread it decides on. `kills`/`losses` are counters the World adds to; `phase` is a `BrokerStatus`; `alarm` is a `BrokerFlag` the *first* survivor to spot a zombie claims with `compareAndSet:to:` ("CONTACT!" once per tick). |
| **Backpressure** (§5b) | Every zombie groans on every tick onto the radio, whose mailbox holds 3 under `DropNewest`. The HUD shows what was shed (`droppedCount`). |
| **Fault routing** (§5a) | The camp Broker's handler hears the panics (via the Coordinator). Static on the radio is routed to the radio's **own** handler with `onError:handler:`. |

## Layout

- `main.yeet` — wiring: Brokers, cells, the agents, the tick loop (two Coordinators per tick), the frame.
- `src/World.yeet` — the resolver (homed on main): grid, entities, `propose:`/`resolve`, `snapshot`, `render`.
- `src/Tactics.yeet` — pure decision functions over a snapshot string.
- `src/Log.yeet` — the HUD log and fault ledger (`serialized`).
- `src/Zombie.yeet`, `src/Survivor.yeet` — the agents: `Invocation` subclasses whose `run` is the decide step.
- `tests/` — `TacticsTests` (exact decisions on hand-built boards), `WorldTests` (resolve rules on a deterministic board).

## Verified (2026-10-26, the Coordinator version)

- `yeet test`: 13/13.
- The whole program compiled with ThreadSanitizer (`YEET_TSAN=1`, module sources instrumented) and run to the
  end of a game at `YEET_LANES=1`, `2` and `3`: clean. The first TSan run found a **Core** race the Coordinator
  exposed — `Math random*` shared one Mersenne Twister across threads; it is per-thread now.
