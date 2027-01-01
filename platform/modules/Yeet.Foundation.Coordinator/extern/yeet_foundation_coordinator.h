// yeet_foundation_coordinator.h — Yeet Standard Library: Yeet.Foundation.Coordinator
// Yeet usage: import Yeet.Foundation.Coordinator: Coordinator;
// Part of the Yeet stdlib: module Yeet.Foundation.Coordinator. Compiles on its own after
// yeet_core.h, yeet_foundation_controlbus.h and yeet_foundation_eventloop.h.
//
// The Coordinator — structured concurrency's task group (COORDINATOR-design v3, ratified
// this is ). Register a BOUNDED, known set of one-shot units of work —
// `Invocation`s, Core's closure owner: a subclass overriding `run`, or a body written inline
// — then `execute` them in parallel on the worker pool and observe the JOIN: either poll
// `isDone` / `resultSet` on the lane that owns your state, or hand `executeThen:` a
// continuation that runs exactly once, after the join, on the owning Broker's lane, with the
// complete `InvocationResultSet` by value. It is vended by a Broker — `[Coordinator on:camp]`
// — and borrows the Broker's lane and fault routing; it owns no lane, no mailbox, no topic.
// Reactive and open-ended → bus / Broker; a bounded set of work with a join → Coordinator.
//
// Semantics, in one place (the design's §4):
//   • Lifecycle. Group: Pending (registering) → Running (execute) → Joined (every unit
//     accounted for: isDone, resultSet complete) → Done (the continuation ran). One-shot: make
//     another for another round. Unit: Pending → Queued (handed to the pool, under the group
//     lock, before offload) → Running → Succeeded | Failed; or Pending/Queued → Dropped (a
//     cancel before it ran, or the pool refused it). A task's first act is "if not Queued,
//     return": a unit cancel already dropped runs no user code and never decrements twice.
//   • Execution. Units go through ControlBusImpl::offload (never WorkerPool::submit directly,
//     so the generated main's shutdown joins the pool), in registration order. The task body
//     is noexcept by construction: one try around everything; a throwing `run` is recorded as
//     the unit's error and routed as BrokerFault{"coordinator:<label>", message} through the
//     owning Broker's routeFault. A unit never takes the process down.
//   • The join. Each unit's completion decrements `outstanding` under the group mutex; the
//     decrement that reaches zero marks the group Joined, releases the units' claims and
//     references, moves the continuation out (breaking the state ↔ continuation cycle), posts
//     the continuation wrapper to the Broker's lane and then writes the eventfd. isDone means
//     "join reached", never "continuation ran": the polling incantation
//         until ([c isDone]) { [ControlBus drainMainLane]; [OS sleepMs:1]; }
//     terminates on the main lane without any continuation being delivered. Happens-before:
//     every send a unit made before returning (a void send to a serialized object, a publish)
//     is enqueued before its decrement is visible, so one drainMainLane after isDone delivers
//     everything the units said.
//   • Liveness at exit (§4.4, one protocol). execute registers a ref'd eventfd on
//     EventLoop::shared() BEFORE submitting anything; the last decrement posts the wrapper then
//     writes the fd; the fd's handler (main thread, inside runOnce) reads the counter and, when
//     the owning lane is main(), drains it inline — so the continuation runs inside
//     runUntilEmpty even when no wake hook is installed; ONLY the wrapper releases the ref
//     (removeFd, then close), after the user body returned or threw. A group started before
//     main returns always runs its continuation before the process exits, on every pump path.
//   • Cancellation (§7.1, ruled): drop-only + the advisory token. cancel drops every
//     Pending/Queued unit, raises Invocation::isCancelled on every unit (a cooperative body
//     checks it), and lets a Running unit finish and KEEP its outcome. The continuation fires
//     when the last running unit finishes; a cancel that empties the group posts it itself.
//   • Ownership. Dropping the Coordinator handle does not cancel the group (fire-and-forget
//     executeThen: is the common case); the handle is a view and a cancel button. The
//     continuation's `self` is the Coordinator, reached through a strong reference to the
//     group state the continuation holds; that cycle is broken at the join.
//   • Timeouts. `executeWithTimeout:` is a cancel fired by a deadline — from a timerfd on
//     shared() when the loop runs, or from the poll path (isDone / resultSet) when it does not — so
//     the result set reads `timedOut`. The liveness handle names itself ("Coordinator: k of n still
//     running") through EventLoop::describeFd, so a stuck exit is attributable.
//   • Knobs. `setFailFast:` — the first failure cancels the rest (off by default: faults do
//     not cancel siblings, collect semantics). `setMaxParallel:` — at most n units run at once; the rest
//     wait in registration order and are handed to the pool as earlier ones finish.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include "yeet_foundation_controlbus.h"
#include "yeet_foundation_eventloop.h"

