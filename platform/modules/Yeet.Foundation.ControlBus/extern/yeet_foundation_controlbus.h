// yeet_foundation_controlbus.h — Yeet Standard Library: Yeet.Foundation.ControlBus
// Yeet usage: import Yeet.Foundation.ControlBus: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.ControlBus. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"

// System headers — included at global scope, never inside a namespace.
#include <mutex>
#include <thread>
#include <condition_variable>
#include <queue>
#include <deque>
#include <functional>
#include <atomic>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h is
// itself converted to marks and #undefs YEET_API at its end, so defining ours earlier
// would let that #undef remove it. No-ops in a normal build.
#if defined(YEET_GENERATING)
  #define YEET_API                [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)        [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP               [[clang::annotate("yeet:prop")]]
  #define YEET_LANE_CLOSURE(n, lane)  [[clang::annotate("yeet:closure_lane=" #n ":" #lane)]]
  // Closures as objects: who `self` is inside closure slot n. OWNER(n, Invocation) is a built
  // owner; OWNER_PENDING(n, T) declares the owner a later phase gives it (T1 requires one of them).
  #define YEET_CLOSURE_OWNER(n, owner)          [[clang::annotate("yeet:closure_owner=" #n ":" #owner)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
  #define YEET_LANE_CLOSURE(n, lane)
  #define YEET_CLOSURE_OWNER(n, owner)
#endif

