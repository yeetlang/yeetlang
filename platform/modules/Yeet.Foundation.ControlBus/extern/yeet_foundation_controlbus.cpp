// yeet_foundation_controlbus.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_controlbus.h"

#include <algorithm>
#include <chrono>

namespace Yeet::Foundation::ControlBus {

void ClosurePacketHandler::handlePacket(ControlBusPacket packet) {
    if (_fn) _fn(::std::move(packet));
}

// The pool is created lazily on the first background subscription; this flag lets
// shutdown() avoid spinning one up just to tear it down when no async subs exist.
namespace {
::std::atomic<bool> g_pool_started{false};
// True once the WorkerPool singleton has actually been constructed (threads
// spawned). Distinct from g_pool_started (a background subscription exists): the
// getter workerCount() uses it to answer without forcing the pool to spawn.
::std::atomic<bool> g_pool_constructed{false};
// Desired background worker count: 0 = auto (the machine's core count). Set by
// [ControlBus setWorkers:], read when the pool is (re)spawned (L0.9). The former
// hardcoded cap of 4 is gone: an 8-core box now gets 8 by default.
::std::atomic<unsigned> g_desired_workers{0};
unsigned compute_workers() {
    unsigned d = g_desired_workers.load();
    if (d > 0) return d;
    unsigned n = ::std::thread::hardware_concurrency();
    return n == 0 ? 2 : n;   // hardware_concurrency() unknown -> a sensible 2
}
}  // namespace

// ---- WorkerPool ----

WorkerPool& WorkerPool::instance() {
    static WorkerPool pool;
    return pool;
}

WorkerPool::WorkerPool() {
    // Size from the configured worker count (default: the machine's core count).
    // L0.9: the old min(hc, 4) cap throttled servers to 4 workers on any box; the
    // pool is the blocking-offload lane, and its width is now [ControlBus setWorkers:]
    // (default = core count), not a constant.
    _n = compute_workers();
    g_pool_constructed.store(true);
    ::std::lock_guard<::std::mutex> lk(_m);
    spawn_locked();
}

WorkerPool::~WorkerPool() {
    shutdown();
}

void WorkerPool::spawn_locked() {
    unsigned started = 0;
    ::std::string why;
    for (unsigned i = 0; i < _n; ++i) {
        // counted HERE, not at the top of worker_loop: a thread the OS has not scheduled yet is
        // still a worker that will run a queued task — shutdown's "every worker has left" must
        // wait for it, or it joins a thread that then parks on a call into the joiner's lane
        //
        _live.fetch_add(1, ::std::memory_order_acq_rel);
        // the system can refuse a thread (a process limit, such as
        // the one [Sandbox limitProcesses:] sets or a container's, or a huge setWorkers:).
        // std::thread reports that with std::system_error, which used to leave here as a
        // native exception with _live already counted for a thread that never started.
        // Now the pool runs with the threads it got (workerCount reports that number), and
        // only when it got none is that an error, a Yeet one.
        try {
            _threads.emplace_back([this]{ worker_loop(); });
            ++started;
        } catch (const ::std::system_error& e) {
            _live.fetch_sub(1, ::std::memory_order_acq_rel);
            why = e.what();
            break;
        }
    }
    if (started == 0 && _n > 0) {
        _state = State::Stopped;
        throw ::Yeet::Core::Exception("ControlBus: cannot start a worker thread (" + why + ")");
    }
    _n = started;
}

void WorkerPool::worker_loop() {
    // _live was counted at spawn (see spawn_locked); leaving the loop is what uncounts it
    struct Leave { ::std::atomic<unsigned>& c; ~Leave() { c.fetch_sub(1, ::std::memory_order_acq_rel); } } leave{_live};
    for (;;) {
        ::std::function<void()> task;
        {
            ::std::unique_lock<::std::mutex> lk(_m);
            _cv.wait(lk, [&]{ return _state != State::Running || !_tasks.empty(); });
            if (_state != State::Running && _tasks.empty()) return;
            task = ::std::move(_tasks.front());
            _tasks.pop();
        }
        // B-4: an exception leaving a job would leave the thread and end the process
        // (std::terminate). Subscriber deliveries catch their own; a job submitted through
        // offload() had only its submitter's word for it.
        try { task(); }
        catch (...) { ::Yeet::Core::rt::report_dispatch_exception("ControlBus worker job"); }
    }
}

bool WorkerPool::submit(::std::function<void()> task) {
    {
        ::std::lock_guard<::std::mutex> lk(_m);
        if (_state != State::Running) return false;   // shut down: dropped, never revived
        _tasks.push(::std::move(task));
    }
    _cv.notify_one();
    return true;
}

void WorkerPool::shutdown() {
    ::std::vector<::std::thread> joining;
    {
        ::std::lock_guard<::std::mutex> lk(_m);
        if (_state != State::Running) return;   // already draining or stopped
        _state = State::Draining;
        joining.swap(_threads);                 // taken under the lock: restart() sees none
    }
    _cv.notify_all();
    // a worker may be PARKED on a synchronous call to this very
    // thread's lane (main, usually) when shutdown is called: joining it blind would deadlock.
    // So keep serving the caller's lane until every worker has left its loop (_live counts
    // them), then join — rt::yeet_join_lane_thread. A handler may call
    // [ControlBus shutdown] from a pool thread; a thread can't join itself, so the helper lets
    // that one go instead — it leaves worker_loop as soon as the handler returns.
    unsigned self_count = 0;
    for (auto& t : joining) if (t.get_id() == ::std::this_thread::get_id()) ++self_count;
    for (auto& t : joining) {
        ::Yeet::Core::rt::yeet_join_lane_thread(t, [&] {
            return _live.load(::std::memory_order_acquire) <= self_count;
        });
    }
    ::std::lock_guard<::std::mutex> lk(_m);
    _state = State::Stopped;
}

bool WorkerPool::restart() {
    ::std::lock_guard<::std::mutex> lk(_m);
    if (_state == State::Running) return true;    // nothing to do
    if (_state == State::Draining) return false;  // a shutdown() is still joining its workers
    _n = compute_workers();   // pick up any [ControlBus setWorkers:] since the last spawn
    _state = State::Running;
    spawn_locked();
    return true;
}

unsigned WorkerPool::size() {
    ::std::lock_guard<::std::mutex> lk(_m);
    return _n;
}

// ---- Serial-queue drain / post (background lane) ----

// Runs on a pool thread: process this queue's pending messages in order, calling
// the handler outside the lock. Only one drain task per queue is ever scheduled at
// a time, so delivery is strictly serial. A strong ref is held for the duration,
// so the queue survives an owner drop until the drain finishes.
static void drain_serial(::std::weak_ptr<SerialQueue> wq) {
    auto q = wq.lock();
    if (!q) return;
    for (;;) {
        PendingDelivery item;
        ::std::shared_ptr<PacketHandler> h;
        {
            ::std::lock_guard<::std::mutex> lk(q->m);
            if (q->closed.load() || q->pending.empty()) {
                q->scheduled = false;   // a later post_to_serial() will reschedule
                return;
            }
            item = ::std::move(q->pending.front());
            q->pending.pop_front();
            h = q->handler;   // a strong ref for the call: deactivate() mid-delivery can't free it under us
        }
        if (h) {
            // A.5 / L1.1: a throwing handler on a pool thread would otherwise escape
            // worker_loop and std::terminate the process. Catch, log, keep draining.
            // (B1) Materialize the Yeet-facing packet from the shared payload buffer only here,
            // at delivery — one payload copy per delivered message, none for a message dropped first.
            try {
                h->handlePacket(ControlBusPacket{item.topic,
                                                 item.payload ? *item.payload : ::std::string{}});
            }
            catch (...) { ::Yeet::Core::rt::report_dispatch_exception("ControlBus background handler"); }
        }
    }
}

// Append a message to a serial queue and schedule a drain on the pool if one is
// not already in flight.
static void post_to_serial(const ::std::shared_ptr<SerialQueue>& q,
                           const ::std::string& topic,
                           const ::std::shared_ptr<const ::std::string>& payload) {
    bool need_schedule = false;
    {
        ::std::lock_guard<::std::mutex> lk(q->m);
        if (q->closed.load()) return;
        q->pending.push_back(PendingDelivery{topic, payload});
        if (!q->scheduled) { q->scheduled = true; need_schedule = true; }
    }
    if (need_schedule) {
        ::std::weak_ptr<SerialQueue> wq = q;
        if (!WorkerPool::instance().submit([wq]{ drain_serial(wq); })) {
            // The pool is shut down: the drain was dropped, so the message is
            // too — and `scheduled` must come back down, or this queue would
            // wait forever for a drain that never ran, even after a restart().
            ::std::lock_guard<::std::mutex> lk(q->m);
            q->pending.clear();
            q->scheduled = false;
        }
    }
}

// ---- ControlBusImpl ----

// drop the entries whose subscriber is gone and the topics left
// with none; returns how many live entries remain.
namespace {
template <class Map, class Alive>
::std::size_t sweep_topic_map(Map& map, Alive alive) {
    ::std::size_t live = 0;
    for (auto it = map.begin(); it != map.end();) {
        auto& vec = it->second;
        vec.erase(::std::remove_if(vec.begin(), vec.end(), [&](const auto& e) { return !alive(e); }), vec.end());
        live += vec.size();
        if (vec.empty()) it = map.erase(it); else ++it;
    }
    return live;
}
}  // namespace

void ControlBusImpl::sweep_if_due_locked() {
    if (++_adds_since_sweep < _sweep_at) return;
    ::std::size_t live = 0;
    live += sweep_topic_map(_subs,      [](const ::std::weak_ptr<PacketHandler>& w) { return !w.expired(); });
    live += sweep_topic_map(_async,     [](const ::std::weak_ptr<SerialQueue>& w)   { return !w.expired(); });
    live += sweep_topic_map(_lane_subs, [](const LaneSub& ls)                       { return !ls.handler.expired(); });
    _adds_since_sweep = 0;
    _sweep_at = ::std::max<::std::size_t>(256, 2 * live);
}

ControlBusImpl& ControlBusImpl::instance() {
    static ControlBusImpl bus;
    return bus;
}

void ControlBusImpl::subscribe(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler) {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    sweep_if_due_locked();
    _subs[topic].push_back(handler);
}

// A closure-form handler learns which subscription it belongs to once the
// SubscriptionState exists (closures-as-objects Phase 1): the back-reference is
// weak, so the state (which owns the handler strongly) is not kept alive by it.
static void bind_handler_state(const ::std::shared_ptr<PacketHandler>& handler,
                               const ::std::shared_ptr<SubscriptionState>& state) {
    if (auto* ch = dynamic_cast<ClosurePacketHandler*>(handler.get())) ch->_state = state;
}

Subscription ControlBusImpl::subscribeMain(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler) {
    // Bind the handler's back-reference to its state BEFORE the bus can deliver to
    // it (L0.8). The registry push below is what makes the handler reachable by a
    // concurrent publish; if it ran first, a delivery in the gap would read an
    // unbound `_state` (so `[self deactivate]` would no-op) and race the write
    // bind_handler_state makes. Building + binding the state first closes that gap.
    auto state = ::std::make_shared<SubscriptionState>(topic, handler);
    bind_handler_state(handler, state);
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        sweep_if_due_locked();
        _subs[topic].push_back(handler);   // bus keeps only a weak reference
    }
    // The SubscriptionState owns the strong handler ref; the subscriber owns the
    // Subscription. Dropping the last Subscription copy tears the subscription down.
    return Subscription(::std::move(state));
}

