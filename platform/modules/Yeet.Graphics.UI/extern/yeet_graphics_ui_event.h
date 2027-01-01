// yeet_graphics_ui_event.h — the UI event value type, backend-free.
//
// Extracted from yeet_graphics_ui_widgets.h so that
// yeet_graphics_ui_overlay.h — which must compile ALONE (T3 header isolation) and
// stay backend-free (no Blend2D) — can see a COMPLETE UIEvent for its by-value
// input virtuals `onClick(UIEvent)` / `onKey(UIEvent)`, exactly as
// UIElement::onClick(UIEvent) sees it in the widgets header. Both headers include
// this one; it pulls in no backend, so overlay.h stays isolation-clean.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include <string>
#include <cstdint>

// Shape marks for gen_manifest (the same guard every header in this module uses):
// no-ops in a normal build, clang annotations under -DYEET_GENERATING, undefined
// again at the end so no unprefixed macro escapes (contract R3).
#ifdef YEET_GENERATING
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_PROP
#endif

namespace Yeet::Graphics::UI {

enum class UIEventType {
    /// A click or primary activation of the widget.
    Click,
    /// A key was pressed while the widget had focus.
    KeyPress,
    /// The widget's text content changed.
    TextChanged,
    /// The widget's value changed (slider, number input, …).
    ValueChanged,
    /// A checkbox or toggle switched on or off.
    Toggled,
    /// The selected item or index changed.
    SelectionChanged,
    /// The active tab changed.
    TabChanged,
    /// The scroll position changed.
    ScrollChanged,
    /// The widget gained keyboard focus.
    Focus,
    /// The widget lost keyboard focus.
    Blur,
    /// The pointer entered the widget.
    HoverStart,
    /// The pointer left the widget.
    HoverEnd,
    /// A drag gesture began on the widget.
    DragStart,
    /// The pointer moved during a drag.
    DragMove,
    /// A drag gesture ended.
    DragEnd,
};

struct UIEvent {
    /// The kind of event (click, key press, drag, …).
    YEET_PROP UIEventType     type        = UIEventType::Click;
    /// The event's text payload — typed text, key name, or selected item.
    YEET_PROP ::std::string   stringValue;   // text, key name, selected item text
    /// The event's floating-point payload — e.g. a slider or number-input value.
    YEET_PROP double          floatValue  = 0.0;  // slider / number input value
    /// The event's boolean payload — e.g. a checkbox or toggle state.
    YEET_PROP bool            boolValue   = false; // checkbox / toggle state
    /// The event's integer payload — e.g. a selected or tab index.
    YEET_PROP int64_t         intValue    = 0;    // selected index, tab index
    /// The event's x position, relative to the widget.
    YEET_PROP int64_t         x           = 0;    // widget-local x
    /// The event's y position, relative to the widget.
    YEET_PROP int64_t         y           = 0;    // widget-local y
    /// The event's x position in window-absolute coordinates (drag events).
    YEET_PROP int64_t         wx          = 0;    // window-absolute x (drag events)
    /// The event's y position in window-absolute coordinates (drag events).
    YEET_PROP int64_t         wy          = 0;    // window-absolute y (drag events)
    // Legacy — kept for internal widget use during transition
    /// The ControlBus topic the event was published on.
    YEET_PROP ::std::string   topic;
};

}  // namespace Yeet::Graphics::UI

#undef YEET_PROP