namespace Yeet::Foundation::ControlBus {

// ---- Module: ControlBus ----

// One message on the bus: its topic (`key`) and its payload.
struct ControlBusPacket {
/// The packet's routing key — the topic it was published to.
YEET_PROP ::std::string key;
/// The packet's string payload.
YEET_PROP ::std::string payload;
};

// Yeet protocol PacketHandler: - (void) handlePacket:(ControlBusPacket)packet
class PacketHandler {
public:
virtual ~PacketHandler() = default;
virtual void handlePacket(ControlBusPacket packet) = 0;
};

struct SubscriptionState;
class Subscription;

// The callback object behind a closure-form subscription (closures-as-objects,
// Phase 1). Codegen lowers `[ControlBus subscribe:@(ControlBusPacket)m with:<…>
// do:{…}]` to a local subclass of this: the captures are its fields, the body is
// its handlePacket, and `self` in the body is the Subscription it belongs to —
// reached through subscription(), which locks the weak back-reference to the
// SubscriptionState that owns this handler (weak, or it would be a retain
// cycle: SubscriptionState -> handler -> SubscriptionState; and weak is exactly
// right for `active`: a dead state reads as "not active"). The std::function
// form stays for C++ callers and the Catch2 tests.
class ClosurePacketHandler : public PacketHandler {
public:
::std::function<void(ControlBusPacket)> _fn;
ClosurePacketHandler() = default;
explicit ClosurePacketHandler(::std::function<void(ControlBusPacket)> fn)
    : _fn(::std::move(fn)) {}
    void handlePacket(ControlBusPacket packet) override;
    /// The subscription this handler belongs to — `self` inside the closure body.
    /// A default (inactive, deactivate-is-a-no-op) Subscription once the owning
    /// state is gone.
    Subscription subscription() const;
    // Set by subscribeMain/subscribeBackground once the owning state exists.
    ::std::weak_ptr<SubscriptionState> _state;
};

struct BusEvent {
int64_t sequence;
::std::string topic;
::std::string payload;       // at most the log's payload limit (B-10); see payloadBytes
int64_t payloadBytes = 0;    // the size of the payload as published
};

// ---- The background lane: one shared worker pool + per-subscription serial queues
//
// subscribeAsync: opts a handler into the background lane. Following the GCD idiom,
// the process owns ONE shared pool of worker threads, and each subscription
// expresses ordering with its own serial FIFO queue that is dispatched onto that
// pool. A subscription owns *data* (its closure + queue), never a thread — so N
// background subscriptions cost N queues, not N threads, and every handler still
// sees its messages one at a time, in order.

// A fixed pool of worker threads that run submitted tasks. A serial queue submits
// a single "drain me" task at a time, so tasks from one queue never overlap.
//
// shutdown() is terminal on purpose: once the app has said stop, nothing
// revives background delivery behind its back — a task submitted afterwards is
// dropped (submit() returns false), never queued for a pool that could respawn
// itself. The pool comes back only through an explicit restart(), which
// respawns the same fixed number of threads (never more: a respawn can only
// follow a full join). [ControlBus shutdown] / [ControlBus restart] are the
// Yeet spellings.
class WorkerPool {
public:
    static WorkerPool& instance();
    bool submit(::std::function<void()> task);   // false: the pool is shut down, task dropped
    void shutdown();                 // stop accepting, drain queued tasks, join — idempotent, terminal
    bool restart();                  // after shutdown(): spawn the workers again — idempotent;
                                     // false while a shutdown() is still joining
    unsigned size();                 // the current worker-thread count (under the pool lock)
private:
    WorkerPool();
    ~WorkerPool();
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    void worker_loop();
    void spawn_locked();             // start _n workers; _m held
    enum class State { Running, Draining, Stopped };
    ::std::vector<::std::thread> _threads;
    ::std::queue<::std::function<void()>> _tasks;
    ::std::mutex _m;
    ::std::condition_variable _cv;
    ::std::atomic<unsigned> _live{0};     // workers inside worker_loop (shutdown pumps the caller's lane until 0)
    State _state = State::Running;
    unsigned _n = 2;
};

// A per-subscription serial FIFO queue. publish() appends a message and, if no
// drain task is currently scheduled, submits one to the shared pool. The drain
// task processes queued messages in order and runs the handler outside the lock.
// `closed` stops further scheduling on teardown; a running drain keeps the queue
// alive (via a strong ref) until it finishes.
// (B1 zero-copy fan-out) A queued delivery carries the topic plus a REFCOUNTED IMMUTABLE
// payload shared across every subscriber of one publish — so fanning out to N subscribers
// queues one payload buffer plus N refcount bumps, not N payload-string copies. The Yeet-facing
// `ControlBusPacket` (which owns its own `std::string payload`) is materialized from this buffer
// only at actual delivery (`drain_serial`), and never for a message dropped before delivery.
// `ControlBusPacket` and `handlePacket` are unchanged — this is internal to the dispatch.
struct PendingDelivery {
    ::std::string topic;
    ::std::shared_ptr<const ::std::string> payload;
};

// ---- Broker mailbox overflow policy ----
// How a Broker subscription's BOUNDED mailbox behaves when a publish finds it full. The raw
// bus's queues are unbounded by design (§1g: "no Broker, no guardrails"); only Broker-owned
// subscriptions carry a bound. Ratified default: DropNewest — it never stalls the publisher,
// avoiding the main/UI-lane deadlock §1g flagged. The dropped-count signal ([s droppedCount])
// is how a subscriber notices sustained overload under any drop policy.
enum class BrokerOverflow {
    /// Drop the INCOMING message when the mailbox is full, keeping what is already queued. The ratified default: it never stalls the publisher. Counted in droppedCount.
    DropNewest,
    /// Evict the OLDEST queued message to make room for the incoming one. Counted in droppedCount.
    DropOldest,
    /// Make the PUBLISHER wait until the mailbox has room (opt-in: no message loss, in exchange for the stall risk). A publisher on the Broker's own lane cannot wait — the drain that would free a slot runs on that very lane — so there it faults to the Broker's fault handler and drops the message instead.
    Block,
    /// Shed the SUBSCRIPTION (the slow-network-client policy, B3): close its mailbox, deactivate it, and route a BrokerFault to the Broker's fault handler — set one to be told. Counted in droppedCount.
    Disconnect,
};

// A value describing a fault routed to a Broker's fault handler (§9.5) — or, from,
// to a subscription's own override ([b onError:s handler:…]): the topic whose handler threw
// (or whose mailbox overflowed), and the message (what(), "unknown", or the overflow reason).
// Declared here, ahead of SerialQueue, because a Broker mailbox carries its override.
struct BrokerFault {
/// The topic whose handler threw, or whose mailbox raised the fault.
YEET_PROP ::std::string topic;
/// The exception message (what(), or "unknown" for a non-std exception), or the mailbox fault's reason.
YEET_PROP ::std::string message;
};

// The callback object behind a closure-form per-subscription fault override
//Codegen lowers `[b onError:s handler:@(BrokerFault)f
// with:<…> do:{…}]` to a local subclass of this: the captures are its fields, the body
// is its handleFault, and `self` in the body is the Subscription whose faults it
// handles — reached through subscription(), which locks the weak back-reference to the
// SubscriptionState that (through its mailbox) owns this handler. Weak, or it would be
// the cycle state -> mailbox -> override -> handler -> Subscription -> state, and the
// subscription would never tear down; weak is also exactly right for `active`: a dead
// state reads as "not active". The std::function form of onError stays for C++ callers
// and the Catch2 tests.
class ClosureFaultHandler {
public:
    virtual ~ClosureFaultHandler() = default;
    virtual void handleFault(BrokerFault fault) = 0;
    /// The subscription whose faults this handler takes — `self` inside the closure body.
    /// A default (inactive, deactivate-is-a-no-op) Subscription once the owning state is gone.
    Subscription subscription() const;
    // Set by Broker::onError once the override is installed.
    ::std::weak_ptr<SubscriptionState> _state;
};

struct SerialQueue {
    ::std::shared_ptr<PacketHandler> handler;    // the callback object (the strong ref on this lane)
    ::std::deque<PendingDelivery> pending;
    ::std::mutex m;
    bool scheduled = false;
    ::std::atomic<bool> closed{false};
    // Bounded-mailbox fields. The raw bus leaves every one at its default — capacity 0
    // means UNBOUNDED, the bus's unchanged contract — so nothing here alters bus behaviour. A Broker
    // sets capacity + policy at subscribe time from its defaults; `dropped` is the §9.6
    // dropped-count signal, read through [s droppedCount]; `space` is where a cross-lane publisher
    // waits for room under BrokerOverflow::Block.
    ::std::size_t capacity = 0;
    BrokerOverflow policy = BrokerOverflow::DropNewest;
    ::std::atomic<int64_t> dropped{0};
    ::std::condition_variable space;
    // Fault routing for a BROKER mailbox; both unused (null) on the raw bus.
    // `broker` is the identity of the owning Broker — compared, never dereferenced — so
    // Broker::onError can refuse a subscription that is not its own (a raw-bus one, or another
    // Broker's). `fault_override` is the per-subscription handler [b onError:s handler:…] sets:
    // consulted before the Broker-level handler for a throwing handler and for the mailbox's
    // own faults (Disconnect, Block's same-lane drop). Read/written under m; held by shared_ptr
    // so a drain can call it with the lock released while a later onError: replaces it.
    const void* broker = nullptr;
    ::std::shared_ptr<const ::std::function<void(BrokerFault)>> fault_override;
};

// A loop-aware (worker-lane-homed) async subscription registry entry (C1.3): the bus
// holds a WEAK handler ref plus the subscriber's home worker lane. publish() posts the
// packet to that lane's mailbox, so the handler runs on the lane's own thread — a serial
// context that may own serialized state homed there (created-on, C1.1). Used only when
// worker lanes exist (LaneRegistry::count() > 1); at the dark default an async
// subscription uses the SerialQueue pool path below, byte-identical to pre-C1.3 (R4).
struct LaneSub {
    ::std::weak_ptr<PacketHandler> handler;
    ::Yeet::Core::rt::Lane* home = nullptr;
};

// ---- Subscription: subscriber-owned subscription handle ----
//
// Ownership of a subscription lives with the subscriber, not the bus. A Subscription
// is a value handle the subscriber holds (normally in a field); it shares a
// SubscriptionState that owns the STRONG reference — the handler on the synchronous
// lane, or the serial queue on the background lane — while the bus registry holds
// only a WEAK reference. Teardown = ownership: when the last Subscription copy drops,
// ~SubscriptionState removes the subscription from the bus (and closes its queue).
// deactivate() ends delivery early without destroying the object (idempotent);
// there is no reactivate — re-subscribe to resume.
struct SubscriptionState {
    ::std::string topic;
    ::std::shared_ptr<PacketHandler> handler;   // sync lane: the strong ref (bus holds weak)
    ::std::shared_ptr<SerialQueue> queue;        // background lane: the serial queue it owns
    ::std::atomic<bool> active{true};
    ::Yeet::Core::rt::Lane* home_lane = nullptr; // C1.3: worker-lane-homed async; null for sync/pool
    SubscriptionState(::std::string t, ::std::shared_ptr<PacketHandler> h)
        : topic(::std::move(t)), handler(::std::move(h)) {}
    SubscriptionState(::std::string t, ::std::shared_ptr<SerialQueue> q)
        : topic(::std::move(t)), queue(::std::move(q)) {}
    // C1.3 loop-aware async: handler homed to a worker lane, delivered on that lane.
    SubscriptionState(::std::string t, ::std::shared_ptr<PacketHandler> h, ::Yeet::Core::rt::Lane* home)
        : topic(::std::move(t)), handler(::std::move(h)), home_lane(home) {}
    ~SubscriptionState();
    void deactivate();
private:
    void teardown();
};

class Subscription {
public:
    Subscription() = default;
    explicit Subscription(::std::shared_ptr<SubscriptionState> s) : _state(::std::move(s)) {}
    /// End delivery to this subscription early without destroying it. Idempotent; there is no reactivate — re-subscribe to resume.
    YEET_API_AS("deactivate") void deactivate() { if (_state) _state->deactivate(); }
    /// Whether this subscription is still delivering.
    YEET_API_AS("active") bool active() const { return _state && _state->active.load(); }
    /// Messages this subscription's bounded mailbox has shed under its overflow policy — the signal a subscriber uses to notice sustained overload. Always 0 for an unbounded (raw-bus) subscription.
    YEET_API_AS("droppedCount") int64_t droppedCount() const {
        return (_state && _state->queue) ? _state->queue->dropped.load() : 0;
    }
private:
    friend class Broker;   // onError: reaches the mailbox through the state
    ::std::shared_ptr<SubscriptionState> _state;
};

class ControlBusImpl {
public:
    static ControlBusImpl& instance();