// System headers — included at global scope, never inside a namespace.
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <unordered_map>
#include <functional>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): the included
// modules are themselves marked and #undef their marks at their end, so defining ours
// earlier would let that #undef remove it. No-ops in a normal build.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Foundation::Coordinator {

class Coordinator;
struct GroupState;   // the group's shared state (defined in the .cpp; opaque here)

// CoordinatorContinuation — the callback object behind `executeThen:` (closures as objects:
// the body is a method on a generated subclass; `self` inside it is the Coordinator). What
// the `executeThen:` sugar lowers to: `[c executeThen:@(InvocationResultSet)results with:<…>
// do:{…}]` becomes a local subclass overriding `run`, constructed with the captures. Not a
// Yeet export (Yeet never names it); C++ callers may subclass it directly.
class CoordinatorContinuation {
public:
    virtual ~CoordinatorContinuation() = default;
    // The body: receives the COMPLETE result set by value, after the join, on the Broker's lane.
    virtual void run(::Yeet::Core::InvocationResultSet results) = 0;
    // `self` inside the body: a Coordinator handle over the group this continuation belongs to.
    // Set by executeThen (a STRONG reference to the state — a weak one would lock null for a
    // fire-and-forget group whose handle was dropped, the common case; the state → continuation
    // → state cycle is intended while the group runs and is broken at the join, when the state
    // lets go of the continuation).
    ::std::shared_ptr<Coordinator> coordinator() const;
    ::std::shared_ptr<GroupState> _state;
};

/// A task group: register a bounded set of Invocations, execute them in parallel on the worker pool, and observe the join — by polling isDone / resultSet, or through a continuation that runs once with the complete result set on the owning Broker's lane.
/// @lane service
class Coordinator : public ::std::enable_shared_from_this<Coordinator> {
public:
    // [Coordinator on:broker] — a new, Pending group owned by `broker`: its lane carries the
    // continuation; its fault handler hears a unit's exception. The Broker is not retained.
    /// A new Coordinator vended by this Broker: the group's continuation is delivered on the Broker's lane and a unit's exception is routed to the Broker's fault handler.
    YEET_API_AS("on:") static ::Yeet::Core::NonNull<Coordinator> on(::std::shared_ptr<::Yeet::Foundation::ControlBus::Broker> broker);

    // ---- registering (before execute) ----
    // [c register:unit] — an Invocation you built (a subclass overriding `run`). Its label is
    // its name in the result set; an empty label becomes the unit's index as text. Claims the
    // unit: one already claimed by a group that has not reached its join is refused (Exception),
    // as is a duplicate label, or registering after execute.
    /// Register an Invocation (a subclass overriding run) as one unit of this group. Its label names it in the result set (empty: its index). Throws after execute, for a duplicate label, or for a unit another group still holds.
    YEET_API_AS("register:") void registerUnit(::std::shared_ptr<::Yeet::Core::Invocation> unit);
    // [c register:unit named:"north"] — sets the unit's label, then registers it.
    /// Register an Invocation under this label (sets the unit's label first). Same rules as register:.
    YEET_API_AS("register:named:") void registerNamed(::std::shared_ptr<::Yeet::Core::Invocation> unit, const ::std::string& label);
    // [c register:"east" usingInvocation:@with:<…> do:{ return …; }] — an Invocation written
    // inline: codegen lowers the body to a local Invocation subclass whose `run` IS the body and
    // hands the OBJECT here (the `register:usingInvocation:` sugar; a callback_class slot). `self`
    // in the body is that Invocation — the very object this group cancels. Labels, then registers.
    void registerInline(const ::std::string& label, ::std::shared_ptr<::Yeet::Core::Invocation> unit);