Subscription ControlBusImpl::subscribeBackground(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler) {
    // C1.3 loop-aware: when worker lanes exist, home this subscription to a worker lane
    // (round-robin at subscribe time) and deliver on it — the handler then runs on that
    // lane's own thread, a serial context that may own serialized state homed there
    // (created-on, C1.1). At the dark default (no worker lanes) fall through to the
    // SerialQueue pool path below, byte-identical to pre-C1.3 (R4).
    {
        auto& reg = ::Yeet::Core::rt::LaneRegistry::instance();
        const ::std::size_t n = reg.count();
        if (n > 1) {
            const ::std::size_t worker = 1 + (_rr.fetch_add(1, ::std::memory_order_relaxed) % (n - 1));
            ::Yeet::Core::rt::Lane* home = &reg.at(worker);
            auto state = ::std::make_shared<SubscriptionState>(topic, handler, home);
            bind_handler_state(handler, state);   // closure `self`/active works before delivery (L0.8)
            {
                ::std::lock_guard<::std::mutex> lock(_mutex);
                sweep_if_due_locked();
                _lane_subs[topic].push_back(LaneSub{handler, home});   // bus keeps only a weak ref
            }
            return Subscription(::std::move(state));
        }
    }
    auto q = ::std::make_shared<SerialQueue>();
    q->handler = handler;
    g_pool_started.store(true);
    // Bind the handler's back-reference before the queue is reachable by a publish
    // (L0.8): the registry push below is what exposes this queue to post_to_serial,
    // so binding first means any delivery already sees a bound `_state`.
    // The SubscriptionState owns the serial queue (and thereby the handler); the
    // subscriber owns the Subscription. Dropping it closes the queue.
    auto state = ::std::make_shared<SubscriptionState>(topic, q);
    bind_handler_state(handler, state);
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        sweep_if_due_locked();
        _async[topic].push_back(q);   // bus keeps only a weak reference
    }
    return Subscription(::std::move(state));
}