    // Object-handler subscription on a specific topic; the handler's owner keeps it
    // alive, the bus keeps only a weak reference. Returns no handle: this is the
    // `subscribe:handler:self` form, where the caller already holds the owner, so the
    // subscription lives exactly as long as that owner (NOT immortal fire-and-forget —
    // with no other strong ref the weak expires at once).
    void subscribe(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler);

    // Synchronous (main-lane) subscription: the handler runs inline when published
    // from the main thread, or is marshaled to it via the UI post hook otherwise.
    // Returns an owning Subscription (bus holds only weak).
    Subscription subscribeMain(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler);

    // Background-lane subscription: the handler runs on the shared worker pool via
    // this subscription's own serial FIFO queue. Returns an owning Subscription that
    // owns the handler + queue (bus holds only weak). The std::function overload
    // wraps the closure in a ClosurePacketHandler.
    Subscription subscribeBackground(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler);
    Subscription subscribeBackground(const ::std::string& topic, ::std::function<void(ControlBusPacket)> fn);

    void unsubscribe(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler);

    // Close a background subscription's serial queue and drop it from the registry.
    void closeSerialQueue(const ::std::string& topic, const ::std::shared_ptr<SerialQueue>& q);

    // Drop a worker-lane-homed async subscription (C1.3) from the registry by handler.
    void unsubscribeLane(const ::std::string& topic, const ::std::shared_ptr<PacketHandler>& handler);

    void publish(const ::std::string& topic, const ::std::string& payload);

