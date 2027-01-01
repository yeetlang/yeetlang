// yeet_graphics_ui_frame.h — Yeet Standard Library: Yeet.Graphics.UI (frame scheduler)
//
// The PURE per-frame scheduling decision lifted out of the windowed event loop
// (yeet_graphics_ui.h, Window::run() steps 3–5). Given "now" and the loop's
// timer / scroll-momentum / tooltip state, decide_frame() returns which work is
// due this pass and the next wake deadline — with NO dependency on any widget,
// Blend2D, or XCB. The Window keeps the side effects (fire onTick, tick
// scrollviews, show the tooltip, redraw); this header owns only the arithmetic.
//
// This is a FAITHFUL 1:1 port of the current loop, quirks included (see the
// momentum note below) — it characterizes today's behavior so the loop
// unification (Phase 2) can be refactored against a test, not re-derived.
// Part of the Yeet stdlib: module Yeet.Graphics.UI. Header-only; no Yeet deps.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>
#include <algorithm>

namespace Yeet::Graphics::UI::frame {

// One repeating timer's schedulable state (mirrors the fields Window::_timers
// carries that the loop reads: running flag, next fire time, interval).
struct TimerState {
    bool    running;
    int64_t next_ms;
    int64_t interval_ms;
};

struct Decision {
    int64_t              next_wake;    // INT64_MAX == nothing timed is pending
    std::vector<size_t>  due_timers;   // indices of running timers whose deadline passed
    bool                 momentum_due; // tick scroll momentum this pass
    bool                 tooltip_due;  // show the pending tooltip this pass
};

// Mirrors yeet_graphics_ui.h Window::run() exactly:
//
//   timers  : a non-running timer still contributes now+interval to next_wake;
//             a running timer that is due is reported in due_timers and
//             contributes its POST-reset deadline (now+interval); a running
//             timer not yet due contributes its current next_ms.
//
//   momentum: due iff now >= momentum_next; when due it contributes now+16
//             (~60 fps). NOTE: when NOT due the original adds nothing to
//             next_wake — there is no `else` branch in run(). Preserved verbatim;
//             do not "fix" this here (that would be a behavior change). Momentum
//             only runs hot while a ScrollView has velocity, so an idle frame
//             legitimately contributes no momentum deadline.
//
//   tooltip : when a tooltip is pending and not yet visible, it is due iff
//             now >= hover_start + delay; otherwise it contributes that deadline.
inline Decision decide_frame(int64_t now,
                             const std::vector<TimerState>& timers,
                             int64_t momentum_next,
                             bool    tooltip_pending,
                             bool    tooltip_visible,
                             int64_t tooltip_hover_start,
                             int64_t tooltip_delay_ms) {
    Decision d;
    d.next_wake = INT64_MAX;
    d.momentum_due = false;
    d.tooltip_due = false;

    for (size_t i = 0; i < timers.size(); ++i) {
        const TimerState& t = timers[i];
        if (!t.running) {
            d.next_wake = std::min(d.next_wake, now + t.interval_ms);
            continue;
        }
        if (now >= t.next_ms) {
            d.due_timers.push_back(i);
            d.next_wake = std::min(d.next_wake, now + t.interval_ms);  // post-reset
        } else {
            d.next_wake = std::min(d.next_wake, t.next_ms);
        }
    }

    if (now >= momentum_next) {
        d.momentum_due = true;
        d.next_wake = std::min(d.next_wake, now + 16);
    }
    // (intentionally no else — matches run(): momentum_next does not feed
    //  next_wake when momentum is not due this pass)

    if (tooltip_pending && !tooltip_visible) {
        int64_t tip = tooltip_hover_start + tooltip_delay_ms;
        if (now >= tip) d.tooltip_due = true;
        else            d.next_wake = std::min(d.next_wake, tip);
    }

    return d;
}

}  // namespace Yeet::Graphics::UI::frame
