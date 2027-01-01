// yeet_graphics_ui_backend.h — Yeet Standard Library: Yeet.Graphics.UI (windowing seam)
//
// The WindowBackend interface: the seam between the platform-agnostic UI driver
// (timers / scroll-momentum / tooltip scheduling, paint cadence, the wait loop —
// see yeet_graphics_ui_frame.h and the FrameDriver) and the platform-specific
// windowing system (X11 today, Wayland next, plus the headless test backend).
//
// A backend owns ONLY what is platform-specific:
//   • which fd(s) carry input (the display socket; headless: none)
//   • the flush / read-barrier around the blocking wait
//   • decoding native events and dispatching them into the widget tree
//   • putting an already-rendered frame on screen
// It owns no timers, no scheduling, no widget state.
//
// The wait contract is the Wayland-general "bracket" (decided in the Phase-2
// spike, option C): beginWait() may say "not safe to block yet, I had queued
// events" so a Wayland backend can honour wl_display_prepare_read()'s loop;
// X11 and headless simply flush (or no-op) and return ReadyToBlock.
//
// Dependency-free on purpose (only <cstdint>/<vector>): the renderer (Blend2D
// today, GL later) fills a PRGB32 FrameBuffer; the backend blits/commits/swaps
// it. Keeping Blend2D and XCB out of this header is what lets a new windowing
// system or renderer be added without touching the driver. Header-only; no Yeet
// deps. Part of the Yeet stdlib: module Yeet.Graphics.UI.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include <cstdint>
#include <vector>

// Internal C++ seam — intentionally in the `backend` sub-namespace (like `frame`)
// so gen_yeeti does NOT harvest it into the public Yeet surface. Backends are C++
// (X11 / headless / Wayland), not Yeet-implementable types.
namespace Yeet::Graphics::UI::backend {

// A rendered frame's pixels, handed to a backend to put on screen. PRGB32,
// row-major; `stride` is bytes per row. No Blend2D types so the seam stays
// renderer-agnostic (the Blend2D BLImage, or a GL texture upload, fills this).
struct FrameBuffer {
    const uint32_t* pixels;
    int64_t         width;
    int64_t         height;
    int64_t         stride;   // bytes per row
};

// What the driver should do after beginWait().
enum class WaitPlan {
    ReadyToBlock,      // protocol flushed; safe to block on inputFds() until the deadline
    DispatchAndRetry   // events were already queued — call drainEvents(), then beginWait() again
};

// The windowing seam. Implemented by the X11 backend, the headless backend, and
// (future) a Wayland backend. See prepare_to_wait() for how the driver drives it.
class WindowBackend {
public:
    virtual ~WindowBackend() = default;

    // fd(s) the driver must watch for input readiness. X11/Wayland: the one
    // display fd. Headless: empty (input is injected by the test API).
    virtual std::vector<int> inputFds() = 0;

    // Called right before the driver blocks. Flush outgoing protocol and report
    // whether it is safe to block.
    //   X11:      xcb_flush();                 return ReadyToBlock
    //   headless: (nothing)                    return ReadyToBlock
    //   Wayland:  if (wl_display_prepare_read() != 0) return DispatchAndRetry;
    //             wl_display_flush();           return ReadyToBlock
    virtual WaitPlan beginWait() = 0;

    // Called right after the wait returns, with whether an inputFd was readable.
    //   X11:      no-op (events are polled in drainEvents)
    //   Wayland:  inputReadable ? wl_display_read_events() : wl_display_cancel_read()
    virtual void endWait(bool inputReadable) = 0;

    // Decode pending native events and dispatch them into the widget tree.
    // Returns true if the frame is now dirty and must be re-presented.
    //   X11: drain xcb_poll_for_event;  Wayland: wl_display_dispatch_pending
    virtual bool drainEvents() = 0;

    // Whether the window should close now — a native quit (X11 WM_DELETE or
    // Escape-to-close; Wayland xdg_toplevel close) or a programmatic close().
    // The driver queries this each turn, after drainEvents(), and exits the loop
    // when it is true. Kept separate from drainEvents()'s "dirty" return so each
    // method carries one meaning (Phase-2 spike close-channel decision).
    //   X11/headless: return the _close_requested flag.
    virtual bool shouldClose() = 0;

    // Put an already-rendered frame on screen. X11: xcb_put_image;
    // Wayland: attach+damage+commit; GL-hosted: swap buffers. Separate from
    // rendering (the driver/renderer produced `frame`).
    virtual void present(const FrameBuffer& frame) = 0;
};

// Driver helper — run beginWait()'s prepare loop until the backend says it is
// safe to block. On DispatchAndRetry (a Wayland backend had queued events) it
// drains and retries; a backend that never returns DispatchAndRetry (X11,
// headless) runs the body exactly once. Returns the number of drain-and-retry
// iterations (0 for X11/headless). Termination is the backend's contract: each
// DispatchAndRetry must make progress (Wayland's dispatch_pending drains the
// queue so prepare_read eventually succeeds), exactly as the native idiom requires.
inline int prepare_to_wait(WindowBackend& backend) {
    int retries = 0;
    for (;;) {
        if (backend.beginWait() == WaitPlan::ReadyToBlock) return retries;
        backend.drainEvents();
        ++retries;
    }
}

}  // namespace Yeet::Graphics::UI::backend