    // C1.5 offload lane: run a blocking job on the worker pool, off the hot reactor
    // lanes. The job returns its result itself — publish it to the bus, or a void send to
    // a serialized object homed on a real lane (which marshals to that lane). false if the
    // offload lane has been shut down.
    bool offload(::std::function<void()> job);

    void shutdown();
    void restart();

    int64_t subscriberCount(const ::std::string& topic);

    // how many entries the three registries hold right now — live
    // or not — plus one per topic. For tests and diagnostics: it is what must stay bounded
    // when subscriptions come and go.
    ::std::size_t registryEntries();

    ::std::vector<BusEvent> log();

    // the log kept each of its last 500 payloads whole, so an
    // application publishing large payloads held 500 of them for the life of the process.
    // Each entry now keeps at most this many bytes of its payload (and the full size).
    // Lowering it trims what the log already holds; raising it cannot bring bytes back.
    static constexpr int64_t kDefaultLogPayloadLimit = 256;
    void setLogPayloadLimit(int64_t bytes);
    int64_t logPayloadLimit();

    int64_t logCount();

private:
    // The main lane's identity now lives in the shared Core registry (A.1, L0.1),
    // not a private field. Bind the calling thread as the main lane ONLY if nothing
    // has claimed it yet — preserving today's "whichever thread first touched the
    // bus is main" semantics, while letting an explicit startup bind (the generated
    // main, A.3) take precedence once it exists.
    ControlBusImpl() {
        auto& m = ::Yeet::Core::rt::LaneRegistry::instance().main();
        if (!m.has_thread()) m.bind_current_thread();
    }
    ControlBusImpl(const ControlBusImpl&) = delete;
    ControlBusImpl& operator=(const ControlBusImpl&) = delete;
    ::std::mutex _mutex;
    ::std::unordered_map<::std::string,
        ::std::vector<::std::weak_ptr<PacketHandler>>> _subs;
    ::std::unordered_map<::std::string,
        ::std::vector<::std::weak_ptr<SerialQueue>>> _async;
    // C1.3: worker-lane-homed async subscribers (populated only when worker lanes exist).
    ::std::unordered_map<::std::string,
        ::std::vector<LaneSub>> _lane_subs;
    ::std::atomic<::std::size_t> _rr{0};   // round-robin cursor for worker-lane assignment
    // entries whose subscriber is gone were only removed by a publish
    // on the same topic, so a topic nobody publishes to again kept them for the life of the
    // process. Every subscribe counts toward a sweep of all three maps; the threshold doubles
    // with the live count, so the sweep costs O(1) per subscribe on average. Under _mutex.
    void sweep_if_due_locked();
    ::std::size_t _adds_since_sweep = 0;
    ::std::size_t _sweep_at = 256;
    ::std::atomic<::std::uint64_t> _unsub_gen{0};   // B-7: counts unsubscribes (see publish)
    // A std::deque, not a std::vector: the 500-entry cap is enforced by pop_front on every
    // publish, which is O(1) on a deque but was an O(n) front-erase (memmove of ~500
    // BusEvents) on a vector — paid under _mutex on every publish once the cap was reached.
    // log() still returns a ::std::vector<BusEvent>, so no caller or selector changes.
    ::std::deque<BusEvent> _log;
    int64_t _log_payload_limit = kDefaultLogPayloadLimit;   // under _mutex
    int64_t _seq = 0;
};

class ControlBus {
public:
/// Publish a payload on a topic to its subscribers.
YEET_API_AS("publish:payload:") static void publish(const ::std::string& topic, const ::std::string& payload) {
    ControlBusImpl::instance().publish(topic, payload);
}

/// Pump the main lane: run every action queued onto it (a serialized object's cross-lane void sends — e.g. a background subscriber appending to a MutableString, a widget update) and return how many ran. A windowed or loop-driven program drains the main lane every turn; a loopless program or a test calls this to apply that queued work before reading a main-lane-homed object (design §12, "read on the main lane after the pump"). Runs on the calling thread, which must be the main lane's.
YEET_API_AS("drainMainLane") static int64_t drainMainLane() {
    return static_cast<int64_t>(::Yeet::Core::rt::LaneRegistry::instance().main().drain());
}

/// Run the main lane for `ms` milliseconds: every call a worker makes into a main-homed object, and every queued action, runs here as it arrives; the lane sleeps between arrivals. Returns how many ran. A windowed or loop-driven program does this by itself every turn; a loopless program or a test calls this instead of sleeping, because a plain sleep followed by one drainMainLane lets exactly one waited call through. Runs on the calling thread, which must be the main lane's.
YEET_API_AS("pumpMainLaneMs:") static int64_t pumpMainLaneMs(int64_t ms) {
    return static_cast<int64_t>(::Yeet::Core::rt::LaneRegistry::instance().main().pump_for_ms(ms));
}

/// Subscribe a handler object to a topic; the handler's owner keeps it alive (the bus holds only a weak reference), so it lives exactly as long as that owner.
YEET_API_AS("subscribe:handler:") static void subscribe(const ::std::string& topic,
    ::std::shared_ptr<PacketHandler> handler) {
    ControlBusImpl::instance().subscribe(topic, handler);
}

/// Subscribes a handler to a topic, delivered on the main thread; returns an owning Subscription.
static Subscription subscribeMain(const ::std::string& topic,
    ::std::shared_ptr<PacketHandler> handler) {
    return ControlBusImpl::instance().subscribeMain(topic, handler);
}

/// Subscribes a handler to a topic, delivered on a background worker pool; returns an owning Subscription.
/// NOTE (security review CB-1): this per-subscription background queue is UNBOUNDED by design — a
/// publisher that outruns a slow handler grows it without limit (memory-exhaustion risk). Use the
/// raw bus only for trusted, rate-bounded internal fan-out; for any topic driven by untrusted or
/// variable-rate input, use a Broker, whose mailboxes are bounded with an explicit overflow policy.
static Subscription subscribeBackground(const ::std::string& topic,
    ::std::shared_ptr<PacketHandler> handler) {
    return ControlBusImpl::instance().subscribeBackground(topic, ::std::move(handler));
}
static Subscription subscribeBackground(const ::std::string& topic,
    ::std::function<void(ControlBusPacket)> fn) {
    return ControlBusImpl::instance().subscribeBackground(topic, ::std::move(fn));
}

/// Remove a previously subscribed handler object from a topic.
YEET_API_AS("unsubscribe:handler:") static void unsubscribe(const ::std::string& topic,
    ::std::shared_ptr<PacketHandler> handler) {
    ControlBusImpl::instance().unsubscribe(topic, handler);
}

// [ControlBus shutdown] — stop the background lane: the worker pool drains its
// queued tasks, joins its threads and accepts nothing more; a publish to an
// async subscriber is dropped from then on. Synchronous (main-lane) delivery
// is untouched. Terminal: only an explicit [ControlBus restart] brings the
// background lane back, so background work can't revive behind the app's back.
/// Stop the background lane: the worker pool drains its queued tasks, joins its threads and accepts nothing more; publishes to async subscribers are then dropped. Synchronous delivery is untouched. Terminal until restart.
YEET_API_AS("shutdown") static void shutdown() {
    ControlBusImpl::instance().shutdown();
}

// [ControlBus restart] — bring the background lane back after [ControlBus
// shutdown]: the pool respawns its workers (the same fixed count), and async
// subscriptions — kept across the shutdown, or made while it was down — deliver
// again from the next publish. Messages published while shut down were dropped
// and are not replayed. Idempotent; a no-op if the lane was never shut down.
/// Bring the background lane back after shutdown: the pool respawns its workers and async subscriptions deliver again from the next publish. Messages dropped while shut down are not replayed. Idempotent.
YEET_API_AS("restart") static void restart() {
    ControlBusImpl::instance().restart();
}

// Internal: run a blocking job on the worker pool. NOT a public selector — the raw
// offload primitive was removed from the language (its hazards are covered by the
// Coordinator, subscribe async:, the Store, and homing). Retained only as the C++
// substrate the Coordinator builds on (ControlBusImpl::offload); do not annotate for export.
static bool offload(::std::function<void()> job) {
    return ControlBusImpl::instance().offload(::std::move(job));
}

/// The number of live subscribers on a topic, main-lane and background alike (subscribers to every topic, "*", are counted under "*").
YEET_API_AS("subscriberCount:") static int64_t subscriberCount(const ::std::string& topic) {
    return ControlBusImpl::instance().subscriberCount(topic);
}

/// The number of events recorded in the bus log.
YEET_API_AS("logCount") static int64_t logCount() {
    return ControlBusImpl::instance().logCount();
}

