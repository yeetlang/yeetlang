// yeet_foundation_eventloop.cpp — Yeet Standard Library: EventLoop Module impl
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_foundation_eventloop.h"

#include <chrono>
#include <cstdlib>   // getenv, strtol (YEET_LANES)
#include <strings.h> // strcasecmp (YEET_LANES=auto)
#include <thread>

namespace Yeet::Foundation::EventLoop {

EventLoop& EventLoop::shared() {
    static EventLoop inst;
    return inst;
}

EventLoop*& EventLoop::_slot() {
    static thread_local EventLoop* p = nullptr;
    return p;
}

EventLoop& EventLoop::current() {
    EventLoop* p = _slot();
    return p ? *p : shared();
}

void EventLoop::bind_current_thread()   { _slot() = this; }
void EventLoop::unbind_current_thread() { _slot() = nullptr; }

// A worker reactor loop, heap-allocated and never freed (process-lifetime, R8). The
// ReactorPool keeps the pointer, so it stays reachable at exit.
EventLoop* EventLoop::create_worker() { return new EventLoop(); }

// ── ReactorPool ──────────────────────────────────────────────────────────────────────

ReactorPool& ReactorPool::instance() {
    // Immortal singleton: allocated once and never destroyed, so it roots the
    // process-lifetime worker loops (a late timer/socket removeFd stays safe) and keeps
    // them reachable at exit (LSan-clean). The OS reclaims the memory and fds at exit.
    static ReactorPool* inst = new ReactorPool();
    return *inst;
}

::std::size_t ReactorPool::reactor_auto_count() {
    unsigned n = ::std::thread::hardware_concurrency();
    return n == 0 ? 2 : static_cast<::std::size_t>(n);   // unknown -> a sensible 2 (as the offload pool)
}

::std::size_t ReactorPool::configured_worker_count() {
    // Bundle 7a: `auto` is a supported opt-in value — YEET_LANES=auto -> the machine's
    // core count (matching the ControlBus offload pool). The DEFAULT stays dark (R4): unset / empty
    // / "0" / non-numeric -> 0 (the host spawns nothing, lane 0 driven as before). A positive
    // integer -> exactly that many worker reactor lanes beside lane 0.
    const char* v = ::std::getenv("YEET_LANES");
    if (!v || !*v) return 0;                              // unset / empty -> dark (R4)
    if (::strcasecmp(v, "auto") == 0) return reactor_auto_count();   // explicit opt-in
    char* end = nullptr;
    long n = ::std::strtol(v, &end, 10);
    if (end == v || *end != '\0' || n <= 0) return 0;    // non-numeric / junk / <= 0 -> dark
    return static_cast<::std::size_t>(n);                 // N worker lanes beside lane 0
}

void ReactorPool::start() {
    ::std::lock_guard<::std::mutex> lk(_m);
    if (_running) return;
    const ::std::size_t n = configured_worker_count();
    if (n == 0) return;                         // dark: lane 0 is driven as before (R4)

    auto& reg = ::Yeet::Core::rt::LaneRegistry::instance();
    // Bind lane 0 to the calling (startup) thread if nothing has yet. With worker lanes
    // live, a worker's cross-lane marshal to a main-homed object must QUEUE to lane 0, not
    // run inline — but marshal's unbound fallback runs inline while lane 0 has no thread,
    // so lane 0 must be bound before any worker can post to it. Harmless if already bound
    // (the generated main binds it for ControlBus/UI programs); unreachable at the dark
    // default (we returned above), so a one-lane program is unchanged (R4).
    if (!reg.main().has_thread()) reg.main().bind_current_thread();
    // Mint the lanes/loops once; a later start() after stop() reuses them (both are
    // process-lifetime), so restart never grows the registry.
    while (_lanes.size() < n) {
        _lanes.push_back(&reg.add_lane());
        _loops.push_back(EventLoop::create_worker());
    }

    _workers.clear();
    for (::std::size_t i = 0; i < n; ++i) {
        auto w = ::std::make_unique<Worker>();
        Worker* wp = w.get();
        ::Yeet::Core::rt::Lane* lane = _lanes[i];
        EventLoop* loop = _loops[i];
        wp->thread = ::std::thread([this, wp, lane, loop] { _run_worker(wp, lane, loop); });
        _workers.push_back(::std::move(w));
    }
    _running = true;
}

void ReactorPool::_run_worker(Worker* w, ::Yeet::Core::rt::Lane* lane, EventLoop* loop) {
    // This thread owns the lane (Core serial context) and the loop (its reactor).
    lane->bind_current_thread();
    loop->bind_current_thread();
    // The lane's mailbox wake pokes THIS loop, so a cross-lane post() rouses it. Installed
    // before the first drain so no post is missed: a post before the wake is caught by the
    // drain below; a post after it latches the wakefd, breaking the next runOnce(-1).
    lane->set_wake([loop] { loop->postToLoop([] {}); });

    // One turn: DRAIN the mailbox first (so work queued before the wake was installed, or
    // between turns, always runs), then sleep in runOnce(-1) until an fd is ready or a
    // post/stop wakes us. Draining before blocking is what avoids a lost-wakeup stall for
    // work posted during startup. Both run on this thread, in order, never concurrently.
    while (!w->stop.load(::std::memory_order_acquire)) {
        lane->drain();
        if (w->stop.load(::std::memory_order_acquire)) break;
        loop->runOnce(-1);
    }
    lane->drain();          // best-effort: run work queued just before stop()
    lane->clear_wake();     // no one pumps this loop after join; stop poking it
    loop->unbind_current_thread();
    w->exited.store(true, ::std::memory_order_release);
    // loop is NOT deleted (process-lifetime, R8).
}

void ReactorPool::stop() {
    ::std::vector<::std::unique_ptr<Worker>> workers;
    ::std::vector<EventLoop*> loops;
    {
        ::std::lock_guard<::std::mutex> lk(_m);
        if (!_running) return;
        workers.swap(_workers);
        loops = _loops;         // pointers to wake (loops themselves persist)
        _running = false;
    }
    // Signal stop, then wake each loop so a blocked runOnce(-1) returns and sees it.
    for (::std::size_t i = 0; i < workers.size(); ++i) {
        workers[i]->stop.store(true, ::std::memory_order_release);
        loops[i]->postToLoop([] {});
    }
    // a worker's last handler — a connection's onClose, say — may be a
    // cross-lane call INTO the stopping thread's own lane, waiting for it to be served. A bare join
    // here would deadlock (seen: relay's `[hub left:fd]` from a reactor while main joined it). So the
    // caller keeps serving its lane until each worker has left its loop, then joins (:
    // rt::yeet_join_lane_thread, the one shape every join of a lane thread takes).
    for (auto& w : workers) {
        Worker* wp = w.get();
        ::Yeet::Core::rt::yeet_join_lane_thread(wp->thread, [wp] { return wp->exited.load(::std::memory_order_acquire); });
    }
    // workers (thread handles) are released here; _lanes/_loops persist for a restart.
}

::std::size_t ReactorPool::count() const {
    ::std::lock_guard<::std::mutex> lk(_m);
    return _running ? _workers.size() : 0;
}

::Yeet::Core::rt::Lane& ReactorPool::worker_lane(::std::size_t i) {
    ::std::lock_guard<::std::mutex> lk(_m);
    return *_lanes.at(i);
}

EventLoop::EventLoop() {
    _epfd = ::epoll_create1(EPOLL_CLOEXEC);
    if (_epfd < 0)
        throw EventLoopException(::std::string("epoll_create1: ") + ::strerror(errno));
    _wakefd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (_wakefd < 0)
        throw EventLoopException(::std::string("eventfd: ") + ::strerror(errno));
    // Register the wake fd readable. It is never ref'd — it must not, by
    // itself, keep the loop alive.
    struct epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.u64 = static_cast<uint64_t>(static_cast<uint32_t>(_wakefd));   // (gen 0, fd): see Reg::gen
    ::epoll_ctl(_epfd, EPOLL_CTL_ADD, _wakefd, &ev);
}

EventLoop::~EventLoop() {
    if (_wakefd >= 0) ::close(_wakefd);
    if (_epfd   >= 0) ::close(_epfd);
}

static uint32_t to_epoll(uint32_t interest) {
    uint32_t e = 0;
    if (interest & static_cast<uint32_t>(IoInterest::Read))   e |= EPOLLIN;
    if (interest & static_cast<uint32_t>(IoInterest::Write))  e |= EPOLLOUT;
    if (interest & static_cast<uint32_t>(IoInterest::Hangup)) e |= EPOLLRDHUP;   // a peer's FIN is reported only when asked
    return e;
}

static uint32_t from_epoll(uint32_t events) {
    uint32_t i = 0;
    if (events & EPOLLIN)  i |= static_cast<uint32_t>(IoInterest::Read);
    if (events & EPOLLOUT) i |= static_cast<uint32_t>(IoInterest::Write);
    // the two flags the kernel always reports. Dropping them left a
    // Write-only registration spinning on a closed peer (see IoInterest::Hangup).
    if (events & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) i |= static_cast<uint32_t>(IoInterest::Hangup);
    return i;
}

void EventLoop::addFd(int fd, uint32_t interest, Handler cb, bool ref) {
    ::std::lock_guard<::std::mutex> lk(_mtx);
    bool existed = _regs.count(fd) != 0;
    bool oldRef  = existed ? _regs[fd].ref : false;
    // A descriptor already registered keeps its generation (same descriptor, new interest
    // or handler); a new registration gets a fresh one — see Reg::gen (E-2).
    uint32_t gen = existed ? _regs[fd].gen : _nextGen;
    auto tag = [&](uint32_t g) { return (static_cast<uint64_t>(g) << 32) | static_cast<uint32_t>(fd); };
    struct epoll_event ev{};
    ev.events   = to_epoll(interest);
    ev.data.u64 = tag(gen);
    // Review, E-1. The table and the kernel can disagree: a descriptor
    // closed without removeFd: is dropped by epoll but stays in the table, and when its
    // number is handed out again the table said "known — modify" and the kernel said
    // ENOENT, so registering a brand-new descriptor threw. If the kernel does not know
    // it, add it (the old entry was for a descriptor that no longer exists; its name
    // and ref go with it). And register with the kernel BEFORE touching the table, so
    // a failed add leaves no entry behind to mislead the next one.
    int rc = ::epoll_ctl(_epfd, existed ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, fd, &ev);
    bool stale = false;
    if (rc < 0 && existed && errno == ENOENT) {
        stale = true;
        gen = _nextGen;                           // a different descriptor: a new generation
        ev.data.u64 = tag(gen);
        rc = ::epoll_ctl(_epfd, EPOLL_CTL_ADD, fd, &ev);
    }
    int err = (rc < 0) ? errno : 0;
    if (stale) { if (oldRef && _refCount > 0) _refCount--; _regs.erase(fd); existed = false; oldRef = false; }
    if (rc < 0)
        throw EventLoopException(::std::string("epoll_ctl: ") + ::strerror(err));
    if (gen == _nextGen) { if (++_nextGen == 0) _nextGen = 1; }   // consumed; 0 stays the wake fd's
    auto describe = existed ? ::std::move(_regs[fd].describe) : ::std::function<::std::string()>{};   // a re-add keeps its name
    _regs[fd] = Reg{ interest, ::std::move(cb), ref, ::std::move(describe), gen };

    // Maintain the liveness count across ref-state transitions.
    if (ref && !(existed && oldRef))      _refCount++;
    else if (!ref && existed && oldRef)   _refCount--;
    wake();
}

void EventLoop::modifyFd(int fd, uint32_t interest) {
    ::std::lock_guard<::std::mutex> lk(_mtx);
    auto it = _regs.find(fd);
    if (it == _regs.end()) return;
    it->second.interest = interest;
    struct epoll_event ev{};
    ev.events   = to_epoll(interest);
    ev.data.u64 = (static_cast<uint64_t>(it->second.gen) << 32) | static_cast<uint32_t>(fd);
    ::epoll_ctl(_epfd, EPOLL_CTL_MOD, fd, &ev);
    wake();
}

void EventLoop::removeFd(int fd) {
    ::std::lock_guard<::std::mutex> lk(_mtx);
    auto it = _regs.find(fd);
    if (it == _regs.end()) return;
    bool wasRef = it->second.ref;
    _regs.erase(it);
    ::epoll_ctl(_epfd, EPOLL_CTL_DEL, fd, nullptr);
    if (wasRef && _refCount > 0) _refCount--;
    wake();
}

void EventLoop::wake() {
    uint64_t one = 1;
    ssize_t r;
    do { r = ::write(_wakefd, &one, sizeof(one)); } while (r < 0 && errno == EINTR);
}

void EventLoop::drainWake() {
    uint64_t buf;
    ssize_t r;
    do { r = ::read(_wakefd, &buf, sizeof(buf)); } while (r < 0 && errno == EINTR);
}

int EventLoop::runOnce(int64_t timeoutMs64) {
    int timeoutMs = ::Yeet::Core::yeet_narrow_int(timeoutMs64, "EventLoop runOnce: timeoutMs");   // §9: no silent narrowing
    // Reentrancy guard (T5 Step 4 follow-up): the loop is single-threaded and must
    // not be pumped from within itself. The classic trap is calling HTTP
    // AsyncHTTP::runUntilDone()/poll() from a UI-thread handler while a window is
    // already driving this loop — that would nest runOnce() and double-dispatch /
    // corrupt epoll state. Turn that footgun into a clear, immediate error instead.
    // (With a live window the window drives the loop; read the AsyncRequest once
    // get_done() is true rather than pumping.)
    bool expected = false;
    if (!_dispatching.compare_exchange_strong(expected, true))
        throw EventLoopException(
            "EventLoop::runOnce() entered while the loop is already being driven — "
            "do not pump the shared loop from more than one thread, nor reentrantly "
            "(e.g. HTTP runUntilDone/poll) from inside an event handler or the UI "
            "thread. It is single-pump by contract.");
    struct DispatchGuard { ::std::atomic<bool>& f; ~DispatchGuard() { f.store(false); } } _dg{_dispatching};

    struct epoll_event evs[64];
    int n;
    do { n = ::epoll_wait(_epfd, evs, 64, timeoutMs); } while (n < 0 && errno == EINTR);
    if (n < 0)
        throw EventLoopException(::std::string("epoll_wait: ") + ::strerror(errno));

    int serviced = 0;
    for (int i = 0; i < n; ++i) {
        const int fd = static_cast<int>(static_cast<uint32_t>(evs[i].data.u64 & 0xffffffffu));
        const uint32_t gen = static_cast<uint32_t>(evs[i].data.u64 >> 32);
        if (fd == _wakefd && gen == 0) { drainWake(); continue; }
        // Copy the handler out under the lock so dispatch runs unlocked — a
        // handler may safely re-register or remove fds (including its own).
        Handler cb;
        {
            ::std::lock_guard<::std::mutex> lk(_mtx);
            auto it = _regs.find(fd);
            if (it == _regs.end()) continue;   // removed earlier in this batch
            if (it->second.gen != gen) continue;   // removed AND its number re-registered earlier in this batch (E-2)
            cb = it->second.cb;
        }
        if (cb) {
            // A.5 / L1.1: a throwing fd handler must not escape the loop (it would
            // propagate out of runOnce/run and take down the program).
            try { cb(from_epoll(evs[i].events)); }
            catch (...) { ::Yeet::Core::rt::report_dispatch_exception("EventLoop handler"); }
            serviced++;
        }
    }

    // Run closures posted to the loop thread (postToLoop / the main-lane mailbox).
    // Swapped out under the lock, then run unlocked so a posted closure may post
    // more (which wakes the loop for the next pass) without deadlocking.
    ::std::vector<::std::function<void()>> posted;
    { ::std::lock_guard<::std::mutex> lk(_post_mtx); posted.swap(_posted); }
    for (auto& f : posted) if (f) {
        try { f(); }
        catch (...) { ::Yeet::Core::rt::report_dispatch_exception("EventLoop posted task"); }
    }

    return serviced;
}

void EventLoop::postToLoop(::std::function<void()> fn) {
    { ::std::lock_guard<::std::mutex> lk(_post_mtx); _posted.push_back(::std::move(fn)); }
    wake();   // interrupt epoll_wait so the loop thread drains _posted on its next pass
}

void EventLoop::run() {
    _stop = false;
    while (!_stop) runOnce(-1);
}

// Run until no ref'd handle is left. A handle's release may come with work already QUEUED to the
// lane this thread pumps (the main lane, whose wake posts to this loop): a Coordinator's wrapper on
// a worker lane first void-sends the continuation's result to a main-homed object, then releases
// the group's handle — and that queued send may register the NEXT handle (a serialized Mint
// starting the next round). Deciding "empty" on the ref count alone exited the program between
// two rounds under YEET_LANES; the queued work is drained
// first, and only an idle mailbox with no handle ends the run. The dark default never hits this
// branch (the owner lane is main and the eventfd handler drains it inline).
void EventLoop::runUntilEmpty() {
    _stop = false;
    for (;;) {
        if (_stop) break;
        if (_refCount.load() > 0) { runOnce(-1); continue; }
        auto* lane = ::Yeet::Core::rt::Lane::current();
        if (lane && lane->pending() > 0) { lane->drain(); continue; }
        break;
    }
}

size_t EventLoop::liveHandleCount() { return _refCount.load(); }

void EventLoop::describeFd(int fd, ::std::function<::std::string()> describe) {
    ::std::lock_guard<::std::mutex> lk(_mtx);
    auto it = _regs.find(fd);
    if (it != _regs.end()) it->second.describe = ::std::move(describe);
}

::std::vector<::std::string> EventLoop::liveHandleDescriptions() {
    ::std::vector<::std::pair<int, ::std::function<::std::string()>>> live;
    {
        ::std::lock_guard<::std::mutex> lk(_mtx);
        for (const auto& kv : _regs)
            if (kv.second.ref) live.emplace_back(kv.first, kv.second.describe);
    }
    ::std::vector<::std::string> out;   // describers run UNLOCKED: one may take its owner's lock
    out.reserve(live.size());
    for (auto& e : live) {
        ::std::string d;
        if (e.second) { try { d = e.second(); } catch (...) { d.clear(); } }
        out.push_back(d.empty() ? "fd " + ::std::to_string(e.first) : d);
    }
    return out;
}

void EventLoop::stop() {
    _stop = true;
    wake();
}

}  // namespace Yeet::Foundation::EventLoop
