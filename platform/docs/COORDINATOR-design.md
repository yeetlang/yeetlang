# The Coordinator — consolidated design

Design reference for `Yeet.Foundation.Coordinator` as it ships. For the user-facing account, see
the documentation under [`docs/`](../../docs/); this document is the rationale behind the design.
(Section numbers are kept stable because the sources cite them.)

## 1. What it is (and is not)

A **task group** — nursery / scatter-gather / `errgroup` — the canonical structured-concurrency
primitive: spawn a **bounded, known set of one-shot jobs**, then **join** (run a continuation once
they are all done, or poll for the join) or **cancel**. Jobs run in parallel on the worker pool
and **return values**.

It is **not** the bus and not the Broker: the bus and the Broker are open-ended (unbounded,
many-to-many, no join), a Coordinator is closed. Making a group's children also subscribers would
give their lifecycle two sources of control (an out-of-band message could end a child the join is
waiting on → a stalled join), so the Coordinator is its own type, **vended by a Broker**: the
Broker owns the lane, the fault handler and the cells; the Coordinator is only
synchronize-and-join. The rule of thumb: *reactive and open-ended → bus / Broker; a bounded set of
work with a join → Coordinator.*

The unit of work is an `Invocation` (the platform's closure owner): a body with a label, a cancel
flag and a `run` hook. A subclass overrides `run`; an inline Invocation
(`register:usingInvocation:`) *is* the Invocation the closure already lowers to, so
`[self isCancelled]` in the inline body reads the very flag the Coordinator's `cancel` raises. The
module is `Yeet.Foundation.Coordinator` (depends on Core, ControlBus, EventLoop; one export,
`Coordinator`). `Invocation`, `InvocationResult` and `InvocationResultSet` live in Core and are in
the prelude.

## 2. Verified against the tree (the facts the design rests on)

The worker pool is the executor (`ControlBusImpl::offload`, which also makes process exit join the
pool); children are submitted through it, never `WorkerPool::submit` directly, and each child task
is noexcept by construction (one outer `catch (...)`). ControlBus does not depend on EventLoop, so
the Coordinator is its own module depending on both (an R4 constraint, not a cycle). `EventLoop`
liveness is ref'd fd handles, so a pending group holds a ref'd eventfd on `EventLoop::shared()`
(§4.4). A Yeet class may subclass a native base and override its virtuals, which is how an
`Invocation` subclass works; a subclass may not redeclare `run`/`label`/`setLabel:`/`isCancelled`/
`cancel`. A unit is **not** homed (that would pin `run` to the creating lane and kill the
parallelism); it may void-send to a homed object and publish on a Broker, and the happens-before
to the join is stated in §4.3.

## 3. Surface (Yeet)

A Coordinator is a reference type, vended by a Broker, one-shot. Every closure is spelled
`@(Type)name [with:<…>] do:{}` or, when there is nothing to bind, `@with:<…> do:{}`.

```yeet
import Yeet.Foundation.ControlBus: Broker;
import Yeet.Foundation.Coordinator: Coordinator;

// A stateful unit: inputs are fields set in init, the output is run's return value. run is
// compiled as a cross-lane body (a serialized-object read or a non-void cross-lane send inside
// it is a compile error, and its stored properties must be values/homed/registry objects, §4.8).
class Scout : Invocation {
    String sector = "";
    - initWithSector:(String)s { self.sector = s; [self setLabel:s]; }
    - (String) run {
        if ([self isCancelled]) { return ""; }                 // the advisory token, inherited
        return [Recon sweep:self.sector];                      // on a pool thread; may throw
    }
}

class Camp {
    Broker net;
    String plan = "";
    - (void) recon {
        Coordinator c = [Coordinator on:self.net];              // owned by net: its lane, its fault handler
        [c register:[Scout initWithSector:"north"]];            // an Invocation you built; its label is its name
        [c register:"east" usingInvocation:@with:<> do:{        // an Invocation written inline: `self` is it
            return [Recon quickLook:"east"];
        }];
        [c executeThen:@(InvocationResultSet)results with:<self as me> do:{   // launches now; runs ONCE
            if (results.cancelled) { return; }                                // after the join, on net's lane
            [me adopt:[results valueNamed:"north"] east:[results valueNamed:"east"]];
        }];
    }
    - (void) adopt:(String)north east:(String)east { self.plan = north ++ " / " ++ east; }
}
```

The loop-driven form (no continuation; the join is polled on the lane that owns the state):

```yeet
Coordinator c = [Coordinator on:horde];
repeat agents as i { [c register:[Brain initWithId:i snapshot:snap]]; }
[c execute];
until ([c isDone]) { [ControlBus drainMainLane]; [OS sleepMs:1]; }     // the polling incantation (§4.3)
InvocationResultSet results = [c resultSet];
repeat results.count as i { InvocationResult r = [results resultAt:i]; if (r.ok) { [world propose:r.value]; } }
[world resolve];
```

**`Coordinator`** (one-shot): `+ on:(Broker)` · `- register:(Invocation)` (the unit's `label` is
its name; empty → the index) · `- register:(Invocation) named:(String)` ·
`- register:(String) usingInvocation:` (an inline Invocation returning a `String`; `self` is it,
§4.10) · `- execute` · `- executeThen:` (`@(InvocationResultSet)results`; `self` is this
Coordinator) · `- executeWithTimeout:(Int)` / `- executeWithTimeout:(Int) then:` (a deadline in
ms, §4.6) · `- cancel` · `- setMaxParallel:(Int)` / `- maxParallel` (cap concurrent children; 0 =
unbounded) · `- setFailFast:(Bool)` / `- failFast` (first failure cancels the rest; off by
default) · `- isDone` · `- isCancelled` · `- count` · `- resultSet` → `InvocationResultSet`.
`register:` after `execute`, `execute` twice, or a duplicate label throw.

**`Invocation`** (Core): `label`, `setLabel:`, `isCancelled` (the advisory token, §4.6),
`run` (the hook a subclass overrides; the base returns `""`). A unit is claimed by `register:`
(CAS) and reusable after the join.

**`InvocationResult`** (value type, one per unit): `label`, `index`, `ok`, `dropped`, `value`,
`error`. **`InvocationResultSet`** (value type, aggregate): `count`, `succeeded`, `failed`,
`dropped`, `cancelled`, `timedOut`, `complete`, plus `resultAt:`/`resultNamed:`,
`valueAt:`/`valueNamed:`, `okAt:`/`okNamed:`, `labels`, `results`. An unknown label or
out-of-range index throws; emptiness is not a signal — test `ok`. Results are string/value-typed.

## 4. Semantics

### 4.1 Lifecycle
Group: `Pending` (registering) → `Running` (after `execute`) → `Joined` (every child accounted for;
`isDone` true, `resultSet` complete) → `Done` (the continuation, if any, has run). One-shot; make
another for another round. Child: `Pending` → `Queued` (under the group lock, before `offload`) →
`Running` → `Succeeded`|`Failed`, or → `Dropped`. A task's first act on pickup is
`lock; if (state != Queued) return;`, so a child cancelled while queued runs no user code and does
not decrement twice.

### 4.2 Execution
`execute` runs `rt::guard_no_cell_lock`, creates and registers the liveness handle (§4.4) before
the first child is submitted, then submits every child through `ControlBusImpl::offload` in
`register:` order; `setMaxParallel:` caps how many run at once. Each child calls `unit->run()`
inside one `try` around everything (run, result store, fault route, decrement, post); any throw is
recorded as that child's `error` and routed as `BrokerFault{"coordinator:<label>", …}` through the
owning Broker's `routeFault` (noexcept) — nothing escapes onto the pool thread. The route runs on
the faulting unit's pool thread, so a Yeet fault handler (captures are values/homed/registry
objects) is safe; a C++ one must guard its own state.

