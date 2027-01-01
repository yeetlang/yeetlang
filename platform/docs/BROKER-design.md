# The Broker — consolidated design

Design reference for the Broker (shipped in `Yeet.Foundation.ControlBus`) as it works. For the
user-facing account, see the documentation under [`docs/`](../../docs/); this document is the
rationale behind the design. (Section numbers are kept stable because the sources cite them.)

## 1. What the Broker is (and is not)

The **Broker** is an **instantiable** object that provides structured, guard-railed concurrency —
the counterpart to the raw `ControlBus`:

> The raw `ControlBus` is a deliberately guard-rail-free global bus — loose, ad-hoc pub/sub, with
> log-and-continue fault handling and unbounded delivery queues. When you want guarantees —
> per-subscription fault routing, bounded mailboxes / backpressure, a shared coordination cell
> with defined read semantics — you **instantiate a Broker.**

It is not the `ControlBus` (a process-global singleton; a Broker is an instance you create, own and
drop — the global bus is the public square, a Broker a private room you pass by reference), not the
Coordinator (join/cancel, not ownership; vended by and run on a Broker — see
[`COORDINATOR-design.md`](COORDINATOR-design.md)), and not a shared-object store (shared mutable
*objects* are a homed class's job; the Broker's cells are values-only). It fills three roles: **A**
lane owner, **B** values-only coordination cells, **C** error routing + backpressure.

## 2. The three roles

| Role | One-liner |
|------|-----------|
| **A. Lane owner / reactor** | an instance owns the dispatch onto a lane; subordinate work runs on it |
| **B. Coordination cells** | values-only, lock-guarded cells — the one sanctioned synchronous cross-lane read |
| **C. Error routing + backpressure** | per-subscription fault handlers + bounded mailboxes for its subordinate dispatch |

## 3. Role A — lane owner / reactor

A `Lane` (`yeet_core.h` §"Lane") is a mailbox + wake: `post(fn)` (enqueue from any thread, then
wake), `drain()` (run the queue FIFO on the lane's own thread), `is_current()`/`current()` (the
thread→lane binding), `set_wake`. A Broker owns the dispatch onto one such lane and the lifetime of
everything homed there: its subordinate subscriptions deliver on the Broker's lane, its cells are
read under their own locks, its fault routing governs that lane's dispatch. A Broker **takes an
existing worker lane from the registry** — it does not spawn its own thread; at a lane count of 1 a
Broker's lane is the main lane (logical ownership until the count rises). Runtime ownership is
invisible to the compiler's static lane rule (which judges by lane *label*), so it never weakens the
compile-time capture check. A Broker is its own pub/sub domain: `[b subscribe:"t" …]` hears only
`[b publish:"t" …]`, never another Broker's or a raw-bus publish; Brokers share the worker
pool/lanes for execution but not the topic registry.

## 4. Role B — coordination cells (`update:do:`)

The one case a homed object handles awkwardly is an atomic read-modify-write on a *small value* from
many lanes where the caller needs the answer synchronously in sequential code (a quota). That is a
**cell**, safe to hand to developers *precisely because it is values-only*: a value cannot escape the
critical section, so no deadlock or race can be created through it and the lock stays invisible. An
aggregate needing shared mutation is a homed object, not a cell. Three concrete typed cells, vended
by a Broker and reached by name:

```yeet
Broker b = [Broker init];
BrokerCounter hits  = [b counter:"hits"  initial:0];       // Int:    get / set: / add: / tryTake: / update:do:
BrokerFlag    claim = [b flag:"claim"    initial:false];   // Bool:   get / set: / compareAndSet:to: / toggle
BrokerStatus  phase = [b status:"phase"  initial:"idle"];  // String: get / set: / compareAndSet:to: / update:do:
Int  after = [hits update:@(Int)n do:{ return n + 1; }];  // atomic RMW, under the hidden lock, caller's thread
Bool got   = [hits tryTake:1];                            // the quota primitive: exact at the boundary
Bool won   = [claim compareAndSet:false to:true];         // a one-winner claim
```

Three rules keep a cell from becoming shared objects by the back door: **(1) values only** (a handle
is a value sharing the cell; `get` is the sanctioned cross-lane read, a copy under the lock);
**(2) one operation, one lock, never held across calls** — `update:do:` runs the body under the lock
on the caller's thread, and a runtime guard (`rt::guard_no_cell_lock`, a Core thread-local depth
checked at `Lane::post`, both publishes and every cell operation) throws a Yeet `Exception` naming
the rule (`BROKER-design`) if a send or another cell touch is attempted while a cell lock is held,
with RAII releasing the lock and the value unchanged; **(3) owned by a Broker, named** — the first
`[b counter:"hits" initial:0]` creates the cell and every later ask by that name returns the same
cell (the rendezvous; a name held by another kind throws; names are per Broker; a handle keeps its
cell alive if the Broker drops). Cell types are prefixed `Broker…` because export names are unique
across the platform and a project's own native modules.

## 5. Role C — error-routing + backpressure owner

On the raw bus, dispatch faults are log-and-continue; a Broker adds routing and bounded mailboxes.

