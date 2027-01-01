// yeet_foundation_timer.cpp — ASYNC-1: BackgroundTimer on timerfd + EventLoop.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_foundation_timer.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

namespace Yeet::Foundation::Timer {

// an interval the kernel cannot run. With 0 ms the timer was
// created DISARMED (an all-zero itimerspec means "off"), and with a negative one
// timerfd_settime refused it — unchecked — so in both cases the timer was registered,
// "started", and never fired, without a word.
static void check_interval_(int64_t ms) {
    if (ms <= 0)
        throw ::Yeet::Core::Exception("BackgroundTimer: the interval must be at least 1 ms (got " + ::std::to_string(ms) + ")");
}

// U-3: the registry is one map for the whole process, and timers are per lane; two lanes
// registering or cancelling at once raced on it.
static ::std::mutex& timers_mu_() { static ::std::mutex m; return m; }

void BackgroundTimer::_arm() {
    if (_armed) return;
    check_interval_(intervalMs);
    _tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    // U-2: a timer that could not be created (no descriptors left) or armed used to
    // return as if started. The handler would wait for a tick that never comes.
    if (_tfd < 0)
        throw ::Yeet::Core::Exception(::std::string("BackgroundTimer: cannot create the timer: ") + ::std::strerror(errno));
    struct itimerspec its{};
    its.it_value.tv_sec     = intervalMs / 1000;
    its.it_value.tv_nsec    = (intervalMs % 1000) * 1000000;
    its.it_interval.tv_sec  = intervalMs / 1000;        // periodic
    its.it_interval.tv_nsec = (intervalMs % 1000) * 1000000;
    if (::timerfd_settime(_tfd, 0, &its, nullptr) != 0) {
        const int err = errno;
        ::close(_tfd);
        _tfd = -1;
        throw ::Yeet::Core::Exception(::std::string("BackgroundTimer: cannot arm the timer: ") + ::std::strerror(err));
    }

    int tfd = _tfd;
    auto h  = handler;   // closure holds the handler alive while registered
    // This arming's liveness: stop()/cancel: clear it; the handler checks it before firing, so
    // a stale readiness (an expiration read after a cancel) never ticks a cancelled handler.
    // (Relay demo, : the former per-expiration catch-up loop kept calling a handler
    // that had cancelled itself — "tick 107 of 100" — and starved the loop when a tick was
    // slower than its interval.)
    auto live = ::std::make_shared<::std::atomic<bool>>(true);
    _live = live;
    // Arm on this timer's lane loop (created-on), captured for stop()'s removeFd.
    // current() == shared() at one lane, so byte-identical then (R4).
    _loop = &::Yeet::Foundation::EventLoop::EventLoop::current();
    _loop->addFd(tfd, static_cast<uint32_t>(::Yeet::Foundation::EventLoop::IoInterest::Read),
        [tfd, h, live](uint32_t) {
            uint64_t expirations = 0;
            ssize_t r = ::read(tfd, &expirations, sizeof(expirations));
            if (r == static_cast<ssize_t>(sizeof(expirations)) && h && expirations > 0
                    && live->load(::std::memory_order_acquire)) {
                // COALESCED: one onTick per readiness, however many
                // expirations piled up while the previous tick ran. A tick slower than its interval
                // therefore skips beats instead of monopolising the loop with a catch-up burst
                // (120 ticks through ten epoll_waits, the Relay demo); a handler that needs
                // elapsed time reads a clock. A.5 / L1.1: a throwing onTick must not escape.
                try { h->onTick(); }
                catch (...) { ::Yeet::Core::rt::report_dispatch_exception("BackgroundTimer onTick"); }
            }
        });
    _armed = true;
}

::std::shared_ptr<BackgroundTimer> BackgroundTimer::start(::std::shared_ptr<TimerHandler> h, int64_t ms) {
    check_interval_(ms);
    auto t = ::std::make_shared<BackgroundTimer>();
    t->handler = h;
    t->intervalMs = ms;
    ::std::shared_ptr<BackgroundTimer> replaced;      // released outside the lock (its stop() takes none, but keep the lock short)
    {
        ::std::lock_guard<::std::mutex> lk(timers_mu_());
        auto& slot = _timers()[h.get()];
        replaced = ::std::move(slot);
        slot = t;                                       // registry keeps it alive while running
    }
    t->_arm();
    return t;
}

void BackgroundTimer::register_withInterval(::std::shared_ptr<TimerHandler> h, int64_t ms) {
    check_interval_(ms);                               // U-1: refused here, where the number is given
    auto t = ::std::make_shared<BackgroundTimer>();
    t->handler = h;
    t->intervalMs = ms;
    ::std::shared_ptr<BackgroundTimer> replaced;
    {
        ::std::lock_guard<::std::mutex> lk(timers_mu_());
        auto& slot = _timers()[h.get()];
        replaced = ::std::move(slot);
        slot = t;
    }
}

void BackgroundTimer::start(::std::shared_ptr<TimerHandler> h) {
    ::std::shared_ptr<BackgroundTimer> t;
    {
        ::std::lock_guard<::std::mutex> lk(timers_mu_());
        auto it = _timers().find(h.get());
        if (it == _timers().end()) return;
        t = it->second;
    }
    t->_arm();
}

void BackgroundTimer::stop(::std::shared_ptr<TimerHandler> h) {
    ::std::shared_ptr<BackgroundTimer> t;
    {
        ::std::lock_guard<::std::mutex> lk(timers_mu_());
        auto it = _timers().find(h.get());
        if (it == _timers().end()) return;
        t = it->second;
    }
    t->stop();   // disarmed; the registry entry stays so start: can re-arm it
}

void BackgroundTimer::cancel(::std::shared_ptr<TimerHandler> h) {
    ::std::shared_ptr<BackgroundTimer> t;
    {
        ::std::lock_guard<::std::mutex> lk(timers_mu_());
        auto it = _timers().find(h.get());
        if (it == _timers().end()) return;
        t = ::std::move(it->second);
        _timers().erase(it);
    }
    t->stop();
}

::std::unordered_map<TimerHandler*, ::std::shared_ptr<BackgroundTimer>>& BackgroundTimer::_timers() {
    // L1.3c (static-destruction order): force the EventLoop singleton to be
    // CONSTRUCTED before this registry, so at process exit — static destruction runs
    // in reverse construction order — the loop is destroyed AFTER the registry. Then,
    // when the registry map is torn down and releases its BackgroundTimers, each
    // ~BackgroundTimer -> stop() -> EventLoop::shared().removeFd() runs against a
    // still-live loop rather than a destroyed one (a use-after-destroy). Without this,
    // start() touches _timers() before _arm() first touches EventLoop::shared(), so the
    // registry outlived the loop and exit tore timers down against dead memory.
    static auto& _loop_first = ::Yeet::Foundation::EventLoop::EventLoop::shared();
    (void)_loop_first;
    static ::std::unordered_map<TimerHandler*, ::std::shared_ptr<BackgroundTimer>> _m;
    return _m;
}

void BackgroundTimer::stop() {
    if (_live) { _live->store(false, ::std::memory_order_release); _live.reset(); }
    if (_tfd >= 0) {
        if (_loop) _loop->removeFd(_tfd);
        ::close(_tfd);
        _tfd = -1;
    }
    _armed = false;
}

}  // namespace Yeet::Foundation::Timer