    /// Up to the n most recent bus log entries, each "sequence|topic|payload". A payload longer than the log's payload limit is cut there and followed by "…(+N more bytes)".
    YEET_API_AS("recentLog:") static ::std::vector<::std::string> recentLog(int64_t n);

    /// Set how many bytes of each payload the event log keeps (256 unless set). The log holds the last 500 events, so this bounds what it can hold. Lowering it trims the entries already logged; raising it applies from the next publish. Raises if negative.
    YEET_API_AS("setLogPayloadLimit:") static void setLogPayloadLimit(int64_t bytes) {
        ControlBusImpl::instance().setLogPayloadLimit(bytes);
    }

    /// How many bytes of each payload the event log keeps.
    YEET_API_AS("logPayloadLimit") static int64_t logPayloadLimit() {
        return ControlBusImpl::instance().logPayloadLimit();
    }

    // Internal: the pool sizes to the
    // machine's core count; per-group concurrency is the Coordinator's `setMaxParallel:`. Kept for
    // internal callers. Clamped to at least 1; takes effect when the pool is next (re)started.
    static void setWorkers(int64_t n);

    /// The number of background worker threads: the live pool's width once it exists, otherwise the width it would start with.
    YEET_API_AS("workerCount") static int64_t workerCount();
};


// ---- The Broker: an instantiable, encapsulated pub/sub domain ----
//
// The counterpart to the process-global ControlBus (BROKER-design.md). Where the
// bus is the deliberately guard-rail-free "public square" — one global topic
// namespace, log-and-continue faults, unbounded queues — a Broker is a "private
// room" you create, own and drop: its topics are ITS OWN (§9.9 encapsulation: a
// publish into one Broker never reaches another Broker, nor the global bus), its
// subordinate dispatch delivers on a lane the Broker owns (§9.1), and a throwing
// handler routes to a fault handler supplied once at construction (§9.5) instead
// of the global log-and-continue.
//
// Reuse, not reimplementation (§9.2 as refined by §9.9): the Broker reuses the
// ControlBus *execution machinery* — Lane/LaneRegistry, ClosurePacketHandler and
// the closure->handler lowering, Subscription/SubscriptionState, the
// active()-at-delivery and try/catch patterns — but owns its OWN topic registry
// (below), never ControlBusImpl's _subs/_async/_lane_subs. Later phases add the
// data-exchange store (role B), formal fault routing (role C/5a) and bounded
// mailboxes (role C/5b).

// ---- Broker cells: values-only coordination ----
//
// Role B survived design review as exactly this: a small VALUE a Broker owns, that many
// lanes read and read-modify-write synchronously, in sequential code, with no lock for the
// developer to see — a counter, a quota, a flag, a state name. An aggregate that needs shared
// mutation is a `serialized` object (each method an atomic RMW over the whole object);
// `Store#T` was dropped (§9.10: `#T` is parser-hardwired to the collections), so the cells
// are concrete typed handles: BrokerCounter (Int), BrokerFlag (Bool), BrokerStatus (String).
//
// The three rules (§4), as built:
//  1. VALUES ONLY, copied in and out — a value cannot escape the critical section, so no
//     deadlock or race can be created through a cell; that is what lets the lock stay hidden.
//  2. ONE OPERATION, ONE LOCK, never held across calls. `update:do:` runs the body under the
//     cell's lock ON THE CALLER'S THREAD; the body may touch only values. The §9.4 runtime
//     guard (Core rt::guard_no_cell_lock) throws a Yeet Exception at the offending line if the
//     body sends (Lane::post, the bus, a Broker publish) or touches any cell — the lock is
//     released by RAII and the value is unchanged. Compile-time enforcement is the §9.4 TODO.
//  3. OWNED BY A BROKER: cells are NAMED and live in the Broker's registry — `[b counter:"hits"
//     initial:0]` creates on first ask and returns the SAME cell to every later ask by that
//     name (initial ignored), from any lane: the rendezvous. Asking for a name under another
//     kind throws. A handle is a value (copy it, pass it, capture it); it shares the cell, and
//     keeps it alive if the Broker drops first (the registry entry goes with the Broker).
//
// `get` is the sanctioned cross-lane read (§4): a copy, under the lock.

struct BrokerCounterState { ::std::mutex m; int64_t v; explicit BrokerCounterState(int64_t i) : v(i) {} };
struct BrokerFlagState    { ::std::mutex m; bool    v; explicit BrokerFlagState(bool i) : v(i) {} };
struct BrokerStatusState   { ::std::mutex m; ::std::string v; explicit BrokerStatusState(::std::string i) : v(::std::move(i)) {} };

/// A Broker-owned Int cell: counters and quotas. Every operation is atomic; `get` is the sanctioned cross-lane read.
class BrokerCounter {
public:
    BrokerCounter() = default;
    explicit BrokerCounter(::std::shared_ptr<BrokerCounterState> s) : _s(::std::move(s)) {}
    /// The current value (a copy, read under the cell's lock) — the sanctioned cross-lane read.
    YEET_API_AS("get") int64_t get() const;
    /// Replace the value.
    YEET_API_AS("set:") void set(int64_t v);
    /// Add `n` (negative to subtract) atomically; returns the NEW value. Raises if the result does not fit in an Int (the value is left as it was).
    YEET_API_AS("add:") int64_t add(int64_t n);
    /// The quota primitive: if the value is at least `n`, subtract `n` and return true; otherwise leave it and return false — atomically, so of many lanes racing for the last slots exactly the right number succeed. Raises if `n` is negative (use add: to add).
    YEET_API_AS("tryTake:") bool tryTake(int64_t n);
    // (No unary `tryTake`: the platform keys selectors by name without arity, so `tryTake`
    // and `tryTake:` would collide in the routing registry. `[c tryTake:1]` is the spelling.)
    // [c update:@(Int)n do:{ return …; }] — atomic read-modify-write: the body receives the
    // current value and returns the new one, under the cell's lock on the caller's thread;
    // returns the new value. Lowered from the `update:do:` sugar (a std::function closure).
    int64_t update(const ::std::function<int64_t(int64_t)>& body);
private:
    ::std::shared_ptr<BrokerCounterState> _s;
    friend class Broker;
};

/// A Broker-owned Bool cell: a flag, or a one-winner claim via compareAndSet:to:.
class BrokerFlag {
public:
    BrokerFlag() = default;
    explicit BrokerFlag(::std::shared_ptr<BrokerFlagState> s) : _s(::std::move(s)) {}
    /// The current value (a copy, read under the cell's lock) — the sanctioned cross-lane read.
    YEET_API_AS("get") bool get() const;
    /// Replace the value.
    YEET_API_AS("set:") void set(bool v);
    /// If the value equals `expected`, set it to `v` and return true; else return false — atomically. `[f compareAndSet:false to:true]` is a claim exactly one of many racing lanes wins.
    YEET_API_AS("compareAndSet:to:") bool compareAndSet(bool expected, bool v);
    /// Invert the value atomically; returns the NEW value.
    YEET_API_AS("toggle") bool toggle();
private:
    ::std::shared_ptr<BrokerFlagState> _s;
    friend class Broker;
};

/// A Broker-owned String cell: a state name, atomically read and transitioned. (Named BrokerStatus, not Label: Label is the UI widget.)
class BrokerStatus {
public:
    BrokerStatus() = default;
    explicit BrokerStatus(::std::shared_ptr<BrokerStatusState> s) : _s(::std::move(s)) {}
    /// The current value (a copy, read under the cell's lock) — the sanctioned cross-lane read.
    YEET_API_AS("get") ::std::string get() const;
    /// Replace the value.
    YEET_API_AS("set:") void set(const ::std::string& v);
    /// If the value equals `expected`, set it to `v` and return true; else return false — atomically: a guarded state transition (`[phase compareAndSet:"idle" to:"running"]`).
    YEET_API_AS("compareAndSet:to:") bool compareAndSet(const ::std::string& expected, const ::std::string& v);
    // [st update:@(String)s do:{ return …; }] — atomic read-modify-write, as BrokerCounter::update.
    ::std::string update(const ::std::function<::std::string(::std::string)>& body);
private:
    ::std::shared_ptr<BrokerStatusState> _s;
    friend class Broker;
};

/// @lane service
class Broker {
public:
    // [Broker init] — a Broker with the DEFAULT fault policy: a throwing handler
    // is log-and-continue, exactly like the raw bus (guardrails are opt-in, §1g).
    Broker();
    // [Broker initWithErrorHandler:@(BrokerFault)f do:{…}] — a Broker whose
    // subordinate dispatch routes a throwing handler to `onFault` (on the Broker's
    // lane) instead of the global log-and-continue (§9.5). Supplied at construction
    // so it honours one-closure-per-statement (no second closure on subscribe);
    // lowered from the `initWithErrorHandler:` sugar (a std::function closure, like
    // EventHandler's initWithClosure:do:).
    explicit Broker(::std::function<void(BrokerFault)> onFault);