Subscription ControlBusImpl::subscribeBackground(const ::std::string& topic, ::std::function<void(ControlBusPacket)> fn) {
    return subscribeBackground(topic, ::std::make_shared<ClosurePacketHandler>(::std::move(fn)));
}

Subscription ClosurePacketHandler::subscription() const {
    return Subscription(_state.lock());   // expired -> a default Subscription: inactive, deactivate is a no-op
}

Subscription ClosureFaultHandler::subscription() const {
    return Subscription(_state.lock());   // as above: the override's owner, or a default once it is gone
}

void ControlBusImpl::unsubscribe(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler) {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    _unsub_gen.fetch_add(1, ::std::memory_order_acq_rel);   // B-7: an in-progress inline dispatch re-checks
    auto it = _subs.find(topic);
    if (it != _subs.end()) {
        auto& vec = it->second;
        vec.erase(::std::remove_if(vec.begin(), vec.end(),
            [&](const ::std::weak_ptr<PacketHandler>& w) {
                auto s = w.lock();
                return !s || s == handler;
            }), vec.end());
        if (vec.empty()) _subs.erase(it);   // B-6: a topic with no subscriber keeps no entry
    }
    // The bus holds only weak references now; the subscriber's Subscription owns the
    // strong ref, so there is nothing else to release here.
}

void ControlBusImpl::unsubscribeLane(const ::std::string& topic, const ::std::shared_ptr<PacketHandler>& handler) {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    auto it = _lane_subs.find(topic);
    if (it == _lane_subs.end()) return;
    auto& vec = it->second;
    vec.erase(::std::remove_if(vec.begin(), vec.end(),
        [&](const LaneSub& ls) {
            auto s = ls.handler.lock();
            return !s || s == handler;
        }), vec.end());
    if (vec.empty()) _lane_subs.erase(it);
}

void ControlBusImpl::closeSerialQueue(const ::std::string& topic, const ::std::shared_ptr<SerialQueue>& q) {
    // Stop further scheduling first (any in-flight drain will see this and stop).
    { ::std::lock_guard<::std::mutex> lk(q->m); q->closed.store(true); }
    // A publisher may be waiting on this mailbox for room under
    // BrokerOverflow::Block; closing is the other way its wait ends, so wake it (its
    // predicate sees `closed` and it drops the message). No-op for bus queues: no waiters.
    q->space.notify_all();
    // Then drop the weak handle from the registry. Taken separately (not nested)
    // so this never holds the bus mutex and a queue mutex at the same time.
    ::std::lock_guard<::std::mutex> lock(_mutex);
    auto it = _async.find(topic);
    if (it != _async.end()) {
        auto& vec = it->second;
        vec.erase(::std::remove_if(vec.begin(), vec.end(),
            [&](const ::std::weak_ptr<SerialQueue>& w) {
                auto s = w.lock();
                return !s || s == q;
            }), vec.end());
        if (vec.empty()) _async.erase(it);
    }
}

// ---- SubscriptionState teardown ----

void SubscriptionState::teardown() {
    auto& bus = ControlBusImpl::instance();
    if (handler && home_lane) bus.unsubscribeLane(topic, handler);   // C1.3 worker-lane-homed async
    else if (handler)         bus.unsubscribe(topic, handler);       // sync lane
    if (queue)                bus.closeSerialQueue(topic, queue);    // pool (dark) async
}

SubscriptionState::~SubscriptionState() {
    if (active.exchange(false)) teardown();
}

void SubscriptionState::deactivate() {
    if (active.exchange(false)) {
        teardown();
        handler.reset();   // free the closure/captures now
        queue.reset();
    }
}

// ---- publish ----

// the first `limit` bytes of a payload for the event log, cut back
// to a character boundary when the payload is UTF-8 there (recentLog: returns Strings; a
// cut inside a character would hand back half of one). At most 3 bytes shorter than asked.
namespace {
::std::size_t log_cut(const ::std::string& payload, int64_t limit) {
    if (limit < 0) limit = 0;
    if (static_cast<::std::uint64_t>(limit) >= payload.size()) return payload.size();
    ::std::size_t cut = static_cast<::std::size_t>(limit);
    for (int back = 0; back < 3 && cut > 0 && (static_cast<unsigned char>(payload[cut]) & 0xC0) == 0x80; ++back) --cut;
    return cut;
}
::std::string log_prefix(const ::std::string& payload, int64_t limit) {
    return payload.substr(0, log_cut(payload, limit));
}
}  // namespace

void ControlBusImpl::setLogPayloadLimit(int64_t bytes) {
    if (bytes < 0)
        throw ::Yeet::Core::Exception("ControlBus setLogPayloadLimit: the limit is negative (" + ::std::to_string(bytes) + ")");
    ::std::lock_guard<::std::mutex> lock(_mutex);
    if (bytes < _log_payload_limit) {
        for (auto& e : _log) {
            if (static_cast<::std::uint64_t>(bytes) >= e.payload.size()) continue;
            e.payload.resize(log_cut(e.payload, bytes));
            e.payload.shrink_to_fit();
        }
    }
    _log_payload_limit = bytes;
}

int64_t ControlBusImpl::logPayloadLimit() {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    return _log_payload_limit;
}

