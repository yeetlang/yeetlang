// yeet_graphics_ui_driver.h — Yeet Standard Library: Yeet.Graphics.UI (loop driver)
//
// FrameDriver: the backend-agnostic glue that drives a WindowBackend through the
// shared Yeet.Foundation.EventLoop for one wait+dispatch turn. It is THE merge
// point of Phase 2 (T5): the window's input fd(s) and the UI-wake eventfd become
// ordinary EventLoop sources, so timers, sockets and HTTP — anything else on the
// one EventLoop — are serviced in the same runOnce() pass as the window. That is
// the coexistence the old select()-only UI loop could not provide.
//
// Responsibilities (loop MECHANICS only):
//   • register the backend inputFds() + the UI-wake eventfd with the EventLoop
//   • one turn: prepare_to_wait(backend) → runOnce(timeout) → endWait → drainEvents
//   • report close (backend.shouldClose()) and dirty (a frame needs presenting)
// It owns NO window state: timer / scroll-momentum / tooltip scheduling
// (decide_frame, yeet_graphics_ui_frame.h) and the actual render stay in the
// Window; the caller passes the next-wake timeout it computed from decide_frame.
// Keeping those out is what makes the driver testable with a fake backend (no
// Blend2D / XCB) and identical across the X11 / headless / Wayland backends.
//
// Wait ordering is the Wayland-general one (spike option C): beginWait() (run by
// prepare_to_wait) flushes / sets the read-barrier BEFORE the block; endWait()
// consumes it AFTER the block and BEFORE drainEvents() decodes (Wayland:
// read_events / cancel_read; X11: no-op). drainEvents() runs EVERY turn because
// X11's xcb queue and Wayland's event queue both buffer events independently of
// socket readability — gating it on readability would strand buffered input (the
// classic "window doesn't repaint until the next event" bug).
//
// Dependency-light on purpose: only the backend seam + the EventLoop (both
// Blend2D/XCB-free), so this header compiles and its coexistence test runs
// headless in CI. Concrete class (no pure virtuals) and in the `driver`
// sub-namespace, so gen_yeeti does not harvest it into the Yeet surface.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_graphics_ui_backend.h"
#include "yeet_foundation_eventloop.h"

#include <vector>
#include <cstdint>
#include <unistd.h>

namespace Yeet::Graphics::UI::driver {

class FrameDriver {
public:
    FrameDriver(backend::WindowBackend& be,
                ::Yeet::Foundation::EventLoop::EventLoop& loop,
                int wakeFd = -1)
        : _be(be), _loop(loop), _wakeFd(wakeFd) {}

    ~FrameDriver() { unregisterFds(); }

    FrameDriver(const FrameDriver&)            = delete;
    FrameDriver& operator=(const FrameDriver&) = delete;

    // Register the backend input fd(s) + the UI-wake eventfd with the EventLoop.
    // ref=false ("unref", libuv-style): these fds are serviced but do not by
    // themselves keep runUntilEmpty() alive — app liveness is the window object,
    // not its display socket. Call once before the first pumpOnce().
    void registerFds() {
        using ::Yeet::Foundation::EventLoop::IoInterest;
        for (int fd : _be.inputFds()) {
            if (fd < 0) continue;
            _loop.addFd(fd, (uint32_t)IoInterest::Read,
                        [this](uint32_t) { _input_readable = true; }, /*ref=*/false);
            _registered.push_back(fd);
        }
        if (_wakeFd >= 0) {
            int wf = _wakeFd;
            _loop.addFd(wf, (uint32_t)IoInterest::Read,
                        [this, wf](uint32_t) {
                            uint64_t v;
                            ssize_t n = ::read(wf, &v, sizeof(v));  // drain eventfd counter
                            (void)n;
                            _dirty = true;                          // async thread asked for repaint
                        }, /*ref=*/false);
            _registered.push_back(wf);
        }
    }

    void unregisterFds() {
        for (int fd : _registered) _loop.removeFd(fd);
        _registered.clear();
    }

    // One turn of the merged loop. `timeoutMs` is the caller's next-wake deadline
    // (-1 = block until an fd is ready). Returns false when the window should
    // close, so the caller stops the loop. Does NOT present: presentation stays
    // with the renderer / Window (X11 self-presents inside drainEvents; a GL path
    // would call backend.present() with the rendered FrameBuffer).
    bool pumpOnce(int timeoutMs) {
        backend::prepare_to_wait(_be);     // flush + (Wayland) prepare_read retry loop
        _input_readable = false;
        _loop.runOnce(timeoutMs);          // ONE epoll wait+dispatch across ALL fds
        _be.endWait(_input_readable);      // Wayland read_events/cancel_read; X11 no-op
        _dirty |= _be.drainEvents();       // decode + dispatch (every turn — buffers)
        return !_be.shouldClose();
    }

    bool dirty() const { return _dirty; }
    void clearDirty()  { _dirty = false; }

private:
    backend::WindowBackend&                    _be;
    ::Yeet::Foundation::EventLoop::EventLoop&  _loop;
    int                                        _wakeFd;
    bool                                       _input_readable = false;
    bool                                       _dirty = false;
    ::std::vector<int>                         _registered;
};

}  // namespace Yeet::Graphics::UI::driver
