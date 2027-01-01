// yeet_foundation_coordinator.cpp — Yeet.Foundation.Coordinator (COORDINATOR-design v3,
//). The group state, the state machine, the task body, the join, the
// liveness protocol. See the header for the semantics in one place; the section markers
// below name the design paragraph each piece implements.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_foundation_coordinator.h"

#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <functional>

namespace Yeet::Foundation::Coordinator {

namespace rt = ::Yeet::Core::rt;
using ::Yeet::Core::Invocation;
using ::Yeet::Core::InvocationResult;
using ::Yeet::Core::InvocationResultSet;
using ::Yeet::Foundation::ControlBus::Broker;
using ::Yeet::Foundation::ControlBus::BrokerFault;
using ::Yeet::Foundation::ControlBus::ControlBusImpl;
using ::Yeet::Foundation::EventLoop::EventLoop;
using ::Yeet::Foundation::EventLoop::IoInterest;

// ── teardown note ─────────────────────────
// A rare ThreadSanitizer report once pitted a worker dropping the posted join wrapper against
// main's eventfd handler as it locked `GroupState::m`. The state's lifetime is held by
// shared_ptr, and every fd handler pins it with a weak_ptr lock before taking `m`, so the report
// is believed benign — still to be confirmed with a TSan run on a many-core host. The former
// env-gated reproduction hooks (YEET_COORD_DEBUG stderr logging and YEET_COORD_DELAY_US usleep()
// at the teardown handoffs) have been removed from the shipping code.

// ── the group state (§6) ─────────────────────────────────────────────────────
// Shared by the handle(s), every queued task, the eventfd registration and the continuation
// object; nothing else holds it. Everything below `m` is read and written under `m`, except
// the two fields the eventfd handler reads without it (lane, eventfd — both set before the
// handle is registered and never changed until the wrapper closes it).

struct Child {
    enum class State { Pending, Queued, Running, Succeeded, Failed, Dropped };
    ::std::shared_ptr<Invocation> unit;   // released at the join (the result keeps the strings)
    InvocationResult result;
    State state = State::Pending;
};

struct GroupState {
    enum class Phase { Pending, Running, Joined, Done };

    ::std::mutex m;
    ::std::vector<Child> children;
    ::std::unordered_map<::std::string, ::std::size_t> byLabel;
    ::std::size_t outstanding = 0;
    Phase phase = Phase::Pending;
    bool cancelled = false;
    bool posted = false;                                  // the wrapper was posted (exactly once)
    ::std::shared_ptr<CoordinatorContinuation> then;      // moved out at the join (§4.3)

    // Borrowed from the owning Broker at `on:` (§4.5): pointer-stable lane, routing by value.
    rt::Lane* lane = nullptr;
    ::std::function<void(BrokerFault)> route;
    ::std::string ownerLabel;                             // for the fault topic / diagnostics

    // The liveness handle (§4.4): a ref'd eventfd on EventLoop::shared(), created at execute,
    // released (removeFd, then close) only by the continuation wrapper.
    int eventfd = -1;
    EventLoop* loop = nullptr;

    // The deadline: set at executeWithTimeout. Fired by the timerfd's handler
    // (loop-pumped programs) or by the poll path (isDone / resultSet), whichever comes first; the
    // timerfd is UNREF'D (it adds no liveness: the eventfd already keeps the process alive) and is
    // removed at the join. `timedOut` records that the cancel came from the deadline.
    bool hasDeadline = false;
    ::std::chrono::steady_clock::time_point deadline{};
    int timerfd = -1;
    bool timedOut = false;

    // The knobs. failFast: the first throwing unit cancels the group. maxParallel: at
    // most this many units are handed to the pool at once (0: no cap); `nextToSubmit` is the
    // registration index the next hand-off resumes from, and a unit not yet handed off stays
    // Pending after execute (dropped by a cancel like a Queued one; counted in `outstanding`).
    bool failFast = false;
    ::std::size_t maxParallel = 0;
    ::std::size_t nextToSubmit = 0;
    ::std::size_t inFlight = 0;      // units handed to the pool and not yet finished (Queued or Running)