    // [b subscribe:"topic" closureHandler:@(ControlBusPacket)m do:{…}] — subscribe a
    // handler to `topic` WITHIN THIS BROKER'S own topic space (§9.9). The subscription
    // gets its own BOUNDED mailbox (: capacity + overflow policy copied from the
    // Broker's defaults at this moment), drained in order on the Broker's lane. Returns
    // an owning Subscription (which owns the mailbox); the Broker keeps only a WEAK
    // reference, pruned lazily on publish, mirroring the bus's subscriber-owned model.
    // The closure lowers to a ClosurePacketHandler via the `subscribe:closureHandler:`
    // sugar, so `self` in the body is the Subscription (`[self deactivate]` works).
    Subscription subscribe(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler);

    // [b publish:"topic" payload:"…"] — publish to THIS BROKER'S subscribers only
    // (§9.9): an exact-topic fan-out over the Broker's own registry. Each message is
    // ENQUEUED into the subscriber's bounded mailbox (applying its overflow policy when
    // full) and one drain is scheduled onto the Broker's lane — the same enqueue-then-
    // drain shape as the bus's background path, so the lane's pump delivers it in order.
    // (refines Phase 1's inline-when-on-lane shortcut: delivery is always via the
    // mailbox, which is what makes it boundable and consistent across publishers.) It never
    // reaches another Broker or the global bus.
    /// Publish a payload on a topic to THIS Broker's subscribers only — never another Broker's, nor the global bus. Each message is queued into the subscriber's bounded mailbox (applying its overflow policy when full) and delivered in order on the Broker's lane.
    YEET_API_AS("publish:payload:") void publish(const ::std::string& topic, const ::std::string& payload);