### 4.3 The join and the continuation
Each child, on finishing, records its `InvocationResult` and decrements `outstanding` under the
group mutex; the decrement that reaches zero marks `Joined`, moves the continuation out of the
state, clears claims, and — if there is a continuation — posts the continuation wrapper to the
owning Broker's lane then writes the eventfd. The wrapper builds the complete `InvocationResultSet`
by value, runs the user body with `self` = a Coordinator handle, and releases the liveness handle.
It runs exactly once, also when cancelled, also for zero units. **Happens-before:** every send a
child performed before returning is enqueued before its decrement is visible (the decrement is
under the group mutex after `run` returned), so after `isDone` reads true one `drainMainLane`
delivers every proposal the children made. **`isDone` means "join reached", never "continuation
ran".**

### 4.4 Liveness at exit — the protocol (one, not two)
`execute` creates an eventfd and registers it ref'd on `EventLoop::shared()` before any child is
submitted. The last decrement posts the continuation wrapper to the owning lane, then writes the
eventfd. The eventfd handler (main thread, inside `runOnce`) reads the counter and, if the owning
lane is `main()`, drains it inline — so the continuation runs inside `runUntilEmpty` even with no
wake hook installed. Only the continuation wrapper releases the ref (`removeFd` then `close`). So a
group started before `main` returns always runs its continuation before exit, on every pump path; a
hung child keeps the process alive by design, and the liveness handle names itself
(`"Coordinator <label>: <k> of <n> still running"`) so a stuck exit is attributable.