void ControlBusImpl::publish(const ::std::string& topic, const ::std::string& payload) {
    // BROKER-design §9.4: a publish from inside a Broker cell's update:do: body is a send
    // under the cell's lock (sync subscribers on this lane would even run inline) -> throw.
    ::Yeet::Core::rt::guard_no_cell_lock("a ControlBus publish");
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        // B-10: at most the limit's worth of the payload is copied (and held)
        _log.push_back({_seq++, topic, log_prefix(payload, _log_payload_limit), static_cast<int64_t>(payload.size())});
        // Bound the event log to its last 500 entries. `_log` is a std::deque, so this trim
        // is O(1) per publish (pop_front) under the bus mutex; it was an O(n) std::vector
        // front-erase (a ~500-element memmove on every publish once the cap was reached).
        while (_log.size() > 500) _log.pop_front();
    }

    // (B1 zero-copy fan-out) One refcounted immutable copy of the payload, shared by every
    // QUEUED subscriber of this publish: the queued main-lane, serial-queue and lane paths below
    // capture THIS shared_ptr (a refcount bump) instead of copying the payload per subscriber, and
    // each delivery materializes its own ControlBusPacket from it only when it actually runs. The
    // synchronous inline path keeps using `payload` directly (it delivers in-line, nothing is queued).
    //
    // Built lazily on first queued/off-lane use (shared_payload below): a publish delivered only
    // inline on the main lane — or with no subscriber at all — never allocates or copies it, since
    // the inline path reads `payload` directly. Every queued path still shares the ONE buffer.
    ::std::shared_ptr<const ::std::string> _payload;
    auto shared_payload = [&]() -> const ::std::shared_ptr<const ::std::string>& {
        if (!_payload) _payload = ::std::make_shared<const ::std::string>(payload);
        return _payload;
    };

    // Synchronous (main) lane: exact-topic subscribers AND "*" wildcard subscribers.
    // Collect live handlers under the lock (pruning expired weaks), then dispatch
    // with the lock released so a handler that tears down a subscription can take
    // the mutex without deadlocking.
    ::std::vector<::std::shared_ptr<PacketHandler>> live;
    ::std::uint64_t gen_at_collect = 0;
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        gen_at_collect = _unsub_gen.load(::std::memory_order_acquire);
        auto collect = [&](const ::std::string& key) {
            auto it = _subs.find(key);
            if (it == _subs.end()) return;
            ::std::vector<::std::weak_ptr<PacketHandler>> survivors;
            for (auto& w : it->second) {
                if (auto s = w.lock()) { live.push_back(s); survivors.push_back(w); }
            }
            it->second = ::std::move(survivors);
        };
        collect(topic);
        if (topic != "*") collect("*");
    }
    // On the main thread, call handlers directly; on a background thread, marshal
    // them onto the main thread via the UI post hook to avoid render-loop races.
    auto still_subscribed = [&](const ::std::shared_ptr<PacketHandler>& h) {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        for (const char* key : {topic.c_str(), "*"}) {
            auto it = _subs.find(key);
            if (it == _subs.end()) continue;
            for (auto& w : it->second) if (w.lock() == h) return true;
        }
        return false;
    };
    auto& _main_lane = ::Yeet::Core::rt::LaneRegistry::instance().main();
    if (_main_lane.is_current()) {
        for (auto& h : live) {
            // the queued paths below skip a subscription that ended
            // after the publish collected it; this inline path did not, so a handler ran once
            // more after an earlier handler of the same publish had ended its subscription.
            // Only when something was unsubscribed since the collect (the counter moved) is
            // the handler looked up again.
            if (_unsub_gen.load(::std::memory_order_acquire) != gen_at_collect && !still_subscribed(h)) continue;
            // A.5 / L1.1: one bad sync handler must not kill the publisher.
            try { h->handlePacket(ControlBusPacket{topic, payload}); }
            catch (...) { ::Yeet::Core::rt::report_dispatch_exception("ControlBus handler"); }
        }
    } else {
        // Off the main thread: marshal each delivery onto the main lane's mailbox so
        // a sync subscriber always runs on the main thread (A.2 / L0.2), never on the
        // publishing pool thread. Whoever pumps the main thread drains it: the window
        // run loop, the headless run, or the generated main at exit. (Continuous
        // delivery in a loop-driven headless program still needs the loop wired to
        // drain the lane — the remaining non-windowed A.2 piece.)
        for (auto& h : live) {
            _main_lane.post([h, topic, p = shared_payload()]() {
                // A.6 / L1.5: consult `active` at delivery. A subscription deactivated
                // between publish and this queued delivery is skipped — matching the
                // background lane (which drops via `closed`). Closure handlers carry
                // their Subscription; a raw object handler has owner lifetime, no check.
                if (auto* ch = dynamic_cast<ClosurePacketHandler*>(h.get()))
                    if (!ch->subscription().active()) return;
                try { h->handlePacket(ControlBusPacket{topic, *p}); }
                catch (...) { ::Yeet::Core::rt::report_dispatch_exception("ControlBus handler"); }
            });
        }
    }

    // Background lane: serial queues on the exact topic AND "*". Collect strong refs
    // under the lock, release it, then append + schedule (post_to_serial takes only
    // the queue mutex + the pool mutex — never the bus mutex).
    ::std::vector<::std::shared_ptr<SerialQueue>> queues;
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        auto collect = [&](const ::std::string& key) {
            auto it = _async.find(key);
            if (it == _async.end()) return;
            ::std::vector<::std::weak_ptr<SerialQueue>> survivors;
            for (auto& w : it->second) {
                if (auto s = w.lock()) { queues.push_back(s); survivors.push_back(w); }
            }
            it->second = ::std::move(survivors);
        };
        collect(topic);
        if (topic != "*") collect("*");
    }
    for (auto& q : queues) post_to_serial(q, topic, shared_payload());

    // C1.3 loop-aware lane-homed async subscribers: deliver on each subscriber's home
    // worker lane. Collect live entries under the lock (pruning expired), release it, then
    // run inline when published from the home lane, else post to that lane's mailbox — its
    // reactor thread drains it on the lane's own thread. Empty (a no-op) at the dark
    // default, where no subscription is ever lane-homed (R4).
    ::std::vector<LaneSub> lane_targets;
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        auto collect = [&](const ::std::string& key) {
            auto it = _lane_subs.find(key);
            if (it == _lane_subs.end()) return;
            ::std::vector<LaneSub> survivors;
            for (auto& ls : it->second) {
                if (ls.handler.lock()) { lane_targets.push_back(ls); survivors.push_back(ls); }
            }
            it->second = ::std::move(survivors);
        };
        collect(topic);
        if (topic != "*") collect("*");
    }
    for (auto& ls : lane_targets) {
        auto h = ls.handler.lock();
        if (!h) continue;
        ::Yeet::Core::rt::Lane* home = ls.home;
        auto deliver = [h, topic, p = shared_payload()]() {
            // A.6 / L1.5: skip a subscription deactivated between publish and delivery
            // (closure handlers carry their Subscription; a raw object handler has owner
            // lifetime, no check) — matching the sync lane.
            if (auto* ch = dynamic_cast<ClosurePacketHandler*>(h.get()))
                if (!ch->subscription().active()) return;
            // A.5 / L1.1: one bad handler must not escape the lane's drain.
            try { h->handlePacket(ControlBusPacket{topic, *p}); }
            catch (...) { ::Yeet::Core::rt::report_dispatch_exception("ControlBus lane handler"); }
        };
        if (home->is_current()) deliver();      // published from the home lane: inline
        else home->post(deliver);               // else queue onto the home lane's mailbox
    }
}