    // ---- Mailbox defaults — applied to subscriptions made AFTER the call ----
    /// Set the bounded-mailbox capacity (messages) for subscriptions made after this call. Default 2048 ("low thousands", §9.6). 0 makes them unbounded, like the raw bus. Clamped to at least 0.
    YEET_API_AS("setMailboxCapacity:") void setMailboxCapacity(int64_t n);
    /// The mailbox capacity new subscriptions will get.
    YEET_API_AS("mailboxCapacity") int64_t mailboxCapacity() const;
    /// Set the overflow policy for subscriptions made after this call (default: DropNewest, §9.6).
    YEET_API_AS("setOverflow:") void setOverflow(BrokerOverflow policy);
    /// The overflow policy new subscriptions will get.
    YEET_API_AS("overflow") BrokerOverflow overflow() const;

    // The ratified default bound: "low thousands per subscription" (§9.6).
    static constexpr ::std::size_t kDefaultMailboxCapacity = 2048;

    // ---- Per-subscription fault override ----
    // [b onError:s handler:@(BrokerFault)f do:{…}] — route the faults of ONE of this Broker's
    // subscriptions to `handler` instead of the Broker's construction-time handler: a throwing
    // packet handler (raised from the drain, on the Broker's lane) and the mailbox's own faults
    // (a Disconnect shed, or Block's same-lane drop, raised on the publisher's thread). A Broker
    // verb, not a Subscription one: every fault-routing word stays on
    // the Broker, and it keeps the raw bus bare — a subscription that is not this Broker's (a
    // raw-bus subscription, another Broker's, or a default Subscription) is refused with a
    // ::Yeet::Core::Exception, never silently ignored. Replaces any earlier override for `s`.
    // Its own statement, so one-closure-per-statement holds; lowered from the `onError:handler:`
    // sugar (a std::function closure, like initWithErrorHandler:). A handler that itself throws
    // is log-and-continue: a fault never escapes onto the lane or into the publisher.
    void onError(const Subscription& s, ::std::function<void(BrokerFault)> handler);
    // The closure-object form (closures-as-objects; what the `onError:handler:`
    // sugar lowers to): the handler's `self` is `s`. Installs the same override, through
    // the object, and gives it its weak back-reference. A distinct name, not an overload:
    // `onError(s, nullptr)` (clear) must stay unambiguous for C++ callers.
    void onErrorHandler(const Subscription& s, ::std::shared_ptr<ClosureFaultHandler> handler);