### 4.5 Ownership and lifetime of the handle
The group state is held strongly by the running machinery (each queued task, the eventfd
registration, the continuation object), so **dropping the `Coordinator` handle does not cancel the
group** — a fire-and-forget `executeThen:` is the common case and "drop = cancel" would make it
silently never fire. The handle is a view and a cancel button (the asymmetry with `Subscription`,
drop = stop, is stated in the module prose). A Broker dropped mid-group changes nothing. The
continuation's owner holds a strong reference to the group state (a weak one would lock null
exactly in the dropped-handle case), and that cycle is broken at the join.

### 4.6 Cancellation — drop-only + advisory token
`cancel` is drop-only with an advisory token: under the lock every `Pending`/`Queued` child becomes
`Dropped`; `Invocation::cancel()` is called on every child so `[self isCancelled]` reads true inside
a `run` for cooperative units; a child already `Running` finishes and keeps its outcome (its side
effects already happened). A failed child does not cancel its siblings unless `setFailFast:true` was
set. A timeout (`executeWithTimeout:`) is a `cancel` fired by a deadline — from a timerfd on
`EventLoop::shared()` and from the poll path (`isDone`/`resultSet` compare the deadline), so a
loop-driven program that never pumps the loop still gets its timeout; the set's `timedOut` is then
true.

### 4.7 Faults and the group's fate
A failed child does not cancel its siblings (collect semantics: run all, report all). `setFailFast:`
flips it to first-failure-cancels. Collect-by-default because the join is where the caller already
looks.

### 4.8 The `run` threading contract — enforced, not documented
A unit's fields are its inputs, written before `register:`; `run` reads them and returns a value;
nothing else touches the object while the group runs. The compiler enforces the half it can see:
the `run` of any class whose superclass chain reaches `Invocation` is compiled as a cross-lane body
(a serialized-object read or a non-void cross-lane send inside it is rejected), and its stored
properties must each be a value, a homed object, or a registry object (a Broker, a cell). The
outside-in half (reading `scout.sector` from another lane while it runs) stays a documented rule;
the right way to give a unit the world is a value snapshot in a field, a value out.

### 4.9 The guarantee, scoped
A group started before `main` returns (or, under `YEET_LANES`, before its owning worker lane has
stopped) always reaches its join and runs its continuation before the process exits. A group
started after that — from a continuation in a worker's final drain, or after `[ControlBus shutdown]`
— may have every child dropped and its continuation posted to a lane nobody pumps; that window
exists for every Broker drain and is stated so it is not mistaken for a promise.