bool ControlBusImpl::offload(::std::function<void()> job) {
    // The worker pool is the offload lane (R7): spun up lazily on first use. Mark it
    // started so [ControlBus shutdown] joins it at teardown even when nothing ever
    // subscribed in the background. Returns false if the pool is shut down (dropped).
    g_pool_started.store(true);
    return WorkerPool::instance().submit(::std::move(job));
}

void ControlBusImpl::shutdown() {
    // Only touch the pool if a background subscription ever created it.
    if (g_pool_started.load()) {
        WorkerPool::instance().shutdown();
    }
}

void ControlBusImpl::restart() {
    // A pool that was never created needs nothing: the first background
    // subscription creates it running. One that was shut down respawns.
    if (g_pool_started.load()) {
        WorkerPool::instance().restart();
    }
}

int64_t ControlBusImpl::subscriberCount(const ::std::string& topic) {
    // only main-lane subscribers were counted, so a topic whose
    // subscribers are all background ones answered 0.
    ::std::lock_guard<::std::mutex> lock(_mutex);
    int64_t n = 0;
    if (auto it = _subs.find(topic); it != _subs.end())
        for (auto& w : it->second) if (!w.expired()) ++n;
    if (auto it = _async.find(topic); it != _async.end())
        for (auto& w : it->second) if (!w.expired()) ++n;
    if (auto it = _lane_subs.find(topic); it != _lane_subs.end())
        for (auto& ls : it->second) if (!ls.handler.expired()) ++n;
    return n;
}

::std::size_t ControlBusImpl::registryEntries() {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    ::std::size_t n = _subs.size() + _async.size() + _lane_subs.size();
    for (auto& kv : _subs) n += kv.second.size();
    for (auto& kv : _async) n += kv.second.size();
    for (auto& kv : _lane_subs) n += kv.second.size();
    return n;
}

::std::vector<BusEvent> ControlBusImpl::log() {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    // _log is a std::deque (O(1) trim on publish); the public return type is unchanged,
    // so recentLog: and every other caller still receive a ::std::vector<BusEvent>.
    return ::std::vector<BusEvent>(_log.begin(), _log.end());
}

int64_t ControlBusImpl::logCount() {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    // Cumulative count of events ever published (monotonic, one per publish).
    // _log is a bounded recent-view ring buffer (capped at 500) whose size
    // plateaus once full, so callers using logCount as a before/after delta need
    // the true running total, which _seq tracks (incremented once per publish).
    return _seq;
}

void ControlBus::setWorkers(int64_t n) {
    // Configure the background worker-pool width (L0.9). Clamped to >= 1; no upper
    // cap (the caller owns the trade-off). Takes effect when the pool is next
    // (re)spawned: call it before the first background subscription to size the
    // pool from the start, or follow it with [ControlBus restart] to resize a
    // pool that is already running.
    if (n < 1) n = 1;
    if (n > 65536) n = 65536;   // B-5: a count past 32 bits was cut to its low bits (2^32 + 1 became 1)
    g_desired_workers.store(static_cast<unsigned>(n));
}

int64_t ControlBus::workerCount() {
    // The live pool's width once constructed; otherwise the width it WOULD spawn
    // with (so a getter never forces the pool to spawn).
    if (g_pool_constructed.load())
        return static_cast<int64_t>(WorkerPool::instance().size());
    return static_cast<int64_t>(compute_workers());
}

::std::vector<::std::string> ControlBus::recentLog(int64_t n) {
    auto full = ControlBusImpl::instance().log();
    ::std::vector<::std::string> result;
    if (n <= 0) return result;                       // B-5: (size - INT64_MIN) overflowed
    int64_t start = n >= (int64_t)full.size() ? 0 : (int64_t)full.size() - n;
    for (int64_t i = start; i < (int64_t)full.size(); ++i) {
        ::std::string line = ::std::to_string(full[i].sequence) + "|" + full[i].topic + "|" + full[i].payload;
        const int64_t cut = full[i].payloadBytes - static_cast<int64_t>(full[i].payload.size());
        if (cut > 0) line += "\xE2\x80\xA6(+" + ::std::to_string(cut) + " more bytes)";   // B-10
        result.push_back(::std::move(line));
    }
    return result;
}

// ---- Broker (: role A + encapsulated registry + construction-time fault handler;
//              bounded mailboxes + overflow policy, BROKER-design §5b / §9.6) ----