### 5a. Fault routing — a construction-time handler

A throwing handler on a Broker-owned subscription is routed to a fault handler supplied at
construction (the one-closure-per-statement rule means it can't be a second inline closure on
`subscribe:`), with a per-subscription override as a Broker verb:

```yeet
Broker b = [Broker initWithErrorHandler:@(BrokerFault)f do:{ [log error:f.message]; }];
Subscription s = [b subscribe:"topic" closureHandler:@(ControlBusPacket)m do:{ … }];
[b onError:s handler:@(BrokerFault)f with:<log> do:{ [log record:f.topic message:f.message]; }];
```

`[b onError:s handler:…]` **replaces** the Broker handler for one subscription (its own statement).
The override is Broker-only and loud: a subscription that is not this Broker's is refused with an
`Exception`, never a silent no-op, which keeps the raw bus bare. A fault handler that itself throws
is log-and-continue, for both the override and the Broker-level handler.

### 5b. Bounded mailboxes / backpressure

A Broker-owned subscription gets a bounded mailbox set on the Broker before the subscription is made
(the bound is fixed at subscribe): `setMailboxCapacity:` / `mailboxCapacity` (default **2048**; 0 =
unbounded, opt-in) and `setOverflow:` / `overflow` taking a `BrokerOverflow` enum — `DropNewest`
(the default: never stalls the publisher, avoiding the main/UI-lane deadlock a blocking publish
risks), `DropOldest`, `Block` (the publisher waits for room — no loss, with a stall risk),
`Disconnect` (shed a slow network client and route one `BrokerFault`). `Subscription.droppedCount`
is the signal. `publish:payload:` always enqueues then posts one drain onto the Broker's lane, never
delivering inline, so the mailbox bound is the only thing between publish and delivery; `Block` has a
same-lane guard (a publisher on the Broker's own lane cannot wait for room, so the message is dropped
and a `BrokerFault` raised rather than deadlocking) and a `Block` waiter is released when its mailbox
closes.

## 6. Relationship to the existing primitives

- **`ControlBus`** — unchanged (guard-rail-free, log-and-continue, unbounded). The Broker reuses the
  bus's lane-homed delivery mechanism while owning its own topic registry; it does not replace it.
- **Homed objects** — a method-call-atomic owner of shared behaviour and state; the Broker's cells
  are the values-only complement for synchronous RMW coordination.
- **`Lane`/`LaneRegistry`** — the Broker owns dispatch onto a `Lane`; it does not reimplement the
  mailbox.
- **Coordinator** — a separate primitive (join/cancel), vended by and running on a Broker.
- **A blocking `subscribe:`** — a non-goal: it is the async/await shape the platform rejects, and
  ordinary synchronous code already blocks.

## 7. Prerequisites & what it builds on

The Broker builds on shipped machinery: `Lane`/`LaneRegistry` and created-on homing, the ControlBus
dispatch (`SerialQueue` / the closure→handler lowering, `Subscription`), and the reactor-per-core
lanes + `offload:`. It lives in the `Yeet.Foundation.ControlBus` module (it reuses that module's
dispatch, so a separate module would only depend straight back on it), out of Core (Core stays clear
of epoll/threads).

## 9. Decisions

The design's forks, as they stand (folded into §3–§5):

- **9.1 Lane ownership** — a Broker takes an existing worker lane from the registry; it does not spawn
  its own thread, so Core stays thread-free and `LaneRegistry` is the sole owner of `Lane` objects.
- **9.2 Dispatch** — the Broker reuses + upgrades the ControlBus lane-homed delivery rather than
  running a second implementation; it owns its own topic registry (refined by 9.9).
- **9.3 Data-store spelling** — superseded by 9.10; the first-class `Store#T` handle was not built.
- **9.4 `update:do:` enforcement** — a runtime lock-held guard (`rt::guard_no_cell_lock`) that throws
  a Yeet `Exception` to the caller; a compile-time restricted-closure check is a marked follow-on
  (breadcrumb at the guard in `yeet_core.h`).
- **9.5 Fault-handler shape** — supplied at Broker construction (`initWithErrorHandler:`), with the
  per-subscription override `[b onError:s handler:…]` as the refinement (§5a).
- **9.6 Backpressure** — `DropNewest` default with a dropped-count signal; `Disconnect` for slow
  network clients; `Block` opt-in; default bound 2048 (§5b).
- **9.7 Blocking `subscribe:`** — a non-goal (the async/await shape the platform rejects; inline code
  already blocks).
- **9.8 Reply/correlation convention** — out of scope; the bus carries text, and request/response is
  left to each app (the Broker makes it easier via an owned lane + cells, with no token scheme).
- **9.9 Pub/sub encapsulation** — a Broker is its own pub/sub domain (encapsulated topic registry),
  sharing the worker pool for execution; cross-Broker traffic is an explicit bridge, not ambient.
- **9.10 Role B** — shared *objects* are a homed class's job (a method is an atomic RMW over the whole
  object on its lane); the cell narrows to the values-only coordination primitive of §4 (three
  concrete typed cells: `BrokerCounter`, `BrokerFlag`, `BrokerStatus`).