    // ---- executing ----
    // [c execute] — launch every registered unit on the worker pool now; no continuation. The join
    // is observed by polling isDone / resultSet. Throws on a second execute.
    /// Launch every registered unit on the worker pool now. Observe the join with isDone and resultSet. Throws when called twice.
    YEET_API void execute();
    // [c executeThen:@(InvocationResultSet)results with:<…> do:{…}] — launch now; run the body
    // exactly once after the join, on the owning Broker's lane, with the complete result set.
    // Lowered from the `executeThen:` sugar; `self` in the body is this Coordinator.
    void executeThen(::std::shared_ptr<CoordinatorContinuation> then);
    // ---- timeouts ----
    // [c executeWithTimeout:ms] — execute, and if the join has not been reached `ms` milliseconds
    // later, CANCEL the group (drop-only + the token, §4.6): queued units are dropped, running ones
    // finish and keep their outcome, the join happens as soon as they have, and the result set reads
    // `timedOut` (and `cancelled`). Two clocks, one deadline: a timerfd on EventLoop::shared() fires
    // it when the loop runs, and the POLL PATH — isDone / resultSet — compares the deadline and
    // fires it itself, so a loop-driven program that never pumps the loop still gets its timeout.
    // ms <= 0 is "no timeout" (plain execute); the deadline starts at this call.
    /// Execute, and cancel the group if its join has not been reached after this many milliseconds: queued units are dropped, running ones finish and keep their outcome, and the result set reads timedOut. 0 means no timeout.
    YEET_API_AS("executeWithTimeout:") void executeWithTimeout(int64_t ms);
    // [c executeWithTimeout:ms then:@(InvocationResultSet)results with:<…> do:{…}] — the same, with
    // the continuation (sugar `executeWithTimeout:then:`). A timed-out group's continuation runs
    // when its last running unit has finished, with `results.timedOut` true.
    void executeWithTimeoutThen(int64_t ms, ::std::shared_ptr<CoordinatorContinuation> then);
    // [c cancel] — drop every unit that has not started, raise isCancelled on every unit, let
    // running units finish and keep their outcome. Before execute: the eventual execute joins at
    // once with every unit dropped. After the join: a no-op.
    /// Cancel the group: units that have not started are dropped, every unit's isCancelled reads true, running units finish and keep their outcome; the join still happens exactly once.
    YEET_API void cancel();

    // ---- knobs — set before execute; a setter after it throws ----
    // [c setFailFast:true] — the first unit that THROWS cancels the group (drop-only + the token,
    // §4.6): queued units are dropped, running ones finish and keep their outcome, and the join
    // happens as soon as they have. Off by default: collect semantics — run all, report all — because
    // the join is where the caller already looks, and silently dropping siblings' work on one failure
    // is the surprising default (§4.7). The result set reads `cancelled`; the failure that caused it
    // is the one with `ok == false`.
    /// Fail fast: when true, the first unit that throws cancels the rest (queued units dropped, running ones finish). Default false: every unit runs and is reported. Throws after execute.
    YEET_API_AS("setFailFast:") void setFailFast(bool on);
    /// Whether the first failure cancels the group.
    YEET_API bool failFast() const;
    // [c setMaxParallel:n] — at most `n` units of this group run on the pool at once; the rest wait
    // in registration order and are handed to the pool as earlier ones finish. 0 (the default) is no
    // cap: every unit is submitted at execute and the pool's own width is the limit. A cap bounds a
    // group's share of the pool (and of whatever its units contend for) without touching
    // [ControlBus setWorkers:]. n < 0 throws.
    /// Cap how many of this group's units run at once (0, the default: no cap — the pool's width is the limit). Units wait in registration order. Throws after execute or for a negative cap.
    YEET_API_AS("setMaxParallel:") void setMaxParallel(int64_t n);
    /// The group's concurrency cap (0: none).
    YEET_API int64_t maxParallel() const;

    // ---- the join ----
    /// True once the join is reached: every unit is accounted for and resultSet is complete. Never waits on the continuation.
    YEET_API bool isDone() const;
    /// True once cancel was called on this group.
    YEET_API bool isCancelled() const;
    /// How many units are registered.
    YEET_API int64_t count() const;
    // The result set: complete after the join, a snapshot before it (units still pending read
    // ok == false, dropped == false, error == ""; `complete` says which).
    /// The group's InvocationResultSet: complete once isDone, a snapshot before (its complete flag says which).
    YEET_API ::Yeet::Core::InvocationResultSet resultSet() const;

    // Internal: a handle over an existing group (the continuation's `self`).
    explicit Coordinator(::std::shared_ptr<GroupState> state) : _state(::std::move(state)) {}
    // Internal: the group's state (tests, the continuation).
    const ::std::shared_ptr<GroupState>& _group() const { return _state; }

private:
    void _execute(::std::shared_ptr<CoordinatorContinuation> then, int64_t timeoutMs);
    void _expire_if_due() const;   // the poll-path half of the deadline (isDone / resultSet)
    ::std::shared_ptr<GroupState> _state;
};

}  // namespace Yeet::Foundation::Coordinator

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