namespace {
// §9.1: a Broker owns its dispatch onto a worker lane the reactor-per-core host
// provides; at the dark default (lane count 1) that is the main lane — logical
// ownership until C1 raises the count. Round-robin across the worker lanes so
// several Brokers spread over the inventory (they may still share a lane; a lane
// is a serial context, so shared dispatch just interleaves safely).
::Yeet::Core::rt::Lane* pick_broker_lane() {
    auto& reg = ::Yeet::Core::rt::LaneRegistry::instance();
    const ::std::size_t n = reg.count();
    if (n > 1) {
        static ::std::atomic<::std::size_t> rr{0};
        const ::std::size_t worker = 1 + (rr.fetch_add(1, ::std::memory_order_relaxed) % (n - 1));
        return &reg.at(worker);
    }
    return &reg.main();
}

// Route one fault for the mailbox `q` to the handler that owns it: the subscription's
// own override ([b onError:s handler:…]) if set, else the Broker-level handler, else nobody —
// returns false so the caller applies its own default (log-and-continue for a throwing packet
// handler; silence for a mailbox fault, where droppedCount / the inactive subscription are the
// signals). The override is copied out under the queue mutex and called with it released, so a
// handler may itself call onError: or publish. A fault handler that throws is log-and-continue
// ("Broker fault handler"): a fault must never escape onto the lane or into the publisher.
bool route_broker_fault(const ::std::shared_ptr<SerialQueue>& q,
                        const ::std::function<void(BrokerFault)>& broker_handler,
                        BrokerFault fault) noexcept {
    ::std::shared_ptr<const ::std::function<void(BrokerFault)>> override_;
    {
        ::std::lock_guard<::std::mutex> lk(q->m);
        override_ = q->fault_override;
    }
    const ::std::function<void(BrokerFault)>* fn =
        (override_ && *override_) ? override_.get() : (broker_handler ? &broker_handler : nullptr);
    if (!fn) return false;
    try {
        (*fn)(::std::move(fault));
    } catch (...) {
        ::Yeet::Core::rt::report_dispatch_exception("Broker fault handler");
    }
    return true;
}

// Deliver one Broker mailbox's queued messages in order, ON THE BROKER'S LANE: the
// lane-homed twin of drain_serial (which runs on the pool). Only one drain is ever scheduled per
// mailbox (`scheduled`), so delivery is strictly serial. Each pop frees a slot, so a publisher
// waiting under BrokerOverflow::Block is woken. A throwing handler routes to the subscription's
// override, else the Broker's fault handler (§5a/§9.5), else the bus's log-and-continue. A subscription deactivated between
// publish and delivery is skipped (closure handlers carry their Subscription), as on the bus.
void drain_broker_mailbox(::std::weak_ptr<SerialQueue> wq,
                          ::std::function<void(BrokerFault)> on_fault) {
    auto q = wq.lock();
    if (!q) return;
    for (;;) {
        PendingDelivery item;
        ::std::shared_ptr<PacketHandler> h;
        {
            ::std::lock_guard<::std::mutex> lk(q->m);
            if (q->closed.load() || q->pending.empty()) {
                q->scheduled = false;   // a later enqueue will reschedule
                return;
            }
            item = ::std::move(q->pending.front());
            q->pending.pop_front();
            h = q->handler;   // a strong ref for the call: deactivate() mid-delivery can't free it under us
        }
        q->space.notify_one();   // a slot freed: wake a Block-waiting publisher
        if (!h) continue;
        // "has this subscription ended?" is asked of the queue.
        // Ending a Broker subscription — deactivate, the last Subscription dropped, a
        // Disconnect — closes its queue, so `closed` is the whole answer. This used to ask
        // the handler for a Subscription instead, and that temporary was a strong reference
        // held on THIS lane: when the owner dropped the last Subscription during that
        // instant, the subscription outlived the drop until the temporary went away. A
        // publish in the gap still reached it, and with a full mailbox and Disconnect the
        // owner's onError: handler fired for a subscription the owner had already let go.
        if (q->closed.load()) continue;
        try {
            h->handlePacket(ControlBusPacket{item.topic,
                                             item.payload ? *item.payload : ::std::string{}});
        } catch (const ::std::exception& e) {
            if (!route_broker_fault(q, on_fault, BrokerFault{item.topic, e.what()}))
                ::Yeet::Core::rt::report_dispatch_exception("Broker handler");
        } catch (...) {
            if (!route_broker_fault(q, on_fault, BrokerFault{item.topic, ::std::string("unknown")}))
                ::Yeet::Core::rt::report_dispatch_exception("Broker handler");
        }
    }
}
}  // namespace

Broker::Broker() : _on_fault(nullptr), _lane(pick_broker_lane()) {}

Broker::Broker(::std::function<void(BrokerFault)> onFault)
    : _on_fault(::std::move(onFault)), _lane(pick_broker_lane()) {}

// ---- What a Coordinator borrows ----

void Broker::routeFault(BrokerFault fault) noexcept {
    ::std::function<void(BrokerFault)> fn;
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        fn = _on_fault;
    }
    if (!fn) return;   // no Broker-level handler: the unit's result already carries the error
    try {
        fn(::std::move(fault));
    } catch (...) {
        // log-and-continue, exactly as route_broker_fault treats a throwing handler
        ::Yeet::Core::rt::report_dispatch_exception("Broker fault handler");
    }
}

// ---- Mailbox defaults (applied to subscriptions made after the call) ----

::std::size_t Broker::registryEntries() const {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    ::std::size_t n = _subs.size();
    for (auto& kv : _subs) n += kv.second.size();
    return n;
}

void Broker::setMailboxCapacity(int64_t n) {
    if (n < 0) n = 0;   // 0 = unbounded, like the raw bus
    ::std::lock_guard<::std::mutex> lock(_mutex);
    _capacity = static_cast<::std::size_t>(n);
}

int64_t Broker::mailboxCapacity() const {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    return static_cast<int64_t>(_capacity);
}

void Broker::setOverflow(BrokerOverflow policy) {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    _policy = policy;
}

BrokerOverflow Broker::overflow() const {
    ::std::lock_guard<::std::mutex> lock(_mutex);
    return _policy;
}

Subscription Broker::subscribe(const ::std::string& topic, ::std::shared_ptr<PacketHandler> handler) {
    // One bounded mailbox per subscription, sized by the Broker's defaults as of
    // now. The SubscriptionState OWNS it (the queue ctor) — exactly like a bus background
    // subscription — so dropping the Subscription closes the mailbox through the shared
    // closeSerialQueue (its global-registry scan is a harmless no-op here; the Broker's weak
    // entry expires with the state and is pruned on the next publish). Build + bind the state
    // BEFORE the mailbox is reachable by a publish (L0.8), so `self`/`active()` in a closure
    // body work from the first delivery.
    auto q = ::std::make_shared<SerialQueue>();
    q->handler = handler;
    q->broker = this;   // identity for onError:'s ownership check
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        q->capacity = _capacity;
        q->policy = _policy;
    }
    auto state = ::std::make_shared<SubscriptionState>(topic, q);
    bind_handler_state(handler, state);
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        if (++_adds_since_sweep >= _sweep_at) {   // B-6
            const ::std::size_t live = sweep_topic_map(_subs, [](const ::std::weak_ptr<SerialQueue>& w) { return !w.expired(); });
            _adds_since_sweep = 0;
            _sweep_at = ::std::max<::std::size_t>(256, 2 * live);
        }
        _subs[topic].push_back(q);   // the Broker keeps only a weak reference
    }
    return Subscription(::std::move(state));
}