    static ::std::string state_name(Phase p) {
        switch (p) {
            case Phase::Pending: return "pending";
            case Phase::Running: return "running";
            case Phase::Joined:  return "joined";
            case Phase::Done:    return "done";
        }
        return "?";
    }

    // a group that goes away before its join — a Coordinator dropped
    // without execute, or cancelled and dropped — never released its units' claims (that
    // happened only at the join), so those Invocations could never be registered again:
    // "already registered with a Coordinator that has not reached its join", for good.
    // Nothing can be running here: a queued or running unit holds this state.
    ~GroupState() {
        for (auto& c : children) if (c.unit) c.unit->_release();
    }
};

namespace {

// The group's name in a fault topic: "coordinator:<label>" where label is the unit's.
::std::string fault_topic(const ::std::string& unitLabel) { return "coordinator:" + unitLabel; }

// Build the InvocationResultSet under the lock (a snapshot before the join, complete after).
InvocationResultSet snapshot_locked(const GroupState& st) {
    ::std::vector<InvocationResult> rs;
    rs.reserve(st.children.size());
    for (const auto& c : st.children) rs.push_back(c.result);
    const bool complete = st.phase == GroupState::Phase::Joined || st.phase == GroupState::Phase::Done;
    return InvocationResultSet(::std::move(rs), st.cancelled, complete, st.timedOut);
}

// Release the liveness handle (§4.4 step 4): removeFd THEN close — never the reverse, or a
// reused fd number would turn a later addFd into a failing EPOLL_CTL_MOD. removeFd's own
// wake() makes runUntilEmpty re-check _refCount. Safe from any thread and from inside a
// handler (fact 4).
// `st.loop` is EventLoop::shared() — process-lifetime — and is never reset: the eventfd's release
// (here, on the wrapper's thread) and the timer's release (in `fire`, on whichever thread joined)
// race, and a release that found `loop` nulled would close its fd WITHOUT removeFd, leaving a
// stale registration that turns the next addFd on that reused number into a failing EPOLL_CTL_MOD
//
void release_handle(GroupState& st) {
    int fd;
    EventLoop* loop;
    {
        ::std::lock_guard<::std::mutex> lk(st.m);
        fd = st.eventfd;
        loop = st.loop;
        st.eventfd = -1;
    }
    if (fd >= 0) {
        if (loop) loop->removeFd(fd);
        ::close(fd);
    }
}

// The continuation wrapper (§4.3 / §4.4): runs the user body ONCE with the complete set, routes
// its exception (never lets it escape onto the lane), marks the group Done, releases the ref.
// `then` may be null (a bare `execute`): then the wrapper is the release alone.
void run_wrapper(const ::std::shared_ptr<GroupState>& st, ::std::shared_ptr<CoordinatorContinuation> then) {
    InvocationResultSet results;
    {
        ::std::lock_guard<::std::mutex> lk(st->m);
        results = snapshot_locked(*st);
    }
    if (then) {
        try {
            then->run(::std::move(results));
        } catch (const ::Yeet::Core::Exception& e) {
            if (st->route) st->route(BrokerFault{fault_topic(st->ownerLabel + " continuation"), e.message});
            else rt::report_dispatch_exception("Coordinator continuation");
        } catch (const ::std::exception& e) {
            if (st->route) st->route(BrokerFault{fault_topic(st->ownerLabel + " continuation"), e.what()});
            else rt::report_dispatch_exception("Coordinator continuation");
        } catch (...) {
            if (st->route) st->route(BrokerFault{fault_topic(st->ownerLabel + " continuation"), "unknown"});
            else rt::report_dispatch_exception("Coordinator continuation");
        }
        then->_state.reset();   // the continuation object lets go of the state too
        then.reset();
    }
    {
        ::std::lock_guard<::std::mutex> lk(st->m);
        st->phase = GroupState::Phase::Done;
    }
    release_handle(*st);
}

// The join (§4.3), called with the lock HELD when `outstanding` has reached zero in Running:
// Joined; claims released and unit references dropped; the continuation moved out and the
// wrapper POSTED to the owning lane — still under the lock, so that the moment `isDone` can read
// true the wrapper is already in the lane's queue: a poller that sees isDone and drains the lane
// once gets the continuation (found as a flake in CoordinatorTests,; posting after the
// unlock left a window where isDone was true and the queue still empty). Lane::post only holds
// the lane's own mutex around the push and calls the wake hook after releasing it, and nothing
// takes the group lock while holding a lane's, so the two mutexes stay unordered (a wake hook
// defers — postToLoop — it never drains synchronously, which the whole lane model relies on). What is left
// for AFTER the unlock — writing the eventfd (§4.4 step 2: post, then write) and tearing the
// deadline's timer down — is `fire`.
struct JoinAction {
    bool fire = false;
};

JoinAction join_locked(const ::std::shared_ptr<GroupState>& stp) {
    GroupState& st = *stp;
    JoinAction a;
    if (st.phase != GroupState::Phase::Running || st.outstanding != 0 || st.posted) return a;
    st.phase = GroupState::Phase::Joined;
    st.posted = true;
    for (auto& c : st.children) {
        if (c.unit) {
            c.unit->_release();
            c.unit.reset();
        }
    }
    auto then = ::std::move(st.then);
    st.then.reset();
    st.lane->post([stp, then]() mutable { run_wrapper(stp, ::std::move(then)); });
    a.fire = true;
    return a;
}

// Cancel, with the lock HELD (§4.6): drop every Pending/Queued unit (decremented ONCE, here),
// raise the token on every unit, and — when that empties a Running group — join. Shared by
// Coordinator::cancel (byDeadline = false) and the deadline (true), which also marks timedOut.
JoinAction cancel_locked(const ::std::shared_ptr<GroupState>& stp, bool byDeadline) {
    GroupState& st = *stp;
    JoinAction none;
    if (st.phase == GroupState::Phase::Joined || st.phase == GroupState::Phase::Done) return none;   // no-op after the join
    if (st.cancelled) return none;                                                                 // already cancelled (the first cause stands)
    st.cancelled = true;
    st.timedOut = byDeadline;
    for (auto& c : st.children) {
        if (c.unit) c.unit->cancel();   // the advisory token, on every unit (running ones included)
        if (c.state == Child::State::Pending || c.state == Child::State::Queued) {
            const bool wasQueued = c.state == Child::State::Queued;
            c.state = Child::State::Dropped;
            c.result.dropped = true;
            c.result.error = "dropped";
            // Once Running, `outstanding` counts every unit not yet finished — handed to the pool
            // (Queued) or still waiting its turn under maxParallel (Pending) — so each drop is
            // counted down ONCE, here. Before execute nothing is counted yet. A Queued unit's task,
            // if it is ever picked up, sees != Queued and returns without decrementing again (§4.1).
            if (st.phase == GroupState::Phase::Running && st.outstanding > 0) --st.outstanding;
            if (wasQueued && st.inFlight > 0) --st.inFlight;
        }
    }
    if (st.phase == GroupState::Phase::Running) return join_locked(stp);   // cancel emptied the group
    return none;
}

// The deadline's timer is finished with: disarm and close it (removeFd THEN close, as for the
// eventfd). The handler reads the fd through the state under the lock, so it never touches a
// closed descriptor. Safe to call twice.
void release_timer(GroupState& st) {
    int fd;
    EventLoop* loop;
    {
        ::std::lock_guard<::std::mutex> lk(st.m);
        fd = st.timerfd;
        loop = st.loop;
        st.timerfd = -1;
    }
    if (fd >= 0) {
        if (loop) loop->removeFd(fd);
        ::close(fd);
    }
}

void fire(const ::std::shared_ptr<GroupState>& st, JoinAction a) {
    if (!a.fire) return;
    release_timer(*st);                       // joined: the deadline is moot
    // The wrapper is already posted (join_locked). Now write the eventfd so the main loop — if
    // nobody pumps the lane — drains it inline (§4.4 steps 2-3).
    // The write happens UNDER the group lock against the state's fd: the wrapper may already be
    // running on another thread (the lane's pump delivered it before this write), and
    // release_handle nulls `eventfd` under the same lock before it closes the descriptor — so
    // this either writes the live fd or sees -1 (the ref is already released: nothing to wake).
    // Never a write to a closed, possibly reused, descriptor.
    // eventfd is non-blocking and only ever written 1: this cannot block under the lock.
    ::std::lock_guard<::std::mutex> lk(st->m);
    if (st->eventfd >= 0) {
        const uint64_t one = 1;
        ssize_t n;
        do { n = ::write(st->eventfd, &one, sizeof one); } while (n < 0 && errno == EINTR);
        (void)n;
    }
}

// Hand the next Pending units to the pool, up to the cap, with the lock
// HELD: each is marked Queued here (§4.1: before offload, so a task picked up early cannot run a
// unit about to be dropped) and its index returned for the caller to offload after unlocking.
::std::vector<::std::size_t> take_next_locked(GroupState& st) {
    ::std::vector<::std::size_t> out;
    if (st.phase != GroupState::Phase::Running) return out;
    while (st.nextToSubmit < st.children.size() && (st.maxParallel == 0 || st.inFlight < st.maxParallel)) {
        auto& c = st.children[st.nextToSubmit++];
        if (c.state != Child::State::Pending) continue;   // dropped by a cancel: nothing to hand off
        c.state = Child::State::Queued;
        ++st.inFlight;
        out.push_back(st.nextToSubmit - 1);
    }
    return out;
}

void run_child(const ::std::shared_ptr<GroupState>& st, ::std::size_t idx);

// Offload the units take_next_locked handed out (lock NOT held). A refusal (the pool is shut down)
// drops the unit and counts it down — or the join would hang (fact 1) — and tries the next.
void submit(const ::std::shared_ptr<GroupState>& st, ::std::vector<::std::size_t> indices) {
    while (!indices.empty()) {
        ::std::vector<::std::size_t> more;
        for (::std::size_t i : indices) {
            const bool accepted = ControlBusImpl::instance().offload([st, i]() { run_child(st, i); });
            if (accepted) continue;
            JoinAction b;
            {
                ::std::lock_guard<::std::mutex> lk(st->m);
                auto& c = st->children[i];
                if (c.state == Child::State::Queued) {
                    c.state = Child::State::Dropped;
                    c.result.dropped = true;
                    c.result.error = "dropped";
                    if (st->outstanding > 0) --st->outstanding;
                    if (st->inFlight > 0) --st->inFlight;
                    b = join_locked(st);
                    if (!b.fire) { auto next = take_next_locked(*st); more.insert(more.end(), next.begin(), next.end()); }
                }
            }
            fire(st, ::std::move(b));
        }
        indices.swap(more);
    }
}

// The task a unit runs on the pool (§4.2): noexcept by construction — one try around everything.
void run_child(const ::std::shared_ptr<GroupState>& st, ::std::size_t idx) {
    try {
        ::std::shared_ptr<Invocation> unit;
        ::std::string label;
        {
            ::std::lock_guard<::std::mutex> lk(st->m);
            auto& c = st->children[idx];
            if (c.state != Child::State::Queued) return;   // dropped by a cancel: no user code, no second decrement
            c.state = Child::State::Running;
            unit = c.unit;
            label = c.result.label;
        }
        ::std::string value, error;
        bool ok = true;
        try {
            value = unit->run();
        } catch (const ::Yeet::Core::Exception& e) {
            ok = false; error = e.message;
        } catch (const ::std::exception& e) {
            ok = false; error = e.what();
        } catch (...) {
            ok = false; error = "unknown";
        }
        if (!ok && st->route) st->route(BrokerFault{fault_topic(label), error});   // noexcept
        JoinAction a;
        ::std::vector<::std::size_t> next;
        {
            ::std::lock_guard<::std::mutex> lk(st->m);
            auto& c = st->children[idx];
            c.state = ok ? Child::State::Succeeded : Child::State::Failed;
            c.result.ok = ok;
            c.result.value = ok ? value : ::std::string();
            c.result.error = ok ? ::std::string() : error;
            if (st->outstanding > 0) --st->outstanding;
            if (st->inFlight > 0) --st->inFlight;
            // fail fast — the first failure cancels the rest (a cancel the group makes:
            // `cancelled`, not `timedOut`); a no-op if already cancelled or joined.
            if (!ok && st->failFast) a = cancel_locked(st, /*byDeadline=*/false);
            if (!a.fire) a = join_locked(st);
            if (!a.fire) next = take_next_locked(*st);   // maxParallel: a slot freed up
        }
        fire(st, ::std::move(a));
        submit(st, ::std::move(next));
    } catch (...) {
        // Nothing escapes onto the pool thread (worker_loop has no try/catch; an escape is
        // std::terminate). This can only be reached by an allocation failure in the bookkeeping.
        try { rt::report_dispatch_exception("Coordinator task"); } catch (...) {}
    }
}

}  // namespace

// ── CoordinatorContinuation ──────────────────────────────────────────────────

::std::shared_ptr<Coordinator> CoordinatorContinuation::coordinator() const {
    return ::std::make_shared<Coordinator>(_state);
}

// ── Coordinator ──────────────────────────────────────────────────────────────

::Yeet::Core::NonNull<Coordinator> Coordinator::on(::std::shared_ptr<Broker> broker) {
    if (!broker) throw ::Yeet::Core::Exception("[Coordinator on:] needs a Broker (got null)");
    auto st = ::std::make_shared<GroupState>();
    st->lane = broker->lane();
    // Capture the Broker's fault routing by value: a Broker dropped mid-group changes nothing.
    ::std::weak_ptr<Broker> wb = broker;
    st->route = [wb](BrokerFault f) noexcept {
        if (auto b = wb.lock()) b->routeFault(::std::move(f));
    };
    st->ownerLabel = "Coordinator";
    return ::Yeet::Core::NonNull<Coordinator>(::std::make_shared<Coordinator>(::std::move(st)));
}

// one register path, in this order: claim the unit, THEN look at
// its label, and write the label only once the registration is accepted.
//   * The named forms used to rename the unit before any check, so a refused register
//     (duplicate label, after execute, claimed elsewhere) left the caller's unit renamed —
//     and when it was refused because another group holds the unit, that renamed a unit
//     another group may be running.
//   * The label is the unit's own state; until the claim is won another group may be
//     writing it (two groups racing to register one unlabelled unit both wrote its index
//     label before either had claimed it). After the claim it is this group's to read
//     and write. A refusal after the claim gives the claim back.
namespace {
void register_unit(GroupState& st, ::std::shared_ptr<Invocation> unit, const ::std::string* given) {
    ::std::lock_guard<::std::mutex> lk(st.m);
    if (st.phase != GroupState::Phase::Pending)
        throw ::Yeet::Core::Exception("[Coordinator register:] after execute — a Coordinator is one-shot; "
                                      "make another for another round");
    // Claim (§4.1): a CAS on the unit; refused while another group holds it (until its join).
    // (The message names the unit only when the caller gave the name: the unit's own label
    // belongs to the group that holds it.)
    if (!unit->_claim())
        throw ::Yeet::Core::Exception(::std::string("[Coordinator register:] the Invocation ") +
                                      (given ? "\"" + *given + "\" " : "") +
                                      "is already registered with a Coordinator that has not reached its join");
    ::std::string label = given ? *given : unit->label();
    // An unlabelled unit is named by its index — on the unit too, so `[self label]` inside
    // its run, the fault topic and `resultNamed:` all agree.
    if (label.empty()) label = ::std::to_string(st.children.size());
    if (st.byLabel.count(label)) {
        unit->_release();
        throw ::Yeet::Core::Exception("[Coordinator register:] duplicate label \"" + label +
                                      "\" — every unit of a group needs a distinct label");
    }
    if (unit->label() != label) unit->setLabel(label);   // accepted: the unit is this group's now
    Child c;
    c.unit = ::std::move(unit);
    c.result.label = label;
    c.result.index = static_cast<int64_t>(st.children.size());
    if (st.cancelled) {                        // cancelled before execute: every unit is dropped
        c.state = Child::State::Dropped;
        c.result.dropped = true;
        c.result.error = "dropped";
    }
    st.byLabel.emplace(label, st.children.size());
    st.children.push_back(::std::move(c));
}
}  // namespace

void Coordinator::registerUnit(::std::shared_ptr<Invocation> unit) {
    if (!unit) throw ::Yeet::Core::Exception("[Coordinator register:] needs an Invocation (got null)");
    register_unit(*_state, ::std::move(unit), nullptr);
}

void Coordinator::registerNamed(::std::shared_ptr<Invocation> unit, const ::std::string& label) {
    if (!unit) throw ::Yeet::Core::Exception("[Coordinator register:named:] needs an Invocation (got null)");
    register_unit(*_state, ::std::move(unit), &label);
}

void Coordinator::registerInline(const ::std::string& label, ::std::shared_ptr<Invocation> unit) {
    if (!unit) throw ::Yeet::Core::Exception("[Coordinator register:usingInvocation:] needs an Invocation (got null)");
    register_unit(*_state, ::std::move(unit), &label);
}

void Coordinator::execute() { _execute(nullptr, 0); }

void Coordinator::executeThen(::std::shared_ptr<CoordinatorContinuation> then) {
    if (!then) throw ::Yeet::Core::Exception("[Coordinator executeThen:] needs a continuation (got null)");
    then->_state = _state;   // `self` in the body: a handle over this group (§4.5)
    _execute(::std::move(then), 0);
}

void Coordinator::executeWithTimeout(int64_t ms) {
    if (ms < 0) throw ::Yeet::Core::Exception("[Coordinator executeWithTimeout:] a negative timeout (" + ::std::to_string(ms) + " ms); 0 means none");
    _execute(nullptr, ms);
}

void Coordinator::executeWithTimeoutThen(int64_t ms, ::std::shared_ptr<CoordinatorContinuation> then) {
    if (ms < 0) throw ::Yeet::Core::Exception("[Coordinator executeWithTimeout:then:] a negative timeout (" + ::std::to_string(ms) + " ms); 0 means none");
    if (!then) throw ::Yeet::Core::Exception("[Coordinator executeWithTimeout:then:] needs a continuation (got null)");
    then->_state = _state;
    _execute(::std::move(then), ms);
}

// The poll-path half of the deadline (§7.8): a loop-driven program never pumps the loop, so the
// timerfd would never fire for it; isDone / resultSet compare the deadline themselves and cancel.
void Coordinator::_expire_if_due() const {
    auto st = _state;
    JoinAction a;
    {
        ::std::lock_guard<::std::mutex> lk(st->m);
        if (st->phase != GroupState::Phase::Running || !st->hasDeadline || st->cancelled) return;
        if (::std::chrono::steady_clock::now() < st->deadline) return;
        a = cancel_locked(st, /*byDeadline=*/true);
    }
    fire(st, ::std::move(a));
}

void Coordinator::_execute(::std::shared_ptr<CoordinatorContinuation> then, int64_t timeoutMs) {
    rt::guard_no_cell_lock("a Coordinator execute");   // §4.2: uniform with every send
    auto st = _state;
    ::std::vector<::std::size_t> toSubmit;
    JoinAction a;
    {
        ::std::lock_guard<::std::mutex> lk(st->m);
        if (st->phase != GroupState::Phase::Pending)
            throw ::Yeet::Core::Exception("[Coordinator execute] twice — a Coordinator is one-shot; "
                                          "make another for another round");
        // §4.4 step 1: the liveness handle, BEFORE any unit is submitted (so the ref exists before
        // any unit can finish, and shared() is constructed before the pool). Failure throws before
        // anything was submitted; the group stays Pending.
        int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (fd < 0)
            throw ::Yeet::Core::Exception(::std::string("[Coordinator execute] eventfd failed: ") + ::std::strerror(errno));
        EventLoop* loop = &EventLoop::shared();
        try {
            ::std::weak_ptr<GroupState> wst = st;
            loop->addFd(fd, static_cast<uint32_t>(IoInterest::Read), [wst](uint32_t) {
                // §4.4 step 3: level-triggered — read the counter (an unread eventfd would spin
                // the loop); then, when the owning lane is main(), drain it inline so the wrapper
                // runs inside runUntilEmpty even with no wake hook installed. The read goes
                // through the state's fd under the group lock (release_handle nulls it under the
                // same lock before closing), so it never touches a closed descriptor even when
                // the wrapper releases on another lane's thread.
                auto s = wst.lock();
                if (!s) return;
                {
                    ::std::lock_guard<::std::mutex> lk(s->m);
                    if (s->eventfd >= 0) {
                        uint64_t v = 0;
                        ssize_t n;
                        do { n = ::read(s->eventfd, &v, sizeof v); } while (n < 0 && errno == EINTR);
                        (void)n;
                    }
                }
                auto& main = rt::LaneRegistry::instance().main();
                if (s->lane == &main) main.drain();
            }, /*ref=*/true);
        } catch (...) {
            ::close(fd);
            throw;
        }
        st->eventfd = fd;
        st->loop = loop;
        // §4.4: the handle names itself, so a stuck exit is attributable
        // ("Coordinator: 2 of 5 still running").
        {
            ::std::weak_ptr<GroupState> wst = st;
            loop->describeFd(fd, [wst]() -> ::std::string {
                auto s = wst.lock();
                if (!s) return "Coordinator (gone)";
                ::std::lock_guard<::std::mutex> lk(s->m);
                return s->ownerLabel + ": " + ::std::to_string(s->outstanding) + " of " +
                       ::std::to_string(s->children.size()) + " still running" +
                       (s->phase == GroupState::Phase::Joined ? " (joined; continuation pending)" : "");
            });
        }
        // the deadline — a timerfd on shared, unref'd, plus the poll-path check.
        if (timeoutMs > 0) {
            // now + milliseconds(ms) overflows past ~292 years and the
            // deadline lands in the past, so executeWithTimeout:Int.max ("as long as it
            // takes") timed the group out on the first isDone / resultSet. The deadline and
            // the timer below both use the clamped duration (at most a century).
            const auto deadline = rt::yeet_deadline_after_ms(timeoutMs);
            const int64_t armMs = ::std::max<int64_t>(1, ::std::chrono::duration_cast<::std::chrono::milliseconds>(
                                      deadline - ::std::chrono::steady_clock::now()).count());
            int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
            if (tfd < 0) {
                loop->removeFd(fd); ::close(fd); st->eventfd = -1;
                throw ::Yeet::Core::Exception(::std::string("[Coordinator executeWithTimeout:] timerfd failed: ") + ::std::strerror(errno));
            }
            struct itimerspec its{};
            its.it_value.tv_sec  = static_cast<time_t>(armMs / 1000);
            its.it_value.tv_nsec = static_cast<long>((armMs % 1000) * 1000000L);
            // C-1: the result was not looked at; a timer that did not arm is a deadline that
            // never fires on its own.
            if (::timerfd_settime(tfd, 0, &its, nullptr) != 0) {
                const int err = errno;
                ::close(tfd);
                loop->removeFd(fd); ::close(fd); st->eventfd = -1;
                throw ::Yeet::Core::Exception(::std::string("[Coordinator executeWithTimeout:] cannot arm the timer: ") + ::std::strerror(err));
            }
            try {
                ::std::weak_ptr<GroupState> wst = st;
                loop->addFd(tfd, static_cast<uint32_t>(IoInterest::Read), [wst](uint32_t) {
                    auto s = wst.lock();
                    if (!s) return;
                    JoinAction a;
                    {
                        ::std::lock_guard<::std::mutex> lk(s->m);
                        if (s->timerfd >= 0) {
                            uint64_t v = 0;
                            ssize_t n;
                            do { n = ::read(s->timerfd, &v, sizeof v); } while (n < 0 && errno == EINTR);
                            (void)n;
                        }
                        a = cancel_locked(s, /*byDeadline=*/true);   // a no-op once joined or cancelled
                    }
                    fire(s, ::std::move(a));
                }, /*ref=*/false);
            } catch (...) {
                ::close(tfd);
                loop->removeFd(fd); ::close(fd); st->eventfd = -1;
                throw;
            }
            st->timerfd = tfd;
            st->hasDeadline = true;            // only once the timer is in place (a failed execute leaves no deadline behind)
            st->deadline = deadline;
        }
        st->then = ::std::move(then);
        st->phase = GroupState::Phase::Running;
        // Every unit still Pending is to be accounted for — handed to the pool now, or (under
        // maxParallel) as earlier ones finish; a cancel before execute already dropped the rest.
        st->outstanding = 0;
        for (const auto& c : st->children)
            if (c.state == Child::State::Pending) ++st->outstanding;
        st->nextToSubmit = 0;
        st->inFlight = 0;
        if (st->outstanding == 0) a = join_locked(st);   // zero units, or cancelled before execute
        else toSubmit = take_next_locked(*st);           // Queued under the lock, before offload (§4.1)
    }
    fire(st, ::std::move(a));
    submit(st, ::std::move(toSubmit));
}

// ---- knobs ----

void Coordinator::setFailFast(bool on) {
    ::std::lock_guard<::std::mutex> lk(_state->m);
    if (_state->phase != GroupState::Phase::Pending)
        throw ::Yeet::Core::Exception("[Coordinator setFailFast:] after execute — set the knobs before executing");
    _state->failFast = on;
}

bool Coordinator::failFast() const {
    ::std::lock_guard<::std::mutex> lk(_state->m);
    return _state->failFast;
}

void Coordinator::setMaxParallel(int64_t n) {
    if (n < 0) throw ::Yeet::Core::Exception("[Coordinator setMaxParallel:] a negative cap (" + ::std::to_string(n) + "); 0 means no cap");
    ::std::lock_guard<::std::mutex> lk(_state->m);
    if (_state->phase != GroupState::Phase::Pending)
        throw ::Yeet::Core::Exception("[Coordinator setMaxParallel:] after execute — set the knobs before executing");
    _state->maxParallel = static_cast<::std::size_t>(n);
}

int64_t Coordinator::maxParallel() const {
    ::std::lock_guard<::std::mutex> lk(_state->m);
    return static_cast<int64_t>(_state->maxParallel);
}

void Coordinator::cancel() {
    rt::guard_no_cell_lock("a Coordinator cancel");   // it can post (§4.6)
    auto st = _state;
    JoinAction a;
    {
        ::std::lock_guard<::std::mutex> lk(st->m);
        a = cancel_locked(st, /*byDeadline=*/false);
    }
    fire(st, ::std::move(a));
}

bool Coordinator::isDone() const {
    _expire_if_due();   // the poll path fires the deadline (§7.8)
    ::std::lock_guard<::std::mutex> lk(_state->m);
    return _state->phase == GroupState::Phase::Joined || _state->phase == GroupState::Phase::Done;
}

bool Coordinator::isCancelled() const {
    ::std::lock_guard<::std::mutex> lk(_state->m);
    return _state->cancelled;
}

int64_t Coordinator::count() const {
    ::std::lock_guard<::std::mutex> lk(_state->m);
    return static_cast<int64_t>(_state->children.size());
}

InvocationResultSet Coordinator::resultSet() const {
    _expire_if_due();   // the poll path fires the deadline (§7.8)
    ::std::lock_guard<::std::mutex> lk(_state->m);
    return snapshot_locked(*_state);
}

}  // namespace Yeet::Foundation::Coordinator
