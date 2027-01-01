# Yeet.Foundation.Coordinator — a platform module (compulsory (Foundation))

A wad of native modules only, hosted by the platform (platform modules design v0.1). Yeet.Foundation.Coordinator is a Foundation module: part of the compulsory set (Core + Foundation, §7.4), always installed. Added as of `platform/docs/COORDINATOR-design.md` (v3, ratified the same day).

**What it is.** The task group — structured concurrency's nursery / scatter-gather: register a bounded, known set of one-shot units (Core's `Invocation`: a subclass overriding `run`, or a body written inline), `execute` them in parallel on the worker pool, and observe the join — by polling `isDone` / `resultSet` on the lane that owns your state, or through `executeThen:`, a continuation that runs exactly once after the join, on the owning Broker's lane, with the complete `InvocationResultSet` by value. Vended by a Broker (`[Coordinator on:camp]`); it borrows the Broker's lane and fault routing and owns no lane, mailbox or topic. *Reactive and open-ended → bus / Broker; a bounded set of work with a join → Coordinator.*

```
Coordinator c = [Coordinator on:self.net];
[c register:[Scout initWithSector:"north"]];                                    // Scout : Invocation
[c register:"east" usingInvocation:@with:<> do:{ return [Recon quickLook:"east"]; }];
[c executeThen:@(InvocationResultSet)results with:<self as me> do:{
    [me adopt:[results valueNamed:"north"] east:[results valueNamed:"east"]];
}];
```

Loop-driven: `[c execute];` … `until ([c isDone]) { [ControlBus drainMainLane]; [OS sleepMs:1]; }` … `[c resultSet]`.

Timeouts: `[c executeWithTimeout:200]` / `[c executeWithTimeout:200 then:@(InvocationResultSet)results do:{…}]` — a group whose join is not reached in time is cancelled (queued units dropped, running ones finish and keep their outcome) and `results.timedOut` reads true. The deadline fires from a timerfd when the loop runs and from `isDone` / `resultSet` when it does not, so a loop-driven program gets it too. A group's liveness handle names itself (`EventLoop::liveHandleDescriptions`: "Coordinator: 2 of 5 still running"), so a stuck exit is attributable.

Knobs, set before `execute`: `[c setFailFast:true]` — the first unit that throws cancels the rest (default: collect — run all, report all); `[c setMaxParallel:2]` — at most two of the group's units run at once, the rest wait in registration order (default 0: the pool's width is the limit).

One export (`Coordinator`); the unit (`Invocation`) and the result types (`InvocationResult`, `InvocationResultSet`) are Core's, in the prelude. Cancellation is drop-only plus the advisory token (`[self isCancelled]` inside a unit): units that have not started are dropped, running ones finish and keep their outcome, and the join still happens exactly once.

`yeet test` runs its Yeet suites; `yeet-platform test Yeet.Foundation.Coordinator` runs them and `tests/cpp` against the scratch SDK; the TSan lane runs `tests/tsan`; the gate runs all of it for every installed module.