bool Broker::enqueue(const ::std::shared_ptr<SerialQueue>& q, const ::std::string& topic,
                     const ::std::shared_ptr<const ::std::string>& payload) {
    ::std::unique_lock<::std::mutex> lk(q->m);
    if (q->closed.load()) return false;
    if (q->capacity > 0 && q->pending.size() >= q->capacity) {
        switch (q->policy) {
        case BrokerOverflow::DropNewest:
            // §9.6 default: shed the INCOMING message and keep the queue; never stall the publisher.
            q->dropped.fetch_add(1, ::std::memory_order_relaxed);
            return false;
        case BrokerOverflow::DropOldest:
            // Evict the OLDEST to make room, then enqueue below.
            q->pending.pop_front();
            q->dropped.fetch_add(1, ::std::memory_order_relaxed);
            break;
        case BrokerOverflow::Disconnect: {
            // B3: shed the subscription. Close the mailbox (an in-flight drain stops), count the
            // incoming + still-queued messages as dropped, mark the subscription inactive so
            // [s active] reads false, and tell the app through the fault handler (droppedCount
            // and the inactive subscription are the signals when there is none). The flag is
            // stored directly rather than via deactivate(): deactivate() resets the state's queue
            // ref, which would zero [s droppedCount] — the very signal that explains the shed.
            // Later deactivate()/destruction see `active` already false and stay no-ops; the
            // mailbox is already closed, and the members free with the state.
            q->dropped.fetch_add(1 + static_cast<int64_t>(q->pending.size()),
                                 ::std::memory_order_relaxed);
            q->pending.clear();
            q->closed.store(true);
            auto h = q->handler;
            lk.unlock();
            q->space.notify_all();
            if (auto* ch = dynamic_cast<ClosurePacketHandler*>(h.get()))
                if (auto st = ch->_state.lock()) st->active.store(false);
            route_broker_fault(q, _on_fault, BrokerFault{topic, "mailbox overflow: subscription disconnected"});
            return false;
        }
        case BrokerOverflow::Block: {
            // Opt-in: wait for room. A publisher on the Broker's OWN lane cannot wait — the drain
            // that would free a slot runs on that very lane (the §1g main/UI-lane deadlock) — so
            // it faults and drops instead. A cross-lane publisher waits until the lane drains a
            // slot (space.notify_one in drain_broker_mailbox) or the mailbox closes.
            if (_lane->is_current()) {
                q->dropped.fetch_add(1, ::std::memory_order_relaxed);
                lk.unlock();
                route_broker_fault(q, _on_fault, BrokerFault{topic,
                    "mailbox full: Block cannot wait on the Broker's own lane; message dropped"});
                return false;
            }
            q->space.wait(lk, [&]{ return q->closed.load() || q->pending.size() < q->capacity; });
            if (q->closed.load()) {
                q->dropped.fetch_add(1, ::std::memory_order_relaxed);
                return false;
            }
            break;   // room now; enqueue below
        }
        }
    }
    q->pending.push_back(PendingDelivery{topic, payload});
    if (!q->scheduled) { q->scheduled = true; return true; }
    return false;
}

void Broker::onError(const Subscription& s, ::std::function<void(BrokerFault)> handler) {
    // Ownership check first: only this Broker's own subscriptions carry a Broker
    // mailbox stamped with this Broker's identity. Anything else — a raw-bus subscription (no
    // mailbox, or one with no owner), another Broker's, a default Subscription — is refused
    // loudly: fault routing is a Broker feature and the raw bus stays bare (§1g#1), and a
    // silently ignored override would be the worst outcome for the caller.
    auto q = s._state ? s._state->queue : nullptr;
    if (!q || q->broker != this)
        throw ::Yeet::Core::Exception(
            "onError: the subscription is not this Broker's (fault routing is a Broker feature: "
            "subscribe through this Broker)");
    auto fn = handler ? ::std::make_shared<const ::std::function<void(BrokerFault)>>(::std::move(handler))
                      : nullptr;   // a null handler clears the override: faults fall back to the Broker's
    ::std::lock_guard<::std::mutex> lk(q->m);
    q->fault_override = ::std::move(fn);
}

void Broker::onErrorHandler(const Subscription& s, ::std::shared_ptr<ClosureFaultHandler> handler) {
    if (!handler) { onError(s, ::std::function<void(BrokerFault)>()); return; }   // a null object clears, like a null fn
    // The ownership check and the install are the std::function form's; the object is
    // reached through a forwarding closure, and its back-reference is set only once the
    // override is accepted (a refused subscription leaves the object unbound).
    onError(s, [handler](BrokerFault f) { handler->handleFault(::std::move(f)); });
    handler->_state = s._state;
}

void Broker::publish(const ::std::string& topic, const ::std::string& payload) {
    ::Yeet::Core::rt::guard_no_cell_lock("a Broker publish");   // §9.4 (see Core cell_lock_depth)
    // (B1 zero-copy) one refcounted immutable payload shared by every delivery of this publish.
    auto _payload = ::std::make_shared<const ::std::string>(payload);

    // Collect THIS Broker's live mailboxes on the EXACT topic (encapsulation, §9.9: the
    // Broker's own registry only — no global fan-out, no cross-Broker, no "*" wildcard),
    // pruning expired weaks under the lock, then enqueue with the lock RELEASED: enqueue takes
    // only the queue mutex, and a Disconnect may deactivate a subscription, which must be free
    // to take the Broker mutex.
    ::std::vector<::std::shared_ptr<SerialQueue>> live;
    {
        ::std::lock_guard<::std::mutex> lock(_mutex);
        auto it = _subs.find(topic);
        if (it != _subs.end()) {
            ::std::vector<::std::weak_ptr<SerialQueue>> survivors;
            for (auto& w : it->second) {
                if (auto s = w.lock()) { live.push_back(s); survivors.push_back(w); }
            }
            it->second = ::std::move(survivors);
        }
    }

    // Enqueue into each mailbox and schedule ONE drain onto the Broker's lane per mailbox that
    // was idle. Always via the mailbox — never inline — so the bound applies to every publisher
    // alike and the lane's pump delivers in order: the bus's enqueue-then-drain shape (§9.2).
    auto on_fault = _on_fault;   // a copy for the drain (safe off-lane / after a Broker drop)
    for (auto& q : live) {
        if (enqueue(q, topic, _payload)) {
            ::std::weak_ptr<SerialQueue> wq = q;
            _lane->post([wq, on_fault]() { drain_broker_mailbox(wq, on_fault); });
        }
    }
}


// ---- Broker cells ----
//
// Every operation: the §9.4 guard first (a cell touched from inside an update:do: body is
// re-entry — the same mutex, or lock nesting across cells — and throws to the caller), then
// ONE lock for ONE operation (§4 rule 2), never held across a call out. `update` is the one
// place a developer's code runs under the lock: CellLockScope marks the thread for the body's
// duration so any send or cell touch inside it throws, RAII releases the lock and clears the
// mark on that throw, and the value is left as it was (the body's result is stored only after
// the body returns normally). A default-constructed handle (no state) throws on use.