    // ---- Cells: named, Broker-owned coordination values ----
    // First ask by a name creates the cell with `initial`; every later ask by that name returns
    // the SAME cell (initial ignored) — the cross-lane rendezvous. A name already held by a cell
    // of another kind throws a Yeet Exception.
    /// The Broker's Int cell named `name`, created with `initial` on first ask; later asks return the same cell (initial ignored). Throws if `name` is a cell of another kind.
    YEET_API_AS("counter:initial:") BrokerCounter counter(const ::std::string& name, int64_t initial);
    /// The Broker's Bool cell named `name`, created with `initial` on first ask; later asks return the same cell (initial ignored). Throws if `name` is a cell of another kind.
    YEET_API_AS("flag:initial:") BrokerFlag flag(const ::std::string& name, bool initial);
    /// The Broker's String cell named `name`, created with `initial` on first ask; later asks return the same cell (initial ignored). Throws if `name` is a cell of another kind.
    YEET_API_AS("status:initial:") BrokerStatus status(const ::std::string& name, const ::std::string& initial);

    // ---- What a Coordinator borrows from its Broker ----
    // Unmarked C++ accessors — no Yeet surface, no manifest change. `[Coordinator on:broker]`
    // captures both at construction: the Broker's lane (pointer-stable, process-lifetime) is
    // where the group's continuation is delivered, and routeFault is how a unit's exception is
    // reported. A Broker dropped mid-group changes nothing (the lane outlives it; the routing
    // is captured by value).
    ::Yeet::Core::rt::Lane* lane() const { return _lane; }
    // entries (live or not) plus topics in this Broker's
    // subscriber registry. For tests and diagnostics.
    ::std::size_t registryEntries() const;
    // Route one fault to this Broker's construction-time handler, if any — the Broker-level
    // half of route_broker_fault (there is no subscription here to carry an override).
    // noexcept: a throwing handler is log-and-continue, as it is for a packet handler's
    // fault; nothing escapes onto a pool thread. Silent when the Broker has no handler
    // (the fault is already recorded in the unit's InvocationResult).
    void routeFault(BrokerFault fault) noexcept;

private:
    // Append one message to a mailbox, applying its overflow policy when full. Returns true
    // when the caller must schedule a drain (the mailbox was idle). Takes only the queue
    // mutex, never the Broker mutex (the same discipline as the bus's post_to_serial).
    bool enqueue(const ::std::shared_ptr<SerialQueue>& q, const ::std::string& topic,
                 const ::std::shared_ptr<const ::std::string>& payload);

    // The Broker's OWN registry (§9.9 encapsulation): topic -> its subscribers' mailboxes,
    // each a WEAK ref (the subscriber's Subscription owns the strong one; expired weaks are
    // pruned on publish, exactly as the bus prunes its own `_async`). Mutable: the const
    // default-getters read under it.
    mutable ::std::mutex _mutex;
    ::std::unordered_map<::std::string, ::std::vector<::std::weak_ptr<SerialQueue>>> _subs;
    // as on the bus, a sweep of entries whose subscriber is gone,
    // counted per subscribe (a Subscription's deactivate does not reach this map). Under _mutex.
    ::std::size_t _adds_since_sweep = 0;
    ::std::size_t _sweep_at = 256;
    // Mailbox defaults for subsequent subscriptions (read/written under _mutex).
    ::std::size_t _capacity = kDefaultMailboxCapacity;
    BrokerOverflow _policy = BrokerOverflow::DropNewest;
    // The construction-time fault handler (§9.5); null -> global log-and-continue.
    ::std::function<void(BrokerFault)> _on_fault;
    // The cell registry (§4 rule 3): name -> one cell, tagged by kind. Under _mutex. Entries
    // hold the cells' states strongly; handles share them and outlive the Broker if they must.
    struct CellEntry {
        ::std::shared_ptr<BrokerCounterState> counter;
        ::std::shared_ptr<BrokerFlagState>    flag;
        ::std::shared_ptr<BrokerStatusState>  status;
        const char* kind() const { return counter ? "BrokerCounter" : flag ? "BrokerFlag" : "BrokerStatus"; }
    };
    ::std::unordered_map<::std::string, CellEntry> _cells;
    // The lane this Broker owns its dispatch onto (§9.1): a worker lane when the
    // reactor-per-core host has raised the lane count, else the main lane (logical
    // ownership at the dark default). Pointer-stable (the LaneRegistry guarantee).
    ::Yeet::Core::rt::Lane* _lane;
};


}  // namespace Yeet::Foundation::ControlBus

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#undef YEET_LANE_CLOSURE
#undef YEET_CLOSURE_OWNER