### 4.10 The inline Invocation is the Invocation
`[c register:"east" usingInvocation:@with:<…> do:{ return …; }]` lowers the body to a local
`Invocation` subclass, with three differences: the body is emitted as a returning no-parameter
`run()`; the slot receives the object itself (not a forwarding callable), which the Coordinator
labels and claims; and the plain-lambda optimisation for a body that never names `self` is
suppressed. So `self` inside the body is the very object the Coordinator holds. The subclass form is
the same object seen from the other side.

### 4.11 The continuation
`[c executeThen:@(InvocationResultSet)results with:<…> do:{ … }]` is a standard callback slot
delivered on the Broker's lane: `self` is the Coordinator (reached through the strongly-held state,
§4.5), and the bound parameter is the complete set by value, built by the wrapper at the join.
`results` and `[self resultSet]` agree.

## 5. Delineation

| | Bus / Broker | Coordinator |
|---|---|---|
| Participants | open, unbounded | closed, bounded, known at `execute` |
| Unit | a subscription (handler, long-lived) | an `Invocation` (one-shot, returns a value) |
| Ordering | serial, on one lane | parallel, on the pool |
| End state | none | the join (poll, or exactly one continuation) |
| Control over a unit | the subscriber / mailbox policy | the Coordinator only (`cancel`) |
| Results | void sends / publishes | by value: an `InvocationResult` per unit, aggregated |
| Lane | the Broker's | the Broker's, for the continuation only |
| Faults | the Broker's handler / override | the Broker's handler + `InvocationResult.error` |

The Coordinator reuses the Broker's lane, fault routing and (through its continuation) its cells,
and reuses Core's `Invocation` as its unit; it does not reuse mailboxes, subscriptions or topics.

## 6. Module & implementation sketch

`Yeet.Foundation.Coordinator` (`yeet_foundation_coordinator.{h,cpp}`; deps `yeet_core`,
`yeet_foundation_controlbus`, `yeet_foundation_eventloop`; one export, `Coordinator`). Core carries
`Invocation` (with an atomic `_claimed`) plus the value types `InvocationResult` /
`InvocationResultSet`. The `Coordinator` C++ type (a handle over a `GroupState`) exposes `on`,
`registerUnit`/`registerNamed`/`registerInline`, `execute`/`executeThen`/`executeWithTimeout…`,
`cancel`, `setMaxParallel`/`setFailFast`, `isDone`/`isCancelled`/`count`/`resultSet`. The native-wad
contract (T1–T5, O6, K1) applies, with the Broker phases as the checklist template.

## 7. Forks

The design's open forks were resolved into §3–§4: the unit is Core's `Invocation` (no new type);
the inline form is `register:usingInvocation:` (the selector kept distinct so the `do:` fold does
not collide with `register:(Invocation)`); results return by value as a string/value object (a
typed `InvocationResultSet#T` was ruled out); the join is observable by polling (`isDone`/
`resultSet`) or by exactly one continuation; and timeouts/fail-fast/max-parallel are shipped knobs
(§4.6). A blocking receive is a non-goal.

## 8. Cross-examination

The design was examined from both sides and the rulings fold into §3–§4.

### 8.1 Method
Each claim was checked against the tree and against an application developer's and a runtime
implementer's use.

### 8.2 The application developer
A unit's inputs are fields set before `register:`; results come back by value; the loop-driven
`isDone` poll is the right shape for a game/sim tick (the reference being `demos/zombie_town`), the
continuation for fire-and-forget.

### 8.3 The runtime implementer
Exactly-once accounting (the `!= Queued` check on pickup), noexcept child tasks, the liveness eventfd
registered before any child is submitted, and the strong-reference lifetime that keeps a dropped
handle from cancelling the group are the load-bearing invariants.

### 8.4 The rulings that stand
`cancel` keeps a running child's finished value; collect-by-default with `setFailFast:` as the
opt-in; the continuation runs exactly once including when cancelled or empty; `isDone` means "join
reached"; and a unit is never homed.