namespace {
template <class S>
S& cell_state(const ::std::shared_ptr<S>& s, const char* kind) {
    ::Yeet::Core::rt::guard_no_cell_lock("a cell operation");
    if (!s) throw ::Yeet::Core::Exception(::std::string("this ") + kind +
                                          " is empty: get one from a Broker ([b counter:initial:] …)");
    return *s;
}
}  // namespace

int64_t BrokerCounter::get() const { auto& st = cell_state(_s, "BrokerCounter"); ::std::lock_guard<::std::mutex> lk(st.m); return st.v; }
void    BrokerCounter::set(int64_t v) { auto& st = cell_state(_s, "BrokerCounter"); ::std::lock_guard<::std::mutex> lk(st.m); st.v = v; }
// Int arithmetic in Yeet is checked: a result outside 64 bits
// raises. The counter cell's add: was a place it wrapped instead (INT64_MAX add:1
// answered INT64_MIN). The value is left as it was.
int64_t BrokerCounter::add(int64_t n) {
    auto& st = cell_state(_s, "BrokerCounter");
    ::std::lock_guard<::std::mutex> lk(st.m);
    int64_t next;
    if (__builtin_add_overflow(st.v, n, &next))
        throw ::Yeet::Core::Exception("BrokerCounter add: the result does not fit in an Int (" + ::std::to_string(st.v) + " + " + ::std::to_string(n) + ")");
    st.v = next;
    return st.v;
}
// B-2: tryTake: takes; a negative amount put that much IN (tryTake:-5 on 10 answered true
// and left 15). It raises: use add: to add.
bool BrokerCounter::tryTake(int64_t n) {
    if (n < 0) throw ::Yeet::Core::Exception("BrokerCounter tryTake: the amount is negative (" + ::std::to_string(n) + "); use add: to add");
    auto& st = cell_state(_s, "BrokerCounter");
    ::std::lock_guard<::std::mutex> lk(st.m);
    if (st.v < n) return false;
    st.v -= n;                                        // v >= n >= 0: cannot overflow
    return true;
}
int64_t BrokerCounter::update(const ::std::function<int64_t(int64_t)>& body) {
    auto& st = cell_state(_s, "BrokerCounter");
    ::std::lock_guard<::std::mutex> lk(st.m);
    int64_t next;
    {
        ::Yeet::Core::rt::CellLockScope inside;   // §9.4: sends / cell touches in the body throw
        next = body(st.v);
    }
    st.v = next;
    return st.v;
}

bool BrokerFlag::get() const { auto& st = cell_state(_s, "BrokerFlag"); ::std::lock_guard<::std::mutex> lk(st.m); return st.v; }
void BrokerFlag::set(bool v) { auto& st = cell_state(_s, "BrokerFlag"); ::std::lock_guard<::std::mutex> lk(st.m); st.v = v; }
bool BrokerFlag::compareAndSet(bool expected, bool v) {
    auto& st = cell_state(_s, "BrokerFlag");
    ::std::lock_guard<::std::mutex> lk(st.m);
    if (st.v != expected) return false;
    st.v = v;
    return true;
}
bool BrokerFlag::toggle() { auto& st = cell_state(_s, "BrokerFlag"); ::std::lock_guard<::std::mutex> lk(st.m); st.v = !st.v; return st.v; }

::std::string BrokerStatus::get() const { auto& st = cell_state(_s, "BrokerStatus"); ::std::lock_guard<::std::mutex> lk(st.m); return st.v; }
void BrokerStatus::set(const ::std::string& v) { auto& st = cell_state(_s, "BrokerStatus"); ::std::lock_guard<::std::mutex> lk(st.m); st.v = v; }
bool BrokerStatus::compareAndSet(const ::std::string& expected, const ::std::string& v) {
    auto& st = cell_state(_s, "BrokerStatus");
    ::std::lock_guard<::std::mutex> lk(st.m);
    if (st.v != expected) return false;
    st.v = v;
    return true;
}
::std::string BrokerStatus::update(const ::std::function<::std::string(::std::string)>& body) {
    auto& st = cell_state(_s, "BrokerStatus");
    ::std::lock_guard<::std::mutex> lk(st.m);
    ::std::string next;
    {
        ::Yeet::Core::rt::CellLockScope inside;
        next = body(st.v);
    }
    st.v = ::std::move(next);
    return st.v;
}

// The registry (§4 rule 3): create-on-first-ask, same cell on every later ask, kind-checked.
namespace {
[[noreturn]] void cell_kind_clash(const ::std::string& name, const char* have, const char* want) {
    throw ::Yeet::Core::Exception("cell \"" + name + "\" is already a " + have +
                                  " on this Broker; it cannot also be a " + ::std::string(want));
}
}  // namespace

BrokerCounter Broker::counter(const ::std::string& name, int64_t initial) {
    ::Yeet::Core::rt::guard_no_cell_lock("a cell lookup");
    ::std::lock_guard<::std::mutex> lock(_mutex);
    auto& e = _cells[name];
    if (!e.counter) {
        if (e.flag || e.status) cell_kind_clash(name, e.kind(), "BrokerCounter");
        e.counter = ::std::make_shared<BrokerCounterState>(initial);
    }
    return BrokerCounter(e.counter);
}

BrokerFlag Broker::flag(const ::std::string& name, bool initial) {
    ::Yeet::Core::rt::guard_no_cell_lock("a cell lookup");
    ::std::lock_guard<::std::mutex> lock(_mutex);
    auto& e = _cells[name];
    if (!e.flag) {
        if (e.counter || e.status) cell_kind_clash(name, e.kind(), "BrokerFlag");
        e.flag = ::std::make_shared<BrokerFlagState>(initial);
    }
    return BrokerFlag(e.flag);
}

BrokerStatus Broker::status(const ::std::string& name, const ::std::string& initial) {
    ::Yeet::Core::rt::guard_no_cell_lock("a cell lookup");
    ::std::lock_guard<::std::mutex> lock(_mutex);
    auto& e = _cells[name];
    if (!e.status) {
        if (e.counter || e.flag) cell_kind_clash(name, e.kind(), "BrokerStatus");
        e.status = ::std::make_shared<BrokerStatusState>(initial);
    }
    return BrokerStatus(e.status);
}

}  // namespace Yeet::Foundation::ControlBus
