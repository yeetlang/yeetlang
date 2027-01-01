// yeet_foundation_timer.h — Yeet Standard Library: Yeet.Foundation.Timer
// Yeet usage: import Yeet.Foundation.Timer: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.Timer. Compiles on its own after yeet_core.h.
//
// ASYNC-1: BackgroundTimer is rebased onto a timerfd registered with
// EventLoop::shared() — no more thread-per-timer. Timers fire on whatever
// thread drives the loop (for a headless program, the post-main drain), so a
// periodic timer is a ref'd handle that keeps the process alive until cancelled,
// and a program with only a finished timer exits on its own.
//
// (UI animation timers are unaffected — those use the Window's own loop-driven
// timer registry, not BackgroundTimer.)
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include "yeet_foundation_eventloop.h"
#include <atomic>
#include <memory>

#include <memory>
#include <unordered_map>
#include <sys/timerfd.h>
#include <unistd.h>

// Yeet API breadcrumb macros — inline so the header is self-contained; no-ops in a
// normal build, [[clang::annotate]] under -DYEET_GENERATING. The /// above a marked
// member is harvested as its documentation (behaviour only). DEFINED AFTER the
// includes on purpose: yeet_foundation_eventloop.h is itself a marked module and
// #undefs YEET_API at its end (R3), so defining ours earlier would let that #undef
// remove it (YEET_API_AS, which EventLoop never defined, would survive — a confusing
// half-broken state). Define after every marked-module include.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Foundation::Timer {

// TimerHandler — implement on any class that wants timer callbacks. A bare export:
// Yeet code implements it, but sends it no selector of its own.
class TimerHandler {
public:
virtual ~TimerHandler() = default;
virtual void onTick() = 0;
};

// WindowTimerHandler — extends TimerHandler for UI timers.
// Gets both onTick() and onWindowClose() callbacks. A bare export.
class WindowTimerHandler : public TimerHandler {
public:
virtual ~WindowTimerHandler() = default;
virtual void onTick() override = 0;
virtual void onWindowClose() = 0;
};

// BackgroundTimer — periodic timer driven by the EventLoop (timerfd). Ticks are COALESCED: when
// a tick runs longer than the interval, the expirations that piled up fire ONE onTick, not one
// each (— a catch-up burst starved the loop; a handler that needs the
// elapsed time reads a clock). A tick that stops or cancels its own timer is the last one.
class BackgroundTimer {
public:
::std::shared_ptr<TimerHandler> handler;
int64_t intervalMs = 0;
int     _tfd       = -1;
bool    _armed     = false;
// The loop this timer's fd is registered on — captured at _arm() via
// EventLoop::current() (the lane that armed it), reused for removeFd in stop() so
// teardown hits the SAME loop. Lane 0's loop (shared()) at one lane; nullptr until armed.
::Yeet::Foundation::EventLoop::EventLoop* _loop = nullptr;
// Set at _arm(), cleared by stop(): the catch-up loop in the fd handler checks it per tick.
::std::shared_ptr<::std::atomic<bool>> _live;

    static ::std::shared_ptr<BackgroundTimer> start(::std::shared_ptr<TimerHandler> h, int64_t ms);
    /// Register a handler to fire periodically at the given interval in milliseconds. Throws if the interval is less than 1.
    YEET_API_AS("register:withInterval:") static void register_withInterval(::std::shared_ptr<TimerHandler> h, int64_t ms);
    /// Arm a registered handler's timer, or re-arm one stopped earlier, so it fires again. Throws if the system cannot create the timer.
    YEET_API static void start(::std::shared_ptr<TimerHandler> h);
    // [BackgroundTimer stop:h] — disarm a registered handler's timer but keep its
    // registration, so a later [BackgroundTimer start:h] re-arms it at the same
    // interval. [BackgroundTimer cancel:h] disarms AND drops the registration.
    // (The manifest routed stop: here before this static existed: A5.)
    /// Disarm a registered handler's timer but keep its registration, so a later start re-arms it at the same interval.
    YEET_API static void stop(::std::shared_ptr<TimerHandler> h);
    /// Disarm a handler's timer and drop its registration entirely.
    YEET_API static void cancel(::std::shared_ptr<TimerHandler> h);
    static ::std::unordered_map<TimerHandler*, ::std::shared_ptr<BackgroundTimer>>& _timers();

    void stop();
    ~BackgroundTimer() { stop(); }

private:
    void _arm();   // create + arm the timerfd and register it on the loop
};

}  // namespace Yeet::Foundation::Timer

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
