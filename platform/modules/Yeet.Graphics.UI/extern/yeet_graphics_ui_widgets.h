// yeet_graphics_ui_widgets.h — Yeet Standard Library: UI widgets (backend-agnostic)
// Extracted from yeet_graphics_ui.h. Contains RenderContext, Style, UIElement and
// every widget (layout, containers, controls, Menu/MenuBar/MenuItem, dialogs) —
// everything that renders through RenderContext and is independent of the
// windowing backend (contains no xcb). Included by every UI backend's Window
// (xcb today; headless / Wayland / etc. share this same widget source).
// Dependencies: yeet_core.h, yeet_graphics_theme.h, yeet_foundation_timer.h
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include <sys/stat.h>
#include "yeet_core.h"
#include "yeet_graphics_theme.h"
#include "yeet_foundation_timer.h"
#include "yeet_foundation_controlbus.h"
#include "yeet_graphics_bitmap.h"       // pictures are decoded by Bitmap (U-14)
// The event value type and the overlay layer, both backend-free, both at FILE
// SCOPE (before this header opens its namespace) so their own
// `namespace Yeet::Graphics::UI { … }` does not nest. event.h must precede
// overlay.h: Overlay's input virtuals take UIEvent by value and need it complete.
#include "yeet_graphics_ui_event.h"     // UIEventType + UIEvent (shared value type)
#include "yeet_graphics_ui_overlay.h"   // Overlay + OverlayStack (modality arbiter)

// Rendering backend (Blend2D) + non-windowing platform headers — must precede namespace
#include <blend2d/blend2d.h>
#include <set>          // UIElement::_user_pins (theme-cascade bookkeeping)
#include "yeet_graphics_ui_defaults.h"   // uiDefaults() — the unthemed baseline
#include <time.h>
#include <sys/select.h>
#include <sys/eventfd.h>

// System headers — included at global scope, never inside a namespace.
#include <cstdint>
#include <climits>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <stdexcept>
#include <functional>
#include <iomanip>
#include <unordered_set>
#include <queue>
#include <mutex>
#include <thread>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <unistd.h>
#include <filesystem>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9). No-ops in a normal build;
// [[clang::annotate]] under -DYEET_GENERATING. /// above a marked member is its doc.
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
  #define YEET_GET           [[clang::annotate("yeet:get")]]
  #define YEET_SET           [[clang::annotate("yeet:set")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
  #define YEET_GET
  #define YEET_SET
#endif
// Return nullability (null-safety, Option A): the stub sets "derive_ptr_nullability", so a
// return's nullability is carried by its C++ TYPE — a bare ::std::shared_ptr<T> return is
// nullable (Yeet sees `T?`), a ::Yeet::Core::NonNull<T> return is non-optional (`T`). The
// two itemWithKey: lookups hand back nil for an unknown key (bare); Menu addItem:... always
// constructs its MenuItem (NonNull). No YEET_NULLABLE here any more: bare IS the signal.

namespace Yeet::Graphics::UI {

// ---- Module: UI ----

// ── Render threading ─────────────────────────────────────────────────────────
// blend2d rasterizes a frame across a worker pool when the BLContextCreateInfo
// handed to begin() carries a non-zero thread_count.  The pool self-balances:
// blend2d chops the frame into many small strips and each free worker pulls the
// next one — no manual region assignment.  thread_count == 0 is blend2d's
// synchronous single-threaded mode, i.e. the historical behaviour and the
// correct "off" value.
//
// The count is a property of the machine, decided once at window creation.  It
// is deliberately NOT exposed to Yeetspace — a per-widget knob would only add a
// way to set it wrong and leak the renderer into the widget API.
//
// YEET_RENDER_THREADS is the single escape hatch: set it to 0 to force
// single-threaded (e.g. when debugging a render bug), or to a smaller number
// when the app also runs heavy background compute.  Set YEET_RENDER_THREADS_LOG
// to have the chosen count printed once to stderr.
inline uint32_t _yeet_render_thread_count() {
    if (const char* e = ::std::getenv("YEET_RENDER_THREADS")) {
        char* end = nullptr;
        long v = ::std::strtol(e, &end, 10);
        if (end != e && v >= 0) {
            if (v > 32) v = 32;          // blend2d's practical ceiling
            return (uint32_t)v;
        }
        // Unparseable value falls through to auto-detection.
    }
    unsigned hw = ::std::thread::hardware_concurrency();
    if (hw <= 1) return 0;               // 1 core (or unknown): no pool overhead
    unsigned n = hw - 1;                 // leave a core for the app/event loop
    if (n > 8) n = 8;                    // don't oversubscribe on big machines
    return (uint32_t)n;
}

// The create-info every Window BLContext is begun with — production and
// headless alike, including the re-begin after a resize.
inline BLContextCreateInfo _yeet_render_ctx_info() {
    BLContextCreateInfo ci{};
    ci.thread_count = _yeet_render_thread_count();
    static bool _logged = false;
    if (!_logged && ::std::getenv("YEET_RENDER_THREADS_LOG")) {
        _logged = true;
        ::std::fprintf(stderr, "[yeet.ui] blend2d render threads: %u\n",
                       (unsigned)ci.thread_count);
    }
    return ci;
}

// UIEventType and UIEvent now live in yeet_graphics_ui_event.h (included at file
// scope above), so the backend-free overlay header can see a complete UIEvent for
// its by-value input virtuals. They remain ::Yeet::Graphics::UI types, unchanged.

// ── Numbers from outside ────────────────────────────
// Every size, offset and index a program hands a widget is an Int, and every value a
// Float; the layout code adds, multiplies and casts them freely. Int.max as a gap, a
// content height or a scroll delta overflowed (undefined behaviour — the sanitizers
// flagged dozens of sites), and NaN or an infinity reached float-to-int casts. Rather
// than guard each expression, values are bounded where they come in: a pixel quantity
// to ±2^30 (a billion pixels — far past any surface, and small enough that the sums and
// products the layout forms stay in range), and a Float that is not finite is refused
// by the setter it was given to (the value keeps what it had). This is the module's
// existing convention — setters clamp rather than raise — applied everywhere.
inline constexpr int64_t _UI_PX_MAX = int64_t(1) << 30;
inline int64_t _ui_px(int64_t v) { return v < -_UI_PX_MAX ? -_UI_PX_MAX : (v > _UI_PX_MAX ? _UI_PX_MAX : v); }
inline int64_t _ui_px0(int64_t v) { return v < 0 ? 0 : (v > _UI_PX_MAX ? _UI_PX_MAX : v); }   // a length
inline bool    _ui_finite(double v) { return ::std::isfinite(v); }
// float -> pixel, saturating; NaN is 0
inline int64_t _ui_d2px(double v) {
    if (!(v == v)) return 0;
    if (v >= (double)_UI_PX_MAX) return _UI_PX_MAX;
    if (v <= -(double)_UI_PX_MAX) return -_UI_PX_MAX;
    return (int64_t)v;
}

// ── Text positions ──────────────────────────────────
// The text fields keep their cursor as a byte offset and moved it one BYTE at a time.
// With "é" in the field (set by the program, or pasted) Backspace removed half of the
// character and left a string that is not UTF-8 — and that string is what getText and
// the TextChanged event hand the program. The cursor now moves, and deletes, by whole
// characters (code points). Text that is already broken is stepped over without ever
// reading outside it: a "character" is one byte and up to three continuation bytes.
inline bool    _ui_u8_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }
inline int64_t _ui_u8_prev(const ::std::string& s, int64_t i) {
    int64_t n = (int64_t)s.size(); if (i > n) i = n; if (i <= 0) return 0;
    --i; for (int k = 0; k < 3 && i > 0 && _ui_u8_cont(s[(size_t)i]); ++k) --i;
    return i;
}
inline int64_t _ui_u8_next(const ::std::string& s, int64_t i) {
    int64_t n = (int64_t)s.size(); if (i < 0) i = 0; if (i >= n) return n;
    ++i; for (int k = 0; k < 3 && i < n && _ui_u8_cont(s[(size_t)i]); ++k) ++i;
    return i;
}
// the nearest character boundary at or before i
inline int64_t _ui_u8_snap(const ::std::string& s, int64_t i) {
    int64_t n = (int64_t)s.size(); if (i >= n) return n; if (i <= 0) return 0;
    for (int k = 0; k < 3 && i > 0 && _ui_u8_cont(s[(size_t)i]); ++k) --i;
    return i;
}
// One printable character, as a key delivers it: a single code point, well formed, not
// a control. (The fields took only one-byte keys, and compared the byte as a signed
// char — so nothing outside ASCII could ever be typed.)
inline bool _ui_u8_one_printable(const ::std::string& k) {
    if (k.empty() || k.size() > 4) return false;
    unsigned char c = (unsigned char)k[0];
    size_t want = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
    if (want != k.size()) return false;
    for (size_t i = 1; i < k.size(); ++i) if (!_ui_u8_cont(k[i])) return false;
    if (want == 1) return c >= 32 && c != 127;
    if (want == 2 && c == 0xC2 && (unsigned char)k[1] < 0xA0) return false;   // C1 controls
    return true;
}
// How many undo steps a field keeps, and how much text they may hold together (U-5).
inline constexpr size_t _UI_UNDO_MAX_STEPS = 256;
inline constexpr size_t _UI_UNDO_MAX_BYTES = size_t(32) << 20;

/// A reusable wrapper around an event-handler closure, to share one handler across widgets.
// Closures as objects: `[EventHandler initWithClosure:@(UIEvent)e do:{…}]` lowers to
// a local subclass of this whose fire is the body — the handler IS the closure's object, and
// `self` in the body is that handler (through shared_from_this). The std::function form stays
// for C++ callers and the widget setters.
class EventHandler : public ::std::enable_shared_from_this<EventHandler> {
public:
    ::std::function<void(UIEvent)> _closure;
    EventHandler() = default;
    explicit EventHandler(::std::function<void(UIEvent)> c) : _closure(::std::move(c)) {}
    virtual ~EventHandler() = default;
    virtual void fire(UIEvent event) { if (_closure) _closure(event); }
};

class RenderContext;

// Global wake hook — written by Window::create(), called by markDirty().
static ::std::function<void()> _yeet_wake_hook;

/// A bundle of colours and metrics that overrides the theme for a widget.
struct Style {
    // All from uiDefaults() — a theme still overwrites any of these, since
    // _applyComponentStyle applies the role AFTER resetting to the baseline.
    /// Set the background fill colour.
    YEET_SET YEET_PROP ::std::string backgroundColor  = uiDefaults().defaultBackground;
    /// Set the background colour shown on hover.
    YEET_SET YEET_PROP ::std::string hoverColor        = uiDefaults().defaultHover;
    /// Set the background colour shown while pressed or active.
    YEET_SET YEET_PROP ::std::string activeColor       = uiDefaults().defaultActive;
    /// Set the background colour shown when disabled.
    YEET_SET YEET_PROP ::std::string disabledColor     = uiDefaults().defaultDisabled;
    /// Set the text colour.
    YEET_SET YEET_PROP ::std::string textColor         = uiDefaults().defaultText;
    /// Set the text colour shown on hover.
    YEET_SET YEET_PROP ::std::string hoverTextColor    = uiDefaults().defaultHoverText;
    /// Set the text colour shown when disabled.
    YEET_SET YEET_PROP ::std::string disabledTextColor = uiDefaults().defaultDisabledText;
    /// Set the border colour.
    YEET_SET YEET_PROP ::std::string borderColor       = "";   // empty = no border
    /// Set the border width in pixels.
    YEET_SET YEET_PROP int64_t     borderWidth        = 0;
    /// Set the corner radius in pixels.
    YEET_SET YEET_PROP int64_t     borderRadius       = 0;
    /// Set the accent colour used for highlights and selection.
    YEET_SET YEET_PROP ::std::string accentColor       = uiDefaults().defaultAccent;
    // Recessed area a control sits in — checkbox box, slider channel, scroll
    // well. Empty means "unset", so widgets keep their pre-existing behaviour.
    YEET_PROP ::std::string wellColor         = "";
    // Set only when wellColor carried two colours; both empty means flat.
    YEET_PROP ::std::string wellColorTop      = "";
    YEET_PROP ::std::string wellColorBottom   = "";
    /// Set the top colour of a vertical background gradient.
    YEET_SET YEET_PROP ::std::string topColor          = "";   // empty = use backgroundColor
    /// Set the bottom colour of a vertical background gradient.
    YEET_SET YEET_PROP ::std::string bottomColor       = "";   // empty = use backgroundColor
    /// Set the inner top highlight line colour.
    YEET_SET YEET_PROP ::std::string highlightColor    = "";   // 1px inner-top line, e.g. rgba white
    /// Set the inner bottom shadow line colour.
    YEET_SET YEET_PROP ::std::string shadowLineColor   = "";   // 1px inner-bottom line
    YEET_PROP ::std::string shadowColor       = "";   // empty = no drop shadow
    YEET_PROP int64_t     shadowBlur         = 0;
    YEET_PROP int64_t     shadowOffsetX      = 0;
    YEET_PROP int64_t     shadowOffsetY      = 0;
    /// Set the font size in points.
    YEET_SET YEET_PROP int64_t     fontSize           = uiDefaults().fontSize;
    /// Set the font weight (CSS-like; 600 and up renders bold).
    YEET_SET YEET_PROP int64_t     fontWeight         = uiDefaults().fontWeight;  // CSS-like; >= 600 renders bold (TEXT-1)
    // The role's font file ("fontPath" in the theme). Empty: the theme's default font.
    //
    YEET_PROP ::std::string        fontPath           = "";
    /// Set the inner padding in pixels.
    YEET_SET YEET_PROP int64_t     padding            = uiDefaults().padding;
    // Slider geometry. 0 == "auto" — Slider falls back to its historical
    // frame-derived sizing. See Slider::_thumbRadius()/_trackHalf().
    // Space between tab headers — TabView's strip is hand-drawn, so the
    // container gap does not apply. Defaults to 2 so themes that say nothing
    // keep the spacing they had.
    YEET_PROP int64_t     headerGap          = 2;
    YEET_PROP int64_t     thumbRadius        = 0;
    YEET_PROP int64_t     trackThickness     = 0;
    // Per-edge border colours, CSS order (Top Right Bottom Left, clockwise
    // from the top). Populated from the `borderColor` shorthand; an empty
    // string means no stroke on that edge. borderColorInner* is a second ring,
    // which is what a double bevel needs. `borderColor` above is kept as the
    // representative colour for the many widgets that draw a uniform stroke.
    YEET_PROP ::std::string borderColorTop    = "";
    YEET_PROP ::std::string borderColorRight  = "";
    YEET_PROP ::std::string borderColorBottom = "";
    YEET_PROP ::std::string borderColorLeft   = "";
    YEET_PROP ::std::string borderColorInnerTop    = "";
    YEET_PROP ::std::string borderColorInnerRight  = "";
    YEET_PROP ::std::string borderColorInnerBottom = "";
    YEET_PROP ::std::string borderColorInnerLeft   = "";

    // A bevel proper: OPPOSITE edges carrying different, non-empty colours —
    // that is what a light/dark 3D edge is. An edge merely omitted (a tab's
    // open bottom) is not a bevel, so this stays false there and the flat
    // render paths keep running.
    // Text colour for the current interaction state. Widgets were reaching
    // straight for textColor, so hoverTextColor and disabledTextColor were
    // parsed from every theme and honoured almost nowhere.
    const ::std::string& textFor(bool hovered, bool disabled) const {
        if (disabled && !disabledTextColor.empty()) return disabledTextColor;
        if (hovered  && !hoverTextColor.empty())    return hoverTextColor;
        return textColor;
    }

    bool isBeveled() const {
        auto differs = [](const ::std::string& a, const ::std::string& b) {
            return !a.empty() && !b.empty() && a != b;
        };
        return differs(borderColorTop, borderColorBottom)
            || differs(borderColorLeft, borderColorRight);
    }
    // Any edge that isn't the same as the others needs the per-edge painter.
    bool hasEdgeVariation() const {
        return !(borderColorTop == borderColorRight
              && borderColorRight == borderColorBottom
              && borderColorBottom == borderColorLeft)
            || !borderColorInnerTop.empty();
    }
/// A copy of the baseline widget style.

    static Style defaultStyle() {
        return Style{};  // all defaults above
    }

    // The three presets now derive from uiDefaults() rather than carrying 29
    // literals of their own. They stay distinct — dark() is recessed, raised()
    // has a gradient and depth lines, flat() has no border — but they share one
    // palette instead of three unrelated ones.
    /// A dark-themed preset style.
    static Style dark() {
        const UIDefaults& d = uiDefaults();
        Style s;
        s.backgroundColor  = d.bg;
        s.hoverColor       = d.defaultBackground;
        s.activeColor      = d.defaultAccent;
        s.disabledColor    = d.defaultDisabled;
        s.textColor        = d.defaultText;
        s.hoverTextColor   = d.defaultHoverText;
        s.disabledTextColor= d.defaultDisabledText;
        s.borderColor      = d.border;
        s.borderWidth      = d.borderWidth;
        s.accentColor      = d.defaultAccent;
        return s;
    }
/// A preset style with a raised, bevelled look.

    static Style raised() {
        const UIDefaults& d = uiDefaults();
        Style s;
        s.backgroundColor  = d.raised;
        s.hoverColor       = d.defaultHover;
        s.activeColor      = d.defaultActive;
        s.disabledColor    = d.defaultDisabled;
        s.textColor        = d.onRaised;      // raised sits lighter than surface
        s.hoverTextColor   = d.onRaised;
        s.disabledTextColor= d.defaultDisabledText;
        s.borderColor      = d.border;
        s.borderWidth      = d.borderWidth;
        s.borderRadius     = d.radius;
        s.accentColor      = d.defaultAccent;
        s.topColor         = d.defaultHover;         // subtle vertical gradient
        s.bottomColor      = d.raised;
        return s;
    }
/// A preset style with a flat, borderless look.

    static Style flat() {
        const UIDefaults& d = uiDefaults();
        Style s;
        s.backgroundColor  = d.defaultBackground;
        s.hoverColor       = d.defaultHover;
        s.activeColor      = d.defaultAccent;
        s.disabledColor    = d.defaultDisabled;
        s.textColor        = d.defaultText;
        s.hoverTextColor   = d.defaultHoverText;
        s.disabledTextColor= d.defaultDisabledText;
        s.borderColor      = "";              // flat means no border
        s.borderWidth      = 0;
        s.borderRadius     = d.radius;
        s.accentColor      = d.defaultAccent;
        return s;
    }
};

// Returns a FRESH default Style each call, so it reflects the current
// uiDefaults(). It used to be a static built once at program start, which
// meant mutating uiDefaults() later had no effect — the baseline had already
// captured the old values.
inline Style _yeetDefaultStyle() { return Style{}; }

class Dropdown;  // forward decl — defined after containers

class UIQueue {
public:
    static UIQueue& instance() { static UIQueue q; return q; }
    // ── UI-thread affinity ───────────────────────────────────────────────
    // Records the calling thread as the UI (render/event-loop) thread. Called
    // once at the top of Window::run(). Structural widget mutations issued
    // on this thread run synchronously; those from any other thread are
    // marshalled here so they apply on the UI thread, serialized with render.
    // Identity comes from the one authoritative main lane (A.1 / L0.1), not a
    // private hashed thread id (no hash-collision risk). mark_ui_thread binds the
    // calling thread as the main lane (Window::run and the headless run call this);
    // on_ui_thread asks the lane.
    void mark_ui_thread() {
        ::Yeet::Core::rt::LaneRegistry::instance().main().bind_current_thread();
    }
    // Once the main lane is bound, its identity is authoritative. Before any bind,
    // fall back to "on thread": pre-run construction is single-threaded on the main
    // thread with no render to race. The generated main binds the lane at startup
    // (A.3), before App::main() — so by the time any other thread exists in a real
    // program, "unbound" is unreachable and this is exactly is_current(). The
    // fallback only eases unit tests and embeddings that never bind.
    bool on_ui_thread() const {
        auto& m = ::Yeet::Core::rt::LaneRegistry::instance().main();
        return !m.has_thread() || m.is_current();
    }
    // The mailbox is now the one main lane's (A.2 / L0.2-L0.3). UIQueue is a thin
    // adapter over it, kept for its existing call sites (Window::run drains, widget
    // _ui_post and ControlBus marshalling push). One queue, drained by whoever pumps
    // the main thread — the window's run loop, the headless run, or the generated
    // main at exit — so off-thread work is never stranded in a second queue.
    void push(::std::function<void()> fn) {
        ::Yeet::Core::rt::LaneRegistry::instance().main().post(::std::move(fn));
    }
    void drain() {
        ::Yeet::Core::rt::LaneRegistry::instance().main().drain();
    }
    bool empty() const {
        return ::Yeet::Core::rt::LaneRegistry::instance().main().pending() == 0;
    }
};

// ── applyComponentVisuals ────────────────────────────────────────────────
// Copy a role's VISUAL properties onto a Style. Split out of
// UIElement::_applyComponentStyle so the window chrome can share it:
// ContextMenu, Tooltip, ToastManager and FileDialog are NOT UIElements — they
// are value members of Window, outside the widget tree — so they have no
// _autoRole path and cannot be reached by _reapplyRoles. Window applies
// their roles directly instead, exactly as it already does for MenuBar.
//
// The only thing that differs between the two callers is `has`: a widget
// consults its user pins so an explicit setter outranks the theme, while
// chrome has no setters and passes a plain presence test. Keeping ONE copy
// means a new Style key cannot land for widgets and silently miss chrome.
//
// Layout bounds stay in the UIElement member: chrome sizes itself.
template <typename Pred>
inline void applyComponentVisuals(const ::Yeet::Graphics::Theme::ComponentStyle& cs, Style& style, Pred has) {
    // ── Visual — write a Style field ONLY when the role set its source
    //    key. Presence (via _setKeys), not ""/0 sentinels, decides. This
    //    fixes two old bugs: an unspecified border/shadow no longer stomps
    //    the widget's own default to 0/empty, and "" now correctly means
    //    "explicitly transparent" rather than "leave default".
    if (has("backgroundColor"))   style.backgroundColor   = cs.backgroundColor;
    if (has("hoverColor"))        style.hoverColor        = cs.hoverColor;
    if (has("activeColor"))       style.activeColor       = cs.activeColor;
    if (has("disabledColor"))     style.disabledColor     = cs.disabledColor;
    if (has("textColor"))         style.textColor         = cs.textColor;
    if (has("hoverTextColor"))    style.hoverTextColor    = cs.hoverTextColor;
    if (has("disabledTextColor")) style.disabledTextColor = cs.disabledTextColor;
    if (has("borderColor"))       style.borderColor       = cs.borderColor;
    if (has("borderWidth"))       style.borderWidth       = cs.borderWidth;
    if (has("accentColor"))       style.accentColor       = cs.accentColor;
    if (has("wellColor"))         style.wellColor         = cs.wellColor;
    if (has("wellColorTop"))      style.wellColorTop      = cs.wellColorTop;
    if (has("wellColorBottom"))   style.wellColorBottom   = cs.wellColorBottom;
    if (has("topColor"))          style.topColor          = cs.topColor;
    if (has("bottomColor"))       style.bottomColor       = cs.bottomColor;
    if (has("shadowColor"))       style.shadowColor       = cs.shadowColor;
    if (has("shadowBlur"))        style.shadowBlur        = cs.shadowBlur;
    if (has("shadowOffsetX"))     style.shadowOffsetX     = cs.shadowOffsetX;
    if (has("shadowOffsetY"))     style.shadowOffsetY     = cs.shadowOffsetY;
    if (has("fontSize"))          style.fontSize          = cs.fontSize;
    if (has("fontWeight"))        style.fontWeight        = cs.fontWeight;
    if (has("fontPath"))          style.fontPath          = cs.fontPath;

    // Style currently holds a single radius / single padding, while
    // ComponentStyle carries per-corner / per-side. Map TL / top as the
    // representative until Style is widened (see Style-expansion task).
    // Gated on presence, so it no longer stomps when the role is silent.
    if (has("borderRadiusTL"))    style.borderRadius      = cs.borderRadiusTL;
    if (has("paddingTop"))        style.padding           = cs.paddingTop;

    // Slider geometry — 0 means "auto", handled in Slider itself.
    if (has("headerGap"))         style.headerGap         = cs.headerGap;
    if (has("thumbRadius"))       style.thumbRadius       = cs.thumbRadius;
    if (has("trackThickness"))    style.trackThickness    = cs.trackThickness;
    if (has("borderColorTop"))    style.borderColorTop    = cs.borderColorTop;
    if (has("borderColorRight"))  style.borderColorRight  = cs.borderColorRight;
    if (has("borderColorBottom")) style.borderColorBottom = cs.borderColorBottom;
    if (has("borderColorLeft"))   style.borderColorLeft   = cs.borderColorLeft;
    if (has("borderColorInnerTop"))    style.borderColorInnerTop    = cs.borderColorInnerTop;
    if (has("borderColorInnerRight"))  style.borderColorInnerRight  = cs.borderColorInnerRight;
    if (has("borderColorInnerBottom")) style.borderColorInnerBottom = cs.borderColorInnerBottom;
    if (has("borderColorInnerLeft"))   style.borderColorInnerLeft   = cs.borderColorInnerLeft;

}

// `UIStyleable` — the direct colour setters every built-in widget accepts
// ([w setBackgroundColor:"#…"] etc.). A real C++ base so the Yeet name maps to
// a type of the same name (native wad contract R0); UIElement implements it.
class UIStyleable {
public:
    virtual ~UIStyleable() = default;
    /// Set the element's background colour, overriding the theme.
    YEET_API_AS("setBackgroundColor:")
    virtual void setBackgroundColor(const ::std::string& c) = 0;
    /// Set the element's hover background colour, overriding the theme.
    YEET_API_AS("setHoverColor:")
    virtual void setHoverColor(const ::std::string& c) = 0;
    /// Set the element's pressed/active background colour, overriding the theme.
    YEET_API_AS("setActiveColor:")
    virtual void setActiveColor(const ::std::string& c) = 0;
    /// Set the element's text colour, overriding the theme.
    YEET_API_AS("setTextColor:")
    virtual void setTextColor(const ::std::string& c) = 0;
    /// Set the element's border colour, overriding the theme.
    YEET_API_AS("setBorderColor:")
    virtual void setBorderColor(const ::std::string& c) = 0;
    /// Set the element's accent colour, overriding the theme.
    YEET_API_AS("setAccentColor:")
    virtual void setAccentColor(const ::std::string& c) = 0;
};

// Record-at-render geometry (UI-HITTEST-PROPOSAL Part 1a): a monotonic counter
// bumped once per top-level window render. Each element stamps the pass that
// wrote its _abs_* geometry, so a later reader (hit-testing, popup placement)
// can tell current geometry from stale — an inactive tab panel or a child that
// was clipped away keeps an old id. A single UI thread writes and reads this
// within one frame, so a plain counter needs no atomics.
inline uint64_t& _ui_geom_frame() { static uint64_t f = 0; return f; }

// True while the window is painting the main element tree, during which a Dropdown defers its open
// popup to the window's popup layer (drawn afterwards, unclipped and on top). False elsewhere — e.g.
// inside an overlay, which already paints under a full-window clip — where the popup draws inline.
// Single UI thread toggles and reads this within one render, so it needs no atomics.
inline bool& _ui_defer_popups() { static bool b = false; return b; }

class UIElement : public UIStyleable, public ::std::enable_shared_from_this<UIElement> {
public:
    virtual ~UIElement() = default;
    virtual void render(const ::std::shared_ptr<RenderContext>& ctx) = 0;
    // Minimum size hints — containers guarantee at least this much space.
    // Default 0 = 'give me whatever space is available'.
    virtual int64_t minWidth()  { return 0; }
    virtual int64_t minHeight() { return 0; }
    // overflowH: extra height this element renders BELOW its frame (e.g. open dropdown)
    virtual int64_t overflowH() const { return 0; }
    virtual bool    isSpacer()  const { return false; }  // overridden by Spacer — avoids forward-ref dynamic_cast
    // shadowExtH/W: shadow bleed distance. Containers bubble up max of children.
    virtual int64_t shadowExtH() const {
        if (!style.shadowColor.empty() && style.shadowOffsetY >= 0)
            return style.shadowBlur + style.shadowOffsetY;
        return 0;
    }
    virtual int64_t shadowExtW() const {
        if (!style.shadowColor.empty() && style.shadowOffsetX >= 0)
            return style.shadowBlur + style.shadowOffsetX;
        return 0;
    }
    // Assigned frame — set by Window::addChild or by a container layout pass.
    /// The element's laid-out width, in pixels.
    YEET_PROP YEET_API_AS("frameWidth") int64_t _frame_w = 0;
    /// The element's laid-out height, in pixels.
    YEET_PROP YEET_API_AS("frameHeight") int64_t _frame_h = 0;
    /// The element's x position within its parent, in pixels.
    YEET_PROP YEET_API_AS("frameX") int64_t _frame_x = 0;
    /// The element's y position within its parent, in pixels.
    YEET_PROP YEET_API_AS("frameY") int64_t _frame_y = 0;
    // Absolute window coordinates, recorded during the render pass. _frame_x/y
    // are PARENT-LOCAL and there is no parent pointer to walk, so anything
    // needing window-space geometry for a nested element — a modal scrim
    // re-rendering the panel above itself, hit-testing outside a modal — has
    // no other way to get it. Valid only after a render; stale before the
    // first one, which is fine for both current callers since they run in the
    // same frame, immediately after the tree pass.
    int64_t _abs_x = 0, _abs_y = 0;
    // The rest of the recorded geometry (UI-HITTEST-PROPOSAL 1a): _abs_w/_abs_h
    // is the painted size; _clip_{x0,y0,x1,y1} is the window-absolute VISIBLE
    // rectangle (the element's box intersected with every ancestor's clip);
    // _geom_frame is the render pass that wrote them (see _ui_geom_frame). The
    // parent writes all of these as it renders this child, for every container
    // kind — so the geometry a reader sees is exactly the geometry the painter
    // used ("what you click is what you see"). Valid only after a render; a
    // child not painted this frame keeps a stale _geom_frame on purpose.
    int64_t _abs_w = 0, _abs_h = 0;
    int64_t _clip_x0 = 0, _clip_y0 = 0, _clip_x1 = 0, _clip_y1 = 0;
    uint64_t _geom_frame = 0;
    // Record this child's painted geometry. ox/oy and the clip corners are in
    // window-absolute (canvas) space; w/h is the painted size. Called from each
    // container's render at the point it positions and clips this child, and
    // only on the painted path, so _geom_frame marks "painted this frame".
    void _recordGeom(double ox, double oy, int64_t w, int64_t h,
                     double cx0, double cy0, double cx1, double cy1) {
        _abs_x = (int64_t)ox; _abs_y = (int64_t)oy;
        _abs_w = w;           _abs_h = h;
        _clip_x0 = (int64_t)cx0; _clip_y0 = (int64_t)cy0;
        _clip_x1 = (int64_t)(cx1 > cx0 ? cx1 : cx0);
        _clip_y1 = (int64_t)(cy1 > cy0 ? cy1 : cy0);
        _geom_frame = _ui_geom_frame();
    }
    bool _enabled = true;
    bool _visible = true;
    ::std::string _tooltip_text;  // empty = no tooltip
    /// Set the tooltip text shown on hover.
    YEET_API_AS("setTooltip:")
    void setTooltip(const ::std::string& t) { _tooltip_text = t; }
    // ── _ui_post: thread-safe widget mutation ────────────────────────────
    // Call this from ANY thread to safely modify widget state.
    // Direct field writes from a background thread are a data race.
    // _ui_post schedules the mutation to run on the UI thread instead.
    //
    // THIS IS THE SINGLE FUNNEL for all widget-state mutation. Every value,
    // geometry and content setter routes through it so marshaling is uniform
    // (T4): on the UI thread the fast path applies synchronously, so on-thread
    // callers pay nothing and behaviour is unchanged; off-thread callers are
    // marshaled instead of racing the render walk. A new setter that writes a
    // widget field directly instead of through _ui_post is a thread-safety bug.
    //
    // Safety mechanism: captures a weak_ptr to this widget, not a raw
    // pointer or shared_ptr. If the widget is destroyed before the lambda
    // runs (e.g. window closed while a background fetch is in-flight),
    // weak.lock() returns null and the mutation is silently dropped.
    // No crash, no dangling pointer, no stale write.
    //
    // After pushing, calls _yeet_wake_hook() if set. The hook writes to
    // the eventfd (_wake_fd), which wakes the select() in run() so the
    // mutation is applied in the next frame — not on the next user event.
    void _ui_post(::std::function<void(UIElement*)> fn) {
        // Fast path: already on the UI thread — apply now. Keeps synchronous
        // callers working (startup tree-building, main-thread setters) and is
        // REQUIRED for structural mutation, which builds the tree on the main
        // thread before run() and cannot be deferred to the first drain.
        if (UIQueue::instance().on_ui_thread()) { fn(this); return; }
        // Off the UI thread (a worker): run it on the UI thread and WAIT for it (Homelane D18,
        // every cross-lane call is synchronous; rt::yeet_run_on_home posts to lane 0,
        // whose mailbox UIQueue is, and parks until the frame loop has run it). weak_ptr so a
        // widget destroyed before the drain drops the mutation instead of dangling. The wake
        // hook pokes the frame loop's eventfd so the drain is now, not the next user event.
        auto weak = ::std::weak_ptr<UIElement>(shared_from_this());
        auto hook = _yeet_wake_hook;
        ::Yeet::Core::rt::yeet_run_on_home(&::Yeet::Core::rt::LaneRegistry::instance().main(), "_ui_post", "UIElement",
            [weak, fn]() { if (auto self = weak.lock()) fn(self.get()); },
            hook);
    }
    bool _dirty = true;  // true = needs repaint this frame
    /// Show or hide the element.
    YEET_API_AS("setVisible:")
    void setVisible(bool v) { _ui_post([v](UIElement* e){ e->_visible = v; e->_dirty = true; }); }
    /// Enable or disable the element.
    YEET_API_AS("setEnabled:")
    void setEnabled(bool v) { _ui_post([v](UIElement* e){ e->_enabled = v; e->_dirty = true; }); }
    /// The element's visual properties (colors, padding, font, border); read and set as `self.style`.
    YEET_PROP Style style = _yeetDefaultStyle();

    // ── Theme cascade bookkeeping ────────────────────────────────────────
    // _base_style is this widget's style with NO role applied: the built-in
    // default, plus anything an explicit setter or container propagation has
    // put there. _applyComponentStyle resets to it before applying a role, so
    // a field the incoming role does not declare reverts here rather than
    // silently retaining the OUTGOING theme's value.
    //
    // _user_pins names fields written by an explicit per-widget setter. Those
    // are never reset and never overwritten by a role — an explicit override
    // outranks the theme, matching the contract UIContainerBase::addKid
    // already documents for propagation.
    Style _base_style = _yeetDefaultStyle();
    ::std::set<::std::string> _user_pins;
    bool _isPinned(const char* k) const { return _user_pins.count(k) > 0; }
    // Adopt a whole style as the new baseline (propagation / setStyle).
    // Does NOT pin: a propagated or wholesale-assigned style is still a
    // default that a role may legitimately re-theme.
    void _adoptStyle(const Style& s) { style = s; _base_style = s; }
    /// Apply a Style to the element, overriding the theme's defaults.
    YEET_API_AS("setStyle:")
    void setStyle(const Style& s) { _adoptStyle(s); markDirty(); }

    // Layout bounds — set by applyRole() or manually
    int64_t _min_w = 0, _max_w = 99999, _min_h = 0, _max_h = 99999;
    int64_t _base_min_w = 0, _base_max_w = 99999, _base_min_h = 0, _base_max_h = 99999;
    void setMinHeight(int64_t h) { _min_h = _base_min_h = h; _user_pins.insert("minHeight"); }
    void setMaxHeight(int64_t h) { _max_h = _base_max_h = h; _user_pins.insert("maxHeight"); }
    ::std::string _role;
    // ── applyRole: connect a widget to the theme system ──────────────────
    // Looks up role (e.g. 'primaryButton') in ThemeRegistry, which
    // reads the currently loaded JSON theme file. The ComponentStyle result
    // is then mapped onto this widget's Style (colors, font size, padding)
    // and its layout constraints (_min_w, _min_h, etc.).
    //
    // Called from Yeet: [widget applyRole:"primaryButton"]
    // Also called automatically when reloadTheme() is used to switch themes.
    //
    // If the role is not found in the theme, the widget keeps its default
    // Style (dark navy, readable defaults). No crash, no blank widget.
    // Core: map a resolved ComponentStyle onto this widget's Style + layout.
    // Presence-driven — only keys the role explicitly set are written.
    void _applyComponentStyle(const ::Yeet::Graphics::Theme::ComponentStyle& cs) {
        // A role may write a field only if it declares it AND the field has
        // not been pinned by an explicit per-widget setter.
        auto has = [&](const char* k){ return cs.isSet(k) && !_isPinned(k); };

        // ── Baseline reset ───────────────────────────────────────────────
        // Without this the apply below is purely additive, so on a theme
        // switch every field the INCOMING role omits keeps the OUTGOING
        // theme's value. That is how a Warm theme's topColor/bottomColor
        // survived a switch to Ocean and kept drawStyle on its gradient
        // branch, hiding Ocean's flat backgroundColor entirely.
        //
        // _base_style already carries any explicitly-set values (the setters
        // write both), so restoring from it preserves pinned fields for free.
        style = _base_style;
        if (!_isPinned("minWidth"))  _min_w = _base_min_w;
        if (!_isPinned("maxWidth"))  _max_w = _base_max_w;
        if (!_isPinned("minHeight")) _min_h = _base_min_h;
        if (!_isPinned("maxHeight")) _max_h = _base_max_h;

        // ── Layout bounds — only when the role actually specifies them, so
        //    applying a role that says nothing about size no longer resets a
        //    widget's bounds to ComponentStyle's 0/99999 defaults.
        if (has("minWidth"))  _min_w = cs.minWidth;
        if (has("maxWidth"))  _max_w = cs.maxWidth;
        if (has("minHeight")) _min_h = cs.minHeight;
        if (has("maxHeight")) _max_h = cs.maxHeight;

        // The visual copy lives in applyComponentVisuals so the window chrome
        // (ContextMenu/Tooltip/ToastManager/FileDialog), which is not part of
        // the widget tree, is themed by the very same code.
        applyComponentVisuals(cs, style, has);

        // DEFERRED — these have a ComponentStyle source but no Style target
        // yet, so they need Style + renderer/layout support, not just this
        // bridge: focusColor, margin, per-corner radius, per-side
        // padding. Tracked as the Style-expansion follow-on.

        markDirty();
    }

    // Explicit role application — [widget applyRole:"primaryButton"].
    // An UNKNOWN role is a true no-op: _role is left intact. This matters
    // because a widget may already carry an auto-applied class role (e.g.
    // "Label"); a stale or renamed role string ("label") must not clobber it,
    // or the widget would fail to re-theme on the next theme switch.
    /// Apply a named visual role from the active theme (e.g. "primary", "danger"), setting the element's colours and metrics.
    void applyRole(const ::std::string& role) {
        if (!::Yeet::Graphics::Theme::ThemeRegistry::instance().hasRole(role)) return;
        _role = role;
        _applyComponentStyle(::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor(role));
    }

    // Auto-apply by widget class — called from each widget's constructor.
    // Always records _role (even if no theme is loaded yet) so the widget
    // themes once a theme is loaded and re-themes on every switch via
    // _reapplyRoles. Bare-default widgets (no theme key, e.g. Button) simply
    // never call this.
    void _autoRole(const ::std::string& role) {
        _role = role;
        if (::Yeet::Graphics::Theme::ThemeRegistry::instance().hasRole(role))
            _applyComponentStyle(::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor(role));
    }
    void markDirty() {
        _dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // Individual style setters — work on any widget directly.
    // [widget setBackgroundColor:"#..."] → widget->style.backgroundColor = "#..."
    // Each writes the live style AND the baseline, then pins the field so a
    // later theme switch cannot take it back.
    void setBackgroundColor(const ::std::string& c) override { _ui_post([c](UIElement* e){ e->style.backgroundColor = e->_base_style.backgroundColor = c; e->_user_pins.insert("backgroundColor"); e->_dirty = true; }); }
    void setHoverColor(const ::std::string& c) override { _ui_post([c](UIElement* e){ e->style.hoverColor = e->_base_style.hoverColor = c; e->_user_pins.insert("hoverColor"); e->_dirty = true; }); }
    void setActiveColor(const ::std::string& c) override { _ui_post([c](UIElement* e){ e->style.activeColor = e->_base_style.activeColor = c; e->_user_pins.insert("activeColor"); e->_dirty = true; }); }
    void setTextColor(const ::std::string& c) override { _ui_post([c](UIElement* e){ e->style.textColor = e->_base_style.textColor = c; e->_user_pins.insert("textColor"); e->_dirty = true; }); }
    void setBorderColor(const ::std::string& c) override { _ui_post([c](UIElement* e){ e->style.borderColor = e->_base_style.borderColor = c; e->_user_pins.insert("borderColor"); e->_dirty = true; }); }
    void setAccentColor(const ::std::string& c) override { _ui_post([c](UIElement* e){ e->style.accentColor = e->_base_style.accentColor = c; e->_user_pins.insert("accentColor"); e->_dirty = true; }); }
};

class UIControl : public UIElement {
public:
    // Built-in interaction state — managed by the platform, read-only from Yeet.
    /// Whether the control is currently pressed.
    YEET_PROP bool controlPressed = false;
    /// Whether the pointer is currently hovering the control.
    YEET_PROP bool controlHovered = false;
    // Direct event handler — a widget owns an EventHandler object.
    // Set via [widget onClick:@(UIEvent)ev with:<> do:{}] (sugar) or
    // [widget onClick:handler] with a shared EventHandler.
    ::std::shared_ptr<EventHandler> _event_handler;
    void setEventHandler(::std::shared_ptr<EventHandler> h) { _event_handler = ::std::move(h); }
    // Internal helper — called by UIClickable::setPressed to avoid
    // accessing _yeet_wake_hook through an external pointer.
    void _set_pressed(bool p) {
        controlPressed = p; _dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    virtual void onHover(UIEvent e) {
        controlHovered = (e.type == UIEventType::HoverStart);
        _dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    virtual void onFocus(UIEvent e) {}
    virtual void onBlur(UIEvent e) {}
    // ── Focus/blur events (Gap 2) ──────────────────────────────────────
    bool _focused = false;  // single focus cache; written ONLY by the window's setFocus
    ::std::shared_ptr<EventHandler> _on_focus;
    ::std::shared_ptr<EventHandler> _on_blur;
    void setOnFocus(::std::shared_ptr<EventHandler> h) { _on_focus = ::std::move(h); }
    void setOnBlur (::std::shared_ptr<EventHandler> h) { _on_blur  = ::std::move(h); }
    virtual void _fillFocusEvent(UIEvent&) {}
    virtual void _onGainFocus()   {}
    virtual void _onResignFocus() {}
    void _fireFocus() { if (_on_focus) { UIEvent e; e.type = UIEventType::Focus; _fillFocusEvent(e); _on_focus->fire(e); } }
    void _fireBlur()  { if (_on_blur)  { UIEvent e; e.type = UIEventType::Blur;  _fillFocusEvent(e); _on_blur->fire(e); } }
};

// Focus authority — implemented by the window. Widgets route every focus
// change through this single choke point via the global pointer below.
class IFocusManager {
public:
    virtual ~IFocusManager() = default;
    virtual void setFocus(const ::std::shared_ptr<UIControl>& w) = 0;
    virtual void requestBlur(UIControl* w) = 0;
};
static IFocusManager* _yeet_focus_manager = nullptr;

class UIClickable {
public:
    virtual ~UIClickable() = default;
    virtual void onClick(UIEvent e) = 0;
    // Platform-called — updates controlPressed on the UIControl base.
    // Defined after UIControl is fully declared (forward-ref issue).
    virtual void setPressed(bool p);
};

// UIClickable::setPressed — defined after both UIControl and UIClickable are declared.
inline void UIClickable::setPressed(bool p) {
    if (auto* ctrl = dynamic_cast<UIControl*>(this)) ctrl->_set_pressed(p);
}

// Draggable mixin — implement to receive drag events
class UIDraggable {
public:
    virtual ~UIDraggable() = default;
    virtual void onDragStart(UIEvent e) = 0;
    virtual void onDragMove(UIEvent e) = 0;  // x/y = current window coords
    virtual void onDragEnd(UIEvent e) = 0;
};

class UIEditable {
public:
    virtual ~UIEditable() = default;
    virtual void onChange(UIEvent e) = 0;
};


struct ElementEntry {
    ::std::shared_ptr<UIElement> elem;
    int64_t x, y, w, h;
    // Layout rule — how this element responds to window resize
    // Stored as fractions of window size at addChild time.
    // If fx/fy/fw/fh are set (>0), they override x/y/w/h on resize.
    double fx = -1, fy = -1, fw = -1, fh = -1;  // -1 = fixed pixel
};

// ── Images on disk ──────────────────────────────────
// drawImage: and the Image widget each kept a map from path to decoded picture, for
// ever. Every picture a program ever showed stayed in memory (200 thumbnails of
// 1000x1000: 765 MB); a file that changed on disk was never read again; a file that
// could not be read was opened again on EVERY frame; a 5 MB PNG of 12000x12000 took
// 552 MB; and a path that named a FIFO stopped the UI thread inside open(). One cache
// now, for both:
//   • only regular files are opened, of at most 64 MiB, and a picture is decoded only
//     if its header says it has at most 64 million pixels — and by Bitmap's decoder,
//     not Blend2D's (U-14, below);
//   • a file is looked at again at most once a second, and reloaded when its size or
//     modification time changed — a failure is remembered for that second too;
//   • decoded pictures share a 256 MiB budget; the least recently drawn go first.
struct _UIImageCache {
    struct Entry { BLImage img; bool ok = false; int64_t mtime_ns = 0, size = -1, checked_ms = 0; uint64_t used = 0; size_t bytes = 0; };
    ::std::unordered_map<::std::string, Entry> _map;
    uint64_t _tick = 0; size_t _total = 0;
    static constexpr size_t  BUDGET_BYTES = size_t(256) << 20;
    static constexpr int64_t MAX_FILE     = int64_t(64) << 20;
    static constexpr int64_t MAX_PIXELS   = int64_t(64) * 1000 * 1000;
    static constexpr size_t  MAX_ENTRIES  = 4096;
    static _UIImageCache& get() { static _UIImageCache c; return c; }
    static int64_t _now_ms() {
        using namespace ::std::chrono;
        return (int64_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    // The decoded picture for `path`, or nullptr. The pointer is good until the next call.
    const BLImage* find(const ::std::string& path) {
        int64_t now = _now_ms();
        auto it = _map.find(path);
        if (it != _map.end() && now - it->second.checked_ms < 1000) {
            it->second.used = ++_tick;
            return it->second.ok ? &it->second.img : nullptr;
        }
        struct ::stat st{};
        bool reg = path.find('\0') == ::std::string::npos && !path.empty()
                && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
        int64_t mtime = reg ? (int64_t)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec : 0;
        int64_t size  = reg ? (int64_t)st.st_size : -1;
        if (it != _map.end() && it->second.mtime_ns == mtime && it->second.size == size) {
            it->second.checked_ms = now; it->second.used = ++_tick;
            return it->second.ok ? &it->second.img : nullptr;
        }
        Entry e; e.mtime_ns = mtime; e.size = size; e.checked_ms = now; e.used = ++_tick;
        if (reg && size > 0 && size <= MAX_FILE) {
            ::std::vector<uint8_t> data((size_t)size);
            size_t got = 0;
            if (FILE* f = ::fopen(path.c_str(), "rb")) { got = ::fread(data.data(), 1, data.size(), f); ::fclose(f); }
            // U-14: the bytes are decoded by Yeet.Graphics.Bitmap (the vendored stb_image),
            // not by Blend2D. Blend2D's PNG reader walks past the end of a file that stops
            // after its header: a 33-byte "picture" was a SIGSEGV for any program that
            // showed it. Blend2D is built from upstream by install_deps.sh, so its
            // decoders are whatever that day's source was; Bitmap's is in the repository,
            // has a size limit of its own, and reports failure with an exception.
            int64_t iw = 0, ih = 0;
            if (got > 0 && ::Yeet::Graphics::Bitmap::Bitmap::probe(data.data(), got, iw, ih)
                && iw <= 16384 && ih <= 16384 && iw * ih <= MAX_PIXELS) {
                try {
                    data.resize(got);
                    auto bmp = ::Yeet::Graphics::Bitmap::Bitmap::fromBytes(::Yeet::Core::Bytes(::std::move(data)));
                    BLImageData px{};
                    if (bmp->get_isValid()
                        && e.img.create((int)bmp->_w, (int)bmp->_h, BL_FORMAT_PRGB32) == BL_SUCCESS
                        && e.img.make_mutable(&px) == BL_SUCCESS && px.pixel_data) {
                        const uint8_t* src = bmp->_rgba.data();
                        for (int64_t y = 0; y < bmp->_h; ++y) {
                            uint32_t* row = (uint32_t*)((uint8_t*)px.pixel_data + y * px.stride);
                            for (int64_t x = 0; x < bmp->_w; ++x, src += 4) {
                                uint32_t a = src[3];                     // straight RGBA -> premultiplied ARGB
                                uint32_t r = (src[0] * a + 127) / 255, g = (src[1] * a + 127) / 255, b = (src[2] * a + 127) / 255;
                                row[x] = (a << 24) | (r << 16) | (g << 8) | b;
                            }
                        }
                        e.ok = true;
                        e.bytes = (size_t)bmp->_w * (size_t)bmp->_h * 4;
                    }
                } catch (...) { e.ok = false; }                          // not a picture after all
            }
        }
        if (it != _map.end()) _total -= it->second.bytes;
        _total += e.bytes;
        _map[path] = ::std::move(e);
        // over budget, or too many names: drop the least recently drawn (never this one)
        while ((_total > BUDGET_BYTES || _map.size() > MAX_ENTRIES) && _map.size() > 1) {
            auto victim = _map.end();
            for (auto i = _map.begin(); i != _map.end(); ++i) {
                if (i->first == path) continue;
                if (_total > BUDGET_BYTES && i->second.bytes == 0 && _map.size() <= MAX_ENTRIES) continue;
                if (victim == _map.end() || i->second.used < victim->second.used) victim = i;
            }
            if (victim == _map.end()) break;
            _total -= victim->second.bytes; _map.erase(victim);
        }
        auto& cur = _map[path];
        return cur.ok ? &cur.img : nullptr;
    }
};

class RenderContext {
public:
    BLContext* _ctx;        // Blend2D drawing context (not owned)
    double     _ox = 0, _oy = 0;  // element-local origin offset
    // Absolute clip bounds in canvas coordinates — maintained in software
    // because BLContext has no get_clip_box() getter.  Initialised to
    // the full window; narrowed at each container nesting level.
    double _cx0 = 0, _cy0 = 0, _cx1 = 1e9, _cy1 = 1e9;

    RenderContext(BLContext* ctx, double ox=0, double oy=0,
                      double cx0=0, double cy0=0, double cx1=1e9, double cy1=1e9)
        : _ctx(ctx), _ox(ox), _oy(oy), _cx0(cx0), _cy0(cy0), _cx1(cx1), _cy1(cy1) {}

    // Clip extent of this context. For the window-scale context the overlay stack
    // hands an Overlay (clip box 0,0 .. winW,winH), these are the window size — so
    // an overlay reads its drawing area from the context and the overlay `render`
    // virtual stays single-arg, exactly like UIElement's.
    /// The width of this context's drawing area, in pixels.
    int64_t width()  const { return (int64_t)(_cx1 - _cx0); }
    /// The height of this context's drawing area, in pixels.
    int64_t height() const { return (int64_t)(_cy1 - _cy0); }

    // Parse '#rrggbb' or '#rgb' -> BLRgba32
    static BLRgba32 _parse(const ::std::string& hex) {
        ::std::string h = hex;
        if (!h.empty() && h[0] == '#') h = h.substr(1);
        // Expand shorthand: #RGB -> #RRGGBB, #RGBA -> #RRGGBBAA
        if (h.size() == 3) {
            h = ::std::string(2,h[0])+::std::string(2,h[1])+::std::string(2,h[2]);
        } else if (h.size() == 4) {
            h = ::std::string(2,h[0])+::std::string(2,h[1])+::std::string(2,h[2])+::std::string(2,h[3]);
        }
        if (h.size() != 6 && h.size() != 8) return BLRgba32(0xFF000000);
        // Guard: every char must be a hex digit. A malformed value (a bad
        // hex, or an unresolved theme token like "$surface") must NOT reach
        // stoul, which throws std::invalid_argument and aborts the app.
        for (char _c : h) if (!::std::isxdigit((unsigned char)_c)) return BLRgba32(0xFF000000);
        uint32_t r = ::std::stoul(h.substr(0,2),nullptr,16);
        uint32_t g = ::std::stoul(h.substr(2,2),nullptr,16);
        uint32_t b = ::std::stoul(h.substr(4,2),nullptr,16);
        uint32_t a = (h.size() == 8) ? ::std::stoul(h.substr(6,2),nullptr,16) : 0xFF;
        return BLRgba32((a<<24)|(r<<16)|(g<<8)|b);
    }

    // Rectangular clip in element-local coordinates, applied to whichever
    // context is CURRENTLY active. This matters inside a RoundedClip scope,
    // where the active context is the offscreen buffer -- clipping the window
    // context there would constrain a surface nothing is being drawn on, and
    // the content being drawn would go unclipped.
    void pushClip(int64_t x, int64_t y, int64_t w, int64_t h) {
        _ctx->save();
        _ctx->clip_to_rect(BLRect(x + _ox, y + _oy, w, h));
    }
    void popClip() { _ctx->restore(); }
    /// Fill an axis-aligned rectangle with a solid colour.

    YEET_API_AS("fillRect:y:width:height:color:")
    void fillRect(int64_t x, int64_t y, int64_t w, int64_t h, const ::std::string& color) {
        _ctx->set_fill_style(_parse(color));
        _ctx->fill_rect(BLRect(x+_ox, y+_oy, w, h));
    }

    // ── RoundedClip ──────────────────────────────────────────────────────
    // Crop everything drawn inside a scope to a rounded rectangle, so a
    // container can round its own corners without every child knowing about
    // the radius.
    //
    // Blend2D cannot do this directly: its whole clipping surface is
    // clip_to_rect (integer and double) plus restore_clipping. There is no
    // path clip. So the scope redirects this RenderContext at an offscreen
    // PRGB32 buffer, lets the children draw in ignorance, then masks the
    // buffer with BL_COMP_OP_DST_IN against a rounded rect -- keeping only
    // pixels inside the shape -- and blits the result back.
    //
    // Radius 0 is the fast path and allocates nothing, so square themes pay
    // nothing for the capability. Everything else costs one w*h buffer and
    // one blit per repaint, which is why this is a scope a container opts
    // into rather than something the render pass does everywhere.
    //
    // Usage:
    //     { RenderContext::RoundedClip clip(*ctx, x, y, w, h, radius);
    //       ...draw children in element-local coordinates as usual... }
    //     // buffer is masked and composited when the scope exits
    class RoundedClip {
        RenderContext& _rc;
        BLContext*     _saved_ctx;
        double         _saved_ox, _saved_oy;
        BLImage        _img;
        BLContext      _buf;
        double         _x, _y, _w, _h;
        double         _saved_cx0 = 0, _saved_cy0 = 0, _saved_cx1 = 0, _saved_cy1 = 0;
        int64_t        _r;
        bool           _active = false;
    public:
        RoundedClip(RenderContext& rc, int64_t x, int64_t y,
                    int64_t w, int64_t h, int64_t radius)
            : _rc(rc), _saved_ctx(rc._ctx), _saved_ox(rc._ox), _saved_oy(rc._oy),
              _x((double)x), _y((double)y), _w((double)w), _h((double)h), _r(radius) {
            if (radius <= 0 || w <= 0 || h <= 0) return;
            if (_img.create((int)w, (int)h, BL_FORMAT_PRGB32) != BL_SUCCESS) return;
            if (_buf.begin(_img) != BL_SUCCESS) return;
            _buf.clear_all();
            // Children draw in element-local coords; landing them at the
            // buffer's origin means cancelling the element origin exactly.
            //
            // The software clip bounds are CANVAS-space, so they must shift by
            // the same delta or the two coordinate systems mix and children get
            // clipped against a rectangle from the wrong space. Everything
            // inside the scope is therefore consistently buffer-space --
            // EXCEPT _abs_x/_abs_y, which must stay canvas-absolute because the
            // modal scrim and hit-testing read them. Callers that record those
            // must use saved_ox()/saved_oy(), not _ox/_oy.
            _saved_cx0 = rc._cx0; _saved_cy0 = rc._cy0;
            _saved_cx1 = rc._cx1; _saved_cy1 = rc._cy1;
            double ddx = _x + _saved_ox, ddy = _y + _saved_oy;
            _rc._ctx = &_buf;
            _rc._ox  = -_x;
            _rc._oy  = -_y;
            _rc._cx0 = _saved_cx0 - ddx; _rc._cx1 = _saved_cx1 - ddx;
            _rc._cy0 = _saved_cy0 - ddy; _rc._cy1 = _saved_cy1 - ddy;
            _active  = true;
        }
        ~RoundedClip() {
            if (!_active) return;
            // Erase the CORNERS rather than preserve the interior.
            //
            // The obvious move -- DST_IN against a filled rounded rect -- does
            // not work: a composite operator only touches pixels the fill
            // actually covers, so DST_IN keeps everything inside the shape and
            // never writes the corners at all, leaving them fully intact. The
            // mask has to be the inverse region.
            //
            // Even-odd winding over {outer rect, rounded rect} gives exactly
            // that: the interior is covered twice (even, unfilled) and the
            // four corner slivers once (odd, filled). DST_OUT then clears them.
            BLPath mask;
            mask.add_rect(BLRect(0, 0, _w, _h));
            mask.add_round_rect(BLRoundRect(0, 0, _w, _h, (double)_r));
            _buf.set_fill_rule(BL_FILL_RULE_EVEN_ODD);
            _buf.set_comp_op(BL_COMP_OP_DST_OUT);
            _buf.set_fill_style(BLRgba32(0xFFFFFFFFu));
            _buf.fill_path(mask);
            _buf.end();
            _rc._ctx = _saved_ctx;
            _rc._ox  = _saved_ox;
            _rc._oy  = _saved_oy;
            _rc._cx0 = _saved_cx0; _rc._cy0 = _saved_cy0;
            _rc._cx1 = _saved_cx1; _rc._cy1 = _saved_cy1;
            _rc._ctx->blit_image(BLPoint(_x + _saved_ox, _y + _saved_oy), _img);
        }
        RoundedClip(const RoundedClip&) = delete;
        RoundedClip& operator=(const RoundedClip&) = delete;
        bool active() const { return _active; }
        // Canvas-space origin as it was BEFORE the redirect. Anything that has
        // to stay canvas-absolute inside the scope -- _abs_x/_abs_y above all
        // -- must be computed from these, never from the live _ox/_oy.
        double saved_ox() const { return _saved_ox; }
        double saved_oy() const { return _saved_oy; }
    };

    // fillGradientV — vertical linear gradient, top to bottom
    /// Fill a box with a vertical gradient between a top and bottom colour.
    void fillGradientV(int64_t x, int64_t y, int64_t w, int64_t h,
                       const ::std::string& topColor, const ::std::string& bottomColor) {
        BLGradient g(BLLinearGradientValues(0, y+_oy, 0, y+_oy+h));
        g.add_stop(0.0, _parse(topColor));
        g.add_stop(1.0, _parse(bottomColor));
        _ctx->set_fill_style(g);
        _ctx->fill_rect(BLRect(x+_ox, y+_oy, w, h));
    }

    // fillRoundedRect — filled rect with corner radius
    /// Fill a rectangle with rounded corners of the given radius.
    YEET_API_AS("fillRoundedRect:y:width:height:radius:color:")
    void fillRoundedRect(int64_t x, int64_t y, int64_t w, int64_t h,
                         int64_t radius, const ::std::string& color) {
        if (radius <= 0) { fillRect(x, y, w, h, color); return; }
        _ctx->set_fill_style(_parse(color));
        _ctx->fill_round_rect(BLRoundRect(x+_ox, y+_oy, w, h, radius));
    }

    // fillGradientVRounded — vertical gradient with corner radius
    void fillGradientVRounded(int64_t x, int64_t y, int64_t w, int64_t h,
                              int64_t radius, const ::std::string& topColor,
                              const ::std::string& bottomColor) {
        BLGradient g(BLLinearGradientValues(0, y+_oy, 0, y+_oy+h));
        g.add_stop(0.0, _parse(topColor));
        g.add_stop(1.0, _parse(bottomColor));
        _ctx->set_fill_style(g);
        if (radius <= 0) _ctx->fill_rect(BLRect(x+_ox, y+_oy, w, h));
        else _ctx->fill_round_rect(BLRoundRect(x+_ox, y+_oy, w, h, radius));
    }

    // drawRoundedRect — stroked rect with corner radius
    /// Stroke the outline of a rounded rectangle with the given corner radius and line width.
    YEET_API_AS("drawRoundedRect:y:width:height:radius:strokeWidth:color:")
    void drawRoundedRect(int64_t x, int64_t y, int64_t w, int64_t h,
                         int64_t radius, double sw, const ::std::string& color) {
        if (color.empty()) return;   // unset means NO stroke (_parse("") is black)
        _ctx->set_stroke_style(_parse(color));
        _ctx->set_stroke_width(sw);
        double inset = sw * 0.5;
        if (radius <= 0)
            _ctx->stroke_rect(BLRect(x+_ox+inset, y+_oy+inset, w-sw, h-sw));
        else
            _ctx->stroke_round_rect(BLRoundRect(x+_ox+inset, y+_oy+inset, w-sw, h-sw, radius));
    }
    /// Stroke the outline of an axis-aligned rectangle.

    YEET_API_AS("drawRect:y:width:height:color:")
    void drawRect(int64_t x, int64_t y, int64_t w, int64_t h, const ::std::string& color) {
        if (color.empty()) return;   // unset means NO stroke (_parse("") is black)
        _ctx->set_stroke_style(_parse(color));
        _ctx->set_stroke_width(1.0);
        _ctx->stroke_rect(BLRect(x+_ox+0.5, y+_oy+0.5, w-1, h-1));
    }

    // fillArc / drawArc — angles in degrees, 0=3 o'clock, CCW positive
    /// Fill a pie/arc wedge within the given box, from a start angle through a sweep (degrees).
    YEET_API_AS("fillArc:y:width:height:startAngle:sweep:color:")
    void fillArc(int64_t x, int64_t y, int64_t w, int64_t h,
                 int64_t startDeg, int64_t sweepDeg, const ::std::string& color) {
        _ctx->set_fill_style(_parse(color));
        double cx = x+_ox + w*0.5, cy = y+_oy + h*0.5;
        double rx = w*0.5, ry = h*0.5;
        double a1 = startDeg * M_PI / 180.0;
        double a2 = (startDeg + sweepDeg) * M_PI / 180.0;
        // Build ellipse path via save/restore + scale
        _ctx->save();
        _ctx->translate(BLPoint(cx, cy));
        _ctx->scale(BLPoint(rx, ry));
        BLPath path;
        if (sweepDeg != 360) path.move_to(0, 0);
        path.arc_to(BLPoint(0,0), BLPoint(1,1), a1, sweepDeg * M_PI / 180.0, sweepDeg == 360);
        if (sweepDeg != 360) path.close();
        _ctx->fill_path(path);
        _ctx->restore();
    }
    /// Stroke an arc within the given box, from a start angle through a sweep (degrees).

    YEET_API_AS("drawArc:y:width:height:startAngle:sweep:color:")
    void drawArc(int64_t x, int64_t y, int64_t w, int64_t h,
                 int64_t startDeg, int64_t sweepDeg, const ::std::string& color) {
        _ctx->set_stroke_style(_parse(color));
        _ctx->set_stroke_width(1.0);
        double cx = x+_ox + w*0.5, cy = y+_oy + h*0.5;
        double rx = w*0.5, ry = h*0.5;
        double a1 = startDeg * M_PI / 180.0;
        _ctx->save();
        _ctx->translate(BLPoint(cx, cy));
        _ctx->scale(BLPoint(rx, ry));
        BLPath path;
        path.arc_to(BLPoint(0,0), BLPoint(1,1), a1, sweepDeg * M_PI / 180.0, sweepDeg == 360);
        _ctx->stroke_path(path);
        _ctx->restore();
    }

    // fillPoly / drawPoly — flat [x0,y0, x1,y1, ...] coord array
    /// Fill a polygon from a flat list of x,y vertices.
    YEET_API_AS("fillPoly:color:")
    void fillPoly(const ::std::vector<int64_t>& coords, const ::std::string& color) {
        size_t n = coords.size()/2; if (n < 3) return;
        _ctx->set_fill_style(_parse(color));
        BLPath path;
        path.move_to(coords[0]+_ox, coords[1]+_oy);
        for (size_t i=1; i<n; ++i) path.line_to(coords[i*2]+_ox, coords[i*2+1]+_oy);
        path.close();
        _ctx->fill_path(path);
    }
    /// Stroke the outline of a polygon from a flat list of x,y vertices.

    YEET_API_AS("drawPoly:color:")
    void drawPoly(const ::std::vector<int64_t>& coords, const ::std::string& color) {
        size_t n = coords.size()/2; if (n < 2) return;
        _ctx->set_stroke_style(_parse(color));
        _ctx->set_stroke_width(1.0);
        BLPath path;
        path.move_to(coords[0]+_ox, coords[1]+_oy);
        for (size_t i=1; i<n; ++i) path.line_to(coords[i*2]+_ox, coords[i*2+1]+_oy);
        path.close();
        _ctx->stroke_path(path);
    }
    /// Stroke a straight line between two points.

    YEET_API_AS("drawLine:y:toX:toY:color:")
    void drawLine(int64_t x1, int64_t y1, int64_t x2, int64_t y2, const ::std::string& color) {
        if (color.empty()) return;   // unset means NO stroke (_parse("") is black)
        _ctx->set_stroke_style(_parse(color));
        _ctx->set_stroke_width(1.0);
        _ctx->stroke_line(BLLine(x1+_ox+0.5, y1+_oy+0.5, x2+_ox+0.5, y2+_oy+0.5));
    }

    // fillCircle — filled circle at centre (cx, cy) with radius r
    void fillCircle(int64_t cx, int64_t cy, int64_t r, const ::std::string& color) {
        _ctx->set_fill_style(_parse(color));
        _ctx->set_comp_op(BL_COMP_OP_SRC_OVER);
        _ctx->fill_circle(BLCircle(cx + _ox, cy + _oy, (double)r));
    };

    // drawCircle — stroked circle
    void drawCircle(int64_t cx, int64_t cy, int64_t r, double sw, const ::std::string& color) {
        if (color.empty()) return;   // unset means NO stroke (_parse("") is black)
        _ctx->set_stroke_style(_parse(color));
        _ctx->set_stroke_width(sw);
        _ctx->set_comp_op(BL_COMP_OP_SRC_OVER);
        _ctx->stroke_circle(BLCircle(cx + _ox, cy + _oy, (double)r));
    };

    // drawImage — blit a PNG/JPEG/BMP from disk at element-local (x, y).
    // w/h==0 means use the image's natural size.
    // The loaded image is cached by path so each file is decoded once.
    /// Draw a named image scaled into the given box.
    YEET_API_AS("drawImage:x:y:width:height:")
    void drawImage(const ::std::string& path, int64_t x, int64_t y,
                   int64_t w = 0, int64_t h = 0) {
        const BLImage* cached = _UIImageCache::get().find(path);
        if (!cached) return;
        const BLImage& img = *cached;
        int64_t iw = (w > 0) ? w : img.width();
        int64_t ih = (h > 0) ? h : img.height();
        BLRect dst(x + _ox, y + _oy, (double)iw, (double)ih);
        BLRectI src(0, 0, img.width(), img.height());
        _ctx->blit_image(dst, img, src);
    }

    // drawImageMode — render image with scale mode:
    //   'fit'     — letterbox, preserves aspect, no crop (default)
    //   'fill'    — crop to fill, preserves aspect
    //   'stretch' — stretch to fill exactly
    //   'none'    — natural size, centred
    void drawImageMode(const ::std::string& path, int64_t x, int64_t y,
                       int64_t w, int64_t h, const ::std::string& mode) {
        const BLImage* cached = _UIImageCache::get().find(path);
        if (!cached) {
            // Failed — draw a placeholder so layout is visible
            _ctx->set_fill_style(_parse(::std::string("#1a2030")));
            _ctx->fill_rect(BLRect(x+_ox, y+_oy, (double)w, (double)h));
            _ctx->set_stroke_style(_parse(::std::string("#3a4a6a")));
            _ctx->set_stroke_width(1.0);
            _ctx->stroke_rect(BLRect(x+_ox+0.5, y+_oy+0.5, (double)w-1, (double)h-1));
            return;
        }
        const BLImage& img = *cached;
        double iw = (double)img.width(), ih = (double)img.height();
        double fw = (double)w, fh = (double)h;
        if (iw <= 0 || ih <= 0 || fw <= 0 || fh <= 0) {
            // Image loaded but has zero dimensions — draw error color
            _ctx->set_fill_style(_parse(::std::string("#ff8800")));
            _ctx->fill_rect(BLRect(x+_ox, y+_oy, (double)w, (double)h));
            return;
        }
        double dst_x, dst_y, dst_w, dst_h;
        BLRectI src(0, 0, img.width(), img.height());
        if (mode == "stretch") {
            dst_x = x + _ox; dst_y = y + _oy; dst_w = fw; dst_h = fh;
        } else if (mode == "none") {
            dst_w = iw; dst_h = ih;
            dst_x = x + _ox + (fw - iw) / 2.0;
            dst_y = y + _oy + (fh - ih) / 2.0;
        } else if (mode == "fill") {
            double scale = ::std::max(fw / iw, fh / ih);
            double sw = fw / scale, sh = fh / scale;
            double sx = (iw - sw) / 2.0, sy = (ih - sh) / 2.0;
            src = BLRectI((int)sx, (int)sy, (int)sw, (int)sh);
            dst_x = x + _ox; dst_y = y + _oy; dst_w = fw; dst_h = fh;
        } else {  // 'fit' (default)
            double scale = ::std::min(fw / iw, fh / ih);
            dst_w = iw * scale; dst_h = ih * scale;
            dst_x = x + _ox + (fw - dst_w) / 2.0;
            dst_y = y + _oy + (fh - dst_h) / 2.0;
        }
        BLRect dst(dst_x, dst_y, dst_w, dst_h);
        _ctx->blit_image(dst, img, src);
    }

    // ── Text: fonts are honoured, and ALL text is measured from the font ────────────
    // Every text call takes a font file (`fontPath`) and a weight. An empty path means the
    // theme's default font (Theme: "defaultFont", a `window` role's fontPath, or
    // setDefaultFont:), and without one the built-in list, which is monospace first. The
    // widgets pass their role's `fontPath`.
    //
    // Measuring is ONE thing (_measure): the string is shaped in the face it is drawn in
    // and the glyphs' advances are read back — for a fixed-pitch face too. (For a while a
    // fixed-pitch face was still "measured" at 0.60 em a character, on the reasoning that
    // that is what such a face advances. It is not: DejaVu Sans Mono advances 0.602 em, so
    // the caret fell a pixel behind the glyphs every ~35 characters — the drift the text
    // fields were reported for.) The 0.60 em estimate remains only as the fallback for a
    // face that cannot be loaded or shaped.
    //
    // drawText — render a string at element-local (x, y baseline)
    // fontPath: full path to a TTF/OTF file, or empty for the theme's font (see _face_for)
    // halign: 0=left  1=center  2=right
    // weight: CSS-like font weight (>= 600 renders bold via a bold font file)
    /// Draw a line of text at a position, in a size and colour.
    void drawText(const ::std::string& text, int64_t x, int64_t y,
                  double size, const ::std::string& color,
                  const ::std::string& fontPath = "",
                  int64_t halign = 0, int64_t weight = 400) {
        if (text.empty()) return;  // Blend2D crashes shaping empty string
        BLFont font;
        if (font.create_from_face(_face_for(fontPath, weight), (float)size) != BL_SUCCESS) return;
        if (halign != 0) {
            // The text's real width. (This was bytes * size * 0.62: a guess at the advance,
            // and of BYTES — so centred and right-aligned text sat off its mark by a few
            // percent of its length, and by a whole character for every accented one.)
            double advance = _measure(text, size, fontPath, weight, nullptr);
            if (halign == 1) x -= (int64_t)::std::floor(advance / 2.0 + 0.5);
            else             x -= (int64_t)::std::floor(advance + 0.5);
        }
        _ctx->set_fill_style(_parse(color));
        _ctx->fill_utf8_text(BLPoint(x+_ox, y+_oy), font, text.c_str());
    }
    /// Draw text wrapped to a maximum width, with the given line height.
    int64_t drawTextWrapped(const ::std::string& text, int64_t x, int64_t y,
                            int64_t maxWidth, int64_t lineHeight,
                            double size, const ::std::string& color,
                            int64_t weight = 400, const ::std::string& fontPath = "") {
        if (text.empty()) return 0;
        BLFont font;
        if (font.create_from_face(_face_for(fontPath, weight), (float)size) != BL_SUCCESS) return 0;
        _ctx->set_fill_style(_parse(color));
        ::std::vector<::std::pair<size_t, size_t>> lines;
        _wrap(text, maxWidth, size, weight, &lines, fontPath);
        for (size_t i = 0; i < lines.size(); ++i) {
            ::std::string line = text.substr(lines[i].first, lines[i].second - lines[i].first);
            while (!line.empty() && (line.back() == '\n' || line.back() == ' ')) line.pop_back();
            if (!line.empty())
                _ctx->fill_utf8_text(BLPoint(x+_ox, y+_oy+(double)((int64_t)i*lineHeight)), font, line.c_str());
        }
        return (int64_t)lines.size();
    }

    // Count the wrapped lines for `text` at `maxWidth`/`size` WITHOUT
    // drawing. Context-free and static so layout code (e.g. a widget's
    // minHeight()) can measure text before any render has happened —
    // off-screen widgets then report a correct height for scroll sizing.
    // The same _wrap as drawTextWrapped, so the two cannot disagree — given the same
    // weight and fontPath.
    static int64_t wrappedLineCount(const ::std::string& text,
                                    int64_t maxWidth, double size,
                                    int64_t weight = 400, const ::std::string& fontPath = "") {
        return _wrap(text, maxWidth, size, weight, nullptr, fontPath);
    }
    static int64_t _wrappedLineCountW(const ::std::string& text, int64_t maxWidth, double size, int64_t weight,
                                      const ::std::string& fontPath = "") {
        return _wrap(text, maxWidth, size, weight, nullptr, fontPath);
    }
    // _wrap — break `text` into lines no wider than maxWidth, by MEASURED width. Returns the
    // number of lines and, when `lines` is given, each line's [begin, end) in bytes (a
    // line's end includes the newline or the space it broke after; the caller trims).
    //
    // The rules are the ones the character-count version had: a newline ends a line; a
    // line that would be too wide breaks after its last space; one with no space breaks
    // at the last character that fits, never inside a character, and always takes at
    // least one. (It counted 0.60 em a BYTE, so a line of accented or CJK text wrapped at
    // half or a third of the width, and a line in a proportional face at the wrong place.)
    // maxWidth <= 0 keeps its old meaning: about 80 characters.
    static int64_t _wrap(const ::std::string& text, int64_t maxWidth, double size, int64_t weight,
                         ::std::vector<::std::pair<size_t, size_t>>* lines,
                         const ::std::string& fontPath = "") {
        if (text.empty()) return 0;
        const double limit = maxWidth > 0 ? (double)maxWidth : 80.0 * 0.60 * (size > 0 ? size : 1.0);
        int64_t count = 0;
        ::std::vector<int64_t> offs, starts;
        size_t pos = 0;
        while (pos < text.size()) {
            size_t nl = text.find('\n', pos);
            const size_t pend = nl == ::std::string::npos ? text.size() : nl;      // this paragraph is [pos, pend)
            const ::std::string para = text.substr(pos, pend - pos);
            _measure(para, size, fontPath, weight, &offs);
            _wrapBreaks(para, offs, limit, starts);
            for (size_t r = 0; r < starts.size(); ++r) {
                const bool last = r + 1 == starts.size();
                const size_t b = (size_t)starts[r], e = last ? para.size() : (size_t)starts[r + 1];
                // the paragraph's last line takes its newline with it, as it always did
                if (lines) lines->emplace_back(pos + b, pos + e + ((last && nl != ::std::string::npos) ? 1 : 0));
                ++count;
            }
            pos = nl == ::std::string::npos ? text.size() : nl + 1;
        }
        return count;
    }
    // _wrapBreaks — where the rows of ONE paragraph (no newline in it) start, for a width:
    // `starts` gets each row's first byte, beginning with 0. `offs` is the paragraph's
    // _measure table. This is the wrapping rule itself; drawTextWrapped and the multi-line
    // field both come here, so text wraps the same way wherever it is.
    static void _wrapBreaks(const ::std::string& para, const ::std::vector<int64_t>& offs, double limit,
                            ::std::vector<int64_t>& starts) {
        starts.clear(); starts.push_back(0);
        if (offs.size() != para.size() + 1) return;
        size_t s0 = 0;                                                              // row start
        for (;;) {
            size_t e = s0, lastSpace = ::std::string::npos;
            while (e < para.size()) {                                               // the last boundary that fits
                size_t nx = e + 1;
                while (nx < para.size() && ((unsigned char)para[nx] & 0xC0) == 0x80) ++nx;
                if ((double)(offs[nx] - offs[s0]) > limit && e > s0) break;
                if (para[e] == ' ') lastSpace = e;
                e = nx;
            }
            if (e < para.size() && lastSpace != ::std::string::npos) e = lastSpace + 1;
            if (e >= para.size()) break;
            starts.push_back((int64_t)e);
            s0 = e;
        }
    }
/// The pixel width that a string would occupy at a given font size.

    int64_t textWidth(const ::std::string& text, double size,
                      const ::std::string& fontPath = "", int64_t weight = 400) {
        return _width(text, size, fontPath, weight);
    }
    // textWidth without a context: for layout (minWidth and the like).
    static int64_t measureText(const ::std::string& text, double size,
                               const ::std::string& fontPath = "", int64_t weight = 400) {
        return _width(text, size, fontPath, weight);
    }
    // The measured width of `text`, or `estimate` when there is nothing to measure it with
    // (empty text, or a face that cannot be loaded or shaped). It was "the measured width
    // if the font is proportional, else the estimate"; a fixed-pitch face is measured now
    // too, so the estimate is only what is left when measuring is impossible.
    static int64_t measuredOr(const ::std::string& text, double size, int64_t estimate,
                              const ::std::string& fontPath = "", int64_t weight = 400) {
        if (text.empty() || !(size > 0)) return estimate;
        bool measured = false;
        double w = _measure(text, size, fontPath, weight, nullptr, &measured);
        return measured ? (int64_t)(w + 0.5) : estimate;
    }
    // textWidth for a weight: a bold face is a different file, with its own advances.
    static int64_t _width(const ::std::string& text, double size,
                          const ::std::string& fontPath, int64_t weight) {
        return (int64_t)(_measure(text, size, fontPath, weight, nullptr) + 0.5);
    }
    // The number of 0.6 em cells in the first `bytes` bytes of `text`: one per character,
    // two for the wide East Asian and emoji ranges. A continuation byte adds nothing, so a
    // position inside a character measures as the character's start. This is the ESTIMATE,
    // used only when the face cannot be loaded or shaped (see _measure).
    static int64_t _cells(const ::std::string& text, size_t bytes) {
        int64_t cells = 0; size_t n = ::std::min(bytes, text.size());
        for (size_t i = 0; i < n; ++i) cells += _cell_width_at(text, i);
        return cells;
    }
    static int _cell_width_at(const ::std::string& text, size_t i) {
        unsigned char c = (unsigned char)text[i];
        if ((c & 0xC0) == 0x80) return 0;                        // continuation byte
        if (c < 0xE1) return 1;                                   // below U+1000
        uint32_t cp = 0;
        if (c >= 0xF0) return 2;                                  // U+10000 and up: emoji, CJK extensions
        if (i + 2 < text.size()) cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)((unsigned char)text[i+1] & 0x3F) << 6) | (uint32_t)((unsigned char)text[i+2] & 0x3F);
        bool wide = (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3)
                 || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6);
        return wide ? 2 : 1;
    }
    // The width of every prefix of `text` — out[i] is the x of the boundary before byte i —
    // in one pass. (U-11: the text fields built this table with one textWidth call, and one
    // copy of the prefix, per byte: a frame cost the square of the line length. A line of
    // 100,000 characters took a quarter of a second per frame; a megabyte, most of a minute.)
    void textOffsets(const ::std::string& text, double size, ::std::vector<int64_t>& out,
                     const ::std::string& fontPath = "", int64_t weight = 400) {
        _measure(text, size, fontPath, weight, &out);
    }

    // _measure — the one place text is measured. Returns the width of `text` in pixels and,
    // when `out` is given, fills out[i] (text.size()+1 entries) with the x of the boundary
    // before byte i.
    //
    // The numbers come from the FONT: the text is shaped with the same face (_face_for),
    // size and weight drawText uses, and each glyph's advance is read back. They used to be an
    // estimate of 0.60 em per character, which no face matches exactly (DejaVu Sans Mono
    // advances 1233/2048 = 0.602 em, so a caret fell a pixel behind the glyphs every ~35
    // characters), which counted CJK and emoji as two cells while the default faces draw a
    // one-cell missing-glyph box for them, and which was simply wrong for a proportional
    // face. Measuring makes the caret, the selection and click-to-position agree with the
    // glyphs for any face.
    //
    // Within one glyph cluster (a ligature such as "ffi", or a multi-byte character) the
    // advance is divided evenly between its characters; a position inside a character
    // measures as the character's start. Bytes after an embedded NUL measure as the end,
    // because drawText stops there.
    //
    // Falls back to the 0.60 em estimate when the face cannot be loaded or shaped, so a
    // machine without the font files still gets a sane number. Define
    // YEET_UI_TEXT_ESTIMATE to force the estimate (the escape hatch for a Blend2D build
    // whose shape() misbehaves — the reason the estimate existed).
    static double _measure(const ::std::string& text, double size,
                           const ::std::string& fontPath, int64_t weight,
                           ::std::vector<int64_t>* out, bool* measured = nullptr) {
        const size_t n = text.size();
        if (measured) *measured = false;          // true only when the face itself gave the numbers
        if (out) out->assign(n + 1, 0);
        if (n == 0 || !(size > 0)) return 0.0;
#ifndef YEET_UI_TEXT_ESTIMATE
        size_t m = text.find('\0'); if (m == ::std::string::npos) m = n;   // what drawText draws
        if (m == 0) return 0.0;
        if (m <= (size_t)0x7FFFFFFF) {                                     // clusters are 32-bit
            BLFont font; BLGlyphBuffer gb;
            if (font.create_from_face(_face_for(fontPath, weight), (float)size) == BL_SUCCESS
                && gb.set_utf8_text(text.data(), m) == BL_SUCCESS
                && font.shape(gb) == BL_SUCCESS
                && gb.size() > 0 && gb.info_data() && gb.placement_data()
                && gb.glyph_run().placement_type == BL_GLYPH_PLACEMENT_TYPE_ADVANCE_OFFSET) {
                const BLGlyphInfo* info = gb.info_data();
                const BLGlyphPlacement* pl = gb.placement_data();
                const size_t g = gb.size();
                const double sx = font.matrix().m00;                       // design units -> pixels
                bool ok = true; double x = 0.0;
                for (size_t gi = 0; gi < g && ok; ) {
                    const size_t c0 = (size_t)info[gi].cluster;            // a byte offset into text
                    double adv = 0.0; size_t gj = gi;
                    while (gj < g && (size_t)info[gj].cluster == c0) { adv += (double)pl[gj].advance.x * sx; ++gj; }
                    const size_t c1 = gj < g ? (size_t)info[gj].cluster : m;
                    if (c1 <= c0 || c1 > m) { ok = false; break; }         // not left-to-right: do not guess
                    if (adv < 0.0) adv = 0.0;
                    if (out) {
                        size_t k = 0;                                      // characters in this cluster
                        for (size_t b = c0; b < c1; ++b) if (((unsigned char)text[b] & 0xC0) != 0x80) ++k;
                        if (k == 0) k = 1;
                        size_t j = 0;
                        for (size_t b = c0; b < c1; ++b) {
                            if (b > c0 && ((unsigned char)text[b] & 0xC0) != 0x80) ++j;
                            (*out)[b] = (int64_t)(x + adv * (double)j / (double)k + 0.5);
                        }
                    }
                    x += adv; gi = gj;
                }
                if (ok) {
                    if (out) for (size_t b = m; b <= n; ++b) (*out)[b] = (int64_t)(x + 0.5);
                    if (measured) *measured = true;
                    return x;
                }
                if (out) out->assign(n + 1, 0);
            }
        }
#endif
        int64_t cells = 0;
        for (size_t i = 0; i < n; ++i) {
            cells += _cell_width_at(text, i);
            if (out) (*out)[i + 1] = (int64_t)((double)cells * size * 0.60 + 0.5);
        }
        return (double)cells * size * 0.60;
    }

    // Font-face cache — keyed by path (+ weight for the default). Loading a
    // BLFontFace from disk is expensive; caching means each unique face is
    // loaded at most once per process. For an explicit path the bold sibling is
    // already resolved by resolveFontPath, so the path alone keys it; for the
    // built-in default (empty path) bold and regular are separate entries.
    // `ok` records whether the file loaded, so a face that did not is never drawn with.
    struct _FaceEntry { BLFontFace face; bool ok = false; };
    static ::std::mutex& _face_mutex() { static ::std::mutex m; return m; }
    // (call with _face_mutex held)
    static _FaceEntry& _face_entry_locked(const ::std::string& path, bool bold) {
        static ::std::unordered_map<::std::string, _FaceEntry> _cache;
        ::std::string key = path.empty()
            ? (::std::string(1, '\x01') + (bold ? "default-bold" : "default-reg"))
            : path;
        auto it = _cache.find(key);
        if (it != _cache.end()) return it->second;
        _FaceEntry& e = _cache[key];
        if (path.empty()) {
            // Ordered system fallbacks (bold list degrades to regular if absent).
            for (const auto& cand : ::Yeet::Graphics::Theme::defaultFontCandidates(bold)) {
                if (e.face.create_from_file(cand.c_str()) == BL_SUCCESS) { e.ok = true; break; }
            }
        } else {
            e.ok = e.face.create_from_file(path.c_str()) == BL_SUCCESS;
            // Said once (the entry is cached): a font that is named and cannot be used
            // is a mistake somebody wants to hear about, not a silent substitution.
            if (!e.ok) ::fprintf(stderr, "Yeet.Graphics.UI: cannot load the font \"%s\"; using the default face\n", path.c_str());
        }
        return e;
    }
    static BLFontFace& _face_for_path(const ::std::string& path, bool bold = false) {
        ::std::lock_guard<::std::mutex> lk(_face_mutex());
        return _face_entry_locked(path, bold).face;
    }
    // _face_for — THE face a string is drawn in and measured in. drawText, drawTextWrapped
    // and _measure all come here, so what is measured is what is drawn.
    //
    //   fontPath given      -> that file (its Bold sibling for a bold weight, if there is one)
    //   fontPath empty      -> the theme's default font (Theme::defaultFontPath: a theme's
    //                          "defaultFont", its `window` role's fontPath, or setDefaultFont:),
    //                          likewise
    //   neither, or the file cannot be loaded -> the built-in default (defaultFontCandidates:
    //                          a monospaced system face first)
    //
    // A font that cannot be loaded falls back rather than drawing nothing: text that has
    // vanished is worse than text in the wrong face. Entries are never removed, so the
    // reference stays good; the lock makes a call from a thread other than the UI's safe.
    static BLFontFace& _face_for(const ::std::string& fontPath, int64_t weight) {
        const bool bold = ::Yeet::Graphics::Theme::fontWeightIsBold(weight);
        const ::std::string want = fontPath.empty() ? ::Yeet::Graphics::Theme::defaultFontPath() : fontPath;
        ::std::lock_guard<::std::mutex> lk(_face_mutex());
        if (!want.empty()) {
            // (want, bold) -> entry, so finding a bold sibling's file is done once, not per draw
            static ::std::unordered_map<::std::string, _FaceEntry*> _resolved[2];
            auto& r = _resolved[bold ? 1 : 0];
            auto it = r.find(want);
            _FaceEntry* e = it != r.end() ? it->second
                : (r[want] = &_face_entry_locked(::Yeet::Graphics::Theme::resolveFontPath(want, weight), bold));
            if (e->ok) return e->face;
        }
        static _FaceEntry* _default[2] = { nullptr, nullptr };
        _FaceEntry*& d = _default[bold ? 1 : 0];
        if (!d) d = &_face_entry_locked(::std::string(), bold);
        return d->face;
    }
    // What the caches of measured text are keyed on besides the text, size and weight: the
    // font file in force — the role's own (`rolePath`) or, without one, the theme's default.
    // When it changes, every table measured in the old font is stale.
    static ::std::string _fontKey(const ::std::string& rolePath = ::std::string()) {
        return rolePath.empty() ? ::Yeet::Graphics::Theme::defaultFontPath() : rolePath;
    }

    // drawBevel — nested single-pixel rings giving a raised (or, with the
    // colours swapped, sunken) edge. Square corners by construction: per-edge
    // strokes on a ROUNDED rect would need each corner arc split between two
    // colours with matched tangents, which is the part that never looked
    // right. Skeuomorphic UIs of this era are square anyway.
    //
    // Ring 0 uses outerLight/outerDark, rings 1+ use innerLight/innerDark
    // (falling back to the outer pair when those are empty). Light draws
    // top+left, dark draws bottom+right and is drawn second, so the
    // top-right and bottom-left corner pixels land dark — the same rule
    // GDI's DrawEdge used.
    // drawEdges — nested single-pixel rings, one colour per edge.
    //
    // Four differing colours make a bevel; one colour repeated makes a plain
    // outline; an empty colour omits that edge entirely (which is how a tab
    // gets its open bottom). Square corners by construction — per-edge strokes
    // on a ROUNDED rect would need each corner arc split between two colours
    // with matched tangents, which is the part that never looked right.
    //
    // Bottom and right are painted after top and left, so they win the corner
    // pixels they share — the same rule GDI's DrawEdge used.
    void drawEdges(int64_t x, int64_t y, int64_t w, int64_t h, int64_t width,
                   const ::std::string& t, const ::std::string& r,
                   const ::std::string& b, const ::std::string& l,
                   const ::std::string& it = "", const ::std::string& ir = "",
                   const ::std::string& ib = "", const ::std::string& il = "") {
        if (width <= 0 || w <= 0 || h <= 0) return;
        int64_t rings = ::std::min<int64_t>(width, ::std::min(w, h) / 2);
        for (int64_t i = 0; i < rings; ++i) {
            auto pick = [&](const ::std::string& outer, const ::std::string& inner) -> const ::std::string& {
                return (i == 0) ? outer : (inner.empty() ? outer : inner);
            };
            const ::std::string& ct = pick(t, it);
            const ::std::string& cr = pick(r, ir);
            const ::std::string& cb = pick(b, ib);
            const ::std::string& cl = pick(l, il);
            if (!ct.empty()) { _ctx->set_fill_style(_parse(ct));
                _ctx->fill_rect(BLRect(_ox+x+i, _oy+y+i, (double)(w-2*i), 1.0)); }
            if (!cl.empty()) { _ctx->set_fill_style(_parse(cl));
                _ctx->fill_rect(BLRect(_ox+x+i, _oy+y+i, 1.0, (double)(h-2*i))); }
            if (!cb.empty()) { _ctx->set_fill_style(_parse(cb));
                _ctx->fill_rect(BLRect(_ox+x+i, _oy+y+h-i-1, (double)(w-2*i), 1.0)); }
            if (!cr.empty()) { _ctx->set_fill_style(_parse(cr));
                _ctx->fill_rect(BLRect(_ox+x+w-i-1, _oy+y+i, 1.0, (double)(h-2*i))); }
        }
    }

    // drawBevelCircle — the circular counterpart to drawBevel.
    //
    // Rounded RECTANGLES are hard to bevel because of the transitions: each
    // corner is a 90-degree arc that must be split between two colours with
    // matched tangents where it meets a straight edge. A circle has no corners
    // and no straight edges — uniform curvature the whole way round — so the
    // light/dark split is a single clean cut along the diagonal. In screen
    // coords (y down) a pixel offset (dx, dy) from the centre is on the
    // upper-left side exactly when dx + dy < 0. That one test is the entire
    // "arc splitting" problem for a circle.
    //
    // Rasterised pixel by pixel rather than stroked, for two reasons. Blend2D
    // has no aliased rendering mode, and two 1px antialiased rings on a ~20px
    // circle blend into a single grey halo instead of two distinct tones. The
    // originals were aliased bitmaps, so crisp is also the authentic result.
    // (drawArc() is no use here regardless — it strokes under a non-uniform
    // scale(rx, ry), which scales the pen along with the geometry.)
    void drawBevelCircle(int64_t cx, int64_t cy, int64_t r, int64_t width,
                         const ::std::string& outerLight, const ::std::string& outerDark,
                         const ::std::string& innerLight = "",
                         const ::std::string& innerDark  = "") {
        if (width <= 0 || r <= 0) return;
        int64_t rings = ::std::min<int64_t>(width, r);
        for (int64_t i = 0; i < rings; ++i) {
            const ::std::string& lt = (i == 0) ? outerLight
                                   : (innerLight.empty() ? outerLight : innerLight);
            const ::std::string& dk = (i == 0) ? outerDark
                                   : (innerDark.empty()  ? outerDark  : innerDark);
            BLRgba32 cl = _parse(lt), cd = _parse(dk);
            bool haveL = !lt.empty(), haveD = !dk.empty();
            double outer = (double)(r - i), inner = outer - 1.0;
            for (int64_t dy = -r; dy <= r; ++dy) {
                for (int64_t dx = -r; dx <= r; ++dx) {
                    double d = ::std::sqrt((double)(dx*dx + dy*dy));
                    if (d > outer || d <= inner) continue;
                    bool upperLeft = (dx + dy) < 0;
                    if (upperLeft ? !haveL : !haveD) continue;
                    _ctx->set_fill_style(upperLeft ? cl : cd);
                    _ctx->fill_rect(BLRect(_ox + cx + dx, _oy + cy + dy, 1.0, 1.0));
                }
            }
        }
    }

    // drawTabTop — a bevelled tab: chamfered top corners, open at the bottom.
    //
    // Two things make a tab read as a tab rather than a button:
    //
    //  1. NO BOTTOM EDGE. The Win95 spec's box-shadow for a tab is
    //     "inset -1px 0 ... inset 2px 2px ..." — every offset-y on the dark
    //     side is 0, and there is no bottom shadow at all. A bevel closed on
    //     four sides is a button; open at the bottom, it is a tab.
    //  2. The chamfer. The originals used a 3px top-corner radius, but at that
    //     size an aliased quarter-arc rasterises to a stepped diagonal that is
    //     within a pixel of a straight 45-degree cut — so the chamfer gets the
    //     same result without splitting an arc where it meets a straight edge.
    //
    // Light covers the top edge, the left edge and the top-left chamfer; dark
    // covers the right edge and the top-right chamfer, drawn second so it wins
    // the shared corner. Same rule as drawBevel.
    void drawTabTop(int64_t x, int64_t y, int64_t w, int64_t h,
                    int64_t chamfer, int64_t bevel, const ::std::string& face,
                    const ::std::string& lightOuter, const ::std::string& lightInner,
                    const ::std::string& darkOuter,  const ::std::string& darkInner) {
        if (w <= 0 || h <= 0) return;
        auto cutAt = [&](int64_t yy) -> int64_t { return yy < chamfer ? chamfer - yy : 0; };
        // Face, chamfered at the top corners.
        if (!face.empty())
            for (int64_t yy = 0; yy < h; ++yy) {
                int64_t c = cutAt(yy), rw = w - c * 2;
                if (rw > 0) fillRect(x + c, y + yy, rw, 1, face);
            }
        for (int64_t i = 0; i < bevel; ++i) {
            const ::std::string& lt = (i == 0) ? lightOuter
                                   : (lightInner.empty() ? lightOuter : lightInner);
            const ::std::string& dk = (i == 0) ? darkOuter
                                   : (darkInner.empty()  ? darkOuter  : darkInner);
            int64_t c  = cutAt(i);
            int64_t rw = w - (c + i) * 2;
            if (rw > 0 && !lt.empty()) fillRect(x + c + i, y + i, rw, 1, lt);
            for (int64_t yy = i; yy < h; ++yy) {
                int64_t cc = cutAt(yy);
                int64_t lx = x + cc + i, rx = x + w - 1 - cc - i;
                if (lx > rx) continue;
                if (!lt.empty()) fillRect(lx, y + yy, 1, 1, lt);
                if (!dk.empty()) fillRect(rx, y + yy, 1, 1, dk);
            }
        }
    }

    // drawSurface — THE single implementation of "paint a widget's box".
    //
    // Fill, then the border: per-edge when the style varies by edge (a bevel,
    // or any style that omits one — a tab's open bottom), uniform otherwise.
    // The radius rule lives here too: per-edge strokes are drawn as rectangles,
    // so a rounded fill underneath would leave a hole at each corner.
    //
    // This used to be copy-pasted into every widget that draws a box. Three of
    // those copies kept their own uniform-stroke line, and when the per-edge
    // painter landed, two of them went on painting over it — a beveled panel
    // rendered flat while every widget-level test passed. One implementation
    // means one place to get it right.
    void drawSurface(const Style& s, int64_t x, int64_t y, int64_t w, int64_t h,
                     const ::std::string& bg, bool invertEdges = false,
                     bool allowGradient = true) {
        int64_t r = s.hasEdgeVariation() ? 0 : s.borderRadius;
        if (!bg.empty()) {
            // A role that declares BOTH topColor and bottomColor wants a
            // vertical gradient on its RESTING fill. State fills stay flat:
            // when a widget passes hoverColor/activeColor/disabledColor it has
            // already resolved the colour it wants, and painting a gradient
            // over it would throw that away. Comparing bg against
            // backgroundColor is what tells the two apart, and it needs no
            // extra parameter — every caller already passes one or the other.
            //
            // This used to live in drawStyle, which is why only Button ever
            // rendered a gradient: the other ten widgets call drawSurface and
            // silently dropped topColor/bottomColor.
            // ProgressBar is the exception that needs allowGradient=false: it
            // spends topColor/bottomColor on its FILL, not its surface, so
            // gradienting its track here painted the whole bar accent-coloured
            // and every bar read as 100% full regardless of value.
            if (allowGradient && !s.topColor.empty() && !s.bottomColor.empty()
                && bg == s.backgroundColor) {
                BLGradient g(BLLinearGradientValues(x+_ox, y+_oy, x+_ox, y+_oy+h));
                g.add_stop(0.0, _parse(s.topColor));
                g.add_stop(1.0, _parse(s.bottomColor));
                _ctx->set_fill_style(g);
                if (r > 0) _ctx->fill_round_rect(BLRoundRect(x+_ox, y+_oy, w, h, r, r));
                else       _ctx->fill_rect(BLRect(x+_ox, y+_oy, w, h));
            }
            else if (r > 0) fillRoundedRect(x, y, w, h, r, bg);
            else            fillRect(x, y, w, h, bg);
        }
        if (s.hasEdgeVariation()) {
            drawStyleEdges(s, x, y, w, h, invertEdges);
        } else if (!s.borderColor.empty() && s.borderWidth > 0) {
            drawRoundedRect(x, y, w, h, r, (double)s.borderWidth, s.borderColor);
        }
    }

    // Convenience: draw a Style's edges. `invert` swaps top<->bottom and
    // left<->right, turning a raised edge into a sunken one — which is what a
    // pressed button does, and what a slider channel is relative to its grip.
    void drawStyleEdges(const Style& s, int64_t x, int64_t y,
                        int64_t w, int64_t h, bool invert = false) {
        if (s.borderWidth <= 0) return;
        if (invert) drawEdges(x, y, w, h, s.borderWidth,
                              s.borderColorBottom, s.borderColorLeft,
                              s.borderColorTop,    s.borderColorRight,
                              s.borderColorInnerBottom, s.borderColorInnerLeft,
                              s.borderColorInnerTop,    s.borderColorInnerRight);
        else        drawEdges(x, y, w, h, s.borderWidth,
                              s.borderColorTop,    s.borderColorRight,
                              s.borderColorBottom, s.borderColorLeft,
                              s.borderColorInnerTop,    s.borderColorInnerRight,
                              s.borderColorInnerBottom, s.borderColorInnerLeft);
    }
    // A circle has no edges, so it takes the top/bottom pair as light/dark.
    void drawStyleCircleEdges(const Style& s, int64_t cx, int64_t cy, int64_t r) {
        if (s.borderWidth <= 0) return;
        drawBevelCircle(cx, cy, r, s.borderWidth,
                        s.borderColorTop, s.borderColorBottom,
                        s.borderColorInnerTop, s.borderColorInnerBottom);
    }

    // drawShadow — THE drop-shadow painter.
    //
    // Extracted verbatim from drawStyle, which only Button ever calls, so the
    // shadow keys in ComponentStyle (shadowColor / shadowBlur / shadowOffsetX /
    // shadowOffsetY) were reachable by exactly one widget. This is the safe
    // half of "move shadows into drawSurface" (handoff SS7): it makes the
    // painter callable by anything, opt-in per caller, WITHOUT every widget
    // suddenly gaining a shadow. shadowColor is already set on menuBarDropdown
    // and ContextMenu, so an unconditional move would change their appearance
    // immediately -- which is why that step still wants an audit first.
    //
    // Blur is faked by `blur` expanding passes of decreasing alpha, capped at
    // 8. Empty shadowColor means no shadow, so the theme opts in by naming one.
    void drawShadow(const Style& s, int64_t x, int64_t y,
                    int64_t w, int64_t h, int64_t radius) {
        if (s.shadowColor.empty()) return;
        int64_t passes = ::std::max(int64_t(1), ::std::min(s.shadowBlur, int64_t(8)));
        BLRgba32 sc = _parse(s.shadowColor);
        uint32_t sr = (sc.value >> 16) & 0xFF;
        uint32_t sg = (sc.value >>  8) & 0xFF;
        uint32_t sb = (sc.value >>  0) & 0xFF;
        uint32_t sa = (sc.value >> 24) & 0xFF;
        // Callers that live inside a container rely on it having extended its
        // clip via overflowH()/overflowW(); absolute coords, no clip fiddling.
        for (int64_t p = passes; p >= 1; --p) {
            double t = (double)(passes - p + 1) / (double)(passes + 1);
            double exp = (double)p;
            uint32_t a = (uint32_t)(sa * t * 0.55);
            _ctx->set_fill_style(BLRgba32((a<<24)|(sr<<16)|(sg<<8)|sb));
            double sx = _ox + x + s.shadowOffsetX - exp;
            double sy = _oy + y + s.shadowOffsetY - exp;
            double sw2 = w + exp * 2.0;
            double sh2 = h + exp * 2.0;
            double sr2 = (double)radius + exp;
            if (sr2 > 0) _ctx->fill_round_rect(BLRoundRect(sx, sy, sw2, sh2, sr2));
            else         _ctx->fill_rect(BLRect(sx, sy, sw2, sh2));
        }
    }
    /// Draw a themed widget background for a box in the given interaction state.
    /// Draw a themed widget background for the given box, honouring the hovered, pressed, and disabled states.

    YEET_API_AS("drawStyle:x:y:width:height:hovered:pressed:disabled:")
    void drawStyle(const Style& s, int64_t x, int64_t y,
                   int64_t w, int64_t h,
                   bool hovered = false, bool pressed = false,
                   bool disabled = false) {
        if (w <= 0 || h <= 0) return;
        // Per-edge strokes are rectangles, so a radius would leave the fill
        // and the edge disagreeing at the corners. Matches drawSurface.
        int64_t r = s.hasEdgeVariation() ? 0 : s.borderRadius;

        // ── Drop shadow (rendered before background) ─────────
        if (!disabled) drawShadow(s, x, y, w, h, r);

        // ── Background ──────────────────────────────────────
        ::std::string bg = disabled ? s.disabledColor
                       : pressed  ? s.activeColor
                       : hovered  ? s.hoverColor
                       : s.backgroundColor;
        // Fill AND border in one call — the same implementation every other
        // widget uses, so the two cannot drift apart again. The gradient
        // branch that used to sit here now lives in drawSurface, which keys
        // off bg == backgroundColor and so reproduces the old behaviour
        // exactly: resting draws the gradient, hover/pressed/disabled stay
        // flat on their state colour.
        drawSurface(s, x, y, w, h, bg, pressed);

        // ── Legacy 1px depth lines (only when no edge variation) ────
        if (!s.hasEdgeVariation()) {
        if (!s.highlightColor.empty() && !disabled) {
            // 1px lighter line at top-inside edge
            _ctx->set_stroke_style(_parse(s.highlightColor));
            _ctx->set_stroke_width(1.0);
            double lx = x+_ox+r, ly = y+_oy+0.5;
            _ctx->stroke_line(BLLine(lx, ly, x+_ox+w-r, ly));
        }
        if (!s.shadowLineColor.empty() && !disabled) {
            // 1px darker line at bottom-inside edge
            _ctx->set_stroke_style(_parse(s.shadowLineColor));
            _ctx->set_stroke_width(1.0);
            double lx = x+_ox+r, ly = y+_oy+h-0.5;
            _ctx->stroke_line(BLLine(lx, ly, x+_ox+w-r, ly));
        }
        }
    }
};

class UIContainerBase : public UIElement {
public:
    // Crop children to this container's borderRadius. Off by default: the
    // clip costs a buffer allocation and a blit per repaint, so it is worth
    // it for a small grouped control and not worth it for a full-page panel
    // that happens to carry a radius. See render().
    bool _clip_children = false;
    /// Set whether children are clipped to the container's bounds.
    void setClipsChildren(bool v) { _ui_post([v](UIElement* e){ static_cast<UIContainerBase*>(e)->_clip_children = v; e->markDirty(); }); }

public:
    struct ChildEntry {
        ::std::shared_ptr<UIElement> elem;
        int64_t x = 0, y = 0, w = 0, h = 0;  // assigned by layout()
    };
    ::std::vector<ChildEntry> _kids;
    // Guards structural changes to _kids (addKid/clearKids) against the
    // render thread's snapshot copy — a concurrent push_back can reallocate
    // the vector and tear a copy in progress. Recursive so a same-thread
    // re-entrant mutation can never self-deadlock.
    ::std::recursive_mutex _kids_mtx;
    int64_t _gap = 0;      // pixels between children
    int64_t _padding = 0;  // inset from all four edges

    // Structural mutators route through _ui_post so a call from a worker thread
    // (e.g. a ControlBus async handler rebuilding a list) is marshalled to the
    // UI thread and can never free/realloc _kids while a render walk reads it.
    // On the UI thread _ui_post runs the _*Direct helper synchronously.
    /// Append a child element to the container.
    void addKid(::std::shared_ptr<UIElement> elem) {
        _ui_post([elem](UIElement* e){ static_cast<UIContainerBase*>(e)->_addKidDirect(elem); });
    }
    void _addKidDirect(::std::shared_ptr<UIElement> elem) {
        // Propagate this container's style to the child unless the child
        // already has a non-default style set explicitly.
        if (elem->style.backgroundColor == _yeetDefaultStyle().backgroundColor)
            elem->_adoptStyle(style);
        { ::std::lock_guard<::std::recursive_mutex> _lk(_kids_mtx); _kids.push_back({ elem }); } // @kids-raw
    }
    void clearKids() {
        _ui_post([](UIElement* e){ static_cast<UIContainerBase*>(e)->_clearKidsDirect(); });
    }
    void _clearKidsDirect() { ::std::lock_guard<::std::recursive_mutex> _lk(_kids_mtx); _kids.clear(); } // @kids-raw
/// Set the spacing between children, in pixels.

    void setGap(int64_t g)     { g = _ui_px0(g); _ui_post([g](UIElement* e){ static_cast<UIContainerBase*>(e)->_gap = g; }); }
    /// Set the inner padding around the children, in pixels.
    void setPadding(int64_t p) { p = _ui_px0(p); _ui_post([p](UIElement* e){ static_cast<UIContainerBase*>(e)->_padding = p; }); }

    // Subclasses implement this to assign x/y/w/h to each _kids[i].
    virtual void layout() = 0;

    // Shadow overflow bubbles up: a container is as shadow-tall as its deepest child.
    int64_t shadowExtH() const override {
        int64_t ext = UIElement::shadowExtH();
        for (auto& k : _kids) if (k.elem) ext = ::std::max(ext, k.elem->shadowExtH());
        return ext;
    }
    int64_t shadowExtW() const override {
        int64_t ext = UIElement::shadowExtW();
        for (auto& k : _kids) if (k.elem) ext = ::std::max(ext, k.elem->shadowExtW());
        return ext;
    }
    // Overflow bubbles up: if a child (e.g. open Dropdown) renders below the
    // container's own frame, the container reports the excess so its parent
    // can extend its clip region accordingly.
    int64_t overflowH() const override {
        int64_t ext = 0;
        for (auto& k : _kids) {
            // An invisible child does not render, so it cannot overflow.
            // Reachable via Expander: collapsing a section that holds an OPEN
            // Dropdown otherwise reports the popup's height as overflow and
            // inflates the parent's clip region for content nobody paints.
            if (!k.elem || !k.elem->_visible) continue;
            int64_t child_of = k.elem->overflowH();
            if (child_of > 0) {
                int64_t below = k.y + k.h + child_of - _frame_h;
                if (below > ext) ext = below;
            }
        }
        return ext > 0 ? ext : 0;
    }

    // minWidth/minHeight bubble up from children.
    int64_t minWidth() override {
        return 0;  // overridden by HorizontalList / VerticalList
    }
    int64_t minHeight() override { return 0; }

    // render: runs layout then delegates to each visible child.
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        // Pin self for the whole render: a concurrent reassignment of the
        // pointer that owns this container (e.g. ScrollView::setChild during
        // a conversation switch) must not free us while render() is running.
        auto _self_pin = weak_from_this().lock();
        // Lay out and snapshot the child list under _kids_mtx so a structural
        // mutation (addKid/clearKids) on another thread cannot tear the copy.
        ::std::vector<ChildEntry> _kids_render;
        {
            ::std::lock_guard<::std::recursive_mutex> _lk(_kids_mtx);
            layout();
            _kids_render = _kids;
        }
        // Draw background if a role has been applied (non-default backgroundColor)
        if (!_role.empty() && !style.backgroundColor.empty()) {
            ctx->drawSurface(style, 0, 0, _frame_w, _frame_h, style.backgroundColor);
        }
        // Crop children to the container's own corner radius. Before this,
        // `int64_t r = style.borderRadius;` sat here unused -- the radius
        // rounded the container's own surface and children then painted square
        // over the corners, so a rounded container with edge-to-edge content
        // simply did not look rounded.
        //
        // OPT-IN, and deliberately so. RoundedClip costs a full-size buffer
        // plus a blit per repaint, and `panel` carries a radius of 6-8 in five
        // of the nine themes -- cropping by default would put a page-sized
        // allocation on every panel on every frame to fix corners that almost
        // nothing actually overflows. Containers that need it ask for it.
        //
        // Inside the scope the RenderContext is buffer-space, so _abs_x/_abs_y
        // must come from the ORIGIN SAVED BY THE SCOPE, not from _ox/_oy. Those
        // two fields are what the modal scrim and nested hit-testing read;
        // feeding them buffer-local values puts a modal in the wrong place and
        // desynchronises its buttons from their hit rects (handoff SS1).
        int64_t _clip_r = (_clip_children && style.borderRadius > 0)
                        ? style.borderRadius : 0;
        {
        RenderContext::RoundedClip _clip(*ctx, 0, 0, _frame_w, _frame_h, _clip_r);
        double abs_ox = _clip.active() ? _clip.saved_ox() : ctx->_ox;
        double abs_oy = _clip.active() ? _clip.saved_oy() : ctx->_oy;
        // Render helper — used for both normal and overflow passes
        auto renderKidAt = [&](const ChildEntry& k, bool with_overflow) {
            if (!k.elem || !k.elem->_visible) return;
            int64_t extra = with_overflow ? k.elem->overflowH() : 0;
            if (!with_overflow && extra > 0) return;  // skip in normal pass
            if (with_overflow  && extra == 0) return;  // skip in overflow pass
            double cx0 = ctx->_ox + k.x,  cy0 = ctx->_oy + k.y;
            double cx1 = cx0 + k.w,        cy1 = cy0 + k.h;
            k.elem->_abs_x = (int64_t)(abs_ox + k.x);
            k.elem->_abs_y = (int64_t)(abs_oy + k.y);
            double ix0 = ::std::max(cx0, ctx->_cx0);
            double iy0 = ::std::max(cy0, ctx->_cy0);
            double ix1 = ::std::min(cx1, ctx->_cx1);
            double iy1 = ::std::min(cy1, ctx->_cy1);
            if (ix1 <= ix0 || iy1 <= iy0) return;
            // Extend clip for shadow bleed — bubbled up through containers via shadowExtH/W()
            double iy1_eff = iy1 + (double)extra + (double)k.elem->shadowExtH();
            double ix1_eff = ix1 + (double)k.elem->shadowExtW();
            // Record geometry (1a). Origin stays canvas-absolute via abs_ox/abs_oy
            // (not the buffer-local _ox/_oy under a RoundedClip); the clip corners
            // are translated into that same canvas space by the scope delta, so a
            // rounded-clipped list records the same frame of reference as any other.
            { double _dx = abs_ox - ctx->_ox, _dy = abs_oy - ctx->_oy;
              k.elem->_recordGeom(abs_ox + k.x, abs_oy + k.y, k.w, k.h,
                                  ix0 + _dx, iy0 + _dy, ix1_eff + _dx, iy1_eff + _dy); }
            ctx->_ctx->save();
            ctx->_ctx->clip_to_rect(BLRect(ix0, iy0, ix1_eff - ix0, iy1_eff - iy0));
            auto child_ctx = ::std::make_shared<RenderContext>(
                ctx->_ctx, cx0, cy0, ix0, iy0, ix1_eff, iy1_eff);
            k.elem->_frame_x = k.x; k.elem->_frame_y = k.y;
            k.elem->_frame_w = k.w; k.elem->_frame_h = k.h;
            k.elem->render(child_ctx);
            ctx->_ctx->restore();
        };
        // Render against the _kids snapshot taken above under _kids_mtx.
        // Each ChildEntry copy holds a shared_ptr, so every child stays alive
        // for the whole render even if the live _kids is cleared or replaced
        // (re-entrantly by a child's render, or by another thread).
        // Pass 1: normal children (no overflow)
        for (auto& k : _kids_render) renderKidAt(k, false);
        // Pass 2: overflow children (e.g. open dropdowns) — paint on top
        for (auto& k : _kids_render) renderKidAt(k, true);
        }  // ── end RoundedClip scope: buffer is masked and composited here ──

        // Re-stroke the border ON TOP of the children when cropping.
        //
        // The background and border are painted before the children (so the
        // children sit on the fill), but the crop pulls the children right out
        // to the same arc the border occupies, and a 1px border loses. At any
        // visible radius the corners come out with the border missing along the
        // curve, which reads as a gap in the frame. Same fix as the dialog
        // frame: stroke last. Only when cropping — without it the children
        // never reach the corners and the original stroke survives untouched.
        if (_clip_r > 0 && style.borderWidth > 0 && !style.borderColor.empty()) {
            ctx->drawRoundedRect(0, 0, _frame_w, _frame_h, _clip_r,
                                 (double)style.borderWidth, style.borderColor);
        }
    }

    // Hit-test a point (in container-local coords) against children.
    // Returns the child index or -1.
    int64_t _hitChild(int64_t lx, int64_t ly) {
        for (int64_t i = (int64_t)_kids.size()-1; i >= 0; --i) {
            auto& k = _kids[i];
            if (k.elem->_enabled && k.elem->_visible &&
                lx >= k.x && lx < k.x+k.w && ly >= k.y && ly < k.y+k.h)
                return i;
        }
        return -1;
    }
};

/// A container that lays its children out left to right.
class HorizontalList : public UIContainerBase {
public:
    int64_t minWidth() override {
        if (_kids.empty()) return 2 * _padding;
        int64_t n = (int64_t)_kids.size();
        int64_t total = 0;
        for (auto& k : _kids) total += k.elem->minWidth();
        return total + 2*_padding + (n-1)*_gap;
    }
    int64_t minHeight() override {
        int64_t mx = 0;
        for (auto& k : _kids) mx = ::std::max(mx, k.elem->minHeight());
        return mx + 2*_padding;
    }
    void layout() override {
        if (_kids.empty()) return;
        int64_t n = (int64_t)_kids.size();
        // Available space after padding and gaps
        int64_t avail = _frame_w - 2*_padding - (n-1)*_gap;
        avail = ::std::max(avail, int64_t(0));
        int64_t innerH = _frame_h - 2*_padding;
        innerH = ::std::max(innerH, int64_t(0));
        // Sum minimums, compute slack
        int64_t sumMin = 0;
        for (auto& k : _kids) sumMin += k.elem->minWidth();
        int64_t slack = ::std::max(int64_t(0), avail - sumMin);
        // Distribute slack to flexible (min==0) children
        int64_t flexCount = 0;
        for (auto& k : _kids) if (k.elem->minWidth() == 0) ++flexCount;
        int64_t flexShare = flexCount > 0 ? slack / flexCount : 0;
        int64_t flexExtra = flexCount > 0 ? slack % flexCount : 0;
        int64_t cx = _padding;
        bool firstFlex = true;
        for (auto& k : _kids) {
            int64_t mw = k.elem->minWidth();
            int64_t maxW = k.elem->_max_w;
            int64_t cellW = (mw == 0) ? (flexShare + (firstFlex ? flexExtra : 0)) : mw;
            // Respect max width — cap flex children that can't grow beyond their max
            if (maxW < 99999) cellW = ::std::min(cellW, maxW);
            if (mw == 0) firstFlex = false;
            // Respect max height from role if set
            int64_t kh = innerH;
            if (k.elem->_max_h < 99999) kh = ::std::min(kh, k.elem->_max_h);
            k.x = cx; k.y = _padding;
            k.w = cellW; k.h = kh;
            cx += cellW + _gap;
        }
    }
};

/// A container that lays its children out top to bottom.
class VerticalList : public UIContainerBase {
public:
    int64_t minWidth() override {
        int64_t mx = 0;
        for (auto& k : _kids) {
            // Spacers are vertical gaps in a VerticalList — they don't constrain width.
            if (k.elem->isSpacer()) continue;
            mx = ::std::max(mx, k.elem->minWidth());
        }
        return mx + 2*_padding;
    }
    int64_t minHeight() override {
        if (_kids.empty()) return 2 * _padding;
        int64_t n = (int64_t)_kids.size();
        int64_t total = 0;
        for (auto& k : _kids) total += k.elem->minHeight();
        return total + 2*_padding + (n-1)*_gap;
    }
    void layout() override {
        if (_kids.empty()) return;
        int64_t n = (int64_t)_kids.size();
        int64_t avail = _frame_h - 2*_padding - (n-1)*_gap;
        avail = ::std::max(avail, int64_t(0));
        int64_t innerW = _frame_w - 2*_padding;
        innerW = ::std::max(innerW, int64_t(0));
        // Height-for-width: give each child its final width up front so a
        // width-dependent minHeight() (wrapped text, etc.) measures correctly
        // even for children that are off-screen and never get a render() pass.
        for (auto& k : _kids) {
            int64_t kw0 = (k.elem->_min_w > 0) ? ::std::max(innerW, k.elem->_min_w) : innerW;
            if (k.elem->_max_w < 99999) kw0 = ::std::min(kw0, k.elem->_max_w);
            k.elem->_frame_w = kw0;
        }
        int64_t sumMin = 0;
        for (auto& k : _kids) sumMin += k.elem->minHeight();
        int64_t slack = ::std::max(int64_t(0), avail - sumMin);
        int64_t flexCount = 0;
        for (auto& k : _kids) if (k.elem->minHeight() == 0) ++flexCount;
        int64_t flexShare = flexCount > 0 ? slack / flexCount : 0;
        int64_t flexExtra = flexCount > 0 ? slack % flexCount : 0;
        int64_t cy = _padding;
        bool firstFlex = true;
        for (auto& k : _kids) {
            int64_t mh = k.elem->minHeight();
            int64_t maxH = k.elem->_max_h;
            int64_t cellH = (mh == 0) ? (flexShare + (firstFlex ? flexExtra : 0)) : mh;
            // Respect max height — cap flex children that can't grow beyond their max
            if (maxH < 99999) cellH = ::std::min(cellH, maxH);
            if (mh == 0) firstFlex = false;
            // Respect min width from role if set
            int64_t kw = (k.elem->_min_w > 0) ? ::std::max(innerW, k.elem->_min_w) : innerW;
            int64_t maxW = k.elem->_max_w;
            if (maxW < 99999) kw = ::std::min(kw, maxW);
            k.x = _padding; k.y = cy;
            k.w = kw; k.h = cellH;
            cy += cellH + _gap;
        }
    }
};

// Thin alias — user classes that declare <UIContainer> inherit UIContainerBase.
using UIContainer = UIContainerBase;

/// A container that arranges its children in a fixed number of columns.
class GridContainer : public UIContainerBase {
public:
    int64_t _columns = 2;  // number of equal-width columns
    /// Set the number of columns in the grid.
    YEET_API_AS("setColumns:")
    void setColumns(int64_t c) { _ui_post([c](UIElement* e){ static_cast<GridContainer*>(e)->_columns = ::std::min(int64_t(4096), ::std::max(int64_t(1), c)); }); }
    int64_t minWidth()  override { return _min_w > 0 ? _min_w : 2 * _padding; }
    int64_t minHeight() override {
        if (_kids.empty() || _columns < 1) return 2 * _padding;
        int64_t rows = ((int64_t)_kids.size() + _columns - 1) / _columns;
        // Rough min: sum of per-row max minHeight
        int64_t total = 0;
        for (int64_t r = 0; r < rows; ++r) {
            int64_t rh = 0;
            for (int64_t c = 0; c < _columns; ++c) {
                int64_t i = r * _columns + c;
                if (i < (int64_t)_kids.size()) rh = ::std::max(rh, _kids[i].elem->minHeight());
            }
            total += rh;
        }
        return total + 2*_padding + ::std::max(int64_t(0), rows-1)*_gap;
    }
    void layout() override {
        if (_kids.empty() || _columns < 1) return;
        int64_t n    = (int64_t)_kids.size();
        int64_t rows = (n + _columns - 1) / _columns;
        int64_t innerW = _frame_w - 2*_padding;
        innerW = ::std::max(innerW, int64_t(0));
        // Each column gets an equal share; remainder px go to leftmost cols
        int64_t colW   = innerW / _columns;
        int64_t colRem = innerW % _columns;
        int64_t cy = _padding;
        for (int64_t r = 0; r < rows; ++r) {
            // Row height = tallest child (clamped by max_h)
            int64_t rowH = 0;
            for (int64_t c = 0; c < _columns; ++c) {
                int64_t i = r * _columns + c;
                if (i >= n) break;
                int64_t mh = _kids[i].elem->minHeight();
                int64_t ch = (mh > 0) ? mh : (int64_t)((_frame_h - 2*_padding) / rows - _gap);
                int64_t maxH = _kids[i].elem->_max_h;
                if (maxH < 99999) ch = ::std::min(ch, maxH);
                rowH = ::std::max(rowH, ch);
            }
            rowH = ::std::max(rowH, int64_t(1));
            int64_t cx = _padding;
            for (int64_t c = 0; c < _columns; ++c) {
                int64_t i = r * _columns + c;
                if (i >= n) break;
                int64_t cw = colW + (c < colRem ? 1 : 0);
                int64_t cellW = c > 0 ? cw : cw;  // first col gets colRem extra px
                // Apply gap: shrink inner cell, leave gap as dead space on right
                int64_t gapRight = (c < _columns - 1) ? _gap : 0;
                int64_t kw = ::std::max(int64_t(0), cw - gapRight);
                _kids[i].x = cx; _kids[i].y = cy;
                _kids[i].w = kw; _kids[i].h = rowH;
                cx += cw;
            }
            cy += rowH + _gap;
        }
    }
};

// ── Expander ─────────────────────────────────────────────────────────────
//
// A vertical section with a clickable header that collapses and expands its
// content, as in Blender's properties panels: a triangle at the left of the
// header points down when open and right when closed.
//
// WHY TWO CLASSES
//
// The header is a REAL CHILD ELEMENT (_kids[0]), not something Expander
// paints itself. That is the whole trick, and it is worth understanding
// before changing it.
//
// Every tree walk in ui.h dispatches on `dynamic_cast<UIContainerBase*>` and
// iterates _kids -- _isDirty, _clearDirty, _markAllDirty, _reapplyRoles,
// _clearAllFocus, _deepLayout, both click paths, close_dropdowns,
// the shared `_ui_children` walk (_ui_walk_painted / _ui_open_popup_at),
// _find_ctrl, and the Tab-order collector. A plain UIContainerBase
// subclass is covered by all of them for free.
//
// Hover is the one thing that does NOT come free that way: _find_ctrl
// returns UIControl*, and Expander cannot BE a UIControl -- UIControl and
// UIContainerBase both derive from UIElement non-virtually, so inheriting
// both yields two UIElement subobjects and breaks enable_shared_from_this.
// That is exactly why TabView, ScrollView and Splitter are not containers,
// and each of them pays for it with ~16-19 hand-written dispatch branches.
//
// Making the header an ordinary UIControl sitting in _kids sidesteps all of
// it: the header is found by the existing walks, so it gets hover, press and
// click with ZERO new branches in ui.h and no multiple inheritance anywhere.
// A header painted by Expander itself would have had a hoverColor that never
// rendered -- the same latent bug as FileDialog::_hovered.
//
// The cost is that _kids[0] is reserved. addContent/clearContent below are
// what Yeet's addChild:/clearChildren route to, so the header cannot be
// walked over by user content.
class Expander;

class ExpanderHeader : public UIControl, public UIClickable {
public:
    ExpanderHeader() { _autoRole("ExpanderHeader"); }
    // Raw, and safe: the header is owned by its Expander's _kids, so the
    // owner cannot outlive-invert. A weak_ptr would need the Expander to be
    // shared_from_this-able at construction time, which it is not.
    Expander* _owner = nullptr;
    ::std::string _title;
    bool _hovered = false;
    void setTitle(const ::std::string& t) { _ui_post([t](UIElement* e){ static_cast<ExpanderHeader*>(e)->_title = t; e->_dirty = true; }); }
    int64_t minHeight() override {
        return _min_h > 0 ? _min_h : style.fontSize + style.padding * 2;
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart) { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd)   { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    // Both defined out-of-line below, after Expander is complete. render()
    // reads _owner->_expanded rather than mirroring it into a local flag:
    // two copies of one boolean is precisely the kind of state that drifts.
    void onClick(UIEvent e) override;
    void render(const ::std::shared_ptr<RenderContext>& ctx) override;
};

/// A titled section that expands and collapses its content.
class Expander : public UIContainerBase {
public:
    Expander() {
        auto h = ::std::make_shared<ExpanderHeader>();
        h->_owner = this;
        // push_back, NOT addKid: addKid propagates this container's style to
        // a child whose backgroundColor still matches the built-in default,
        // which would overwrite what the header's _autoRole just resolved.
        _kids.push_back({ h }); // @kids-raw (constructor: pre-sharing, not yet reachable by other threads)
        _header = h;
    }
    ::std::shared_ptr<ExpanderHeader> _header;
    bool _expanded = true;
    /// Set the expander's header title.

    YEET_API_AS("setTitle:")
    void setTitle(const ::std::string& t) { if (_header) _header->setTitle(t); markDirty(); }
    ::std::string title() const { return _header ? _header->_title : ::std::string(); }
    /// Whether the expander is currently open.
    YEET_API_AS("isExpanded")
    bool isExpanded() const { return _expanded; }

    // Yeet's [expander onToggle:...] sugar lowers to setEventHandler on the
    // RECEIVER, which is the Expander -- so forward it to the header, which
    // is the UIControl that actually owns an _event_handler.
    void setEventHandler(::std::shared_ptr<EventHandler> h) {
        if (_header) _header->setEventHandler(::std::move(h));
    }
    /// Open or collapse the expander.

    YEET_API_AS("setExpanded:")
    void setExpanded(bool v) {
        if (_expanded == v) return;
        _expanded = v;
        // Children leave the tree entirely when collapsed. Zeroing their
        // height alone is NOT enough: three separate systems gate on
        // _visible and only one of them is layout. renderKidAt skips
        // invisible children, _hitChild skips them, and the Tab-order
        // collector in ui.h (_collect_inputs) skips them -- without this a
        // TextInput inside a collapsed section stays reachable by Tab and
        // takes keystrokes nobody can see.
        {
            ::std::lock_guard<::std::recursive_mutex> _lk(_kids_mtx);
            for (size_t i = 1; i < _kids.size(); ++i)
                if (_kids[i].elem) _kids[i].elem->_visible = v;
        }
        markDirty();
    }
    /// Toggle the expander between open and collapsed.
    YEET_API_AS("toggle")
    void toggle() { setExpanded(!_expanded); }

    // Content accessors. Yeet's addChild:/clearChildren route HERE rather
    // than to addKid/clearKids, so user content can never displace or delete
    // the header at _kids[0]. clearKids() itself is non-virtual and is left
    // alone -- calling it directly still wipes the header, which is why the
    // manifest points the Yeet-visible selectors at these two.
    /// Set the element shown as the expander's content.
    void addContent(::std::shared_ptr<UIElement> e) {
        if (!e) return;
        if (!_expanded) e->_visible = false;  // added while collapsed: stay hidden
        addKid(::std::move(e));
    }
    /// Remove all content from the expander.
    YEET_API_AS("clearChildren")
    void clearContent() {
        _ui_post([](UIElement* e){ static_cast<Expander*>(e)->_clearContentDirect(); });
    }
    void _clearContentDirect() {
        { ::std::lock_guard<::std::recursive_mutex> _lk(_kids_mtx);
          if (_kids.size() > 1) _kids.erase(_kids.begin() + 1, _kids.end()); } // @kids-raw
        markDirty();
    }

    int64_t minWidth() override {
        int64_t mx = 0;
        for (auto& k : _kids)
            if (k.elem && k.elem->_visible) mx = ::std::max(mx, k.elem->minWidth());
        return mx + 2 * _padding;
    }
    // An Expander sizes to its content: it reports a real minHeight rather
    // than 0, so a parent VerticalList gives it exactly its content height
    // and the sibling reflow on toggle is automatic. The consequence is that
    // a FLEX child (minHeight() == 0) inside an Expander gets no space --
    // put flex content in a plain VerticalList, not here.
    int64_t minHeight() override {
        int64_t hh = _header ? _header->minHeight() : 0;
        if (!_expanded) return hh + 2 * _padding;
        int64_t total = hh, rows = 1;
        for (size_t i = 1; i < _kids.size(); ++i) {
            if (!_kids[i].elem || !_kids[i].elem->_visible) continue;
            total += _kids[i].elem->minHeight();
            ++rows;
        }
        return total + 2 * _padding + (rows - 1) * _gap;
    }
    void layout() override {
        if (_kids.empty()) return;
        int64_t innerW = ::std::max(int64_t(0), _frame_w - 2 * _padding);
        int64_t hh = _header ? _header->minHeight() : 0;
        _kids[0].x = _padding; _kids[0].y = _padding;
        _kids[0].w = innerW;   _kids[0].h = hh;
        int64_t cy = _padding + hh + _gap;
        for (size_t i = 1; i < _kids.size(); ++i) {
            auto& k = _kids[i];
            if (!k.elem) continue;
            if (!_expanded || !k.elem->_visible) {
                k.x = _padding; k.y = cy; k.w = innerW; k.h = 0;
                continue;
            }
            // Height-for-width: hand the child its final width before asking
            // for minHeight(), so a width-dependent measurement (wrapped
            // text) is correct. Same order VerticalList::layout uses.
            int64_t kw = (k.elem->_min_w > 0) ? ::std::max(innerW, k.elem->_min_w) : innerW;
            if (k.elem->_max_w < 99999) kw = ::std::min(kw, k.elem->_max_w);
            k.elem->_frame_w = kw;
            int64_t cellH = k.elem->minHeight();
            if (k.elem->_max_h < 99999) cellH = ::std::min(cellH, k.elem->_max_h);
            k.x = _padding; k.y = cy; k.w = kw; k.h = cellH;
            cy += cellH + _gap;
        }
    }
};

inline void ExpanderHeader::onClick(UIEvent e) {
    (void)e;
    if (_owner) _owner->toggle();
    bool open = _owner ? _owner->_expanded : false;
    if (_event_handler) {
        UIEvent _hev;
        _hev.type = UIEventType::Toggled;
        _hev.boolValue = open;
        _event_handler->fire(_hev);
    }
    if (_yeet_wake_hook) _yeet_wake_hook();
}

inline void ExpanderHeader::render(const ::std::shared_ptr<RenderContext>& ctx) {
    int64_t h = _frame_h, p = style.padding;
    bool open = _owner ? _owner->_expanded : true;
    ::std::string bg = _hovered ? style.hoverColor : style.backgroundColor;
    ctx->drawSurface(style, 0, 0, _frame_w, h, bg);
    ::std::string fg = _enabled ? style.textFor(_hovered, !_enabled)
                                : style.disabledTextColor;
    // The triangle is a VECTOR, deliberately, not a glyph: the default faces
    // (DejaVu, Liberation) are not guaranteed to carry a filled triangle
    // codepoint, and a theme's font still less. Same reasoning as the file
    // dialog's row icons.
    int64_t t  = ::std::max(int64_t(6), (int64_t)(style.fontSize * 0.55));
    int64_t tx = p;
    int64_t cy = h / 2;
    ::std::vector<int64_t> tri;
    if (open) {
        // Pointing down: section is open.
        tri = { tx, cy - t/2, tx + t, cy - t/2, tx + t/2, cy + t/2 };
    } else {
        // Pointing right: section is closed.
        tri = { tx, cy - t/2, tx + t, cy, tx, cy + t/2 };
    }
    ctx->fillPoly(tri, fg);
    // Indentation of NESTED expanders is the caller's business -- wrap the
    // inner one in a padded container. Nothing here assumes a nesting depth.
    int64_t lx = tx + t + p;
    ctx->drawText(_title, lx, cy + style.fontSize / 3, (double)style.fontSize,
                  fg, style.fontPath, 0, style.fontWeight);
}

/// A set of tabbed panels, showing one at a time.
class TabView : public UIControl {
public:
    TabView() { _autoRole("TabView"); }  // auto-apply theme class role
    struct Tab {
        ::std::string label;
        ::std::shared_ptr<UIElement> panel;
    };
    ::std::vector<Tab> _tabs;
    int64_t _active   = 0;    // index of active tab
    int64_t _hovered  = -1;   // index of hovered tab header
    int64_t _tab_h    = 36;   // height of tab bar in px
    /// Set the height of the tab strip in pixels.
    YEET_API_AS("setTabHeight:")
    void setTabHeight(int64_t h) { h = _ui_px0(h); _ui_post([h](UIElement* e){ static_cast<TabView*>(e)->_tab_h = h; }); }
    /// Add a tab with a title and its content panel.
    void addTab(const ::std::string& label, ::std::shared_ptr<UIElement> panel) {
        _tabs.push_back({label, panel});
        _dirty = true;
    }
    /// The index of the currently active tab.
    YEET_API_AS("activeIndex")
    int64_t activeIndex() const { return _active; }
    /// Activate the tab at the given index.
    YEET_API_AS("setActive:")
    void setActive(int64_t i) {
        _ui_post([i](UIElement* e){
            auto* w = static_cast<TabView*>(e);
            if (i >= 0 && i < (int64_t)w->_tabs.size()) { w->_active = i; e->_dirty = true; }
        });
    }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : 0; }
    // Hit-test for tab header clicks
    int64_t _hitTab(int64_t lx, int64_t ly) const {
        if (_tabs.empty() || ly < 0 || ly >= _tab_h) return -1;
        int64_t n = (int64_t)_tabs.size();
        int64_t tabW = _frame_w / n;
        // ADV-§8 Med: before the first layout (or when _frame_w < n) tabW is 0,
        // and `lx / tabW` is a divide-by-zero (SIGFPE). Treat a zero-width strip
        // as "first tab".
        if (tabW <= 0) return 0;
        int64_t idx = lx / tabW;
        return (idx >= 0 && idx < n) ? idx : n - 1;
    }
    // Called by the window click dispatcher
    void handleClick(int64_t lx, int64_t ly) {
        int64_t i = _hitTab(lx, ly);
        if (i >= 0 && i != _active) {
            _active = i; _dirty = true;
            if (_event_handler) {
                UIEvent _hev;
                _hev.type = UIEventType::TabChanged;
                _hev.intValue = i;
                _event_handler->fire(_hev);
            }
            if (_yeet_wake_hook) _yeet_wake_hook();
        }
    }
    void handleHover(int64_t lx, int64_t ly, bool end) {
        int64_t prev = _hovered;
        _hovered = end ? -1 : _hitTab(lx, ly);
        if (_hovered != prev) { _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void onHover(UIEvent e) override {
        bool end = (e.type == UIEventType::HoverEnd);
        handleHover(e.x, e.y, end);
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        int64_t n = (int64_t)_tabs.size();
        if (n == 0) return;
        int64_t tabW = w / n;
        int64_t r = style.borderRadius > 0 ? style.borderRadius : 4;
        // ── Tab bar background ──
        ::std::string barBg = style.backgroundColor.empty() ? ::std::string("#0d0a14") : style.backgroundColor;
        ctx->fillRect(0, 0, w, _tab_h, barBg);
        // ── Skeuomorphic tab strip ──────────────────────────────────────
        if (style.isBeveled()) {
            int64_t bw   = style.borderWidth;
            int64_t lift = 2;   // how much higher the active tab sits
            int64_t cham = 3;   // 45-degree cut, matching the original 3px radius
            int64_t gap  = ::std::max<int64_t>(0, style.headerGap);
            int64_t fs   = style.fontSize > 0 ? style.fontSize : 13;
            // The active tab is filled with the PANEL face, not an accent, so
            // it reads as continuous with the body below it.
            for (int64_t i = 0; i < n; ++i) {
                int64_t tx = i * tabW + gap/2;
                int64_t tw = ((i == n-1) ? (w - i*tabW) : tabW) - gap;
                if (tw <= 0) continue;
                bool active  = (i == _active);
                bool hovered = (i == _hovered && !active);
                // Inactive tabs sit `lift` lower and are that much shorter, so
                // the active one stands proud of the row.
                int64_t ty = active ? 0 : lift;
                int64_t th = _tab_h - ty;
                ::std::string idle = style.disabledColor.empty() ? style.backgroundColor
                                                                 : style.disabledColor;
                ::std::string face = active ? style.activeColor
                                   : (hovered ? style.hoverColor : idle);
                // drawTabTop takes a light pair and a dark pair. For a tab the
                // light side is top+left and the DARK side is the RIGHT edge —
                // not the bottom, which is `none` because that edge is open.
                ctx->drawTabTop(tx, ty, tw, th, cham, bw, face,
                                style.borderColorTop,   style.borderColorInnerTop,
                                style.borderColorRight, style.borderColorInnerRight);
                ::std::string tc = style.textFor(false, false).empty() ? ::std::string("#000000")
                                                           : style.textFor(false, false);
                ctx->drawText(_tabs[i].label, tx + tw/2, ty + th/2 + fs/3,
                              (double)fs, tc, style.fontPath, 1, style.fontWeight);
            }
            // The body's top edge runs across the inactive tabs but STOPS at
            // the active one — that gap is what makes the active tab and the
            // panel below read as one surface.
            if (!style.borderColorBottom.empty()) {
                int64_t ax = _active * tabW + gap/2;
                int64_t aw = ((_active == n-1) ? (w - _active*tabW) : tabW) - gap;
                for (int64_t k = 0; k < bw; ++k) {
                    const ::std::string& c = (k == 0) ? style.borderColorTop
                                                      : style.borderColorInnerTop;
                    if (c.empty()) continue;
                    if (ax > 0)      ctx->fillRect(0, _tab_h - bw + k, ax, 1, c);
                    if (ax + aw < w) ctx->fillRect(ax + aw, _tab_h - bw + k,
                                                   w - ax - aw, 1, c);
                }
            }
        } else {

        // ── Flat tab strip ──────────────────────────────────────────────
        // No bevels here, but a tab still needs tab SHAPE. The same three
        // structural cues as the skeuomorphic path, expressed with different
        // materials — rounding and fill elevation instead of light/dark edges:
        //
        //   1. rounded on the TOP corners only, square along the bottom
        //   2. the active tab is lifted, and filled with the panel colour so
        //      the two read as one surface
        //   3. the strip's baseline runs across the inactive tabs and BREAKS
        //      over the active one
        //
        // The accent moved from the bottom of the active tab to its top: an
        // underline there would redraw the very boundary the merge removes.
        int64_t lift = 3;                    // how much lower the inactive tabs sit
        int64_t gap  = ::std::max<int64_t>(0, style.headerGap);
        int64_t r    = style.borderRadius > 0 ? style.borderRadius : 6;
        int64_t fs   = style.fontSize > 0 ? style.fontSize : 13;
        ::std::string bord = style.borderColor.empty() ? ::std::string("#2a2a3a") : style.borderColor;
        for (int64_t i = 0; i < n; ++i) {
            int64_t tx = i * tabW + gap/2;
            int64_t tw = ((i == n-1) ? (w - i*tabW) : tabW) - gap;
            if (tw <= 0) continue;
            bool active  = (i == _active);
            bool hovered = (i == _hovered && !active);
            int64_t ty = active ? 0 : lift;
            int64_t th = _tab_h - ty;
            // disabledColor carries the INACTIVE tab fill. It has to differ
            // from backgroundColor (the strip behind the tabs) or the inactive
            // tabs vanish into it and only the active one has any shape.
            ::std::string idle = style.disabledColor.empty() ? barBg : style.disabledColor;
            ::std::string hbg  = active ? style.activeColor
                               : (hovered ? style.hoverColor : idle);
            if (hbg.empty()) hbg = barBg;
            // Rounded top, squared bottom, outlined on three sides.
            //
            // Fill and stroke the rounded rect, then repaint the bottom band
            // and put straight vertical edges back. That squares the lower
            // corners AND removes the bottom stroke in one go — the tab keeps
            // the same outline every other widget has, but stays open at the
            // bottom so the active one merges into the panel below.
            int64_t rr   = ::std::min<int64_t>(r, th / 2);
            int64_t bwid = style.borderWidth;
            bool    outlined = !bord.empty() && bwid > 0;
            ctx->fillRoundedRect(tx, ty, tw, th, rr, hbg);
            if (outlined) ctx->drawRoundedRect(tx, ty, tw, th, rr, (double)bwid, bord);
            int64_t wipe = rr > 0 ? rr : bwid;
            if (wipe > 0) {
                ctx->fillRect(tx, ty + th - wipe, tw, wipe, hbg);
                if (outlined) {
                    ctx->fillRect(tx,             ty + th - wipe, bwid, wipe, bord);
                    ctx->fillRect(tx + tw - bwid, ty + th - wipe, bwid, wipe, bord);
                }
            }
            // Accent sits inside the outline rather than replacing it.
            if (active) {
                ::std::string ac = style.accentColor.empty() ? ::std::string("#e8a020")
                                                             : style.accentColor;
                int64_t ai = outlined ? bwid : 0;
                ctx->fillRect(tx + rr + ai, ty + ai, tw - (rr + ai) * 2, 2, ac);
            }
            // Active label bright, inactive dim — the same textColor /
            // hoverTextColor pair every other widget uses.
            ::std::string tc = active ? style.hoverTextColor : style.textFor(false, false);
            if (tc.empty()) tc = style.textFor(false, false).empty() ? ::std::string("#8a9aba")
                                                         : style.textFor(false, false);
            ctx->drawText(_tabs[i].label, tx + tw/2, ty + th/2 + fs/3,
                          (double)fs, tc, style.fontPath, 1, style.fontWeight);  // centred
        }
        // Baseline under the strip, broken across the active tab.
        {
            int64_t ax = _active * tabW + gap/2;
            int64_t aw = ((_active == n-1) ? (w - _active*tabW) : tabW) - gap;
            int64_t bwid = style.borderWidth > 0 ? style.borderWidth : 1;
            if (ax > 0)      ctx->fillRect(0, _tab_h - bwid, ax, bwid, bord);
            if (ax + aw < w) ctx->fillRect(ax + aw, _tab_h - bwid, w - ax - aw, bwid, bord);
        }
        }

        // ── Active panel ──
        auto& panel = _tabs[_active].panel;
        if (panel) {
            int64_t ph = h - _tab_h;
            panel->_frame_x = 0; panel->_frame_y = _tab_h;
            panel->_frame_w = w; panel->_frame_h = ph;
            // Clip to panel area
            double ax = ctx->_ox, ay = ctx->_oy + _tab_h;
            double ix0 = ::std::max(ax, ctx->_cx0);
            double iy0 = ::std::max(ay, ctx->_cy0);
            double ix1 = ::std::min(ax + w, ctx->_cx1);
            double iy1 = ::std::min(ay + ph, ctx->_cy1);
            if (ix1 > ix0 && iy1 > iy0) {
                ctx->_ctx->save();
                ctx->_ctx->clip_to_rect(BLRect(ix0, iy0, ix1-ix0, iy1-iy0));
                auto panel_ctx = ::std::make_shared<RenderContext>(
                    ctx->_ctx, ax, ay, ix0, iy0, ix1, iy1);
                // record-at-render (1a): origin includes the tab bar (ay = _ox,_oy+_tab_h)
                panel->_recordGeom(ax, ay, w, ph, ix0, iy0, ix1, iy1);
                panel->render(panel_ctx);
                ctx->_ctx->restore();
            }
        }
    }
};

/// A control that opens a pop-up list to pick one item.
class Dropdown : public UIControl, public UIClickable {
public:
    Dropdown() { _autoRole("Dropdown"); }  // auto-apply theme class role
    ::std::vector<::std::string> _items;
    int64_t _selected   = -1;
    ::std::string _placeholder = "Select...";
    bool _hovered = false;
    bool _open    = false;
    int64_t _hovered_i = -1;  // popup row under mouse (-1 = none)
    int64_t _popup_rows = 6;  // max visible rows in popup
    /// Append an item to the dropdown's list.
    YEET_API_AS("addItem:")
    void addItem(const ::std::string& s) { _items.push_back(s); _dirty = true; }
    /// Remove all items from the dropdown.
    YEET_API_AS("clearItems")
    void clearItems() { _items.clear(); _selected = -1; _dirty = true; }
    /// Select the item at the given index.
    YEET_API_AS("setSelected:")
    void setSelected(int64_t i) {
        _ui_post([i](UIElement* e){
            auto* w = static_cast<Dropdown*>(e);
            w->_selected = (i >= 0 && i < (int64_t)w->_items.size()) ? i : -1; e->_dirty = true;
        });
    }
    /// Set the text shown when no item is selected.
    YEET_API_AS("setPlaceholder:")
    void setPlaceholder(const ::std::string& p) { _ui_post([p](UIElement* e){ static_cast<Dropdown*>(e)->_placeholder = p; e->_dirty = true; }); }
    /// Cap how many rows the open popup shows before it scrolls.
    YEET_API_AS("setMaxRows:")
    void setMaxRows(int64_t n) { n = _ui_px0(n); _ui_post([n](UIElement* e){ static_cast<Dropdown*>(e)->_popup_rows = n; }); }
    /// The text of the currently selected item.
    YEET_API_AS("selectedItem")
    ::std::string selectedItem() const {
        return (_selected >= 0 && _selected < (int64_t)_items.size()) ? _items[_selected] : ::std::string();
    }
    /// The index of the currently selected item, or -1 if none.
    YEET_API_AS("selectedIndex")
    int64_t selectedIndex() const { return _selected; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 2 + 4; }
    // ADV-§8 Med: fontSize 0 and padding 0 make _rowH() 0, and a hit-test that
    // divides a pointer offset by _rowH() is then a divide-by-zero (SIGFPE).
    // Never report a row height below 1px.
    int64_t _rowH() const { return ::std::max<int64_t>(1, style.fontSize + style.padding * 2); }
    int64_t _popupH() const {
        int64_t rows = ::std::min(_popup_rows, (int64_t)_items.size());
        return rows * _rowH() + 4;
    }
    int64_t overflowH() const override { return _open ? _popupH() : 0; }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void onClick(UIEvent e) override {
        // If click is in popup area, handle selection
        if (_open && e.y >= _frame_h) {
            int64_t row = (e.y - _frame_h - 2) / _rowH();
            if (row >= 0 && row < (int64_t)_items.size()) {
                _selected = row;
                if (_yeet_wake_hook) _yeet_wake_hook();
                if (_event_handler) {
                    UIEvent _hev;
                        _hev.type = UIEventType::SelectionChanged;
                        _hev.intValue = row;
                        _hev.stringValue = _items[row];
                    _event_handler->fire(_hev);
                }
            }
            _open = false; _dirty = true; _hovered_i = -1;
            return;
        }
        // Toggle open/closed
        _open = !_open; _dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h, p = style.padding;
        int64_t r = style.borderRadius > 0 ? style.borderRadius : 3;
        int64_t fs = style.fontSize > 0 ? style.fontSize : 13;
        // ── Closed indicator (always drawn) ──
        ::std::string bg = _open ? style.activeColor : _hovered ? style.hoverColor : style.backgroundColor;
        if (bg.empty()) bg = style.backgroundColor;
        ctx->drawSurface(style, 0, 0, w, h, bg);
        ::std::string bc = _open ? style.accentColor : style.borderColor;
        if (bc.empty()) bc = "#3a4a5a";
        if (style.isBeveled()) {
            if (_open) {
                int64_t bi = style.borderWidth;
                ctx->drawRoundedRect(bi, bi, w - bi*2, h - bi*2, 0, 1.0, style.accentColor);
            }
        } else {
            ctx->drawRoundedRect(0, 0, w, h, r, _open ? 2.0 : 1.0, bc);
        }
        ::std::string label = (_selected >= 0 && _selected < (int64_t)_items.size())
            ? _items[_selected] : _placeholder;
        ::std::string tc = (_selected < 0) ? style.disabledTextColor : style.textFor(_hovered, !_enabled);
        if (tc.empty()) tc = "#c8d8f0";
        ctx->drawText(label, p, h/2 + fs/3, (double)fs, tc, style.fontPath, 0, style.fontWeight);
        // Chevron: ▾ drawn as 4 pixel rows
        ::std::string cc = style.textFor(_hovered, !_enabled).empty() ? ::std::string("#8a9aba") : style.textFor(_hovered, !_enabled);
        int64_t cx = w - p - 8;
        int64_t cy = h/2 - 1;
        ctx->fillRect(cx,   cy,   7, 1, cc);
        ctx->fillRect(cx+1, cy+1, 5, 1, cc);
        ctx->fillRect(cx+2, cy+2, 3, 1, cc);
        ctx->fillRect(cx+3, cy+3, 1, 1, cc);
        // ── Popup ──
        // On the main tree pass the open popup is deferred to the window's popup layer, so it is
        // not clipped by an ancestor (e.g. a ScrollView viewport) or hidden behind a later-painted
        // sibling. On any other path — inside an overlay, whose context is already window-clipped —
        // it is drawn inline here. Identical drawing either way; see renderPopup().
        if (!_ui_defer_popups()) renderPopup(ctx);
    }

    // Draw the open popup with `ctx` positioned at this dropdown's origin (ctx->_ox/_oy): render()
    // calls it inline off the main pass; the popup layer calls it at the recorded _abs on the main
    // pass. No-op unless open. The drawing is exactly what render() used to do inline.
    void renderPopup(const ::std::shared_ptr<RenderContext>& ctx) {
        if (!_open || _items.empty()) return;
        int64_t w = _frame_w, h = _frame_h, p = style.padding;
        int64_t fs = style.fontSize > 0 ? style.fontSize : 13;
        ::std::string bc = style.accentColor.empty() ? ::std::string("#3a4a5a") : style.accentColor;
        int64_t ph = _popupH();
        // Save context and expand clip to include popup area below widget
        ctx->_ctx->save();
        double ox = ctx->_ox, oy = ctx->_oy;
        ctx->_ctx->clip_to_rect(BLRect(ox, oy + h, (double)w, (double)ph));
        // Popup background + border
        ::std::string pbg = style.backgroundColor.empty() ? ::std::string("#0d1425") : style.backgroundColor;
        ctx->_ctx->set_fill_style(RenderContext::_parse(pbg));
        ctx->_ctx->fill_rect(BLRect(ox, oy + h, w, ph));
        ctx->_ctx->set_stroke_style(RenderContext::_parse(bc));
        ctx->_ctx->set_stroke_width(1.0);
        ctx->_ctx->stroke_rect(BLRect(ox + 0.5, oy + h + 0.5, w - 1, ph - 1));
        // Rows
        int64_t rh = _rowH();
        for (int64_t i = 0; i < (int64_t)_items.size(); ++i) {
            int64_t ry = h + 2 + i * rh;
            // Hover / selected highlight
            if (i == _selected) {
                ::std::string sel = style.accentColor.empty() ? ::std::string("#2a3a5a") : style.accentColor;
                ctx->_ctx->set_fill_style(RenderContext::_parse(sel + "44"));
                ctx->_ctx->fill_rect(BLRect(ox + 1, oy + ry, w - 2, rh));
            } else if (i == _hovered_i) {
                ::std::string hc = style.hoverColor.empty() ? ::std::string("#3a4a5a") : style.hoverColor;
                ctx->_ctx->set_fill_style(RenderContext::_parse(hc));
                ctx->_ctx->fill_rect(BLRect(ox + 1, oy + ry, w - 2, rh));
            }
            // Row text — use a sub-ctx so drawText offsets work correctly
            ::std::string item_tc = style.textFor(_hovered, !_enabled).empty() ? ::std::string("#c8d8f0") : style.textFor(_hovered, !_enabled);
            auto row_ctx = ::std::make_shared<RenderContext>(
                ctx->_ctx, ox, oy + ry, ox, oy + ry, ox + w, oy + ry + rh);
            row_ctx->drawText(_items[i], p, rh/2 + fs/3, (double)fs, item_tc, style.fontPath, 0, style.fontWeight);
        }
        ctx->_ctx->restore();
    }
};

/// Two panes separated by a draggable divider.
class Splitter : public UIElement {
public:
    // No size is fixed in this constructor, so unlike Divider there is no
    // _base_min_h to preserve — _autoRole alone is enough.
    Splitter() { _autoRole("Splitter"); }
    bool _horizontal = true;   // true=left|right, false=top/bottom
    ::std::shared_ptr<UIElement> _first;   // left or top
    ::std::shared_ptr<UIElement> _second;  // right or bottom
    double  _ratio      = 0.5;  // fraction of space for first pane
    int64_t _div_w      = 5;    // divider width/height in px
    int64_t _min_first  = 40;   // min px for first pane
    int64_t _min_second = 40;   // min px for second pane
    bool    _div_hovered = false;
    // Computed in layout — absolute positions of first and second panes
    int64_t _first_size  = 0;   // px assigned to first pane
    int64_t _div_pos     = 0;   // px start of divider
/// Set the element shown in the first pane.

    void setFirst(::std::shared_ptr<UIElement> e)  { _ui_post([e](UIElement* el){ static_cast<Splitter*>(el)->_first = e; el->_dirty = true; }); }
    /// Set the element shown in the second pane.
    void setSecond(::std::shared_ptr<UIElement> e) { _ui_post([e](UIElement* el){ static_cast<Splitter*>(el)->_second = e; el->_dirty = true; }); }
    /// Set the fraction of space given to the first pane (0.0–1.0).
    YEET_API_AS("setSplitRatio:")
    void setSplitRatio(double r) { if (!_ui_finite(r)) return; double v = ::std::max(0.05, ::std::min(0.95, r)); _ui_post([v](UIElement* e){ static_cast<Splitter*>(e)->_ratio = v; e->_dirty = true; }); }
    /// Set the width of the draggable divider in pixels.
    YEET_API_AS("setDividerWidth:")
    void setDividerWidth(int64_t w) { int64_t v = ::std::max(int64_t(2), _ui_px0(w)); _ui_post([v](UIElement* e){ static_cast<Splitter*>(e)->_div_w = v; e->_dirty = true; }); }
    /// Set the minimum size of the first pane.
    YEET_API_AS("setMinFirst:")
    void setMinFirst(int64_t m)  { m = _ui_px0(m); _ui_post([m](UIElement* e){ static_cast<Splitter*>(e)->_min_first = m; }); }
    /// Set the minimum size of the second pane.
    YEET_API_AS("setMinSecond:")
    void setMinSecond(int64_t m) { m = _ui_px0(m); _ui_post([m](UIElement* e){ static_cast<Splitter*>(e)->_min_second = m; }); }
    /// The current split ratio (fraction given to the first pane).
    YEET_API_AS("getSplitRatio")
    double getSplitRatio() const { return _ratio; }

    int64_t minWidth() override {
        if (_min_w > 0) return _min_w;
        // vertical splitter (top/bottom split): width = max of children
        if (!_horizontal) {
            int64_t fw = _first  ? _first->minWidth()  : 0;
            int64_t sw = _second ? _second->minWidth() : 0;
            return ::std::max(fw, sw);
        }
        return 0;
    }
    int64_t minHeight() override {
        if (_min_h > 0) return _min_h;
        // horizontal splitter (left/right split): height = max of children
        if (_horizontal) {
            int64_t fh = _first  ? _first->minHeight()  : 0;
            int64_t sh = _second ? _second->minHeight() : 0;
            return ::std::max(fh, sh);
        }
        return 0;
    }

    // Returns true if (lx,ly) in local coords hits the divider
    bool _hitDivider(int64_t lx, int64_t ly) const {
        if (_horizontal)
            return lx >= _div_pos && lx < _div_pos + _div_w && ly >= 0 && ly < _frame_h;
        else
            return ly >= _div_pos && ly < _div_pos + _div_w && lx >= 0 && lx < _frame_w;
    }

    void _doLayout() {
        int64_t total = _horizontal ? _frame_w : _frame_h;
        int64_t avail = total - _div_w;
        _first_size = (int64_t)(_ratio * avail);
        // Clamp to min sizes
        _first_size = ::std::max(_min_first, ::std::min(avail - _min_second, _first_size));
        _div_pos    = _first_size;
        int64_t second_size = avail - _first_size;
        if (_horizontal) {
            if (_first)  { _first->_frame_x=0; _first->_frame_y=0; _first->_frame_w=_first_size; _first->_frame_h=_frame_h; }
            if (_second) { _second->_frame_x=_div_pos+_div_w; _second->_frame_y=0; _second->_frame_w=second_size; _second->_frame_h=_frame_h; }
        } else {
            if (_first)  { _first->_frame_x=0; _first->_frame_y=0; _first->_frame_w=_frame_w; _first->_frame_h=_first_size; }
            if (_second) { _second->_frame_x=0; _second->_frame_y=_div_pos+_div_w; _second->_frame_w=_frame_w; _second->_frame_h=second_size; }
        }
    }

    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        _doLayout();
        int64_t W = _frame_w, H = _frame_h;
        // Render first pane
        auto renderPane = [&](::std::shared_ptr<UIElement>& pane, int64_t px, int64_t py, int64_t pw, int64_t ph) {
            if (!pane || pw <= 0 || ph <= 0) return;
            double cx0 = ctx->_ox + px, cy0 = ctx->_oy + py;
            double ix0 = ::std::max(cx0, ctx->_cx0), iy0 = ::std::max(cy0, ctx->_cy0);
            double ix1 = ::std::min(cx0+pw, ctx->_cx1), iy1 = ::std::min(cy0+ph, ctx->_cy1);
            if (ix1 <= ix0 || iy1 <= iy0) return;
            ctx->_ctx->save();
            ctx->_ctx->clip_to_rect(BLRect(ix0, iy0, ix1-ix0, iy1-iy0));
            auto pctx = ::std::make_shared<RenderContext>(ctx->_ctx, cx0, cy0, ix0, iy0, ix1, iy1);
            pane->_recordGeom(cx0, cy0, pw, ph, ix0, iy0, ix1, iy1);  // record-at-render (1a)
            pane->render(pctx);
            ctx->_ctx->restore();
        };
        if (_horizontal) {
            renderPane(_first,  0, 0, _first_size, H);
            renderPane(_second, _div_pos+_div_w, 0, W-_div_pos-_div_w, H);
        } else {
            renderPane(_first,  0, 0, W, _first_size);
            renderPane(_second, 0, _div_pos+_div_w, W, H-_div_pos-_div_w);
        }
        // Divider
        ::std::string div_col = _div_hovered ? style.accentColor : style.borderColor;
        // Was "#2a3a4a" — a navy that belonged to no theme, and which showed
        // under every one of them because Splitter had no role to override it.
        if (div_col.empty()) div_col = uiDefaults().border;
        if (_horizontal)
            ctx->fillRect(_div_pos, 0, _div_w, H, div_col);
        else
            ctx->fillRect(0, _div_pos, W, _div_w, div_col);
    }
};

/// A container that overlays its children, placed by coordinate or flex.
class ZStack : public UIElement {
public:
    struct ZChild {
        ::std::shared_ptr<UIElement> elem;
        int64_t x = 0, y = 0, w = 0, h = 0;
    };
    ::std::vector<ZChild> _kids;
    // addKid: absolute position within ZStack frame
    /// Place a child at an absolute position and size within the stack.
    void addKid(::std::shared_ptr<UIElement> elem,
               int64_t x, int64_t y, int64_t w, int64_t h) {
        x = _ui_px(x); y = _ui_px(y); w = _ui_px0(w); h = _ui_px0(h);
        _ui_post([elem,x,y,w,h](UIElement* e){ static_cast<ZStack*>(e)->_addKidDirect(elem,x,y,w,h); });
    }
    void _addKidDirect(::std::shared_ptr<UIElement> elem,
               int64_t x, int64_t y, int64_t w, int64_t h) {
        if (elem->style.backgroundColor == _yeetDefaultStyle().backgroundColor)
            elem->_adoptStyle(style);
        _kids.push_back({elem, x, y, w, h}); // @kids-raw
    }
    /// Remove all children from the stack.
    YEET_API_AS("clearChildren")
    void clearKids() { _ui_post([](UIElement* e){ static_cast<ZStack*>(e)->_clearKidsDirect(); }); }
    void _clearKidsDirect() { _kids.clear(); } // @kids-raw
    // Fractional addKid: position and size as 0.0-1.0 fraction of ZStack frame
    /// Place a child at a fractional (flex) position and size within the stack.
    void addKidFlex(::std::shared_ptr<UIElement> elem,
                   double fx, double fy, double fw, double fh) {
        // Store as negative sentinel; resolved in render() once frame is known
        if (elem->style.backgroundColor == _yeetDefaultStyle().backgroundColor)
            elem->_adoptStyle(style);
        // Encode fractional layout as a special ZChild with w<0 as signal
        // We use a union-style encoding: store fractions * 1e6 as int in x,y,w,h
        // and mark with a negative sentinel in _frame_w to detect at render time.
        // Simpler: just store a parallel vector of flex entries.
        _ui_post([elem,fx,fy,fw,fh](UIElement* e){ static_cast<ZStack*>(e)->_addKidFlexDirect(elem,fx,fy,fw,fh); });
    }
    void _addKidFlexDirect(::std::shared_ptr<UIElement> elem,
                   double fx, double fy, double fw, double fh) {
        if (elem->style.backgroundColor == _yeetDefaultStyle().backgroundColor)
            elem->_adoptStyle(style);
        // fractions of the frame: a value that is not finite places nothing sensible,
        // and one far outside the frame only has to stay castable
        auto fr = [](double v) { return _ui_finite(v) ? ::std::max(-1024.0, ::std::min(1024.0, v)) : 0.0; };
        _flex_kids.push_back({elem, fr(fx), fr(fy), fr(fw), fr(fh)}); // @kids-raw
    }
    struct FlexChild { ::std::shared_ptr<UIElement> elem; double fx,fy,fw,fh; };
    ::std::vector<FlexChild> _flex_kids;
    int64_t minHeight() override { return _min_h > 0 ? _min_h : 0; }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t W = _frame_w, H = _frame_h;
        // Background fill if set
        if (!style.backgroundColor.empty() && style.backgroundColor != "#070d18")
            ctx->fillRect(0, 0, W, H, style.backgroundColor);
        // Helper to render one child at absolute coords
        auto renderKid = [&](::std::shared_ptr<UIElement>& elem,
                            int64_t kx, int64_t ky, int64_t kw, int64_t kh) {
            if (!elem->_visible) return;
            double cx0 = ctx->_ox + kx, cy0 = ctx->_oy + ky;
            elem->_abs_x = (int64_t)cx0;  elem->_abs_y = (int64_t)cy0;
            double cx1 = cx0 + kw,       cy1 = cy0 + kh;
            double ix0 = ::std::max(cx0, ctx->_cx0);
            double iy0 = ::std::max(cy0, ctx->_cy0);
            double ix1 = ::std::min(cx1, ctx->_cx1);
            double iy1 = ::std::min(cy1, ctx->_cy1);
            if (ix1 <= ix0 || iy1 <= iy0) return;
            ctx->_ctx->save();
            ctx->_ctx->clip_to_rect(BLRect(ix0, iy0, ix1 - ix0, iy1 - iy0));
            auto child_ctx = ::std::make_shared<RenderContext>(
                ctx->_ctx, cx0, cy0, ix0, iy0, ix1, iy1);
            elem->_frame_x = kx; elem->_frame_y = ky;
            elem->_frame_w = kw; elem->_frame_h = kh;
            elem->_recordGeom(cx0, cy0, kw, kh, ix0, iy0, ix1, iy1);  // record-at-render (1a)
            elem->render(child_ctx);
            ctx->_ctx->restore();
        };
        // Fixed kids
        for (auto& k : _kids) renderKid(k.elem, k.x, k.y, k.w, k.h);
        // Flex kids — resolve fractions against current frame size
        for (auto& k : _flex_kids) {
            int64_t kx = (int64_t)(k.fx * W);
            int64_t ky = (int64_t)(k.fy * H);
            int64_t kw = (int64_t)(k.fw * W);
            int64_t kh = (int64_t)(k.fh * H);
            renderKid(k.elem, kx, ky, kw, kh);
        }
    }
    // Hit-test: returns the topmost (last) child at point, or -1
    int64_t _hitChild(int64_t lx, int64_t ly) {
        int64_t W = _frame_w, H = _frame_h;
        // Check flex kids first (they're on top if added last)
        for (int64_t i = (int64_t)_flex_kids.size()-1; i >= 0; --i) {
            auto& k = _flex_kids[i];
            int64_t kx=(int64_t)(k.fx*W), ky=(int64_t)(k.fy*H);
            int64_t kw=(int64_t)(k.fw*W), kh=(int64_t)(k.fh*H);
            if (k.elem->_enabled && k.elem->_visible &&
                lx>=kx && lx<kx+kw && ly>=ky && ly<ky+kh) return (int64_t)_kids.size()+i;
        }
        for (int64_t i = (int64_t)_kids.size()-1; i >= 0; --i) {
            auto& k = _kids[i];
            if (k.elem->_enabled && k.elem->_visible &&
                lx>=k.x && lx<k.x+k.w && ly>=k.y && ly<k.y+k.h) return i;
        }
        return -1;
    }
    // ZStack needs its own dispatch_click since it's not a UIContainerBase
    // The window event loop handles it via dynamic_cast<ZStack*>
};

/// A viewport that scrolls content larger than its frame.
class ScrollView : public UIElement {
public:
    // Scrollbar track is drawn from style.backgroundColor and the thumb from
    // style.accentColor. Without this role the widget fell back to
    // _yeetDefaultStyle(), whose accentColor is "#e94560" — the pink thumbs
    // that showed up under every theme.
    ScrollView() { _autoRole("ScrollView"); }
    ::std::shared_ptr<UIElement> _child;
    int64_t minHeight() override { return _min_h > 0 ? _min_h : 80; }
    int64_t _content_h = 0;  // declared content height (child's full height)
    int64_t _scroll_y  = 0;  // current vertical scroll offset (px, >= 0)
    int64_t _step      = 20; // pixels added to velocity per scroll tick
    double  _velocity  = 0;  // momentum: px/frame, decays each timer tick
    bool    _sb_drag   = false;
    int64_t _sb_drag_start_y = 0;
    int64_t _sb_drag_start_scroll = 0;
    int64_t _sb_w = 6;
    bool    _sb_w_pinned = false;
    // An explicit call outranks the theme, matching the colour setters.
    /// Set the width of the scrollbar in pixels.
    YEET_API_AS("setScrollbarWidth:")
    void setScrollbarWidth(int64_t w) {
        _sb_w = ::std::max(int64_t(2), _ui_px0(w)); _sb_w_pinned = true;
    }
    // Scrollbar thickness. A scrollbar trough IS a track, so this reuses the
    // existing trackThickness property rather than adding a scrollbar-only
    // key — Slider and ScrollView are separate roles, so a theme can still
    // have a thin slider track and fat scrollbars.
    //
    // Used by BOTH the render and the hit-test below: they must agree, or the
    // bar draws at one size and responds to clicks at another.
    // Scrollbar edge painter. A rounded FILL with square EDGES painted over
    // it reads as square, because the corners are the only place a radius
    // shows — which is why the scrollbars looked hard-cornered despite
    // fillRoundedRect. Mirrors drawSurface's rule: a bevel (differing
    // opposite edges) wins and forces square corners, a uniform border
    // follows the radius.
    void _sbEdges(const ::std::shared_ptr<RenderContext>& ctx, int64_t x, int64_t y,
                  int64_t w, int64_t h, int64_t r, bool invert) {
        if (r > 0 && !style.hasEdgeVariation() && style.borderWidth > 0
            && !style.borderColor.empty()) {
            ctx->drawRoundedRect(x, y, w, h, r, (double)style.borderWidth, style.borderColor);
        } else {
            ctx->drawStyleEdges(style, x, y, w, h, invert);
        }
    }
    // Corner radius for the scrollbar track and thumb.
    //
    // NOT borderRadius: that key also rounds the ScrollView's own frame, so a
    // pill-shaped scrollbar would drag the whole panel's corners with it. A
    // scrollbar is a track with a grip riding in it, which is what
    // thumbRadius already describes for Slider — so it means the same thing
    // here, and ScrollView finally has a use for it.
    //
    // A pill is opt-in, NOT the default: win95 (borderRadius 0, a 20px bar)
    // and terminal both want square scrollbars, and defaulting to half the
    // thickness would silently round them. Themes that want a pill set
    // thumbRadius; anything at or above half the bar clamps to exactly a
    // pill, so "thumbRadius": 99 is a safe way to say "fully rounded"
    // without knowing the bar's width.
    int64_t _sbRadius() const {
        int64_t half = ::std::max<int64_t>(1, _sbW() / 2);
        if (style.thumbRadius > 0)  return ::std::min<int64_t>(style.thumbRadius, half);
        if (style.borderRadius > 0) return ::std::min<int64_t>(style.borderRadius, half);
        return 3;   // unchanged legacy default
    }
    int64_t _sbW() const {
        if (!_sb_w_pinned && style.trackThickness > 0)
            return ::std::max<int64_t>(2, style.trackThickness);
        return _sb_w;
    }
    // Direct scroll handler — fires on each discrete scroll action (wheel notch,
    // trackpad kick, or jump-to), carrying the resulting offset in UIEvent.intValue.
    // Replaces the former ControlBus publish; ScrollView no longer touches the bus.
    ::std::shared_ptr<EventHandler> _on_scroll;
    void setOnScroll(::std::shared_ptr<EventHandler> h) { _on_scroll = ::std::move(h); }
    void _fireScroll() {
        if (_on_scroll) {
            UIEvent e; e.type = UIEventType::ScrollChanged; e.intValue = _scroll_y;
            _on_scroll->fire(e);
        }
    }
    bool _passthrough = false;  // child manages its own scroll; SV only provides bar+events
    void setPassthrough(bool p) { _ui_post([p](UIElement* e){ static_cast<ScrollView*>(e)->_passthrough = p; }); }
    bool _inScrollbar(int64_t lx, int64_t ly) const {
        bool result;
        if (_horizontal) result = ly >= _frame_h - _sbW() - 2 && ly < _frame_h && lx >= 0 && lx < _frame_w;
        else             result = lx >= _frame_w - _sbW() - 2 && lx < _frame_w && ly >= 0 && ly < _frame_h;
        return result;
    }
    void _scrollbarJump(int64_t pos) {
        if (_horizontal) {
            int64_t cw = (_child && _child->minWidth() > 0) ? _child->minWidth() : (_content_w > 0 ? _content_w : _frame_w);
            int64_t maxOff = ::std::max(int64_t(0), cw - _frame_w);
            if (maxOff <= 0) return;
            int64_t sbW = ::std::max(int64_t(20), _frame_w * _frame_w / cw);
            double ratio = (double)(pos - sbW/2) / (double)(_frame_w - sbW);
            _scroll_y = (int64_t)(ratio * maxOff);
            _scroll_y = ::std::max(int64_t(0), ::std::min(_scroll_y, maxOff));
        } else {
            int64_t ch = (_child && _child->minHeight() > 0) ? _child->minHeight() : (_content_h > 0 ? _content_h : _frame_h);
            int64_t maxOff = ::std::max(int64_t(0), ch - _frame_h);
            if (maxOff <= 0) return;
            int64_t sbH = ::std::max(int64_t(20), _frame_h * _frame_h / ch);
            double ratio = (double)(pos - sbH/2) / (double)(_frame_h - sbH);
            _scroll_y = (int64_t)(ratio * maxOff);
            _scroll_y = ::std::max(int64_t(0), ::std::min(_scroll_y, maxOff));
        }
        _velocity = 0; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
/// Set the single scrollable content element.

    void setChild(::std::shared_ptr<UIElement> child) {
        _ui_post([child](UIElement* e){ static_cast<ScrollView*>(e)->_child = child; e->_dirty = true; });
    }
    /// Set the scrollable content's height.

    YEET_API_AS("setContentHeight:")
    void setContentHeight(int64_t h) { h = _ui_px0(h); _ui_post([h](UIElement* e){ static_cast<ScrollView*>(e)->_content_h = h; }); }
    int64_t _content_w = 0;  // declared content width (for horizontal mode)
    bool _horizontal = false;
    /// Set the scrollable content's width.
    YEET_API_AS("setContentWidth:")
    void setContentWidth(int64_t w) { w = _ui_px0(w); _ui_post([w](UIElement* e){ static_cast<ScrollView*>(e)->_content_w = w; }); }
    /// Set which axis scrolls (vertical, horizontal, or both).
    YEET_API_AS("setOrientation:")
    void setOrientation(const ::std::string& o) { bool h = (o == "horizontal"); _ui_post([h](UIElement* e){ static_cast<ScrollView*>(e)->_horizontal = h; e->_dirty = true; }); }
    /// Set the distance scrolled per wheel notch or arrow press.
    YEET_API_AS("setStep:")
    void setStep(int64_t s)          { s = _ui_px(s); _ui_post([s](UIElement* e){ static_cast<ScrollView*>(e)->_step = s; }); }

    // kick: called on each wheel tick — adds to velocity rather than jumping
    // Returns true if it actually scrolled; false at the travel limit in that direction — the
    // caller uses that to hand the wheel to the next scrollable outward (Phase 4 nested-scroll).
    bool kick(int64_t direction) {
        direction = direction < 0 ? ::std::max<int64_t>(direction, -64) : ::std::min<int64_t>(direction, 64);   // wheel notches, not pixels
        int64_t extent, frame;
        if (_horizontal) {
            extent = (_content_w > 0) ? _content_w : ((_child && _child->minWidth() > 0) ? _child->minWidth() : _frame_w);
            frame  = _frame_w;
        } else {
            extent = (_content_h > 0) ? _content_h : ((_child && _child->minHeight() > 0) ? _child->minHeight() : _frame_h);
            frame  = _frame_h;
        }
        int64_t mo = ::std::max(int64_t(0), extent - frame);
        if (_scroll_y <= 0 && direction < 0) return false;
        if (_scroll_y >= mo && direction > 0) return false;
        _velocity += direction * (double)_step;
        _velocity = (double)_ui_d2px(_velocity);
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        _fireScroll();
        return true;
    }

    // kickBy: smooth trackpad scroll — adds real pixel delta directly to velocity. Same
    // true/false-at-limit contract as kick(), for the same hand-off.
    bool kickBy(double px) {
        if (!_ui_finite(px)) return false;
        px = (double)_ui_d2px(px);
        int64_t extent, frame;
        if (_horizontal) {
            extent = (_content_w > 0) ? _content_w : ((_child && _child->minWidth() > 0) ? _child->minWidth() : _frame_w);
            frame  = _frame_w;
        } else {
            extent = (_content_h > 0) ? _content_h : ((_child && _child->minHeight() > 0) ? _child->minHeight() : _frame_h);
            frame  = _frame_h;
        }
        int64_t mo = ::std::max(int64_t(0), extent - frame);
        if (_scroll_y <= 0 && px < 0) return false;
        if (_scroll_y >= mo && px > 0) return false;
        _velocity += px;
        _velocity = (double)_ui_d2px(_velocity);
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        _fireScroll();
        return true;
    }

    // scrollTo: jump to an absolute pixel position (e.g. from Page Up/Down)
    void scrollTo(int64_t target_y) {
        target_y = _ui_px0(target_y);
        int64_t extent, frame;
        if (_horizontal) {
            extent = (_content_w > 0) ? _content_w : ((_child && _child->minWidth() > 0) ? _child->minWidth() : _frame_w);
            frame  = _frame_w;
        } else {
            // Use explicit content_h first; fall back to child minHeight.
            // In passthrough mode the child's minHeight == frame height, so _content_h must be used.
            extent = (_content_h > 0) ? _content_h : ((_child && _child->minHeight() > 0) ? _child->minHeight() : _frame_h);
            frame  = _frame_h;
        }
        int64_t mo = ::std::max(int64_t(0), extent - frame);
        _scroll_y = ::std::max(int64_t(0), ::std::min(target_y, mo));
        _velocity = 0;
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        _fireScroll();
    }

    // tick: called by the window's momentum timer (~60fps) — apply and decay
    bool tick() {
        if (::std::abs(_velocity) < 0.5) { _velocity = 0; return false; }
        int64_t extent, frame;
        if (_horizontal) {
            extent = (_content_w > 0) ? _content_w : ((_child && _child->minWidth() > 0) ? _child->minWidth() : _frame_w);
            frame  = _frame_w;
        } else {
            extent = (_content_h > 0) ? _content_h : ((_child && _child->minHeight() > 0) ? _child->minHeight() : _frame_h);
            frame  = _frame_h;
        }
        int64_t max_offset = ::std::max(int64_t(0), extent - frame);
        int64_t new_y = ::std::max(int64_t(0), ::std::min(_scroll_y + (int64_t)_velocity, max_offset));
        bool moved = (new_y != _scroll_y);
        _scroll_y = new_y;
        _velocity *= 0.82;  // friction — tune between 0.7 (fast stop) and 0.95 (long glide)
        // Kill velocity at hard stops to prevent bouncing
        if (_scroll_y == 0 || _scroll_y == max_offset) _velocity = 0;
        if (moved) { _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); _fireScroll(); }
        return moved;
    }

    // scroll: legacy direct-jump (kept for programmatic use)
    void scroll(int64_t delta) {
        delta = _ui_px(delta);
        int64_t extent, frame;
        if (_horizontal) {
            extent = (_content_w > 0) ? _content_w : ((_child && _child->minWidth() > 0) ? _child->minWidth() : _frame_w);
            frame  = _frame_w;
        } else {
            extent = (_content_h > 0) ? _content_h : ((_child && _child->minHeight() > 0) ? _child->minHeight() : _frame_h);
            frame  = _frame_h;
        }
        int64_t max_offset = ::std::max(int64_t(0), extent - frame);
        _scroll_y = ::std::max(int64_t(0), ::std::min(_scroll_y + delta, max_offset));
        _velocity = 0;
        _dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    /// The current vertical scroll offset.

    YEET_API_AS("scrollY")
    int64_t scrollY() const { return _scroll_y; }

    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        if (!_child) return;
        // Hold a strong ref to the child for the whole render: if setChild()
        // swaps _child while this render is in progress, the old child must
        // not be freed out from under its own in-flight render() call.
        auto _child_keepalive = _child;
        // Re-clamp scroll position to the current valid range. A scrollTo()
        // called before the first render (when frame dimensions were still 0)
        // can leave _scroll_y above the real max — correct it now that we know
        // the frame. Must use the correct axis for horizontal vs vertical.
        {
            int64_t _max_now;
            if (_horizontal) {
                int64_t _cw_now = (_content_w > 0) ? _content_w : ((_child_keepalive->minWidth() > 0) ? _child_keepalive->minWidth() : _frame_w);
                _max_now = ::std::max(int64_t(0), _cw_now - _frame_w);
            } else {
                int64_t _ch_now = (_content_h > 0) ? _content_h : ((_child_keepalive->minHeight() > 0) ? _child_keepalive->minHeight() : _frame_h);
                _max_now = ::std::max(int64_t(0), _ch_now - _frame_h);
            }
            if (_scroll_y > _max_now) _scroll_y = _max_now;
            if (_scroll_y < 0) _scroll_y = 0;
        }
        // Set up clip bounds
        double ax = ctx->_ox, ay = ctx->_oy;
        double aw = (double)_frame_w, ah = (double)_frame_h;
        double ix0 = ::std::max(ax, ctx->_cx0);
        double iy0 = ::std::max(ay, ctx->_cy0);
        double ix1 = ::std::min(ax+aw, ctx->_cx1);
        double iy1 = ::std::min(ay+ah, ctx->_cy1);
        if (ix1 <= ix0 || iy1 <= iy0) return;
        ctx->_ctx->save();
        ctx->_ctx->clip_to_rect(BLRect(ix0, iy0, ix1-ix0, iy1-iy0));
        // Child rendering — vertical or horizontal. Render _child_keepalive
        // (not the _child member): if setChild() swaps _child mid-render, the
        // keepalive is the exact object whose render() is on the stack, so it
        // stays alive and we never dereference a half-swapped member.
        if (_passthrough) {
            // Passthrough: child manages its own scroll offset (e.g. HexView).
            // Position child at (0,0) filling the viewport — no visual offset.
            _child_keepalive->_frame_x = 0; _child_keepalive->_frame_y = 0;
            _child_keepalive->_frame_w = _frame_w; _child_keepalive->_frame_h = _frame_h;
            auto child_ctx = ::std::make_shared<RenderContext>(
                ctx->_ctx, ax, ay, ix0, iy0, ix1, iy1);
            _child_keepalive->_recordGeom(ax, ay, _frame_w, _frame_h, ix0, iy0, ix1, iy1);  // record-at-render (1a)
            _child_keepalive->render(child_ctx);
        } else if (_horizontal) {
            int64_t content_w = (_child_keepalive->minWidth() > 0) ? _child_keepalive->minWidth() : (_content_w > 0 ? _content_w : _frame_w);
            if (content_w < _frame_w) content_w = _frame_w;   // fill the viewport when content is short (scroll extent still uses minWidth/_content_w)
            double child_ox = ax - (double)_scroll_y;
            _child_keepalive->_frame_x = -(int64_t)_scroll_y; _child_keepalive->_frame_y = 0;
            _child_keepalive->_frame_w = content_w; _child_keepalive->_frame_h = _frame_h;
            auto child_ctx = ::std::make_shared<RenderContext>(
                ctx->_ctx, child_ox, ay, ix0, iy0, ix1, iy1);
            // record-at-render (1a): origin carries the horizontal scroll offset
            _child_keepalive->_recordGeom(child_ox, ay, content_w, _frame_h, ix0, iy0, ix1, iy1);
            _child_keepalive->render(child_ctx);
        } else {
            int64_t content_h = (_child_keepalive->minHeight() > 0) ? _child_keepalive->minHeight() : (_content_h > 0 ? _content_h : _frame_h);
            if (content_h < _frame_h) content_h = _frame_h;   // fill the viewport when content is short (scroll extent still uses minHeight/_content_h)
            double child_oy = ay - (double)_scroll_y;
            _child_keepalive->_frame_x = 0; _child_keepalive->_frame_y = -(int64_t)_scroll_y;
            _child_keepalive->_frame_w = _frame_w; _child_keepalive->_frame_h = content_h;
            auto child_ctx = ::std::make_shared<RenderContext>(
                ctx->_ctx, ax, child_oy, ix0, iy0, ix1, iy1);
            // record-at-render (1a): origin carries the vertical scroll offset
            _child_keepalive->_recordGeom(ax, child_oy, _frame_w, content_h, ix0, iy0, ix1, iy1);
            _child_keepalive->render(child_ctx);
        }
        ctx->_ctx->restore();
        // Scrollbar
        if (_horizontal) {
            int64_t cw = (_child && _child->minWidth() > 0) ? _child->minWidth() : (_content_w > 0 ? _content_w : _frame_w);
            if (cw > _frame_w) {
                int64_t sbH = _sbW(), sbW = ::std::max(int64_t(24), _frame_w * _frame_w / cw);
                int64_t sbY2 = _frame_h - sbH - 2;
                int64_t maxOff = cw - _frame_w;
                int64_t sbX2 = (maxOff>0) ? (int64_t)((double)_scroll_y/maxOff*(_frame_w-sbW)) : 0;
                // Trough is a sunken well, thumb a raised grip riding in it —
                // the same vocabulary as Slider and Toggle. Per that convention
                // the ROLE states the raised tones (the thumb) and the trough
                // inverts here, so a theme only describes the raised case.
                int64_t sbr = _sbRadius();
                ::std::string tc = style.backgroundColor.empty() ? ::std::string("#1a1a2a") : style.backgroundColor;
                ctx->fillRoundedRect(2, sbY2, _frame_w-4, sbH, sbr, tc);
                _sbEdges(ctx, 2, sbY2, _frame_w-4, sbH, sbr, /*invert=*/true);
                ::std::string tc2 = style.accentColor.empty() ? ::std::string("#4a5a7a") : style.accentColor;
                ctx->fillRoundedRect(sbX2+2, sbY2, sbW-4, sbH, sbr, tc2);
                ctx->drawStyleEdges(style, sbX2+2, sbY2, sbW-4, sbH);
            }
        } else {
            int64_t contentH = (_child && _child->minHeight() > 0) ? _child->minHeight() : (_content_h > 0 ? _content_h : _frame_h);
            if (contentH > _frame_h) {
                int64_t sbW = _sbW(), sbH = ::std::max(int64_t(24), _frame_h * _frame_h / contentH);
                int64_t sbX = _frame_w - sbW - 2;
                int64_t maxOff = contentH - _frame_h;
                int64_t sbY = (maxOff>0) ? (int64_t)((double)_scroll_y/maxOff*(_frame_h-sbH)) : 0;
                int64_t sbr = _sbRadius();
                ::std::string trackCol = style.backgroundColor.empty() ? ::std::string("#1a1a2a") : style.backgroundColor;
                ctx->fillRoundedRect(sbX, 2, sbW, _frame_h-4, sbr, trackCol);
                _sbEdges(ctx, sbX, 2, sbW, _frame_h-4, sbr, /*invert=*/true);
                ::std::string thumbCol = style.accentColor.empty() ? ::std::string("#4a5a7a") : style.accentColor;
                ctx->fillRoundedRect(sbX, sbY+2, sbW, sbH-4, sbr, thumbCol);
                _sbEdges(ctx, sbX, sbY+2, sbW, sbH-4, sbr, /*invert=*/false);
            }
        }
    }

    // Hit-test: adjust y by scroll offset before delegating to child.
    bool _hitScroll(int64_t lx, int64_t ly, int64_t& out_lx, int64_t& out_ly) const {
        if (!_child) return false;
        if (lx < 0 || lx >= _frame_w || ly < 0 || ly >= _frame_h) return false;
        if (_horizontal) { out_lx = lx + _scroll_y; out_ly = ly; }
        else { out_lx = lx; out_ly = ly + _scroll_y; }
        return true;
    }
};

/// A widget that draws an image loaded from a file.
class Image : public UIElement {
public:
    Image() { _autoRole("Image"); }  // auto-apply theme class role
    ::std::string _path;
    ::std::string _scale_mode = "fit";  // fit | fill | stretch | none
    /// Set the image file to display (a path resolved against the project's assets).
    YEET_API_AS("setFile:")
    void setFile(const ::std::string& p) { _ui_post([p](UIElement* e){ static_cast<Image*>(e)->_path = p; e->_dirty = true; }); }
    /// Set how the image scales within its frame (e.g. fit, fill, stretch).
    YEET_API_AS("setScaleMode:")
    void setScaleMode(const ::std::string& m) { _ui_post([m](UIElement* e){ static_cast<Image*>(e)->_scale_mode = m; e->_dirty = true; }); }
    int64_t minWidth()  override { return _min_w > 0 ? _min_w : 0; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : 0; }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        int64_t r = style.borderRadius;
        // Debug: show a bright marker if frame is tiny (helps diagnose layout issues)
        if (w < 4 || h < 4) {
            ctx->fillRect(0, 0, ::std::max(w,int64_t(4)), ::std::max(h,int64_t(4)), ::std::string("#ff0040"));
            return;
        }
        if (_path.empty()) {
            // No path set — draw a visible placeholder
            ctx->fillRoundedRect(0, 0, w, h, r, ::std::string("#1a2030"));
            ctx->drawRoundedRect(0, 0, w, h, r, 1.0, ::std::string("#3a4a6a"));
            ctx->drawText(::std::string("[image]"), w/2, h/2 + 5, 13.0, ::std::string("#8a9aba"), style.fontPath, 1, style.fontWeight);
            return;
        }
        // Draw background / border if styled
        if (!style.backgroundColor.empty() && style.backgroundColor != "#070d18")
            ctx->fillRoundedRect(0, 0, w, h, r, style.backgroundColor);
        ctx->drawImageMode(_path, 0, 0, w, h, _scale_mode);
        // Border on top
        if (!style.borderColor.empty() && style.borderWidth > 0)
            ctx->drawRoundedRect(0, 0, w, h, r, (double)style.borderWidth, style.borderColor);
    }
};

/// A set of mutually-exclusive options with one selected at a time.
class RadioGroup : public UIControl, public UIClickable {
public:
    RadioGroup() { _autoRole("RadioGroup"); }  // auto-apply theme class role
    ::std::vector<::std::string> _options;
    int64_t _selected = -1;
    int64_t _hovered_i = -1;
    /// Append an option with the given label.
    YEET_API_AS("addOption:")
    void addOption(const ::std::string& s) { _options.push_back(s); _dirty = true; }
    /// Select the option at the given index.
    YEET_API_AS("setSelected:")
    void setSelected(int64_t i) {
        _ui_post([i](UIElement* e){
            auto* w = static_cast<RadioGroup*>(e);
            w->_selected = (i >= 0 && i < (int64_t)w->_options.size()) ? i : -1; e->_dirty = true;
        });
    }
    /// The index of the selected option, or -1 if none.
    YEET_API_AS("selectedIndex")
    int64_t selectedIndex() const { return _selected; }
    /// The label of the selected option.
    YEET_API_AS("selectedItem")
    ::std::string selectedItem() const {
        return (_selected >= 0 && _selected < (int64_t)_options.size()) ? _options[_selected] : ::std::string();
    }
    int64_t _rowH() const { return style.fontSize > 0 ? style.fontSize + style.padding * 2 : 28; }
    int64_t minHeight() override {
        return _min_h > 0 ? _min_h : (int64_t)_options.size() * _rowH();
    }
    int64_t _hitRow(int64_t y) const {
        int64_t i = y / _rowH();
        return (i >= 0 && i < (int64_t)_options.size()) ? i : -1;
    }
    void onClick(UIEvent e) override {
        int64_t i = _hitRow(e.y);
        if (i < 0) return;
        _selected = i; _dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::SelectionChanged;
                _hev.intValue = i;
                _hev.stringValue = _options[i];
            _event_handler->fire(_hev);
        }
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered_i = _hitRow(e.y); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered_i = -1;           _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, rh = _rowH(), p = style.padding;
        int64_t fs = style.fontSize > 0 ? style.fontSize : 13;
        int64_t rad = rh / 2 - 4;  // radio circle radius
        for (int64_t i = 0; i < (int64_t)_options.size(); ++i) {
            int64_t ry = i * rh;
            bool sel = (i == _selected);
            bool hov = (i == _hovered_i);
            // Row hover highlight
            if (hov && !sel) {
                ::std::string hc = style.hoverColor.empty() ? ::std::string("#1a2030") : style.hoverColor;
                ctx->fillRect(0, ry, w, rh, hc);
            }
            int64_t cx = p + rad, cy = ry + rh/2;
            if (style.isBeveled()) {
                // Windows 95: a white well with a SUNKEN circular bevel, and a
                // small dark dot when selected — selecting does not fill the
                // circle, same as the checkbox. The role states the sunken
                // tones (see RadioGroup in the theme generator).
                ::std::string well = _enabled ? style.activeColor : style.disabledColor;
                ctx->fillCircle(cx, cy, rad, well);
                ctx->drawBevelCircle(cx, cy, rad, style.borderWidth,
                                     style.borderColorTop, style.borderColorBottom,
                                     style.borderColorInnerTop, style.borderColorInnerBottom);
                if (sel) {
                    ::std::string mark = _enabled ? style.textFor(false, !_enabled) : style.disabledTextColor;
                    ctx->fillCircle(cx, cy, ::std::max<int64_t>(1, rad/2 - 1), mark);
                }
            } else {
            // Fill the well first. A bare outline in borderColor can be all
            // but invisible against the panel — Blender's #2f2f2f hairline on
            // a #4a4a4a panel disappeared entirely — and a filled disc is what
            // the control actually looks like in every toolkit.
            ::std::string well = _enabled ? style.backgroundColor : style.disabledColor;
            if (!well.empty()) ctx->fillCircle(cx, cy, rad, well);
            ::std::string ring = sel ? style.accentColor : style.borderColor;
            if (ring.empty()) ring = sel ? ::std::string("#e8a020") : ::std::string("#3a4a5a");
            ctx->drawCircle(cx, cy, rad,
                            style.borderWidth > 0 ? (double)style.borderWidth : 1.5, ring);
            // Inner fill when selected
            if (sel) {
                ::std::string ac = style.accentColor.empty() ? ::std::string("#e8a020") : style.accentColor;
                ctx->fillCircle(cx, cy, rad - 3, ac);
            }
            }
            // Label
            ::std::string tc = style.textFor(false, !_enabled).empty() ? ::std::string("#c8d8f0") : style.textFor(false, !_enabled);
            ctx->drawText(_options[i], p + rad*2 + 8, ry + rh/2 + fs/3, (double)fs, tc, style.fontPath, 0, style.fontWeight);
        }
    }
};

/// A small coloured label for a count or status tag.
class Badge : public UIElement {
public:
    Badge() { _autoRole("Badge"); }  // auto-apply theme class role
    ::std::string _text;
    ::std::string _color;   // pill background color
    /// Set the badge's text.
    YEET_API_AS("setText:")
    void setText(const ::std::string& t) {
        _ui_post([t](UIElement* e) { static_cast<Badge*>(e)->_text = t; e->_dirty = true; });
    }
    /// Set the badge's background colour (a CSS colour string).
    YEET_API_AS("setColor:")
    void setColor(const ::std::string& c) {
        _ui_post([c](UIElement* e) { static_cast<Badge*>(e)->_color = c; e->_dirty = true; });
    }
    int64_t minWidth() override {
        int64_t fs = style.fontSize > 0 ? style.fontSize : 11;
        // The text's measured width + 12px padding (was 0.6 em a BYTE)
        return _min_w > 0 ? _min_w : RenderContext::_width(_text, (double)fs, style.fontPath, style.fontWeight) + 12;
    }
    int64_t minHeight() override {
        int64_t fs = style.fontSize > 0 ? style.fontSize : 11;
        return _min_h > 0 ? _min_h : fs + 6;
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        int64_t fs = style.fontSize > 0 ? style.fontSize : 11;
        // Background + border via the shared painter, so Badge picks up
        // borderColor/Width/Radius and per-edge colours like everything else.
        // A pill is the DEFAULT (radius = h/2), not a hardcoded shape: a theme
        // that sets borderRadius gets that instead.
        ::std::string bg = !_color.empty() ? _color :
            (!style.backgroundColor.empty() ? style.backgroundColor : ::std::string("#3a4a6a"));
        Style bs = style;
        bs.backgroundColor = bg;
        if (bs.borderRadius <= 0) bs.borderRadius = h / 2;
        ctx->drawSurface(bs, 0, 0, w, h, bg);
        // Text centered, inset by padding when the caller asked for it.
        ::std::string tc = style.textFor(false, false).empty()
                         ? ::std::string("#ffffff") : style.textFor(false, false);
        ctx->drawText(_text, w/2, h/2 + fs/3, (double)fs, tc, style.fontPath, 1, style.fontWeight);
    }
};

/// A flexible empty gap that pushes neighbouring widgets apart.
class Spacer : public UIElement {
public:
    Spacer() { _autoRole("Spacer"); }  // auto-apply theme class role
    int64_t _fixed = -1;  // -1 = flex (fills slack), >=0 = fixed px
    // Pins the four bounds: the Spacer theme role also declares min/maxHeight,
    // and a re-apply on theme switch would otherwise silently resize a spacer
    // that was explicitly built with [Spacer fixed:N].
    void setFixed(int64_t px) {
        px = _ui_px0(px);
        _fixed = px;
        _min_h = _max_h = _min_w = _max_w = px;
        _base_min_h = _base_max_h = _base_min_w = _base_max_w = px;
        _user_pins.insert("minHeight"); _user_pins.insert("maxHeight");
        _user_pins.insert("minWidth");  _user_pins.insert("maxWidth");
    }
    bool isSpacer() const override { return true; }
    int64_t minHeight() override { return _fixed >= 0 ? _fixed : 0; }
    int64_t minWidth()  override { return _fixed >= 0 ? _fixed : 0; }
    void render(const ::std::shared_ptr<RenderContext>&) override {}
};

/// A thin horizontal or vertical separator line.
class Divider : public UIElement {
public:
    ::std::string _color;
    bool _vertical = false;
    // _base_* as well as the live values: _applyComponentStyle restores the
    // bounds from _base_min_h on every role apply, and those default to 0, so
    // a Divider that only set _min_h would collapse to zero height the first
    // time any theme touched it.
    Divider() {
        _min_h = _base_min_h = 1; _max_h = _base_max_h = 1;
        _autoRole("Divider");
    }
    /// Set the divider's orientation (horizontal or vertical).
    YEET_API_AS("setOrientation:")
    void setOrientation(const ::std::string& o) {
        _vertical = (o == "vertical");
        if (_vertical) { _min_h = _base_min_h = 0; _max_h = _base_max_h = 99999;
                         _min_w = _base_min_w = 1; _max_w = _base_max_w = 1; }
        else           { _min_h = _base_min_h = 1; _max_h = _base_max_h = 1;
                         _min_w = _base_min_w = 0; _max_w = _base_max_w = 99999; }
        _dirty = true;
    }
    int64_t minHeight() override { return _vertical ? 0 : (_min_h > 0 ? _min_h : 1); }
    int64_t minWidth()  override { return _vertical ? (_min_w > 0 ? _min_w : 1) : 0; }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        // A groove: two 1px lines, dark then light, which is how a real
        // toolkit engraves a separator rather than stroking one. Expressed as
        // the two OPPOSITE edges of borderColor — "#4e4e4e none #939393 none"
        // for a horizontal rule — so it reuses the TRBL shorthand instead of
        // inventing divider-specific keys. Needs 2px of height to show; the
        // role declares that, and a 1px Divider falls back to a single line.
        const ::std::string& a = _vertical ? style.borderColorLeft : style.borderColorTop;
        const ::std::string& b = _vertical ? style.borderColorRight : style.borderColorBottom;
        bool groove = !a.empty() && !b.empty() && a != b;
        if (groove && (_vertical ? _frame_w : _frame_h) >= 2) {
            if (_vertical) { ctx->fillRect(0, 0, 1, _frame_h, a);
                             ctx->fillRect(1, 0, 1, _frame_h, b); }
            else           { ctx->fillRect(0, 0, _frame_w, 1, a);
                             ctx->fillRect(0, 1, _frame_w, 1, b); }
            return;
        }
        ::std::string col = _color.empty() ? style.borderColor : _color;
        if (col.empty()) col = "#444444";
        if (_vertical) ctx->fillRect(_frame_w/2, 0, 1, _frame_h, col);
        else           ctx->fillRect(0, 0, _frame_w, 1, col);
    }
};

/// A piece of static, non-editable text.
class Label : public UIElement {
public:
    Label() { _autoRole("Label"); }  // auto-apply theme class role
    ::std::string _text;
    int64_t _halign = 0;  // 0=left 1=center 2=right
    /// Set the label's text.
    YEET_API_AS("setText:")
    void setText(const ::std::string& t) {
        _ui_post([t](UIElement* e) { static_cast<Label*>(e)->_text = t; e->_dirty = true; });
    }
    /// The label's current text.
    YEET_API_AS("getText")
    const ::std::string& getText() const { return _text; }
    /// Set the text alignment (left, center, or right).
    YEET_API_AS("setAlign:")
    void setAlign(int64_t a) { _ui_post([a](UIElement* e){ static_cast<Label*>(e)->_halign = a; }); }
    int64_t minWidth()  override { return _min_w > 0 ? _min_w : 0; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 2; }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h, p = style.padding;
        ctx->fillRect(0, 0, w, h, style.backgroundColor);
        int64_t tx = (_halign == 1) ? w/2 : (_halign == 2) ? w-p : p;
        int64_t ty = h/2 + style.fontSize/3;
        ctx->drawText(_text, tx, ty, (double)style.fontSize, style.textFor(false, false), style.fontPath, _halign, style.fontWeight);
    }
};

/// A clickable push button.
class Button : public UIControl, public UIClickable {
public:
    ::std::string _label;
    bool _hovered = false, _pressed = false;
    void setPressed(bool v) override { _pressed = v; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    bool _active_btn = false;  // toolbar toggle state
    /// Set the button's text label.
    YEET_API_AS("setLabel:")
    void setLabel(const ::std::string& l) { _ui_post([l](UIElement* e){ static_cast<Button*>(e)->_label = l; e->_dirty = true; }); }
    /// Set whether the button is held in its active (pressed-toggle) state.
    YEET_API_AS("setActive:")
    void setActive(bool a) { _ui_post([a](UIElement* e){ static_cast<Button*>(e)->_active_btn = a; e->_dirty = true; }); }
    /// Whether the button is currently in its active state.
    YEET_API_AS("isActive")
    bool isActive() const { return _active_btn; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 3; }
    int64_t minWidth()  override { return _min_w > 0 ? _min_w : (int64_t)(_label.size() * style.fontSize) + style.padding * 4; }
    void onClick(UIEvent e) override {
        _pressed = false; _dirty = true;
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::Click;
            _event_handler->fire(_hev);
        }
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _pressed = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        // Active state overrides normal background
        if (_active_btn && !_hovered && !_pressed) {
            int64_t r = style.borderRadius;
            if (style.isBeveled()) r = 0;
            ctx->fillRoundedRect(0, 0, w, h, r, style.activeColor);
            ctx->drawStyleEdges(style, 0, 0, w, h, /*invert=*/true);   // toggled = pushed in
            // The inverted edges ARE the toggled affordance; a uniform accent
            // ring on top of them just erased it.
            if (!style.hasEdgeVariation() && style.borderWidth > 0)
                ctx->drawRoundedRect(0, 0, w, h, r, (double)style.borderWidth, style.accentColor);
        } else {
            ctx->drawStyle(style, 0, 0, w, h, _hovered, _pressed, !_enabled);
        }
        ::std::string tc = _active_btn ? style.accentColor : (_hovered ? style.hoverTextColor : style.textFor(_hovered, !_enabled));
        ctx->drawText(_label, w/2, h/2 + style.fontSize/3, (double)style.fontSize, tc, style.fontPath, 1, style.fontWeight);
    }
};

/// A horizontal bar showing a 0.0–1.0 progress fraction.
class ProgressBar : public UIElement {
public:
    ProgressBar() { _autoRole("ProgressBar"); }  // auto-apply theme class role
    double _value = 0.0;  // 0.0 – 1.0
    bool _show_label = true;
    /// Set the progress fraction, from 0.0 (empty) to 1.0 (full).
    YEET_API_AS("setValue:")
    void setValue(double v) {
        if (!(v == v)) return;                 // NaN used to read as a full bar
        double clamped = ::std::max(0.0, ::std::min(1.0, v));
        _ui_post([clamped](UIElement* e) { static_cast<ProgressBar*>(e)->_value = clamped; e->_dirty = true; });
    }
    /// Set whether the percentage label is drawn over the bar.
    YEET_API_AS("setShowLabel:")
    void setShowLabel(bool s) { _ui_post([s](UIElement* e){ static_cast<ProgressBar*>(e)->_show_label = s; }); }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.padding * 3; }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h, r = style.borderRadius;
        // Track background. allowGradient=false because this widget's
        // topColor/bottomColor describe the FILL below, not this surface —
        // ProgressBar is the only widget where those keys mean a sub-element.
        // Without the opt-out the track paints with the fill's gradient and
        // every bar looks 100% full whatever its value.
        ctx->drawSurface(style, 0, 0, w, h, style.backgroundColor, false, false);
        // Filled portion — drawn at FULL width and clipped to fillW.
        // Drawing a short rounded rect instead (the old behaviour) rounded the
        // fill's trailing edge too, so a part-full bar read as a pill floating
        // in the track rather than as a bar filling it. Clipping keeps the
        // leading edge on the track's radius, gives the trailing edge a clean
        // vertical cut, and lets both ends round naturally at 100%.
        // Inset by the FULL border width, not a hardcoded 1px. With a 2px
        // bevel a 1px inset let the fill cover the inner ring, which read as
        // the bevel being missing.
        int64_t bi = ::std::max<int64_t>(1, style.borderWidth);
        int64_t fillW = (int64_t)((w - bi*2) * _value);
        if (fillW > 0) {
            ctx->_ctx->save();
            ctx->_ctx->clip_to_rect(BLRect(ctx->_ox + bi, ctx->_oy + bi,
                                           (double)fillW, (double)(h - bi*2)));
            if (!style.topColor.empty() && !style.bottomColor.empty())
                ctx->fillGradientVRounded(bi, bi, w-bi*2, h-bi*2, r, style.topColor, style.bottomColor);
            else
                ctx->fillRoundedRect(bi, bi, w-bi*2, h-bi*2, r, style.accentColor);
            ctx->_ctx->restore();
        }
        // NOTE: no border stroke here — drawSurface above already drew it,
        // per-edge or uniform as the style requires. Stroking again painted
        // over the bevel with the representative colour.
        // Percentage label
        if (_show_label) {
            char buf[16]; snprintf(buf, sizeof(buf), "%d%%", (int)(_value * 100));
            ctx->drawText(::std::string(buf), w/2, h/2 + style.fontSize/3,
                          (double)style.fontSize, style.textFor(false, !_enabled), style.fontPath, 1, style.fontWeight);
        }
    }
};

/// A draggable handle that picks a value within a range.
class Slider : public UIControl, public UIDraggable {
public:
    Slider() { _autoRole("Slider"); }  // auto-apply theme class role
    double _value = 0.5;       // normalised 0.0–1.0
    double _min   = 0.0;
    double _max   = 1.0;
    bool _hovered   = false;
    bool _dragging  = false;
    int64_t _drag_start_x = 0;   // window-x at drag start
    double  _drag_start_v = 0.0; // _value at drag start
    // ── setters ──
    /// Set the slider's minimum value.
    YEET_API_AS("setMin:")
    void setMin(double mn) { if (!_ui_finite(mn)) return; _ui_post([mn](UIElement* e){ static_cast<Slider*>(e)->_min = mn; e->_dirty = true; }); }
    /// Set the slider's maximum value.
    YEET_API_AS("setMax:")
    void setMax(double mx) { if (!_ui_finite(mx)) return; _ui_post([mx](UIElement* e){ static_cast<Slider*>(e)->_max = mx; e->_dirty = true; }); }
    /// Set the slider's minimum and maximum together.
    YEET_API_AS("setMinMax:max:")
    void setMinMax(double mn, double mx) { if (!_ui_finite(mn) || !_ui_finite(mx)) return; _ui_post([mn,mx](UIElement* e){ auto* w = static_cast<Slider*>(e); w->_min = mn; w->_max = mx; e->_dirty = true; }); }
    // An inverted range (min > max) is a reversed slider by decision (C3): the
    // value still clamps to the two bounds; only the thumb's direction flips.
    // WidgetBoundaryTests.testSliderInvertedRange pins it (90 → 80, 10 → 20).
    /// Set the slider's current value (clamped to its range).
    YEET_API_AS("setValue:")
    void setValue(double v) {
        if (!(v == v)) return;                 // NaN used to read as the maximum
        double norm = (v - _min) / (_max - _min);
        if (!(norm == norm)) norm = 0.0;       // min == max: 0/0
        double clamped = ::std::max(0.0, ::std::min(1.0, norm));
        _ui_post([clamped](UIElement* e) { static_cast<Slider*>(e)->_value = clamped; e->_dirty = true; });
    }
    /// The slider's current value.
    YEET_API_AS("getValue")
    double getValue() const { return _min + _value * (_max - _min); }
    bool _vertical = false;
    /// Set the slider's orientation (horizontal or vertical).
    YEET_API_AS("setOrientation:")
    void setOrientation(const ::std::string& o) { bool v = (o == "vertical"); _ui_post([v](UIElement* e){ static_cast<Slider*>(e)->_vertical = v; e->_dirty = true; }); }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : (_vertical ? 120 : 36); }
    int64_t minWidth()  override { return _min_w > 0 ? _min_w : (_vertical ? 36  : 0); }
    // ── helpers (work for both orientations) ──
    // Auto sizing = the historical behaviour: knob radius is half the
    // cross-axis, track is a fifth of it. style.thumbRadius /
    // style.trackThickness override, 0 meaning "stay automatic".
    // thumbRadius is clamped to the auto value so a knob set larger than its
    // widget cannot spill outside the frame or invert the track.
    int64_t _autoThumbRadius() const { return (_vertical ? _frame_w : _frame_h) / 2 - 2; }
    int64_t _thumbRadius() const {
        int64_t autoR = _autoThumbRadius();
        if (style.thumbRadius <= 0) return autoR;
        return ::std::max<int64_t>(2, ::std::min<int64_t>(style.thumbRadius, autoR));
    }
    // Half the track thickness — the render paths draw tr*2 across.
    int64_t _trackHalf() const {
        if (style.trackThickness > 0)
            return ::std::max<int64_t>(1, style.trackThickness / 2);
        return (_vertical ? _frame_w : _frame_h) / 5;
    }
    int64_t _trackStart()  const { return _thumbRadius(); }
    int64_t _trackEnd()    const { return (_vertical ? _frame_h : _frame_w) - _thumbRadius(); }
    int64_t _thumbPos()    const {
        // vertical: 0=top(max), 1.0=bottom(min) so invert for natural feel
        double v = _vertical ? (1.0 - _value) : _value;
        return _trackStart() + (int64_t)(v * (_trackEnd() - _trackStart()));
    }
    // Keep old names as aliases for horizontal compat
    int64_t _trackLeft()  const { return _trackStart(); }
    int64_t _trackRight() const { return _trackEnd(); }
    int64_t _thumbX()     const { return _vertical ? _frame_w/2 : _thumbPos(); }
    int64_t _thumbY()     const { return _vertical ? _thumbPos() : _frame_h/2; }
    void _updateFromPos(int64_t pos) {
        int64_t ts = _trackStart(), te = _trackEnd();
        double norm = (double)(pos - ts) / (double)(te - ts);
        norm = ::std::max(0.0, ::std::min(1.0, norm));
        _value = _vertical ? (1.0 - norm) : norm;  // invert for vertical
        _dirty = true;
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::ValueChanged;
                _hev.floatValue = _value;
            _event_handler->fire(_hev);
        }
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // Keep old name for compat
    void _updateFromX(int64_t wx) { _updateFromPos(wx); }
    // ── drag protocol ──
    void onDragStart(UIEvent e) override {
        _dragging = true; _drag_start_v = _value;
        _updateFromPos(_vertical ? e.y : e.x);  // click-to-jump
    }
    void onDragMove(UIEvent e) override {
        // e.x/y are window coords; recover element-local using stored offsets
        int64_t pos = _vertical
            ? (_drag_elem_y + (e.y - _drag_win_y))
            : (_drag_elem_x + (e.x - _drag_win_x));
        _updateFromPos(pos);
    }
    void onDragEnd(UIEvent e) override { _dragging = false; _dirty = true; }
    // Window-level origin for drag move (both axes)
    int64_t _drag_win_x  = 0; int64_t _drag_elem_x = 0;
    int64_t _drag_win_y  = 0; int64_t _drag_elem_y = 0;
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    // ── render ──
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        int64_t br = style.borderRadius > 0 ? style.borderRadius : 3;
        br = ::std::min<int64_t>(br, _trackHalf());   // never over-round the track
        int64_t rad = _thumbRadius();
        int64_t ts = _trackStart(), te = _trackEnd();
        int64_t tp = _thumbPos();
        ::std::string thumbCol = (_dragging || _hovered) ? style.hoverColor : style.accentColor;

        // ── Skeuomorphic variant ────────────────────────────────────────
        // A Windows-95 trackbar is a raised rectangular grip riding in a
        // SUNKEN channel, with no filled portion — the channel shows the whole
        // range and only the grip moves. The grip is a little button: same
        // raised bevel as primaryButton, roughly twice as tall as it is wide.
        // The channel is the same bevel inverted, which is exactly the
        // button-vs-input distinction (white TL / black BR versus the reverse).
        //
        // The ROLE's bevel colours describe the raised grip; the channel flips
        // them in code, so a theme only has to state the raised case.
        if (style.isBeveled()) {
            int64_t bw = style.borderWidth;
            int64_t tr = _trackHalf();
            if (_vertical) {
                int64_t cx = w / 2;
                ctx->fillRect(cx - tr, ts, tr * 2, te - ts, style.activeColor);
                ctx->drawStyleEdges(style, cx - tr, ts, tr * 2, te - ts, /*invert=*/true);
                int64_t gw = ::std::max<int64_t>(4, w - 2), gh = ::std::max<int64_t>(4, rad * 2);
                ctx->fillRect(cx - gw/2, tp - gh/2, gw, gh, style.backgroundColor);
                ctx->drawStyleEdges(style, cx - gw/2, tp - gh/2, gw, gh);
            } else {
                int64_t cy = h / 2;
                ctx->fillRect(ts, cy - tr, te - ts, tr * 2, style.activeColor);
                ctx->drawStyleEdges(style, ts, cy - tr, te - ts, tr * 2, /*invert=*/true);
                int64_t gw = ::std::max<int64_t>(4, rad * 2), gh = ::std::max<int64_t>(4, h - 2);
                ctx->fillRect(tp - gw/2, cy - gh/2, gw, gh, style.backgroundColor);
                ctx->drawStyleEdges(style, tp - gw/2, cy - gh/2, gw, gh);
            }
            return;
        }

        if (_vertical) {
            // Vertical: track is a narrow column, thumb slides up/down
            int64_t cx = w / 2, tr = _trackHalf();
            // Empty track (full height)
            ctx->fillRoundedRect(cx - tr, ts, tr * 2, te - ts, br, style.backgroundColor);
            // Filled track (from thumb to bottom = low values at bottom)
            if (tp < te) ctx->fillRoundedRect(cx - tr, tp, tr * 2, te - tp, br, style.accentColor);
            if (!style.borderColor.empty() && style.borderWidth > 0)
                ctx->drawRoundedRect(cx - tr, ts, tr * 2, te - ts, br, (double)style.borderWidth, style.borderColor);
            ctx->fillCircle(cx, tp, rad, thumbCol);
            if (!style.borderColor.empty()) ctx->drawCircle(cx, tp, rad, 1.5, style.borderColor);
        } else {
            // Horizontal: track is a narrow row, thumb slides left/right
            int64_t cy = h / 2, tr = _trackHalf();
            ctx->fillRoundedRect(ts, cy - tr, te - ts, tr * 2, br, style.backgroundColor);
            if (tp > ts) ctx->fillRoundedRect(ts, cy - tr, tp - ts, tr * 2, br, style.accentColor);
            if (!style.borderColor.empty() && style.borderWidth > 0)
                ctx->drawRoundedRect(ts, cy - tr, te - ts, tr * 2, br, (double)style.borderWidth, style.borderColor);
            ctx->fillCircle(tp, cy, rad, thumbCol);
            if (!style.borderColor.empty()) ctx->drawCircle(tp, cy, rad, 1.5, style.borderColor);
        }
    }
};

/// A labelled box that toggles between checked and unchecked.
class Checkbox : public UIControl, public UIClickable {
public:
    Checkbox() { _autoRole("Checkbox"); }  // auto-apply theme class role
    ::std::string _label;
    bool _checked = false;
    bool _hovered = false;
    /// Set the checkbox's label text.
    YEET_API_AS("setLabel:")
    void setLabel(const ::std::string& l) { _ui_post([l](UIElement* e){ static_cast<Checkbox*>(e)->_label = l; e->_dirty = true; }); }
    /// Set whether the checkbox is checked.
    YEET_API_AS("setChecked:")
    void setChecked(bool c) {
        _ui_post([c](UIElement* e) { static_cast<Checkbox*>(e)->_checked = c; e->_dirty = true; });
    }
    bool checked() const { return _checked; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 2; }
    void onClick(UIEvent e) override {
        _checked = !_checked; _dirty = true;
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::Toggled;
                _hev.boolValue = _checked;
            _event_handler->fire(_hev);
        }
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t h = _frame_h, p = style.padding;
        // Box size is based on font size, not frame height, so it stays
        // consistent regardless of how much flex space the widget receives.
        int64_t boxSize = ::std::min((int64_t)(style.fontSize * 1.2 + 2), h - 2);
        int64_t boxY    = (h - boxSize) / 2;  // vertically centred
        // Row background
        ::std::string bg = _hovered ? style.hoverColor : style.backgroundColor;
        ctx->fillRect(0, 0, _frame_w, h, bg);
        // ── Checkbox box ────────────────────────────────────────────────
        if (style.isBeveled()) {
            // Windows 95: the well is WHITE whether or not the box is ticked —
            // checking it does not fill the box, it puts a black mark inside.
            // The edge is a sunken bevel, because a checkbox is an input.
            // activeColor carries the well colour; textColor carries the mark.
            ::std::string well = _enabled ? style.activeColor : style.disabledColor;
            ctx->fillRect(p, boxY, boxSize, boxSize, well);
            // The role already states the sunken tones (see Checkbox in the
            // theme generator), so no inversion here.
            ctx->drawStyleEdges(style, p, boxY, boxSize, boxSize);
            if (_checked) {
                ::std::string mark = _enabled ? style.textFor(_hovered, !_enabled) : style.disabledTextColor;
                int64_t m  = p + boxSize/4;
                int64_t cx = p + boxSize*2/5, cy = boxY + boxSize*2/3;
                int64_t ex = p + boxSize - boxSize/4, ey = boxY + boxSize/3;
                // Drawn twice, offset a pixel, so the tick has the weight of
                // the original bitmap glyph rather than a hairline.
                for (int64_t d = 0; d < 2; ++d) {
                    ctx->drawLine(m, cy - boxSize/6 + d, cx, cy + d, mark);
                    ctx->drawLine(cx, cy + d, ex, ey + d, mark);
                }
            }
        } else {
        int64_t r = style.borderRadius > 0 ? style.borderRadius / 2 : 3;
        // The well is the box itself, and in most real toolkits its colour
        // does NOT change when ticked — checking adds a mark, it does not
        // repaint the box. The beveled branch above already works that way.
        // This branch used to read `_checked ? accentColor : backgroundColor`,
        // which tied the unchecked box to the widget's ROW fill: darkening the
        // box darkened the whole row, so an unchecked box was invisible on any
        // theme whose control tone differed from its surface.
        // wellColor unset keeps exactly the old behaviour.
        ::std::string boxFill = !style.wellColor.empty()
            ? style.wellColor
            : (_checked ? style.accentColor : style.backgroundColor);
        // Two colours in the wellColor shorthand mean a vertical ramp, which
        // is how Blender draws both the checkbox box and the dropdown well.
        // One colour leaves the pair empty and falls through to the flat fill.
        if (!style.wellColorTop.empty() && !style.wellColorBottom.empty())
            ctx->fillGradientVRounded(p, boxY, boxSize, boxSize, r,
                                      style.wellColorTop, style.wellColorBottom);
        else
            ctx->fillRoundedRect(p, boxY, boxSize, boxSize, r, boxFill);
        ::std::string borderC = style.borderColor.empty() ? style.accentColor : style.borderColor;
        ctx->drawRoundedRect(p, boxY, boxSize, boxSize, r, 1.5, borderC);
        // Checkmark
        if (_checked) {
            int64_t m = p + boxSize/5;
            int64_t cx = p + boxSize/2, cy = boxY + boxSize/2;
            ctx->drawLine(m, cy, cx - boxSize/8, boxY + boxSize*3/4, "#ffffff");
            ctx->drawLine(cx - boxSize/8, boxY + boxSize*3/4, p + boxSize - m/3, boxY + boxSize/4, "#ffffff");
        }
        }
        // Label
        int64_t tx = p + boxSize + p;
        ::std::string tc = _enabled ? style.textFor(_hovered, !_enabled) : style.disabledTextColor;
        ctx->drawText(_label, tx, h/2 + style.fontSize/3, (double)style.fontSize, tc, style.fontPath, 0, style.fontWeight);
    }
};

/// A labelled on/off switch.
class Toggle : public UIControl, public UIClickable {
public:
    Toggle() { _autoRole("Toggle"); }  // auto-apply theme class role
    ::std::string _label;
    bool _on = false;
    bool _hovered = false;
    /// Set the toggle's label text.
    YEET_API_AS("setLabel:")
    void setLabel(const ::std::string& l) { _ui_post([l](UIElement* e){ static_cast<Toggle*>(e)->_label = l; e->_dirty = true; }); }
    /// Set whether the toggle is on.
    YEET_API_AS("setOn:")
    void setOn(bool v) {
        _ui_post([v](UIElement* e) { static_cast<Toggle*>(e)->_on = v; e->_dirty = true; });
    }
    /// Whether the toggle is currently on.
    YEET_API_AS("isOn")
    bool isOn() const { return _on; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 2; }
    void onClick(UIEvent e) override {
        _on = !_on; _dirty = true;
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::Toggled;
                _hev.boolValue = _on;
            _event_handler->fire(_hev);
        }
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t h = _frame_h, p = style.padding;
        // Row background
        ::std::string bg = _hovered ? style.hoverColor : style.backgroundColor;
        ctx->fillRect(0, 0, _frame_w, h, bg);
        // Pill dimensions: height fixed to fontSize+4, not frame height
        // so it stays consistent regardless of flex space received.
        int64_t pillH = ::std::min((int64_t)(style.fontSize + 4), h - 2);
        int64_t pillW = pillH * 2;
        int64_t pillY = (h - pillH) / 2;  // vertically centred
        int64_t pillX = p;
        int64_t pillR = pillH / 2;  // fully rounded
        if (style.isBeveled()) {
            // Windows 95 had no toggle switch, so this is what one would have
            // looked like in that vocabulary: a boxy sunken well with a raised
            // grip that slides to either end. Grey throughout — the grip's
            // POSITION is the state, the way a pushed-in toolbar button is.
            int64_t bw = style.borderWidth;
            ctx->fillRect(pillX, pillY, pillW, pillH, style.activeColor);
            ctx->drawStyleEdges(style, pillX, pillY, pillW, pillH, /*invert=*/true);  // inverted = sunken
            // Inset the grip by the well's own bevel so it reads as a part
            // sitting IN a recess, rather than a panel butted up against it.
            int64_t in = bw;
            int64_t gh = pillH - in * 2;
            int64_t gy = pillY + in;
            int64_t gw = pillW / 2 - in;
            int64_t gx = _on ? (pillX + pillW - in - gw) : (pillX + in);
            ctx->fillRect(gx, gy, gw, gh, style.backgroundColor);
            // The role states the raised tones for the grip (see Toggle in the
            // theme generator), so this one is used as-is.
            ctx->drawStyleEdges(style, gx, gy, gw, gh);
        } else {
        // Pill background: accent when ON, the widget's own background when
        // OFF. This used to fill with borderColor, which meant the pill and its
        // outline were the same colour in any theme where those coincide.
        ::std::string pillCol = _on ? style.accentColor : style.backgroundColor;
        if (pillCol.empty()) pillCol = _on ? style.accentColor : ::std::string("#444444");
        ctx->fillRoundedRect(pillX, pillY, pillW, pillH, pillR, pillCol);
        // Outline, so a toggle is bounded the same way a checkbox or button is.
        if (!style.borderColor.empty() && style.borderWidth > 0)
            ctx->drawRoundedRect(pillX, pillY, pillW, pillH, pillR,
                                 (double)style.borderWidth, style.borderColor);
        // Thumb: white circle slides left (OFF) or right (ON)
        int64_t thumbR = pillR - 2;
        int64_t thumbCY = pillY + pillH / 2;
        int64_t thumbCX = _on ? (pillX + pillW - pillR) : (pillX + pillR);
        ctx->fillCircle(thumbCX, thumbCY, thumbR, "#ffffff");
        }
        // Label to the right of the pill
        if (!_label.empty()) {
            int64_t tx = pillX + pillW + p;
            ::std::string tc = _enabled ? style.textFor(_hovered, !_enabled) : style.disabledTextColor;
            ctx->drawText(_label, tx, h/2 + style.fontSize/3, (double)style.fontSize, tc, style.fontPath, 0, style.fontWeight);
        }
    }
};

/// A numeric entry field with steppers, a range, and fixed decimals.
class NumberInput : public UIControl, public UIClickable {
public:
    NumberInput() { _autoRole("NumberInput"); }  // auto-apply theme class role
    double _value = 0.0;
    double _min   = -1e18;
    double _max   =  1e18;
    double _step  = 1.0;
    int64_t _decimals = 0;  // decimal places to display (0 = integer)
    // _focused hoisted to UIControl
    bool _hovered = false;
    ::std::string _edit_text;   // raw text while editing
    bool _editing = false;    // true while user is typing
    int64_t _cursor = 0;
    /// Set the smallest value the field accepts.
    YEET_API_AS("setMin:")
    void setMin(double v) { if (v != v) return; _min = v; _clamp(); }
    /// Set the largest value the field accepts.
    YEET_API_AS("setMax:")
    void setMax(double v) { if (v != v) return; _max = v; _clamp(); }
    /// Set the increment used by the up/down controls.
    YEET_API_AS("setStep:")
    void setStep(double v) { _step = (v > 0 && _ui_finite(v)) ? v : 1.0; }
    /// Set how many decimal places are shown and kept.
    YEET_API_AS("setDecimals:")
    void setDecimals(int64_t d) {
        // U-2: this went to setprecision() through an (int) cast. 2^32 became 0, 2^31
        // a negative precision, and Int.max asked the stream for 2 GiB of digits — the
        // sanitizer saw a memcpy with a negative size. A double has 17 significant
        // digits; 15 places is every one that means anything.
        _decimals = ::std::min(int64_t(15), ::std::max(int64_t(0), d));
    }
    /// The field's current numeric value.
    YEET_API_AS("getValue")
    double getValue() const { return _value; }
    /// Set the field's numeric value (clamped to the min/max range).
    YEET_API_AS("setValue:")
    void setValue(double v) {
        _ui_post([v](UIElement* e) {
            auto* w = static_cast<NumberInput*>(e);
            if (v == v) w->_value = v;         // NaN keeps the value (it used to become the maximum)
            w->_clamp(); w->_editing = false; e->_dirty = true;
        });
    }
    void _clamp() { _value = ::std::max(_min, ::std::min(_max, _value)); }
    // Gap 1: live ValueChanged while typing (parse the in-progress edit text).
    void _emitLiveEdit() {
        if (_edit_text.empty() || _edit_text == "-") return;  // not yet a parseable number
        try { _value = ::std::stod(_edit_text); _clamp(); _publish(); } catch (...) {}
    }
    void _publish() {
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::ValueChanged;
                _hev.floatValue = _value;
            _event_handler->fire(_hev);
        }
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    ::std::string _formatted() const {
        if (_decimals == 0) {
            // the cast is undefined outside int64 (the default range is ±1e18, and
            // setMin:/setMax: can widen it): print those with the stream instead
            double r = ::std::round(_value);
            if (r >= -9.0e18 && r <= 9.0e18) return ::std::to_string((int64_t)r);
            ::std::ostringstream big; big << ::std::fixed << ::std::setprecision(0) << r;
            return big.str();
        }
        ::std::ostringstream s;
        s << ::std::fixed << ::std::setprecision((int)_decimals) << _value;
        return s.str();
    }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 3; }
    void _increment(double dir) {
        _value += dir * _step; _clamp(); _editing = false;
        _dirty = true; _publish();
    }
    void onClick(UIEvent e) override {
        // Check if click is on left (decrement) or right (increment) arrow button
        int64_t bw = 18;
        if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this()));
        if (e.x < bw) { _increment(-1.0); return; }
        if (e.x >= _frame_w - bw) { _increment(1.0); return; }
        _editing = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    bool scrollWheel(int64_t dir) {
        dir = dir < 0 ? ::std::max<int64_t>(dir, -64) : ::std::min<int64_t>(dir, 64);   // notches
        _increment((double)(-dir)); return true;  // wheel-up (dir=-1) → +step; wheel-down (dir=1) → -step
    }
    void setFocus() { if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this())); }
    void blur()     { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); }
    void _onGainFocus()   override { _editing = false; }
    void _onResignFocus() override { _editing = false; }
    void _fillFocusEvent(UIEvent& e) override { e.floatValue = _value; e.stringValue = _formatted(); }
    /// Feed a key event to the field, for programmatic or test-driven input.
    YEET_API_AS("handleKey:")
    bool handleKey(const ::std::string& key) {
        if (!_focused) return false;
        if (key == "Tab" || key == "Shift+Tab") return false;  // window handles focus cycling
        if (key == "Escape") { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); return true; }
        if (key == "Right") { _increment(1.0);  return true; }
        if (key == "Left")  { _increment(-1.0); return true; }
        if (key == "Up")    { _increment(1.0);  return true; }
        if (key == "Down")  { _increment(-1.0); return true; }
        if (key == "Return") {
            if (_editing) {
                // Parse and commit
                try { double v = ::std::stod(_edit_text); _value = v; _clamp(); } catch (...) {}
                _editing = false; _publish();
            }
            if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); return true;
        }
        if (key == "Backspace") {
            if (!_editing) { _editing = true; _edit_text = _formatted(); _cursor = (int64_t)_edit_text.size(); }
            if (_cursor > 0) { _edit_text.erase(_cursor-1,1); --_cursor; }
            _emitLiveEdit();
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Left")  { if (!_editing) { _editing=true; _edit_text=_formatted(); _cursor=(int64_t)_edit_text.size(); } if(_cursor>0) --_cursor; _dirty=true; return true; }
        if (key == "Right") { if (!_editing) { _editing=true; _edit_text=_formatted(); _cursor=(int64_t)_edit_text.size(); } if(_cursor<(int64_t)_edit_text.size()) ++_cursor; _dirty=true; return true; }
        if (key == "Home")  { if (!_editing) { _editing=true; _edit_text=_formatted(); } _cursor=0; _dirty=true; return true; }
        if (key == "End")   { if (!_editing) { _editing=true; _edit_text=_formatted(); } _cursor=(int64_t)_edit_text.size(); _dirty=true; return true; }
        // Accept digits, minus sign, decimal point
        bool is_digit  = (key.size()==1 && key[0]>='0' && key[0]<='9');
        bool is_minus  = (key == "-" && _cursor == 0 && (_edit_text.empty() || _edit_text[0]!='-'));
        bool is_dot    = (key == "." && _decimals > 0 && _edit_text.find('.')==::std::string::npos);
        if (is_digit || is_minus || is_dot) {
            if (!_editing) { _editing=true; _edit_text=""; _cursor=0; }
            _edit_text.insert(_cursor, key); ++_cursor;
            _emitLiveEdit();
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        return false;
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h, p = style.padding;
        int64_t r = style.borderRadius;
        int64_t fs = style.fontSize > 0 ? style.fontSize : 13;
        ::std::string bg = _focused ? style.activeColor : _hovered ? style.hoverColor : style.backgroundColor;
        ctx->drawSurface(style, 0, 0, w, h, bg);
        // Inset the focus ring when a bevel owns the edge, so it lands inside
        // the rings instead of painting over the outer one.
        if (style.isBeveled()) {
            if (_focused) {
                int64_t bi = style.borderWidth;
                ctx->drawRoundedRect(bi, bi, w - bi*2, h - bi*2, 0, 1.0, style.accentColor);
            }
        } else {
            ::std::string bc = _focused ? style.accentColor : style.borderColor;
            ctx->drawRoundedRect(0, 0, w, h, r, _focused ? 2.0 : 1.0, bc);
        }
        // Value text
        ::std::string display = _editing ? _edit_text : _formatted();
        ::std::string tc = style.textFor(_hovered, !_enabled).empty() ? ::std::string("#c8d8f0") : style.textFor(_hovered, !_enabled);
        int64_t ty = h/2 + fs/3;
        ctx->drawText(display, p, ty, (double)fs, tc, style.fontPath, 0, style.fontWeight);
        // Cursor
        if (_focused) {
            ::std::string before = _editing ? _edit_text.substr(0, _cursor) : display;
            int64_t tw = RenderContext::_width(before, (double)fs, style.fontPath, style.fontWeight);
            int64_t cy1 = h/2 - fs/2, cy2 = h/2 + fs/2 + 2;
            ctx->drawLine(p + tw, cy1, p + tw, cy2, style.accentColor);
        }
        // Left/right arrow buttons on edges
        int64_t bw = 14;
        ::std::string ac = style.accentColor.empty() ? ::std::string("#e8a020") : style.accentColor;
        int64_t my = h/2;
        // Left arrow ◀
        ctx->fillRect(3,   my-3, 1, 7, ac);
        ctx->fillRect(4,   my-2, 1, 5, ac);
        ctx->fillRect(5,   my-1, 1, 3, ac);
        ctx->fillRect(6,   my,   1, 1, ac);
        // Right arrow ▶
        ctx->fillRect(w-7, my,   1, 1, ac);
        ctx->fillRect(w-8, my-1, 1, 3, ac);
        ctx->fillRect(w-9, my-2, 1, 5, ac);
        ctx->fillRect(w-10,my-3, 1, 7, ac);
    }
};

/// A scrollable list of selectable items.
class SelectList : public UIControl, public UIClickable {
public:
    SelectList() { _autoRole("SelectList"); }  // auto-apply theme class role
    ::std::vector<::std::string> _items;
    int64_t _selected  = -1;   // index of selected item, -1 = none
    int64_t _hovered_i = -1;   // index of hovered row
    int64_t _scroll_y  = 0;    // scroll offset in px
    ::std::function<void(int64_t, const ::std::string&)> _on_select;
    // ── setters ──
    /// Append an item to the list.
    YEET_API_AS("addItem:")
    void addItem(const ::std::string& s) { _items.push_back(s); _dirty = true; }
    YEET_API_AS("clearItems")
    void clearItems() { _items.clear(); _selected = -1; _scroll_y = 0; _dirty = true; }
    /// Select the item at the given index.
    YEET_API_AS("setSelected:")
    void setSelected(int64_t i) {
        _ui_post([i](UIElement* e){
            auto* w = static_cast<SelectList*>(e);
            w->_selected = (i >= 0 && i < (int64_t)w->_items.size()) ? i : -1; e->_dirty = true;
        });
    }
    /// The index of the selected item, or -1 if none.
    YEET_API_AS("selectedIndex")
    int64_t selectedIndex() const { return _selected; }
    /// The text of the selected item.
    YEET_API_AS("selectedItem")
    ::std::string selectedItem() const {
        return (_selected >= 0 && _selected < (int64_t)_items.size())
            ? _items[_selected] : ::std::string();
    }
    void _fillFocusEvent(UIEvent& e) override { e.stringValue = selectedItem(); }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : 120; }
    // ── row geometry ──
    // ADV-§8 Med: fontSize 0 and padding 0 make _rowH() 0, and a hit-test that
    // divides a pointer offset by _rowH() is then a divide-by-zero (SIGFPE).
    // Never report a row height below 1px.
    int64_t _rowH() const { return ::std::max<int64_t>(1, style.fontSize + style.padding * 2); }
    int64_t _contentH() const { return (int64_t)_items.size() * _rowH(); }
    // ── scroll helpers ──
    void _scrollBy(int64_t delta) {
        int64_t maxY = ::std::max(int64_t(0), _contentH() - _frame_h);
        _scroll_y = ::std::max(int64_t(0), ::std::min(_scroll_y + _ui_px(delta), maxY));
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // ── hit test: y (element-local) -> item index, -1 if miss ──
    int64_t _hitRow(int64_t y) const {
        int64_t ry = y + _scroll_y;
        int64_t i  = ry / _rowH();
        return (i >= 0 && i < (int64_t)_items.size()) ? i : -1;
    }
    // _focused hoisted to UIControl
    // ── events ──
    void onClick(UIEvent e) override {
        if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this()));
        int64_t i = _hitRow(e.y);
        if (i < 0) return;
        _selected = i; _dirty = true;
        if (_event_handler) {
            UIEvent _hev;
                _hev.type = UIEventType::SelectionChanged;
                _hev.intValue = i;
                _hev.stringValue = _items[i];
            _event_handler->fire(_hev);
        }
        if (_on_select) _on_select(i, _items[i]);
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    bool handleKey(const ::std::string& key) {
        if (!_focused || _items.empty()) return false;
        int64_t n = (int64_t)_items.size();
        if (key == "Escape") { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); return true; }
        if (key == "Up" || key == "Down") {
            int64_t next = _selected + (key == "Down" ? 1 : -1);
            next = ::std::max(int64_t(0), ::std::min(n - 1, next));
            if (next != _selected) {
                _selected = next; _dirty = true;
                // Scroll to keep selection visible
                int64_t row_y = _selected * _rowH();
                if (row_y < _scroll_y) _scroll_y = row_y;
                if (row_y + _rowH() > _scroll_y + _frame_h) _scroll_y = row_y + _rowH() - _frame_h;
                if (_event_handler) {
                    UIEvent _hev;
                    _hev.type = UIEventType::SelectionChanged;
                    _hev.intValue = _selected;
                    _hev.stringValue = _items[_selected];
                    _event_handler->fire(_hev);
                }
                if (_on_select) _on_select(_selected, _items[_selected]);
                if (_yeet_wake_hook) _yeet_wake_hook();
            }
            return true;
        }
        if (key == "Home") { _selected = 0; _scroll_y = 0; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true; }
        if (key == "End")  { _selected = n-1; _scroll_y = ::std::max(int64_t(0), _contentH()-_frame_h); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true; }
        return false;
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart) {
            _hovered_i = _hitRow(e.y);
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        }  else {
            _hovered_i = -1;
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        }
    }
    // ── scroll wheel: called from window scroll dispatcher ──
    /// Scroll the list by a wheel delta.
    YEET_API_AS("scrollWheel:")
    void scrollWheel(int64_t dir) { _scrollBy(_ui_px(dir) * _rowH()); }
    // ── render ──
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        int64_t rh = _rowH(), p = style.padding;
        int64_t r  = style.borderRadius > 0 ? style.borderRadius : 4;
        // Overall background + border
        ctx->drawSurface(style, 0, 0, w, h, style.backgroundColor);
        // Rows — only draw those in viewport
        int64_t firstRow = _scroll_y / rh;
        int64_t lastRow  = ::std::min((int64_t)_items.size() - 1,
                                     (_scroll_y + h) / rh);
        for (int64_t i = firstRow; i <= lastRow; ++i) {
            int64_t ry = i * rh - _scroll_y;
            // Row background
            ::std::string rowBg;
            if (i == _selected)  rowBg = style.activeColor.empty() ? style.accentColor : style.activeColor;
            else if (i == _hovered_i) rowBg = style.hoverColor;
            if (!rowBg.empty()) ctx->fillRect(0, ry, w, rh, rowBg);
            // Row text
            ::std::string tc = (i == _selected) ? style.accentColor : style.textFor(false, !_enabled);
            if (i == _selected) tc = "#ffffff";
            ctx->drawText(_items[i], p, ry + rh/2 + style.fontSize/3,
                          (double)style.fontSize, tc, style.fontPath, 0, style.fontWeight);
        }
        // Scrollbar
        int64_t contentH = _contentH();
        if (contentH > h) {
            int64_t sbW  = 4;
            int64_t sbH  = ::std::max(int64_t(20), h * h / contentH);
            int64_t sbY  = (int64_t)((double)_scroll_y / (contentH - h) * (h - sbH));
            ::std::string sbCol = style.borderColor.empty() ? "#555555" : style.borderColor;
            ctx->fillRoundedRect(w - sbW - 2, sbY + 2, sbW, sbH - 4, 2, sbCol);
        }
    }
};

/// A single-line, editable text field.
class TextInput : public UIControl, public UIClickable, public UIDraggable {
public:
    TextInput() { _autoRole("TextInput"); }  // auto-apply theme class role
    ::std::string _text;
    ::std::string _placeholder;
    // _focused hoisted to UIControl
    bool _hovered = false;
    int64_t _max_len = 256;
    int64_t _cursor  = 0;   // caret position (0 = before first char)
    int64_t _sel_start = -1; // selection anchor (-1 = no selection)
    int64_t _scroll_x = 0;  // horizontal scroll offset in px
    int64_t _drag_win_offset_x = 0; // widget's window-x at drag start, for dragMove coord conversion
    ::std::vector<int64_t> _x_offsets;  // pixel x of each char boundary, built in render()
    ::std::string _x_src, _x_font;      // what _x_offsets was measured from: text, the theme's font,
    int64_t _x_fs = -1, _x_wt = -1;     // size, weight — re-measured only when one of them changes

    // ── Undo/redo ────────────────────────────────────────────
    enum class _EditKind { INSERT, DELETE, PASTE, OTHER };
    struct _UndoEntry {
        ::std::string text;
        int64_t cursor;
        _EditKind kind;
        int64_t ts_ms;  // timestamp for coalescing
    };
    ::std::vector<_UndoEntry> _undo_stack;
    int64_t _undo_pos = -1;  // index of current state in stack (-1 = empty)
    _EditKind _last_kind = _EditKind::OTHER;

    static int64_t _now_ms() {
        using namespace ::std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    // U-7. _push_undo is called BEFORE an edit, so the stack held
    // the text before each edit and never the text after the last one. Undo therefore
    // went back two steps the first time, and redo could not return to where the user
    // had been — type "a", undo, redo gave the text without the "a". The stack now
    // records the live text when undo is first pressed, so every state has an entry:
    //   • before an edit, the current text is pushed unless it is already on top, or the
    //     edit continues a burst (same kind, within 500 ms) — a burst is one step;
    //   • undo first saves the live text if it is not the entry the cursor is on.
    int64_t _last_edit_ms = 0;
    void _undo_trim() {       // U-5: every step is a copy of the text, and nothing ever dropped one
        auto held = [this]() { size_t b = 0; for (auto& u : _undo_stack) b += u.text.size(); return b; };
        while (_undo_stack.size() > 1 && (_undo_stack.size() > _UI_UNDO_MAX_STEPS || held() > _UI_UNDO_MAX_BYTES))
            _undo_stack.erase(_undo_stack.begin());
        _undo_pos = (int64_t)_undo_stack.size() - 1;
    }
    void _push_undo(_EditKind kind) {
        int64_t now = _now_ms();
        // a new edit discards whatever could have been redone
        if (_undo_pos >= 0 && _undo_pos + 1 < (int64_t)_undo_stack.size())
            _undo_stack.erase(_undo_stack.begin() + _undo_pos + 1, _undo_stack.end());
        bool burst = !_undo_stack.empty() && kind == _last_kind &&
                     (kind == _EditKind::INSERT || kind == _EditKind::DELETE) && (now - _last_edit_ms) < 500;
        if (_undo_stack.empty() || (!burst && _undo_stack.back().text != _text)) {
            _undo_stack.push_back({_text, _cursor, kind, now});
            _undo_trim();
        }
        _undo_pos = (int64_t)_undo_stack.size() - 1;
        _last_kind = kind; _last_edit_ms = now;
    }

    void _undo() {
        if (_undo_stack.empty()) return;
        if (_undo_pos < 0 || _undo_pos >= (int64_t)_undo_stack.size()) _undo_pos = (int64_t)_undo_stack.size() - 1;
        if (_undo_stack[_undo_pos].text != _text) {          // edits since the last entry: keep them for redo
            _undo_stack.erase(_undo_stack.begin() + _undo_pos + 1, _undo_stack.end());
            _undo_stack.push_back({_text, _cursor, _EditKind::OTHER, _now_ms()});
            _undo_trim();
        }
        if (_undo_pos <= 0) return;
        --_undo_pos;
        _text = _undo_stack[_undo_pos].text;
        _cursor = ::std::min(_undo_stack[_undo_pos].cursor, (int64_t)_text.size());
        _sel_start = -1; _last_kind = _EditKind::OTHER;
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }

    void _redo() {
        if (_undo_pos < 0 || _undo_pos + 1 >= (int64_t)_undo_stack.size()) return;
        if (_undo_stack[_undo_pos].text != _text) return;    // edited since the undo: nothing to redo onto
        ++_undo_pos;
        _text = _undo_stack[_undo_pos].text;
        _cursor = ::std::min(_undo_stack[_undo_pos].cursor, (int64_t)_text.size());
        _sel_start = -1; _last_kind = _EditKind::OTHER;
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }

    // Gap 1 (HTML `input` parity): fire onChange on every content mutation.
    void _emitChange() {
        if (_event_handler) {
            UIEvent _hev;
            _hev.type = UIEventType::TextChanged;
            _hev.stringValue = _text;
            _event_handler->fire(_hev);
        }
    }
    /// Set the text shown when the field is empty.
    YEET_API_AS("setPlaceholder:")
    void setPlaceholder(const ::std::string& p) { _ui_post([p](UIElement* e){ static_cast<TextInput*>(e)->_placeholder = p; }); }
    /// Cap the number of characters the field accepts.
    YEET_API_AS("setMaxLen:")
    void setMaxLen(int64_t n) { n = _ui_px(n); _ui_post([n](UIElement* e){ static_cast<TextInput*>(e)->_max_len = n; }); }
    const ::std::string& text() const { return _text; }
    /// Replace the field's text.
    YEET_API_AS("setText:")
    void setText(const ::std::string& t) {
        _ui_post([t](UIElement* e) {
            auto* w = static_cast<TextInput*>(e);
            w->_text = t; w->_cursor = (int64_t)t.size();
            w->_sel_start = -1; e->_dirty = true;
            // Push initial undo state so we can undo back to this
            w->_undo_stack.clear(); w->_undo_pos = -1;
            w->_push_undo(_EditKind::OTHER);
        });
    }
    /// The field's current text.
    YEET_API_AS("getText")
    const ::std::string& getText() const { return _text; }
    /// Whether the field currently holds keyboard focus.
    YEET_API_AS("isFocused")
    bool isFocused() const { return _focused; }
    /// Give the field keyboard focus.
    YEET_API_AS("setFocus")
    void setFocus() { if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this())); }
    void blur()     { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); }
    void _onGainFocus()   override { _cursor = (int64_t)_text.size(); _sel_start = -1; }
    void _onResignFocus() override { _sel_start = -1; }
    void _fillFocusEvent(UIEvent& e) override { e.stringValue = _text; }

    // Selection helpers
    bool _hasSelection() const { return _sel_start >= 0 && _sel_start != _cursor; }
    int64_t _selLo() const { return ::std::min(_sel_start, _cursor); }
    int64_t _selHi() const { return ::std::max(_sel_start, _cursor); }
    void _clearSelection() { _sel_start = -1; }
    void _deleteSelection() {
        if (!_hasSelection()) return;
        int64_t lo = _selLo(), hi = _selHi();
        _text.erase(lo, hi - lo);
        _cursor = lo; _sel_start = -1;
    }

    int64_t minHeight() override { return _min_h > 0 ? _min_h : style.fontSize + style.padding * 3; }
    int64_t _cursorAt(int64_t text_x) const {
        if (_x_offsets.empty()) return (int64_t)_text.size();
        int64_t best = (int64_t)_x_offsets.size() - 1;
        for (int64_t i = 0; i < (int64_t)_x_offsets.size() - 1; ++i) {
            int64_t mid = (_x_offsets[i] + _x_offsets[i+1]) / 2;
            if (text_x <= mid) { best = i; break; }
        }
        return _ui_u8_snap(_text, ::std::max(int64_t(0), ::std::min(best, (int64_t)_text.size())));
    }

    void onClick(UIEvent e) override {
        if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this()));
        _sel_start = -1;
        int64_t pad = style.padding > 0 ? style.padding : 8;
        _cursor = _cursorAt(e.x - pad + _scroll_x);
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onDragStart(UIEvent e) override {
        if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this()));
        int64_t pad = style.padding > 0 ? style.padding : 8;
        _drag_win_offset_x = e.wx - e.x;  // widget left edge in window space
        int64_t pos = _cursorAt(e.x - pad + _scroll_x);
        _sel_start = pos;
        _cursor    = pos;
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onDragMove(UIEvent e) override {
        int64_t pad = style.padding > 0 ? style.padding : 8;
        int64_t local_x = e.x - _drag_win_offset_x;
        _cursor = _cursorAt(local_x - pad + _scroll_x);
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onDragEnd(UIEvent e) override {
        if (_sel_start == _cursor) _sel_start = -1;  // collapsed → no selection
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    /// Feed a key event to the field, for programmatic or test-driven input.
    YEET_API_AS("handleKey:")
    bool handleKey(const ::std::string& key) {
        if (!_focused) return false;
        if (key == "Tab" || key == "Shift+Tab") return false;  // window handles focus cycling
        int64_t n = (int64_t)_text.size();

        if (key == "Escape") { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); return true; }

        if (key == "Return") {
            if (_event_handler) {
                UIEvent _hev;
                _hev.type = UIEventType::TextChanged;
                _hev.stringValue = _text;
                _event_handler->fire(_hev);
            }
            if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this);
            return true;
        }

        // Undo / Redo
        if (key == "Ctrl+z" || key == "Ctrl+Z") { _undo(); _emitChange(); return true; }
        if (key == "Ctrl+y" || key == "Ctrl+Y" || key == "Ctrl+Shift+z" || key == "Ctrl+Shift+Z") { _redo(); _emitChange(); return true; }

        if (key == "Ctrl+a" || key == "Ctrl+A") {
            _sel_start = 0; _cursor = n; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        if (key == "Left") {
            if (_hasSelection()) { _cursor = _selLo(); _sel_start = -1; }
            else _cursor = _ui_u8_prev(_text, _cursor);
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Right") {
            if (_hasSelection()) { _cursor = _selHi(); _sel_start = -1; }
            else _cursor = _ui_u8_next(_text, _cursor);
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Home")  { _sel_start = -1; _cursor = 0; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true; }
        if (key == "End")   { _sel_start = -1; _cursor = n; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true; }

        if (key == "Shift+Left") {
            if (_sel_start < 0) _sel_start = _cursor;
            _cursor = _ui_u8_prev(_text, _cursor);
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+Right") {
            if (_sel_start < 0) _sel_start = _cursor;
            _cursor = _ui_u8_next(_text, _cursor);
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+Home") {
            if (_sel_start < 0) _sel_start = _cursor;
            _cursor = 0; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+End") {
            if (_sel_start < 0) _sel_start = _cursor;
            _cursor = n; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        // Ctrl+Left/Right — jump by word
        if (key == "Ctrl+Left" || key == "Ctrl+Shift+Left") {
            if (key == "Ctrl+Shift+Left" && _sel_start < 0) _sel_start = _cursor;
            else if (key == "Ctrl+Left") _sel_start = -1;
            // Skip whitespace, then non-whitespace
            while (_cursor > 0 && _text[_cursor-1] == ' ') --_cursor;
            while (_cursor > 0 && _text[_cursor-1] != ' ') --_cursor;
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Ctrl+Right" || key == "Ctrl+Shift+Right") {
            if (key == "Ctrl+Shift+Right" && _sel_start < 0) _sel_start = _cursor;
            else if (key == "Ctrl+Right") _sel_start = -1;
            while (_cursor < n && _text[_cursor] != ' ') ++_cursor;
            while (_cursor < n && _text[_cursor] == ' ') ++_cursor;
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        if (key == "Backspace") {
            if (_hasSelection()) { _push_undo(_EditKind::DELETE); _deleteSelection(); }
            else if (_cursor > 0 && !_text.empty()) { _push_undo(_EditKind::DELETE); int64_t b = _ui_u8_prev(_text, _cursor); _text.erase((size_t)b, (size_t)(_cursor - b)); _cursor = b; }
            _emitChange(); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Delete") {
            if (_hasSelection()) { _push_undo(_EditKind::DELETE); _deleteSelection(); }
            else if (_cursor < n) { _push_undo(_EditKind::DELETE); _text.erase((size_t)_cursor, (size_t)(_ui_u8_next(_text, _cursor) - _cursor)); }
            _emitChange(); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        // Printable character — replaces selection if active
        ::std::string ch = (key == "Space") ? ::std::string(" ") : key;
        // Filter out modifier combos that reached here unhandled
        if (_ui_u8_one_printable(ch) && n + (int64_t)ch.size() <= _max_len) {
            _push_undo(_EditKind::INSERT);
            if (_hasSelection()) _deleteSelection();
            _text.insert((size_t)_cursor, ch); _cursor += (int64_t)ch.size();
            _emitChange(); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        return false;
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h, p = style.padding;
        int64_t r = style.borderRadius;
        ::std::string bg = _focused ? style.activeColor : _hovered ? style.hoverColor : style.backgroundColor;
        ctx->drawSurface(style, 0, 0, w, h, bg);
        // Border. An empty borderColor means NO border, matching drawStyle's
        // contract — this used to substitute accentColor, so a role that asked
        // for no border got an accent-coloured one. When a bevel is drawing the
        // edge the focus ring is inset so it cannot paint over the outer ring.
        if (style.isBeveled()) {
            if (_focused) {
                int64_t bi = style.borderWidth;
                ctx->drawRoundedRect(bi, bi, w - bi*2, h - bi*2, 0, 1.0, style.accentColor);
            }
        } else {
            ::std::string bc = _focused ? style.accentColor : style.borderColor;
            if (!bc.empty()) ctx->drawRoundedRect(0, 0, w, h, r, _focused ? 2.0 : 1.0, bc);
        }
        int64_t ty = h/2 + style.fontSize/3;
        // Build x-offset cache: the x of every character boundary, measured from the face
        // the text is drawn in (same size, same weight). Shaping is linear but not free,
        // so the table is kept until the text, the size or the weight changes.
        if (_x_offsets.size() != _text.size() + 1 || _x_fs != style.fontSize || _x_wt != style.fontWeight
            || _x_font != RenderContext::_fontKey(style.fontPath) || _x_src != _text) {
            RenderContext::_measure(_text, (double)style.fontSize, style.fontPath, style.fontWeight, &_x_offsets);
            _x_src = _text; _x_fs = style.fontSize; _x_wt = style.fontWeight; _x_font = RenderContext::_fontKey(style.fontPath);
        }
        // Scroll to keep cursor in view — from the same table the caret is drawn from
        if (_focused) {
            int64_t cur_px = _x_offsets[(size_t)::std::max(int64_t(0), ::std::min(_cursor, (int64_t)_text.size()))];
            int64_t visible_w = w - p * 2;
            if (cur_px - _scroll_x > visible_w) _scroll_x = cur_px - visible_w;
            if (cur_px - _scroll_x < 0) _scroll_x = cur_px;
            if (_scroll_x < 0) _scroll_x = 0;
        }
        ctx->_ctx->save();
        ctx->_ctx->clip_to_rect(BLRect(ctx->_ox + p, ctx->_oy, w - p * 2, h));
        // Selection highlight
        if (_focused && _hasSelection()) {
            int64_t lo = _selLo(), hi = _selHi();
            int64_t sx = p + _x_offsets[lo] - _scroll_x;
            int64_t ex = p + _x_offsets[hi] - _scroll_x;
            sx = ::std::max(sx, p); ex = ::std::min(ex, w - p);
            if (ex > sx) {
                ::std::string sel_col = style.accentColor.empty() ? ::std::string("#3a6ea8") : style.accentColor;
                // Draw semi-transparent selection rect by using a slightly lighter accent
                ctx->fillRect(sx, h/2 - style.fontSize/2 - 1, ex - sx, style.fontSize + 4, sel_col);
            }
        }
        if (_text.empty()) {
            ctx->drawText(_placeholder, p, ty, (double)style.fontSize, style.disabledTextColor, style.fontPath, 0, style.fontWeight);
        } else {
            ctx->drawText(_text, p - _scroll_x, ty, (double)style.fontSize, style.textFor(false, !_enabled), style.fontPath, 0, style.fontWeight);
        }
        if (_focused) {
            int64_t tw = _x_offsets[_cursor];
            int64_t cx = p + tw - _scroll_x;
            int64_t cy1 = h/2 - style.fontSize/2, cy2 = h/2 + style.fontSize/2 + 2;
            ctx->drawLine(cx, cy1, cx, cy2, style.accentColor);
        }
        ctx->_ctx->restore();
    }
};

/// A multi-line, editable text field.
class MultiLineTextInput : public UIControl, public UIClickable, public UIDraggable {
public:
    MultiLineTextInput() { _autoRole("MultiLineTextInput"); }  // auto-apply theme class role
    ::std::vector<::std::string> _lines = {::std::string()};
    int64_t _cur_line = 0, _cur_col = 0;  // cursor position
    int64_t _sel_line = -1, _sel_col = -1; // selection anchor (-1,-1 = no selection)
    ::std::vector<::std::vector<int64_t>> _line_x_offsets;  // per-line char x cache
    ::std::vector<::std::string> _line_x_src;               // the line each table was measured from
    int64_t _line_x_fs = -1, _line_x_wt = -1;               // ... and the size and weight
    ::std::string _line_x_font;                             // ... and the theme's font
    int64_t _scroll_y = 0;
    // ── Long lines: scroll sideways, or wrap ─────────────────────────────────
    // Off (the default): a line is one row however long, and the view scrolls sideways to
    // keep the caret in sight (_scroll_x). On: a line wraps at the field's width into as
    // many rows as it needs, and there is no sideways scroll. Either way the text is
    // laid out in ROWS: _rowsOf(line) gives a line's row starts, and every place that
    // turns a row into a y or a y into a row goes through _rowTop / _lineAtRow.
    bool    _wrap = false;
    int64_t _scroll_x = 0;                 // sideways scroll in pixels (always 0 when wrapping)
    int64_t _goal_x = -1;                  // the x Up/Down/PageUp/PageDown are steering for (-1: take the caret's)
    // The end of a wrapped row and the start of the next are the SAME text position. It is
    // shown at the start of the next row, unless the caret was put at the end of the row
    // on purpose (End, a click past the row's end, Up/Down arriving there): then it "trails"
    // the row it was put on. The mark is the position it applies to, so a caret moved by
    // anything else is never mistaken for it.
    int64_t _trail_line = -1, _trail_col = -1;
    bool    _hit_trail = false;            // _colAtX: the place it found is the end of a row
    bool _trailing() const { return _trail_line == _cur_line && _trail_col == _cur_col; }
    void _setTrail(bool on) { _trail_line = on ? _cur_line : -1; _trail_col = on ? _cur_col : -1; }
    // The row of its line the caret is shown on.
    int64_t _caretRow(const ::std::vector<int64_t>& starts) const {
        int64_t r = _rowOfCol(starts, _cur_col);
        if (r > 0 && starts[(size_t)r] == _cur_col && _trailing()) --r;
        return r;
    }
    int64_t _seen_line = -1, _seen_col = -1;   // where the caret was at the last render
    int64_t _widest = 0;                   // the widest line drawn last frame (the sideways range)
    // ── Scrollbars ───────────────────────────────────────────────────────────
    // Thin bars on the right and bottom edges, there only when there is more than fits.
    // They can be dragged, and a press on the track brings the thumb to the pointer. The
    // strip that answers the pointer (_SB_HIT) is wider than the bar that is drawn, so it
    // can be caught. _vBar/_hBar are the ONE description of each bar: the drawing and the
    // hit-test both read it, so a bar cannot be drawn in one place and answer in another.
    static constexpr int64_t _SB_HIT = 10;      // the pointer strip along the edge
    static constexpr int64_t _SB_THICK = 4;     // the bar as drawn (6 while it is held)
    struct _Bar { bool on = false; int64_t track0 = 0, trackLen = 0, thumbPos = 0, thumbLen = 0, maxOff = 0; };
    int     _sb_drag = 0;                  // 0 none, 1 the vertical bar is held, 2 the horizontal
    int64_t _sb_grab = 0;                  // where on the thumb it was caught
    int64_t _h_range = 0;                  // the sideways extent as last drawn (text width + the caret)
    ::std::vector<::std::vector<int64_t>> _line_breaks;     // per line: its rows' first bytes
    ::std::vector<int64_t> _line_breaks_w;                  // ... and the width they were made for (-1: none)
    // How many rows each line takes when wrapping — every line, not only those on screen,
    // because the height of the document and the y of a row depend on all of them. A
    // line's count is kept under a hash of its text (in its slot, and in _wrap_memo so a
    // line that moved slots — Return above it — is not measured again).
    ::std::vector<uint32_t> _wrap_rows;
    ::std::vector<uint64_t> _wrap_hash;
    ::std::vector<int64_t>  _row_top;                       // rows above each line; [n] is the total
    ::std::unordered_map<uint64_t, uint32_t> _wrap_memo;
    int64_t _wrap_w = -1, _wrap_fs = -1, _wrap_wt = -1;     // what the counts were made for
    ::std::string _wrap_font;
    int64_t _drag_win_offset_x = 0;  // widget window x at drag start
    int64_t _drag_win_offset_y = 0;  // widget window y at drag start
    ::std::string _placeholder;
    // _focused hoisted to UIControl
    bool _hovered = false;

    // ── Undo/redo ────────────────────────────────────────────
    enum class _EditKind { INSERT, DELETE, PASTE, OTHER };
    struct _UndoEntry {
        ::std::vector<::std::string> lines;
        int64_t cur_line, cur_col;
        _EditKind kind;
        int64_t ts_ms;
    };
    ::std::vector<_UndoEntry> _undo_stack;
    int64_t _undo_pos = -1;
    _EditKind _last_kind = _EditKind::OTHER;

    static int64_t _now_ms() {
        using namespace ::std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    // U-7: see TextInput::_push_undo — the same repair.
    int64_t _last_edit_ms = 0;
    void _undo_trim() {       // U-5: every step is a copy of the whole document
        auto held = [this]() { size_t b = 0; for (auto& u : _undo_stack) for (auto& l : u.lines) b += l.size() + sizeof(::std::string); return b; };
        while (_undo_stack.size() > 1 && (_undo_stack.size() > _UI_UNDO_MAX_STEPS || held() > _UI_UNDO_MAX_BYTES))
            _undo_stack.erase(_undo_stack.begin());
        _undo_pos = (int64_t)_undo_stack.size() - 1;
    }
    void _push_undo(_EditKind kind) {
        int64_t now = _now_ms();
        if (_undo_pos >= 0 && _undo_pos + 1 < (int64_t)_undo_stack.size())
            _undo_stack.erase(_undo_stack.begin() + _undo_pos + 1, _undo_stack.end());
        bool burst = !_undo_stack.empty() && kind == _last_kind &&
                     (kind == _EditKind::INSERT || kind == _EditKind::DELETE) && (now - _last_edit_ms) < 500;
        if (_undo_stack.empty() || (!burst && _undo_stack.back().lines != _lines)) {
            _undo_stack.push_back({_lines, _cur_line, _cur_col, kind, now});
            _undo_trim();
        }
        _undo_pos = (int64_t)_undo_stack.size() - 1;
        _last_kind = kind; _last_edit_ms = now;
    }

    void _restore_undo() {
        auto& e = _undo_stack[_undo_pos];
        _lines = e.lines; if (_lines.empty()) _lines.push_back(::std::string());
        _cur_line = ::std::max(int64_t(0), ::std::min(e.cur_line, (int64_t)_lines.size() - 1));
        _cur_col  = ::std::max(int64_t(0), ::std::min(e.cur_col, (int64_t)_lines[_cur_line].size()));
        _clearSelection(); _last_kind = _EditKind::OTHER;
        _scrollToCursor(); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void _undo() {
        if (_undo_stack.empty()) return;
        if (_undo_pos < 0 || _undo_pos >= (int64_t)_undo_stack.size()) _undo_pos = (int64_t)_undo_stack.size() - 1;
        if (_undo_stack[_undo_pos].lines != _lines) {
            _undo_stack.erase(_undo_stack.begin() + _undo_pos + 1, _undo_stack.end());
            _undo_stack.push_back({_lines, _cur_line, _cur_col, _EditKind::OTHER, _now_ms()});
            _undo_trim();
        }
        if (_undo_pos <= 0) return;
        --_undo_pos; _restore_undo();
    }
    void _redo() {
        if (_undo_pos < 0 || _undo_pos + 1 >= (int64_t)_undo_stack.size()) return;
        if (_undo_stack[_undo_pos].lines != _lines) return;
        ++_undo_pos; _restore_undo();
    }
    /// Set the text shown when the field is empty.

    YEET_API_AS("setPlaceholder:")
    void setPlaceholder(const ::std::string& p) { _ui_post([p](UIElement* e){ static_cast<MultiLineTextInput*>(e)->_placeholder = p; e->_dirty = true; }); }
    /// Wrap long lines at the field's width (true), or keep each line on one row and scroll sideways to follow the caret (false, the default).
    YEET_API_AS("setWrap:")
    void setWrap(bool on) {
        _ui_post([on](UIElement* e) {
            auto* w = static_cast<MultiLineTextInput*>(e);
            w->_wrap = on; w->_scroll_x = 0; w->_goal_x = -1;
            w->_seen_line = -1;            // the next render brings the caret back into view
            e->_dirty = true;
        });
    }
    /// True if long lines wrap at the field's width.
    YEET_API_AS("wraps")
    bool wraps() const { return _wrap; }
    /// The field's current text.
    YEET_API_AS("getText")
    ::std::string getText() const {
        ::std::string r;
        for (size_t i = 0; i < _lines.size(); ++i) {
            if (i > 0) r += '\n';
            r += _lines[i];
        }
        return r;
    }
    /// Replace the field's text.
    YEET_API_AS("setText:")
    void setText(const ::std::string& t) {
        _ui_post([t](UIElement* e) {
            auto* w = static_cast<MultiLineTextInput*>(e);
            w->_lines.clear(); ::std::string cur;
            for (char c : t) { if (c == '\n') { w->_lines.push_back(cur); cur.clear(); } else cur += c; }
            w->_lines.push_back(cur);
            w->_cur_line = (int64_t)w->_lines.size()-1;
            w->_cur_col  = (int64_t)w->_lines[w->_cur_line].size();
            w->_scroll_x = 0; w->_goal_x = -1;
            w->_sel_line = -1; w->_sel_col = -1;
            // Push initial undo state
            w->_undo_stack.clear(); w->_undo_pos = -1;
            w->_push_undo(MultiLineTextInput::_EditKind::OTHER);
            e->_dirty = true;
        });
    }

    // Selection helpers
    bool _hasSelection() const { return _sel_line >= 0; }
    void _clearSelection() { _sel_line = -1; _sel_col = -1; }
    // Returns true if cursor is before anchor (selection goes up)
    bool _selReversed() const {
        return _cur_line < _sel_line || (_cur_line == _sel_line && _cur_col < _sel_col);
    }
    // Lo/hi positions of selection
    int64_t _selLoLine() const { return _selReversed() ? _cur_line  : _sel_line; }
    int64_t _selLoCol()  const { return _selReversed() ? _cur_col   : _sel_col;  }
    int64_t _selHiLine() const { return _selReversed() ? _sel_line  : _cur_line; }
    int64_t _selHiCol()  const { return _selReversed() ? _sel_col   : _cur_col;  }
    void _deleteSelection() {
        if (!_hasSelection()) return;
        int64_t lo_line = _selLoLine(), lo_col = _selLoCol();
        int64_t hi_line = _selHiLine(), hi_col = _selHiCol();
        if (lo_line == hi_line) {
            _lines[lo_line].erase(lo_col, hi_col - lo_col);
        } else {
            // Merge first and last line, drop lines in between
            _lines[lo_line] = _lines[lo_line].substr(0, lo_col) + _lines[hi_line].substr(hi_col);
            _lines.erase(_lines.begin() + lo_line + 1, _lines.begin() + hi_line + 1);
        }
        _cur_line = lo_line; _cur_col = lo_col;
        _clearSelection();
    }

    int64_t _lineH() const { return style.fontSize > 0 ? style.fontSize + 4 : 18; }
    int64_t _fontPx() const { return style.fontSize > 0 ? style.fontSize : 13; }
    int64_t _viewW() const { return ::std::max(int64_t(1), _frame_w - style.padding * 2); }   // the text area's width
    // Wrapping is in force: asked for, and the field has been given a width to wrap at.
    bool _wrapping() const { return _wrap && _frame_w > style.padding * 2; }
    bool _wrapReady() const { return _wrapping() && _row_top.size() == _lines.size() + 1; }
    // Rows above `line`, all the rows, and the line a row belongs to (sub: which of its rows).
    int64_t _rowTop(int64_t line) const { return _wrapReady() ? _row_top[(size_t)line] : line; }
    int64_t _totalRows() const { return _wrapReady() ? _row_top.back() : (int64_t)_lines.size(); }
    int64_t _lineAtRow(int64_t row, int64_t& sub) const {
        row = ::std::max(int64_t(0), ::std::min(row, _totalRows() - 1));
        if (!_wrapReady()) { sub = 0; return row; }
        auto it = ::std::upper_bound(_row_top.begin(), _row_top.end() - 1, row);    // first line that starts after it
        int64_t line = (int64_t)(it - _row_top.begin()) - 1;
        line = ::std::max(int64_t(0), ::std::min(line, (int64_t)_lines.size() - 1));
        sub = row - _row_top[(size_t)line];
        return line;
    }
    int64_t _contentH() const { return _totalRows() * _lineH() + style.padding * 2; }
    int64_t minHeight() override { return _min_h > 0 ? _min_h : _lineH() * 4 + style.padding * 2; }
    void _clampScroll() {
        int64_t maxY = ::std::max(int64_t(0), _contentH() - _frame_h);
        _scroll_y = ::std::max(int64_t(0), ::std::min(_scroll_y, maxY));
        if (_wrapping() || _scroll_x < 0) _scroll_x = 0;
    }

    // Is line i's table the measurement of the text that is in line i now? A table belongs
    // to the text it was measured from, not to the slot: lines move when one is added or
    // removed above them, and only the lines that are needed are measured.
    bool _lineTableFresh(int64_t i) const {
        return i >= 0 && (size_t)i < _lines.size() && (size_t)i < _line_x_offsets.size() && (size_t)i < _line_x_src.size()
            && _line_x_offsets[i].size() == _lines[i].size() + 1 && _line_x_src[i] == _lines[i];
    }
    // The per-line caches follow the font (size, weight, the theme's face) and the line count.
    void _syncCaches() {
        int64_t fs = _fontPx();
        if (_line_x_fs != fs || _line_x_wt != style.fontWeight || _line_x_font != RenderContext::_fontKey(style.fontPath)) {
            _line_x_offsets.clear(); _line_x_src.clear(); _line_breaks.clear(); _line_breaks_w.clear();
            _line_x_fs = fs; _line_x_wt = style.fontWeight; _line_x_font = RenderContext::_fontKey(style.fontPath);
        }
        if (_line_x_offsets.size() != _lines.size()) _line_x_offsets.resize(_lines.size());
        if (_line_x_src.size()     != _lines.size()) _line_x_src.resize(_lines.size());
        if (_line_breaks.size()    != _lines.size()) _line_breaks.resize(_lines.size());
        if (_line_breaks_w.size()  != _lines.size()) _line_breaks_w.resize(_lines.size(), -1);
    }
    // Line i's table — the x of every character boundary, from the face it is drawn in —
    // measured now if it is not there. A line is measured when something needs it (it is
    // drawn, clicked, or holds the caret), so a frame costs the lines on screen, not the
    // document. (Measuring every stale line made Return on the first line of a
    // 100,000-line document re-measure all of them: each had moved down one slot.)
    const ::std::vector<int64_t>& _table(int64_t i) {
        _syncCaches();
        if (!_lineTableFresh(i)) {
            RenderContext::_measure(_lines[i], (double)_fontPx(), style.fontPath, style.fontWeight, &_line_x_offsets[i]);   // U-11: one pass
            _line_x_src[i] = _lines[i];
            _line_breaks_w[i] = -1;
        }
        return _line_x_offsets[i];
    }
    // Line i's rows: the first byte of each (always starting with 0). One row when not wrapping.
    const ::std::vector<int64_t>& _rowsOf(int64_t i) {
        const ::std::vector<int64_t>& offs = _table(i);
        const int64_t want = _wrapping() ? _viewW() : 0;
        if (_line_breaks_w[i] != want || _line_breaks[i].empty()) {
            if (want > 0) RenderContext::_wrapBreaks(_lines[i], offs, (double)want, _line_breaks[i]);
            else { _line_breaks[i].clear(); _line_breaks[i].push_back(0); }
            _line_breaks_w[i] = want;
        }
        return _line_breaks[i];
    }
    static int64_t _rowOfCol(const ::std::vector<int64_t>& starts, int64_t col) {
        auto it = ::std::upper_bound(starts.begin(), starts.end(), col);
        return ::std::max(int64_t(0), (int64_t)(it - starts.begin()) - 1);
    }
    // Bring the row bookkeeping up to date. Not wrapping: nothing to do — a line is a row.
    // Wrapping: every line's row count, re-made only for a line whose text changed (by its
    // hash) — and all of them when the width or the font changes, which is the one cost of
    // wrapping that grows with the document.
    void _layout() {
        if (_lines.empty()) _lines.push_back(::std::string());
        _cur_line = ::std::max(int64_t(0), ::std::min(_cur_line, (int64_t)_lines.size() - 1));
        _cur_col  = ::std::max(int64_t(0), ::std::min(_cur_col, (int64_t)_lines[_cur_line].size()));
        _syncCaches();
        if (!_wrapping()) { _row_top.clear(); return; }
        const size_t n = _lines.size();
        const int64_t vw = _viewW(), fs = _fontPx();
        if (_wrap_w != vw || _wrap_fs != fs || _wrap_wt != style.fontWeight || _wrap_font != RenderContext::_fontKey(style.fontPath)) {
            _wrap_memo.clear(); _wrap_rows.assign(n, 0); _wrap_hash.assign(n, 0);
            _wrap_w = vw; _wrap_fs = fs; _wrap_wt = style.fontWeight; _wrap_font = RenderContext::_fontKey(style.fontPath);
        }
        _wrap_rows.resize(n, 0); _wrap_hash.resize(n, 0); _row_top.resize(n + 1);
        if (_wrap_memo.size() > 4 * n + 4096) _wrap_memo.clear();
        ::std::vector<int64_t> offs, starts;                 // scratch: a line off screen keeps no table
        int64_t top = 0;
        for (size_t i = 0; i < n; ++i) {
            const ::std::string& ln = _lines[i];
            uint32_t rows = 1;
            if (!ln.empty()) {
                const uint64_t h = (::std::hash<::std::string>()(ln) ^ ((uint64_t)ln.size() * 0x9E3779B97F4A7C15ULL)) | 1;   // never 0
                if (_wrap_rows[i] != 0 && _wrap_hash[i] == h) rows = _wrap_rows[i];
                else {
                    auto it = _wrap_memo.find(h);
                    if (it != _wrap_memo.end()) rows = it->second;
                    else {
                        if (_lineTableFresh((int64_t)i)) rows = (uint32_t)_rowsOf((int64_t)i).size();
                        else {
                            RenderContext::_measure(ln, (double)fs, style.fontPath, style.fontWeight, &offs);
                            RenderContext::_wrapBreaks(ln, offs, (double)vw, starts);
                            rows = (uint32_t)starts.size();
                        }
                        _wrap_memo[h] = rows;
                    }
                    _wrap_hash[i] = h;
                }
            } else _wrap_hash[i] = 0;
            _wrap_rows[i] = rows;
            _row_top[i] = top; top += rows;
        }
        _row_top[n] = top;
    }
    // The column on row `sub` of `line` nearest to x (x: pixels from the row's start).
    int64_t _colAtX(int64_t line, int64_t sub, int64_t x) {
        const ::std::string& ln = _lines[line];
        const ::std::vector<int64_t>& offs = _table(line);
        const ::std::vector<int64_t>& st = _rowsOf(line);
        sub = ::std::max(int64_t(0), ::std::min(sub, (int64_t)st.size() - 1));
        const int64_t rs = st[(size_t)sub];
        const bool lastRow = (size_t)sub + 1 == st.size();
        const int64_t re = lastRow ? (int64_t)ln.size() : st[(size_t)sub + 1];
        const int64_t target = offs[(size_t)rs] + ::std::max(int64_t(0), x);
        // the first boundary at or past the target, and the one before it: take the nearer
        int64_t k = (int64_t)(::std::lower_bound(offs.begin() + rs, offs.begin() + re + 1, target) - offs.begin());
        if (k > re) k = re;
        k = _ui_u8_snap(ln, k);
        if (k > rs) {
            int64_t prev = _ui_u8_prev(ln, k);
            if (prev < rs) prev = rs;
            if (target - offs[(size_t)prev] < offs[(size_t)k] - target) k = prev;
        }
        // The end of a row that is not the line's last is also the start of the next row:
        // say which was meant, so the caret is shown on the row that was pointed at.
        _hit_trail = !lastRow && k >= re && re > rs;
        return ::std::max(rs, ::std::min(k, (int64_t)ln.size()));
    }
    // Bring the caret into view: its row vertically, and — when lines are not wrapped — its
    // x sideways.
    void _scrollToCursor() {
        _layout();
        int64_t p = style.padding;
        int64_t lh = _lineH();
        const ::std::vector<int64_t>& offs = _table(_cur_line);
        const ::std::vector<int64_t>& st = _rowsOf(_cur_line);
        const int64_t r = _caretRow(st);
        int64_t cy = p + (_rowTop(_cur_line) + r) * lh;
        // The text is clipped to the padding-inset rect [p, h-p], so scroll to land
        // the cursor line inside that inset region — not flush with the raw frame,
        // which would clip p px off the first line (top) or last line (bottom).
        if (cy - p < _scroll_y) _scroll_y = cy - p;
        if (cy + lh + p > _scroll_y + _frame_h) _scroll_y = cy + lh + p - _frame_h;
        if (!_wrapping() && _frame_w > p * 2) {
            const int64_t cx = offs[(size_t)_cur_col], vw = _viewW();
            if (cx - _scroll_x > vw - 2) _scroll_x = cx - vw + 2;      // the caret is a line 1px wide: keep it inside
            if (cx - _scroll_x < 0)      _scroll_x = cx;
        }
        _clampScroll();
    }
    _Bar _vBar() const {
        _Bar b;
        const int64_t h = _frame_h, ch = _contentH();
        if (h < 32 || ch <= h) return b;
        b.on = true; b.track0 = 2; b.trackLen = h - 4; b.maxOff = ch - h;
        b.thumbLen = ::std::min(b.trackLen, ::std::max(int64_t(20), (int64_t)((double)b.trackLen * (double)h / (double)ch)));
        const int64_t sy = ::std::max(int64_t(0), ::std::min(_scroll_y, b.maxOff));
        b.thumbPos = b.track0 + (int64_t)((double)sy / (double)b.maxOff * (double)(b.trackLen - b.thumbLen) + 0.5);
        return b;
    }
    _Bar _hBar() const {
        _Bar b;
        const int64_t vw = _viewW();
        if (_wrapping() || vw <= 24 || _frame_h < 32 || _h_range <= vw) return b;
        b.on = true; b.track0 = style.padding; b.trackLen = vw; b.maxOff = _h_range - vw;
        b.thumbLen = ::std::min(b.trackLen, ::std::max(int64_t(20), (int64_t)((double)vw * (double)vw / (double)_h_range)));
        const int64_t sx = ::std::max(int64_t(0), ::std::min(_scroll_x, b.maxOff));
        b.thumbPos = b.track0 + (int64_t)((double)sx / (double)b.maxOff * (double)(b.trackLen - b.thumbLen) + 0.5);
        return b;
    }
    // Which bar's strip a point (field-local) is in: 1 vertical, 2 horizontal, 0 neither.
    // The corner belongs to the vertical bar.
    int _barAt(int64_t lx, int64_t ly) const {
        if (lx < 0 || ly < 0 || lx >= _frame_w || ly >= _frame_h) return 0;
        const bool v = _vBar().on;
        if (v && lx >= _frame_w - _SB_HIT) return 1;
        if (_hBar().on && ly >= _frame_h - _SB_HIT && lx < _frame_w - (v ? _SB_HIT : 0)) return 2;
        return 0;
    }
    // Put a bar's thumb with its start at `pos` (along the track), and scroll to match.
    void _barTo(int which, int64_t pos) {
        const _Bar b = which == 1 ? _vBar() : _hBar();
        if (!b.on) return;
        const int64_t span = b.trackLen - b.thumbLen;
        const int64_t at = ::std::max(int64_t(0), ::std::min(pos - b.track0, span));
        const int64_t off = span > 0 ? (int64_t)((double)at / (double)span * (double)b.maxOff + 0.5) : 0;
        if (which == 1) _scroll_y = off; else _scroll_x = off;
        _clampScroll();
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // A press on a bar: on the thumb, it is caught where it was pressed; on the track, the
    // thumb comes to the pointer (its middle under it) and is caught there. Either way the
    // caret and the selection are left alone — scrolling is looking, not editing.
    bool _barPress(int64_t lx, int64_t ly) {
        _layout();
        const int which = _barAt(lx, ly);
        if (!which) return false;
        const _Bar b = which == 1 ? _vBar() : _hBar();
        const int64_t along = which == 1 ? ly : lx;
        if (along >= b.thumbPos && along < b.thumbPos + b.thumbLen) _sb_grab = along - b.thumbPos;
        else { _sb_grab = b.thumbLen / 2; _barTo(which, along - _sb_grab); }
        _sb_drag = which;
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        return true;
    }
    // The wheel: three rows a notch. True if the view moved (false at a limit, so the wheel
    // can pass to whatever the field is inside).
    bool scrollWheel(int64_t dir) { return _scrollPixels(_ui_px(dir) * 3 * _lineH()); }
    bool _scrollPixels(int64_t d) {
        _layout();
        const int64_t before = _scroll_y;
        _scroll_y = _ui_px(_scroll_y + _ui_px(d));
        _clampScroll();
        if (_scroll_y == before) return false;
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
        return true;
    }
    void onClick(UIEvent e) override {
        // a click on a scrollbar scrolls; it does not move the caret or take the focus
        if (_barPress(e.x, e.y)) { _sb_drag = 0; return; }
        if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this()));
        _clearSelection(); _goal_x = -1; _setTrail(false);
        _cursorAtPos(e.x, e.y, _cur_line, _cur_col);
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // The text position under a point (field-local pixels): the row from y, then the
    // nearest character boundary on that row from x.
    void _cursorAtPos(int64_t lx, int64_t ly, int64_t& out_line, int64_t& out_col) {
        _layout();
        int64_t p = style.padding;
        int64_t lh = _lineH();
        int64_t yy = ly + _scroll_y - p;
        int64_t row = (lh > 0 && yy > 0) ? yy / lh : 0;
        int64_t sub = 0;
        int64_t line = _lineAtRow(row, sub);
        out_line = line;
        out_col = _colAtX(line, sub, lx - p + (_wrapping() ? 0 : _scroll_x));
        _trail_line = _hit_trail ? out_line : -1; _trail_col = _hit_trail ? out_col : -1;
    }
    void onDragStart(UIEvent e) override {
        _drag_win_offset_x = e.wx - e.x;
        _drag_win_offset_y = e.wy - e.y;
        _sb_drag = 0;
        if (_barPress(e.x, e.y)) return;       // a scrollbar was caught: the moves that follow drag it
        if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this()));
        _goal_x = -1;
        _cursorAtPos(e.x, e.y, _cur_line, _cur_col);
        _sel_line = _cur_line; _sel_col = _cur_col;  // anchor
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onDragMove(UIEvent e) override {
        int64_t lx = e.x - _drag_win_offset_x;
        int64_t ly = e.y - _drag_win_offset_y;
        if (_sb_drag) { _layout(); _barTo(_sb_drag, (_sb_drag == 1 ? ly : lx) - _sb_grab); return; }
        _cursorAtPos(lx, ly, _cur_line, _cur_col);
        _scrollToCursor();                 // a drag carried to an edge scrolls the text under it
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onDragEnd(UIEvent e) override {
        if (_sb_drag) { _sb_drag = 0; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return; }
        if (_sel_line == _cur_line && _sel_col == _cur_col) _clearSelection();
        _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void onHover(UIEvent e) override {
        if (e.type == UIEventType::HoverStart)    { _hovered = true;  _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
        if (e.type == UIEventType::HoverEnd) { _hovered = false; _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
    }
    void setFocus() { if (_yeet_focus_manager) _yeet_focus_manager->setFocus(::std::static_pointer_cast<UIControl>(shared_from_this())); }
    void blur()     { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); }
    void _onGainFocus()   override {
        _cur_col = (int64_t)_lines[_cur_line].size(); _clearSelection();
        _seen_line = -1; _goal_x = -1;     // the next render brings the caret into view
    }
    void _onResignFocus() override { _clearSelection(); }
    void _fillFocusEvent(UIEvent& e) override { e.stringValue = getText(); }
    // Gap 1 (HTML `input` parity): fire onChange on every content mutation.
    void _emitChange() {
        if (_event_handler) {
            UIEvent _hev;
            _hev.type = UIEventType::TextChanged;
            _hev.stringValue = getText();
            _event_handler->fire(_hev);
        }
    }
    // Up / Down / PageUp / PageDown: `rows` ROWS up or down — the row above may be another
    // row of the same wrapped line — to the place on it nearest the x being steered for.
    // (Up and Down kept the BYTE index, so the caret jumped sideways across any line with an
    // accent in it, and in a proportional face across every line.) Returns the rows moved.
    int64_t _moveRows(int64_t rows) {
        _layout();
        const ::std::vector<int64_t>& offs = _table(_cur_line);
        const ::std::vector<int64_t>& st = _rowsOf(_cur_line);
        const int64_t r = _caretRow(st);
        if (_goal_x < 0) _goal_x = offs[(size_t)_cur_col] - offs[(size_t)st[(size_t)r]];
        const int64_t from = _rowTop(_cur_line) + r;
        const int64_t row = ::std::max(int64_t(0), ::std::min(from + rows, _totalRows() - 1));
        if (row == from) return 0;
        int64_t sub = 0;
        const int64_t line = _lineAtRow(row, sub);
        const int64_t goal = _goal_x;
        const int64_t col = _colAtX(line, sub, goal);
        _cur_line = line; _cur_col = col; _setTrail(_hit_trail);
        return row - from;
    }
    void _moveVertical(int64_t dir) { _moveRows(dir); }
    // PageUp / PageDown: a screenful of rows (less one, so a row of context stays), and the
    // view goes with the caret so it keeps its place on screen. With no row left to go to,
    // the caret goes to the very start or end of the text.
    void _movePage(int64_t dir) {
        const int64_t lh = _lineH();
        const int64_t page = ::std::max(int64_t(1), (lh > 0 ? (_frame_h - style.padding * 2) / lh : 1) - 1);
        const int64_t moved = _moveRows(dir * page);
        if (moved == 0) {
            if (dir < 0) { _cur_line = 0; _cur_col = 0; }
            else { _cur_line = (int64_t)_lines.size() - 1; _cur_col = (int64_t)_lines[_cur_line].size(); }
            _setTrail(false); _goal_x = -1;
        }
        _scroll_y = _ui_px(_scroll_y + moved * lh);
        _clampScroll();
    }
    // Home / End: the start / end of the ROW the caret is on — which, when lines wrap, is
    // not the line's. Pressed again there, it goes on to the start / end of the whole line.
    void _moveHomeEnd(bool end) {
        _layout();
        const ::std::vector<int64_t>& st = _rowsOf(_cur_line);
        const int64_t r = _caretRow(st);
        const int64_t len = (int64_t)_lines[_cur_line].size();
        const bool lastRow = (size_t)r + 1 == st.size();
        const int64_t rs = st[(size_t)r], re = lastRow ? len : st[(size_t)r + 1];
        if (!end) { _cur_col = (_cur_col == rs) ? 0 : rs; _setTrail(false); }
        else if (lastRow || _cur_col == re) { _cur_col = len; _setTrail(false); }
        else { _cur_col = re; _setTrail(true); }
    }
    /// Feed a key event to the field, for programmatic or test-driven input.
    YEET_API_AS("handleKey:")
    bool handleKey(const ::std::string& key) {
        if (!_focused) return false;
        if (key == "Tab" || key == "Shift+Tab") return false;  // window handles focus cycling
        _layout();
        // Up, Down and the page keys steer for one x across a run of them; any other key ends the run.
        if (key != "Up" && key != "Down" && key != "Shift+Up" && key != "Shift+Down"
            && key != "PageUp" && key != "PageDown" && key != "Shift+PageUp" && key != "Shift+PageDown") _goal_x = -1;
        // A caret at the end of a wrapped row stays "on" that row only for the keys that move
        // by rows (they read it, and say afresh where they leave the caret).
        const bool _keeps_trail = key == "Up" || key == "Down" || key == "Shift+Up" || key == "Shift+Down"
            || key == "PageUp" || key == "PageDown" || key == "Shift+PageUp" || key == "Shift+PageDown"
            || key == "Home" || key == "End" || key == "Shift+Home" || key == "Shift+End";
        if (!_keeps_trail) _setTrail(false);
        int64_t n_lines = (int64_t)_lines.size();
        ::std::string& line = _lines[_cur_line];

        if (key == "Escape") { if (_yeet_focus_manager) _yeet_focus_manager->requestBlur(this); return true; }

        // Undo / Redo
        if (key == "Ctrl+z" || key == "Ctrl+Z") { _undo(); _emitChange(); return true; }
        if (key == "Ctrl+y" || key == "Ctrl+Y" || key == "Ctrl+Shift+z" || key == "Ctrl+Shift+Z") { _redo(); _emitChange(); return true; }

        if (key == "Ctrl+a" || key == "Ctrl+A") {
            _sel_line = 0; _sel_col = 0;
            _cur_line = n_lines - 1;
            _cur_col  = (int64_t)_lines[_cur_line].size();
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        if (key == "Return") {
            _push_undo(_EditKind::INSERT);
            if (_hasSelection()) _deleteSelection();
            ::std::string& ln = _lines[_cur_line];
            ::std::string rest = ln.substr(_cur_col);
            ln = ln.substr(0, _cur_col);
            _lines.insert(_lines.begin() + _cur_line + 1, rest);
            ++_cur_line; _cur_col = 0;
            _emitChange();
            _scrollToCursor(); _dirty = true;
            if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        if (key == "Backspace") {
            _push_undo(_EditKind::DELETE);
            if (_hasSelection()) { _deleteSelection(); }
            else if (_cur_col > 0) { int64_t b = _ui_u8_prev(line, _cur_col); line.erase((size_t)b, (size_t)(_cur_col - b)); _cur_col = b; }
            else if (_cur_line > 0) {
                int64_t prev_len = (int64_t)_lines[_cur_line-1].size();
                _lines[_cur_line-1] += line;
                _lines.erase(_lines.begin() + _cur_line);
                --_cur_line; _cur_col = prev_len;
            }
            _emitChange(); _scrollToCursor(); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Delete") {
            _push_undo(_EditKind::DELETE);
            if (_hasSelection()) { _deleteSelection(); }
            else if (_cur_col < (int64_t)line.size()) line.erase((size_t)_cur_col, (size_t)(_ui_u8_next(line, _cur_col) - _cur_col));
            else if (_cur_line < n_lines-1) {
                line += _lines[_cur_line+1];
                _lines.erase(_lines.begin() + _cur_line + 1);
            }
            _emitChange(); _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        if (key == "Left") {
            if (_hasSelection()) { _cur_line=_selLoLine(); _cur_col=_selLoCol(); _clearSelection(); }
            else if (_cur_col>0) _cur_col = _ui_u8_prev(line, _cur_col);
            else if (_cur_line>0) { --_cur_line; _cur_col=(int64_t)_lines[_cur_line].size(); }
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Right") {
            if (_hasSelection()) { _cur_line=_selHiLine(); _cur_col=_selHiCol(); _clearSelection(); }
            else if (_cur_col<(int64_t)line.size()) _cur_col = _ui_u8_next(line, _cur_col);
            else if (_cur_line<n_lines-1) { ++_cur_line; _cur_col=0; }
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Up") {
            _clearSelection();
            _moveVertical(-1);
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Down") {
            _clearSelection();
            _moveVertical(1);
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Home")  { _clearSelection(); _moveHomeEnd(false); _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true; }
        if (key == "End")   { _clearSelection(); _moveHomeEnd(true);  _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true; }
        if (key == "PageUp" || key == "PageDown") {
            _clearSelection();
            _movePage(key == "PageUp" ? -1 : 1);
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+PageUp" || key == "Shift+PageDown") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            _movePage(key == "Shift+PageUp" ? -1 : 1);
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        // The start and the end of the whole text
        if (key == "Ctrl+Home" || key == "Ctrl+End" || key == "Ctrl+Shift+Home" || key == "Ctrl+Shift+End") {
            const bool selecting = key == "Ctrl+Shift+Home" || key == "Ctrl+Shift+End";
            if (!selecting) _clearSelection();
            else if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            if (key == "Ctrl+Home" || key == "Ctrl+Shift+Home") { _cur_line = 0; _cur_col = 0; }
            else { _cur_line = n_lines - 1; _cur_col = (int64_t)_lines[_cur_line].size(); }
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        if (key == "Shift+Left") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            if (_cur_col>0) _cur_col = _ui_u8_prev(_lines[_cur_line], _cur_col);
            else if (_cur_line>0) { --_cur_line; _cur_col=(int64_t)_lines[_cur_line].size(); }
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+Right") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            if (_cur_col<(int64_t)_lines[_cur_line].size()) _cur_col = _ui_u8_next(_lines[_cur_line], _cur_col);
            else if (_cur_line<n_lines-1) { ++_cur_line; _cur_col=0; }
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+Up") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            _moveVertical(-1);
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+Down") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            _moveVertical(1);
            _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+Home") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            _moveHomeEnd(false); _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        if (key == "Shift+End") {
            if (!_hasSelection()) { _sel_line=_cur_line; _sel_col=_cur_col; }
            _moveHomeEnd(true); _scrollToCursor(); _dirty=true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }

        ::std::string ch = (key == "Space") ? ::std::string(" ") : key;
        if (_ui_u8_one_printable(ch)) {
            _push_undo(_EditKind::INSERT);
            if (_hasSelection()) _deleteSelection();
            _lines[_cur_line].insert((size_t)_cur_col, ch); _cur_col += (int64_t)ch.size();
            _emitChange();
            _dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); return true;
        }
        return false;
    }
    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h, p = style.padding;
        int64_t r = style.borderRadius;
        int64_t fs = _fontPx();
        int64_t lh = _lineH();
        ::std::string bg = _focused ? style.activeColor : _hovered ? style.hoverColor : style.backgroundColor;
        ctx->drawSurface(style, 0, 0, w, h, bg);
        // Inset the focus ring when a bevel owns the edge, so it lands inside
        // the rings instead of painting over the outer one.
        if (style.isBeveled()) {
            if (_focused) {
                int64_t bi = style.borderWidth;
                ctx->drawRoundedRect(bi, bi, w - bi*2, h - bi*2, 0, 1.0, style.accentColor);
            }
        } else {
            ::std::string bc = _focused ? style.accentColor : style.borderColor;
            ctx->drawRoundedRect(0, 0, w, h, r, _focused ? 2.0 : 1.0, bc);
        }
        // Rows first: everything below places text by row.
        _layout();
        // Follow the caret when it has moved since the last frame, whatever moved it (a key,
        // a paste, an undo) — but not otherwise, so the wheel can look elsewhere.
        if (_focused && (_cur_line != _seen_line || _cur_col != _seen_col)) _scrollToCursor();
        _seen_line = _cur_line; _seen_col = _cur_col;
        const bool wrapping = _wrapping();
        const int64_t vw = _viewW();
        // The sideways range is the widest line in view (and the caret's own line): text
        // that got shorter lets the view come back.
        if (!wrapping) {
            int64_t widest = ::std::max(_widest, _table(_cur_line).back());
            _scroll_x = ::std::max(int64_t(0), ::std::min(_scroll_x, ::std::max(int64_t(0), widest - vw + 2)));
        }
        _clampScroll();
        double ax = ctx->_ox + p, ay = ctx->_oy + p;
        ctx->_ctx->save();
        ctx->_ctx->clip_to_rect(BLRect(ax, ay, w - 2*p, h - 2*p));
        if (_lines.size() == 1 && _lines[0].empty() && !_placeholder.empty()) {
            ctx->drawText(_placeholder, p, p + fs, (double)fs, style.disabledTextColor, style.fontPath, 0, style.fontWeight);
        }
        ::std::string sel_col = style.accentColor.empty() ? ::std::string("#3a6ea8") : style.accentColor;
        ::std::string tc = style.textFor(false, !_enabled).empty() ? ::std::string("#c8d8f0") : style.textFor(false, !_enabled);
        const bool sel = _focused && _hasSelection();
        int64_t lo_l = _selLoLine(), lo_c = _selLoCol();
        int64_t hi_l = _selHiLine(), hi_c = _selHiCol();
        // Start at the first row in view and stop at the first one below it: a frame costs
        // the rows on screen.
        int64_t sub0 = 0;
        int64_t first_row = (lh > 0 && _scroll_y > p) ? (_scroll_y - p) / lh : 0;
        int64_t widest = 0;
        bool below = false;
        for (int64_t i = _lineAtRow(first_row, sub0); i < (int64_t)_lines.size() && !below; ++i, sub0 = 0) {
            const ::std::string& ln = _lines[i];
            const ::std::vector<int64_t>& offs = _table(i);
            const ::std::vector<int64_t>& st = _rowsOf(i);
            const int64_t line_len = (int64_t)ln.size();
            widest = ::std::max(widest, offs.back());
            const int64_t caret_row = (_focused && i == _cur_line) ? _caretRow(st) : -1;
            for (int64_t rr = sub0; rr < (int64_t)st.size(); ++rr) {
                int64_t ly = p + (_rowTop(i) + rr) * lh - _scroll_y;
                if (ly > h) { below = true; break; }
                if (ly + lh < 0) continue;
                const bool lastRow = rr + 1 == (int64_t)st.size();
                const int64_t rs = st[(size_t)rr], re = lastRow ? line_len : st[(size_t)rr + 1];
                // x of byte k on this row
                const int64_t x0 = p - (wrapping ? 0 : _scroll_x) - offs[(size_t)rs];
                if (sel && i >= lo_l && i <= hi_l) {
                    int64_t s_col = (i == lo_l) ? lo_c : 0;
                    int64_t e_col = (i == hi_l) ? hi_c : line_len;
                    int64_t a = ::std::max(s_col, rs), b = ::std::min(e_col, re);
                    // the line's newline is selected too when the selection runs on past it:
                    // shown, as it always was, by carrying the highlight to the right edge
                    const bool toEdge = lastRow && i < hi_l && s_col <= re;
                    if (a < b || toEdge) {
                        a = ::std::max(rs, ::std::min(a, re)); b = ::std::max(a, ::std::min(b, re));
                        int64_t sx = x0 + offs[(size_t)a], ex = x0 + offs[(size_t)b];
                        if (toEdge) ex = ::std::max(ex, w - p);
                        if (ex <= sx) ex = sx + 4;  // min width for empty lines in selection
                        ctx->fillRect(sx, ly + 1, ex - sx, lh - 2, sel_col);
                    }
                }
                if (re > rs) {
                    if (rs == 0 && re == line_len) ctx->drawText(ln, x0, ly + fs, (double)fs, tc, style.fontPath, 0, style.fontWeight);
                    else ctx->drawText(ln.substr((size_t)rs, (size_t)(re - rs)), x0 + offs[(size_t)rs], ly + fs, (double)fs, tc, style.fontPath, 0, style.fontWeight);
                }
                if (rr == caret_row) {
                    int64_t cx = x0 + offs[(size_t)_cur_col];
                    // at the end of a wrapped row the space it broke after hangs past the edge:
                    // the caret is shown at the edge, not under the clip
                    if (wrapping) cx = ::std::min(cx, p + vw - 1);
                    ctx->drawLine(cx, ly + 1, cx, ly + lh - 1, style.accentColor);
                }
            }
        }
        _widest = widest;
        ctx->_ctx->restore();
        // Scrollbars: thin, drawn only when there is more than fits; the one being dragged
        // is drawn thicker and in the accent colour. Drawn from _vBar/_hBar — what the
        // pointer is tested against.
        _h_range = wrapping ? 0 : ::std::max(widest, _table(_cur_line).back()) + 2;   // the caret included
        ::std::string sc = style.borderColor.empty() ? ::std::string("#3a4a5a") : style.borderColor;
        ::std::string held = style.accentColor.empty() ? sc : style.accentColor;
        const _Bar vb = _vBar();
        if (vb.on) {
            const int64_t t = _sb_drag == 1 ? _SB_THICK + 2 : _SB_THICK;
            ctx->fillRoundedRect(w - t - 1, vb.thumbPos, t, vb.thumbLen, 2, _sb_drag == 1 ? held : sc);
        }
        const _Bar hb = _hBar();
        if (hb.on) {
            const int64_t t = _sb_drag == 2 ? _SB_THICK + 2 : _SB_THICK;
            ctx->fillRoundedRect(hb.thumbPos, h - t - 1, hb.thumbLen, t, 2, _sb_drag == 2 ? held : sc);
        }
    }
};

/// A bar, usually along the bottom, for status text and sections.
class StatusBar : public UIElement {
public:
    ::std::string _text;
    ::std::string _msg_key;
    ::std::vector<::std::string> _sections;
    ::std::vector<::std::string> _section_keys;  // ControlBus keys per section
    ::Yeet::Foundation::ControlBus::Subscription _msg_responder;                      // owns the setMsgKey subscription
    ::std::vector<::Yeet::Foundation::ControlBus::Subscription> _section_responders;  // owns per-section subscriptions

    StatusBar() {
        _min_h = 24; _max_h = 24;
        _autoRole("StatusBar");
    }
    /// Set the status bar's main text.

    YEET_API_AS("setText:")
    void setText(const ::std::string& t) {
        _ui_post([t](UIElement* e) {
            auto* sb = static_cast<StatusBar*>(e);
            sb->_text = t; sb->_dirty = true;
        });
    }
    /// Add a section with the given label.

    YEET_API_AS("addSection:")
    void addSection(const ::std::string& text) {
        _sections.push_back(text);
        _section_keys.push_back("");
        _dirty = true;
    }
    /// Set the text of the section at the given index.

    YEET_API_AS("setSectionAt:text:")
    void setSectionAt(int64_t idx, const ::std::string& text) {
        _ui_post([idx, text](UIElement* e) {
            auto* sb = static_cast<StatusBar*>(e);
            if (idx >= 0 && idx < (int64_t)sb->_sections.size()) {
                sb->_sections[idx] = text; sb->_dirty = true;
            }
        });
    }
    /// Set the main text from a message-catalogue key.

    YEET_API_AS("setMsgKey:")
    void setMsgKey(const ::std::string& key) {
        _msg_key = key;
        // Hold the Subscription so this subscription (it captures `this`) dies with the
        // StatusBar rather than dangling; delivery is on the main lane.
        _msg_responder = ::Yeet::Foundation::ControlBus::ControlBusImpl::instance().subscribeMain(key,
            ::std::make_shared<::Yeet::Foundation::ControlBus::ClosurePacketHandler>([this](::Yeet::Foundation::ControlBus::ControlBusPacket msg) { setText(msg.payload); }));
    }
    /// Set a section's text from a message-catalogue key.

    YEET_API_AS("setSectionAt:msgKey:")
    void setSectionAt_msgKey(int64_t idx, const ::std::string& key) {
        if (idx >= 0 && idx < (int64_t)_section_keys.size()) {
            _section_keys[idx] = key;
            if ((int64_t)_section_responders.size() < (int64_t)_section_keys.size())
                _section_responders.resize(_section_keys.size());
            _section_responders[idx] = ::Yeet::Foundation::ControlBus::ControlBusImpl::instance().subscribeMain(key,
                ::std::make_shared<::Yeet::Foundation::ControlBus::ClosurePacketHandler>([this, idx](::Yeet::Foundation::ControlBus::ControlBusPacket msg) { setSectionAt(idx, msg.payload); }));
        }
    }

    int64_t minHeight() override { return _min_h > 0 ? _min_h : 24; }
    int64_t minWidth()  override { return 0; }

    void render(const ::std::shared_ptr<RenderContext>& ctx) override {
        int64_t w = _frame_w, h = _frame_h;
        int64_t p = style.padding > 0 ? style.padding : 6;
        int64_t fs = style.fontSize > 0 ? style.fontSize : 11;
        ::std::string bg = style.backgroundColor.empty() ? "#1a1a2e" : style.backgroundColor;
        ::std::string tc = style.textFor(false, false).empty() ? "#8899aa" : style.textFor(false, false);
        ::std::string div_col = style.borderColor.empty() ? "#2a3a4a" : style.borderColor;

        ctx->drawSurface(style, 0, 0, w, h, bg);
        // Top border line
        ctx->fillRect(0, 0, w, 1, div_col);

        // Main text (left-aligned)
        int64_t ty = h/2 + fs/3;
        ctx->drawText(_text, p, ty, (double)fs, tc, style.fontPath, 0, style.fontWeight);

        // Right sections (rendered right-to-left)
        int64_t right_x = w - p;
        for (int64_t i = (int64_t)_sections.size() - 1; i >= 0; --i) {
            // Estimate section width (char count * ~font_width)
            int64_t sec_w = (int64_t)(_sections[i].size()) * (fs * 6 / 10) + p * 2;
            right_x -= sec_w;
            // Divider
            ctx->fillRect(right_x, 2, 1, h - 4, div_col);
            // Section text (right-aligned within its cell)
            ctx->drawText(_sections[i], right_x + p, ty, (double)fs, tc, style.fontPath, 0, style.fontWeight);
        }
    }
};

class Tooltip {
public:
    // Defaults reproduce the values that were hardcoded here, so an unthemed
    // tooltip looks exactly as it did.
    // Same reset requirement as ContextMenu — see defaultStyle() there.
    static Style defaultStyle() {
        Style s;
        const UIDefaults& d = uiDefaults();
        s.backgroundColor = d.bg;      s.textColor = d.defaultText;
        s.borderColor = d.border;      s.borderWidth = 1; s.borderRadius = 4;
        s.shadowColor = "#00000066";   s.fontSize = 13;   s.padding = 6;
        return s;
    }
    Style style = defaultStyle();

public:
    ::std::string _text;
    bool  _visible  = false;
    int64_t _x = 0, _y = 0;      // tip position in window coords
    int64_t _delay_ms = 600;       // show after this many ms of hover
    int64_t _hover_start = 0;      // ms timestamp when hover began
    bool    _pending = false;       // hover started, delay counting
    void show(const ::std::string& text, int64_t x, int64_t y, int64_t now_ms) {
        if (!_pending || _text != text) { _pending = true; _hover_start = now_ms; _text = text; _visible = false; }
        if (_pending && !_visible && (now_ms - _hover_start) >= _delay_ms) {
            _visible = true; _x = x; _y = y;
        }
    }
    void hide() { _pending = false; _visible = false; _text.clear(); }
    void render(BLContext& bl, int64_t win_w, int64_t win_h,
                const ::std::function<::std::shared_ptr<RenderContext>(int64_t,int64_t,int64_t,int64_t)>& make_ctx) {
        if (!_visible || _text.empty()) return;
        // Every value below used to be a literal. Tooltip is not a UIElement,
        // so it has no _autoRole path — but it now carries a Style that an
        // owner can theme (see Window), and reads everything from it.
        int64_t fs  = style.fontSize > 0 ? style.fontSize : 13;
        int64_t pad = style.padding  > 0 ? style.padding  : 6;
        // The text's measured width (was 8px a BYTE, whatever the font size)
        int64_t tw = RenderContext::_width(_text, (double)fs, style.fontPath, style.fontWeight) + pad * 2;
        int64_t th = fs + pad * 2;
        // Smart edge avoidance: prefer below-right of cursor, flip if near edge
        int64_t tx = _x + 14;
        int64_t ty = _y + 20;
        // Flip left if would overflow right edge
        if (tx + tw > win_w - 4) tx = _x - tw - 4;
        // Flip above cursor if would overflow bottom edge
        if (ty + th > win_h - 4) ty = _y - th - 4;
        // Final clamp to stay inside window
        tx = ::std::max(int64_t(4), ::std::min(tx, win_w - tw - 4));
        ty = ::std::max(int64_t(4), ::std::min(ty, win_h - th - 4));
        auto ctx = make_ctx(tx, ty, tw, th);
        int64_t r = style.borderRadius > 0 ? style.borderRadius : 4;
        if (!style.shadowColor.empty())
            ctx->fillRoundedRect(0, 0, tw, th, r, style.shadowColor);
        ctx->drawSurface(style, -1, -2, tw, th, style.backgroundColor);
        ctx->drawText(_text, pad, th/2 + fs/3, (double)fs,
                      style.textColor, style.fontPath, 0, style.fontWeight);
    }
};

// Overlay + OverlayStack now live in yeet_graphics_ui_overlay.h (backend-free,
// included at the top of this file) so the modality policy is unit-testable
// without Blend2D. RenderContext::width()/height() (above) let an overlay size
// itself from the window-scale context the stack hands it.

class ToastManager {
public:
    enum class Corner { TopLeft, TopRight, BottomLeft, BottomRight };
    struct Toast {
        ::std::string title;
        ::std::string body;
        ::std::string color;    // accent left-bar color
        int64_t expire_ms;    // absolute ms when this toast dies
        Corner   corner;
        double   alpha = 1.0; // fade out near end
    };
    ::std::vector<Toast> _toasts;
    int64_t _w = 280;          // toast width
    int64_t _item_h = 56;      // height per toast
    int64_t _gap    = 8;        // gap between toasts
    int64_t _margin = 16;       // margin from window edge
    int64_t _fs     = 13;       // body font size
    int64_t _fs_title = 13;     // title font size
    int64_t _pad    = 10;        // inner padding
    int64_t _bar    = 4;        // left accent bar width

    void show(const ::std::string& title, const ::std::string& body,
              const ::std::string& color, int64_t duration_ms,
              Corner corner, int64_t now_ms) {
        Toast t;
        t.title = title; t.body = body; t.color = color;
        t.expire_ms = now_ms + duration_ms;
        t.corner = corner; t.alpha = 1.0;
        _toasts.push_back(t);
        // Limit stack to 5
        if (_toasts.size() > 5) _toasts.erase(_toasts.begin());
    }

    // Returns true if any toast expired (caller should redraw)
    bool tick(int64_t now_ms) {
        bool changed = false;
        for (auto& t : _toasts) {
            int64_t remaining = t.expire_ms - now_ms;
            // Fade out during last 400ms
            if (remaining < 400) {
                double new_alpha = ::std::max(0.0, (double)remaining / 400.0);
                if (::std::abs(new_alpha - t.alpha) > 0.01) { t.alpha = new_alpha; changed = true; }
            }
        }
        size_t before = _toasts.size();
        _toasts.erase(::std::remove_if(_toasts.begin(), _toasts.end(),
            [now_ms](const Toast& t) { return now_ms >= t.expire_ms; }),
            _toasts.end());
        return changed || _toasts.size() != before;
    }

    bool empty() const { return _toasts.empty(); }

    int64_t _nextWake() const {
        int64_t t = INT64_MAX;
        for (auto& toast : _toasts) t = ::std::min(t, toast.expire_ms);
        return t;
    }

    void render(BLContext& bl, int64_t win_w, int64_t win_h, int64_t now_ms,
                const ::std::function<::std::shared_ptr<RenderContext>(int64_t,int64_t,int64_t,int64_t)>& make_ctx) {
        if (_toasts.empty()) return;
        // Group toasts by corner, render each group stacked from the corner
        for (int corner_i = 0; corner_i < 4; ++corner_i) {
            Corner c = (Corner)corner_i;
            bool is_right  = (c == Corner::TopRight  || c == Corner::BottomRight);
            bool is_bottom = (c == Corner::BottomLeft || c == Corner::BottomRight);
            int64_t stack_offset = 0;
            // Collect toasts for this corner (in order, so newest is on top for bottom corners)
            for (int64_t i = (int64_t)_toasts.size()-1; i >= 0; --i) {
                auto& t = _toasts[i];
                if (t.corner != c) continue;
                // Compute position
                int64_t tx = is_right  ? win_w - _margin - _w : _margin;
                int64_t ty = is_bottom ? win_h - _margin - _item_h - stack_offset
                                        : _margin + stack_offset;
                stack_offset += _item_h + _gap;
                // Alpha for fade
                uint8_t a = (uint8_t)(t.alpha * 220);
                char buf[16]; snprintf(buf, sizeof(buf), "#1e2535%02x", (int)a);
                auto ctx = make_ctx(tx, ty, _w, _item_h);
                // Shadow
                char sbuf[16]; snprintf(sbuf, sizeof(sbuf), "#00000033%02x", (int)(a/2));
                ctx->fillRoundedRect(3, 3, _w, _item_h, 6, ::std::string("#00000044"));
                // Background
                ctx->fillRoundedRect(0, 0, _w, _item_h, 6, ::std::string(buf));
                // Accent bar
                if (!t.color.empty()) {
                    ctx->fillRoundedRect(0, 0, _bar, _item_h, 3, t.color);
                    ctx->fillRect(_bar/2, 0, _bar/2, _item_h, t.color);
                }
                int64_t tx2 = _pad + _bar + 4;
                if (t.body.empty()) {
                    // Title only — vertically centered
                    ctx->drawText(t.title, tx2, _item_h/2 + _fs_title/3,
                                  (double)_fs_title, ::std::string("#e8f0ff"), ::std::string(""), 0);
                } else {
                    // Title + body — title above center, body below
                    ctx->drawText(t.title, tx2, _item_h/2 - 2,
                                  (double)_fs_title, ::std::string("#e8f0ff"), ::std::string(""), 0);
                    ctx->drawText(t.body, tx2, _item_h/2 + _fs + 2,
                                  (double)(_fs - 1), ::std::string("#8090b0"), ::std::string(""), 0);
                }
            }
        }
    }
};

// ── ToastOverlay — toasts as a detachable Overlay (WINDOW-OVERLAYS) ─────────
// The toast surface, lifted off Window into an opt-in Overlay. It reuses
// ToastManager wholesale (data, show/tick, layout, fade, the exact native look)
// and renders it into the window-scale RenderContext the overlay stack hands it.
// A program creates one and attaches it: `[ToastOverlay init]; [win attach:t];
// [t show:"Saved" color:"#36d07f"]`. Window itself no longer owns toast state.
class ToastOverlay : public Overlay {
public:
    ToastManager _mgr;

    static int64_t _now_ms() {
        return (int64_t)::std::chrono::duration_cast<::std::chrono::milliseconds>(
            ::std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // The one enqueue point; the manifest `show:` family fills the defaults.
    void show(const ::std::string& title, const ::std::string& body,
              const ::std::string& color, int64_t duration_ms,
              const ::std::string& corner_str) {
        ToastManager::Corner c = ToastManager::Corner::BottomRight;
        if (corner_str == "topLeft")          c = ToastManager::Corner::TopLeft;
        else if (corner_str == "topRight")    c = ToastManager::Corner::TopRight;
        else if (corner_str == "bottomLeft")  c = ToastManager::Corner::BottomLeft;
        else if (corner_str == "bottomRight") c = ToastManager::Corner::BottomRight;
        _mgr.show(title, body, color, duration_ms, c, _now_ms());
    }

    bool capturesInput() override { return false; }   // passive display layer

    void render(const ::std::shared_ptr<RenderContext>& octx) override {
        if (!octx || _mgr.empty()) return;
        int64_t now = _now_ms();
        _mgr.tick(now);                                // drop expired, advance fade
        if (_mgr.empty()) return;
        BLContext* bl = octx->_ctx;
        if (!bl) return;
        // A per-toast sub-context at window scale (same shape Window used when it
        // owned the toast manager), so ToastManager::render is reused unchanged.
        auto make_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
            return ::std::make_shared<RenderContext>(
                bl, (double)tx, (double)ty, (double)tx, (double)ty,
                (double)(tx + tw), (double)(ty + th));
        };
        _mgr.render(*bl, octx->width(), octx->height(), now, make_ctx);
    }
};

// ── ModalOverlay — a modal panel as a capturing Overlay (WINDOW-OVERLAYS) ───
// The generic modal-panel surface, lifted off Window (the retired setModal:/
// setScrim:/clearModal members + _renderScrim). It wraps an arbitrary UIElement
// `panel` that lives in the widget tree (so the tree computes its layout), dims the
// whole window with a scrim, and re-draws the panel on top of the scrim at its
// tree-computed absolute position — exactly what the welded _renderScrim did. The
// panel is drawn twice (once by the tree under the scrim, once here above it); the
// second pass wins, which keeps layout where it belongs — in the tree.
//
// It captures input: pointer events OUTSIDE the panel rect are swallowed (the UI
// behind the scrim is inert, not merely dimmed), while events INSIDE the panel pass
// through to the tree so the panel's own widgets (buttons, inputs) work unchanged —
// the exact semantics of Window's old rect-gate, now expressed through the overlay.
//
//   VerticalList panel = …;  [zs addChild:panel …];   // panel is a tree member
//   ModalOverlay m = [ModalOverlay initWithPanel:panel];
//   [win attach:m];     // present — queues behind any active modal (OverlayStack)
//   [win detach:m];     // dismiss (e.g. from the panel's Close button handler)
//
// Unlike the reference confirm-dialog overlay, this draws no content of its own and
// makes no dismissal decision: the app owns the panel and drives detach:, so the
// generic case stays a drop-in for setModal:.
class ModalOverlay : public Overlay {
public:
    ::std::shared_ptr<UIElement> _panel;
    ::std::string _scrim_color;         // empty = resolve from the modalScrim theme role
    bool          _scrim_explicit = false;

    ModalOverlay() = default;
    explicit ModalOverlay(::std::shared_ptr<UIElement> panel) : _panel(panel) {}

    void setPanel(::std::shared_ptr<UIElement> panel) { _panel = panel; }
    void setScrimColor(const ::std::string& c) { _scrim_color = c; _scrim_explicit = true; }

    // The scrim colour: an explicit override, else the theme's modalScrim role
    // (resolved at render time so a live theme switch applies), else the built-in
    // default. This preserves the themed scrim the welded Window path provided.
    ::std::string _resolvedScrim() const {
        if (_scrim_explicit && !_scrim_color.empty()) return _scrim_color;
        auto& tr = ::Yeet::Graphics::Theme::ThemeRegistry::instance();
        if (tr.hasRole("modalScrim")) {
            ::Yeet::Graphics::Theme::ComponentStyle sc = tr.styleFor("modalScrim");
            if (sc.isSet("backgroundColor")) return sc.backgroundColor;
        }
        return ::std::string("#0000008c");
    }

    bool capturesInput() override { return true; }   // a modal blocks the tree below

    // Is a window point on the panel? (_abs_* — not _frame_*, which is parent-local.)
    bool _ptInPanel(int64_t x, int64_t y) const {
        if (!_panel || !_panel->_visible) return false;
        int64_t ml = _panel->_abs_x, mt = _panel->_abs_y;
        return !(x < ml || y < mt ||
                 x >= ml + _panel->_frame_w || y >= mt + _panel->_frame_h);
    }

    // Pointer events inside the panel are forwarded to the widget tree (the panel,
    // topmost in its ZStack, receives them); events outside are blocked. Drives the
    // backends' motion/release and non-left-press gates.
    bool passesPointToTree(int64_t wx, int64_t wy) override { return _ptInPanel(wx, wy); }

    // A left-click arrives here first (OverlayStack::deliverClick). An in-panel click
    // is NOT consumed (false) so it falls through to the tree and the panel's own
    // widgets handle it; an out-of-panel click IS consumed (true) — swallowed by the
    // scrim so nothing behind reacts.
    bool onClick(UIEvent e) override { return !_ptInPanel(e.wx, e.wy); }
    // Keys fall through to the focused widget inside the panel (e.g. a TextInput); a
    // modal with no focusable content simply ignores them, as the welded modal did.
    bool onKey(UIEvent e) override { (void)e; return false; }

    void render(const ::std::shared_ptr<RenderContext>& octx) override {
        if (!octx) return;
        BLContext* bl = octx->_ctx;
        if (!bl) return;
        ::std::string scrim = _resolvedScrim();
        if (!scrim.empty())
            octx->fillRect(0, 0, octx->width(), octx->height(), scrim);
        if (_panel && _panel->_visible) {
            // _abs_x/_abs_y (canvas-absolute), not _frame_x/_frame_y (parent-local),
            // so a nested panel's buttons line up with hit-testing. Mirrors the old
            // _renderScrim exactly.
            int64_t mx = _panel->_abs_x, my = _panel->_abs_y;
            int64_t mw = _panel->_frame_w, mh = _panel->_frame_h;
            auto mctx = ::std::make_shared<RenderContext>(
                bl, (double)mx, (double)my, (double)mx, (double)my,
                (double)(mx + mw), (double)(my + mh));
            _panel->render(mctx);
        }
    }
};

// ── Menu — a single pulldown menu (title + items) ──────────────
// -- MenuItem -----------------------------------------------------
// A single menu entry. Heap object held by shared_ptr so a handle handed back
// to calling code (addItem: / itemWithKey:) aliases the exact state the bar
// renders, even though Menu itself is still copied in by value. Mutators call
// the global wake hook to request a repaint, like UIElement::setEnabled/Visible.
class MenuItem {
public:
    ::std::string label;
    ::std::string item_key;
    ::std::string shortcut;
    bool is_separator = false;
    bool enabled = true;
    bool checked = false;

    MenuItem() = default;
    MenuItem(const ::std::string& l, const ::std::string& k,
             const ::std::string& s, bool sep)
        : label(l), item_key(k), shortcut(s), is_separator(sep) {}
    /// Enable or disable the item.

    YEET_API_AS("setEnabled:")
    void setEnabled(bool v) { enabled = v; if (_yeet_wake_hook) _yeet_wake_hook(); }
    /// Set the item's checked state.
    YEET_API_AS("setChecked:")
    void setChecked(bool v) { checked = v; if (_yeet_wake_hook) _yeet_wake_hook(); }
    /// Toggle the item's checked state.
    YEET_API_AS("toggleChecked")
    void toggleChecked()    { checked = !checked; if (_yeet_wake_hook) _yeet_wake_hook(); }
    /// Whether the item is enabled.
    YEET_API_AS("isEnabled")
    bool isEnabled() const { return enabled; }
    /// Whether the item is checked.
    YEET_API_AS("isChecked")
    bool isChecked() const { return checked; }
    /// The item's display label.
    YEET_API_AS("label")
    ::std::string getLabel()  const { return label; }
    /// The item's identifying key.
    YEET_API_AS("itemKey")
    ::std::string getItemKey() const { return item_key; }
};

/// A drop-down menu of items, used on its own or within a menu bar.
class Menu {
public:
    ::std::string id;       // stable, locale-independent identity (distinct from title)
    ::std::string _title;   // display text -- may be reworded / localized freely
    bool _visible = true;   // whether this column is shown in the bar
    ::std::vector<::std::shared_ptr<MenuItem>> _items;
    // layout -- set by MenuBar during render/hit-test
    int64_t _bar_x = 0;   // x of this title in the bar
    int64_t _bar_w = 0;   // width of title cell in bar
    // dropdown geometry
    int64_t _drop_x = 0, _drop_y = 0;
    int64_t _drop_w = 200;
    int64_t _item_h = 26;
    int64_t _sep_h  = 8;
    int64_t _pad    = 12;
    int64_t _fs     = 13;
    int64_t _hovered_i = -1;

    Menu() = default;
    explicit Menu(const ::std::string& title) : _title(title) {}
    Menu(const ::std::string& id_, const ::std::string& title) : id(id_), _title(title) {}
    /// Append an item with a label, an identifying key, and a keyboard-shortcut hint.

    YEET_API_AS("addItem:itemKey:shortcut:")
    ::Yeet::Core::NonNull<MenuItem> addItem(const ::std::string& label,
                                        const ::std::string& item_key,
                                        const ::std::string& shortcut = "") {
        auto it = ::std::make_shared<MenuItem>(label, item_key, shortcut, false);
        _items.push_back(it);
        return it;
    }
    /// Append a separator line between items.
    YEET_API_AS("addSeparator")
    void addSeparator() {
        _items.push_back(::std::make_shared<MenuItem>("", "", "", true));
    }
    /// The menu item registered under the given key, or null.
    YEET_API_AS("itemWithKey:")
    ::std::shared_ptr<MenuItem> itemWithKey(const ::std::string& key) {
        for (auto& it : _items) if (it->item_key == key) return it;
        return nullptr;
    }
    /// Enable or disable the item with the given key.
    YEET_API_AS("setItemEnabled:enabled:")
    void setItemEnabled(const ::std::string& item_key, bool en) {
        for (auto& it : _items) if (it->item_key == item_key) it->enabled = en;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    /// Set the checked state of the item with the given key.
    YEET_API_AS("setItemChecked:checked:")
    void setItemChecked(const ::std::string& item_key, bool ch) {
        for (auto& it : _items) if (it->item_key == item_key) it->checked = ch;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    /// Toggle the checked state of the item with the given key.
    YEET_API_AS("toggleItemChecked:")
    void toggleItemChecked(const ::std::string& item_key) {
        for (auto& it : _items) if (it->item_key == item_key) it->checked = !it->checked;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    /// Show or hide the menu.
    YEET_API_AS("setVisible:")
    void setVisible(bool v) { _visible = v; if (_yeet_wake_hook) _yeet_wake_hook(); }

    int64_t _totalDropH() const {
        int64_t h = 4;
        for (auto& it : _items) h += it->is_separator ? _sep_h : _item_h;
        return h;
    }
    int64_t _hitItem(int64_t lx, int64_t ly) const {
        if (lx < 0 || lx >= _drop_w) return -1;
        int64_t cy = 2;
        for (int64_t i = 0; i < (int64_t)_items.size(); ++i) {
            int64_t ih = _items[i]->is_separator ? _sep_h : _item_h;
            if (ly >= cy && ly < cy + ih) return _items[i]->is_separator ? -1 : i;
            cy += ih;
        }
        return -1;
    }
    bool dropContains(int64_t wx, int64_t wy) const {
        return wx >= _drop_x && wx < _drop_x + _drop_w
            && wy >= _drop_y && wy < _drop_y + _totalDropH();
    }

    void renderDrop(BLContext& bl,
        const ::std::function<::std::shared_ptr<RenderContext>(int64_t,int64_t,int64_t,int64_t)>& make_ctx,
        const ::std::string& bg, const ::std::string& border,
        const ::std::string& text_col, const ::std::string& hover_col,
        const ::std::string& disabled_col, const ::std::string& shortcut_col) const {
        int64_t h = _totalDropH();
        auto ctx = make_ctx(_drop_x, _drop_y, _drop_w, h);
        ctx->fillRoundedRect(3, 3, _drop_w - 3, h - 3, 6, ::std::string("#00000055"));
        ctx->fillRoundedRect(0, 0, _drop_w, h, 6, bg);
        ctx->drawRoundedRect(0, 0, _drop_w, h, 6, 1.0, border);
        int64_t cy = 2;
        for (int64_t i = 0; i < (int64_t)_items.size(); ++i) {
            auto& item = _items[i];
            if (item->is_separator) {
                ctx->fillRect(_pad, cy + _sep_h/2, _drop_w - _pad*2, 1, border);
                cy += _sep_h;
            } else {
                if (i == _hovered_i && item->enabled)
                    ctx->fillRoundedRect(2, cy, _drop_w-4, _item_h, 4, hover_col);
                // Checkmark in left gutter
                int64_t check_w = 18;
                if (item->checked) {
                    ::std::string cc = item->enabled ? text_col : disabled_col;
                    int64_t cm = cy + _item_h/2;
                    ctx->drawLine(check_w/2 - 4, cm,     check_w/2,     cm + 4, cc);
                    ctx->drawLine(check_w/2,     cm + 4, check_w/2 + 7, cm - 3, cc);
                }
                ::std::string tc = item->enabled ? text_col : disabled_col;
                ctx->drawText(item->label, _pad + check_w, cy + _item_h/2 + _fs/3, (double)_fs, tc, ::std::string(""), 0);
                if (!item->shortcut.empty()) {
                    ::std::string sc = item->enabled ? shortcut_col : disabled_col;
                    int64_t sc_w = RenderContext::_width(item->shortcut, (double)(_fs - 1), ::std::string(), 400);   // right-aligned: its real width
                    ctx->drawText(item->shortcut, _drop_w - _pad - sc_w, cy + _item_h/2 + _fs/3, (double)(_fs-1), sc, ::std::string(""), 0);
                }
                cy += _item_h;
            }
        }
    }
};

// ── MenuBar — top-of-window menu strip ──────────────────────────
/// A horizontal bar of top-level drop-down menus.
class MenuBar {
public:
    ::std::vector<Menu> _menus;
    int64_t _height    = 28;
    int64_t _hpad      = 14;   // horizontal padding per title cell
    int64_t _fs        = 14;
    int64_t _open_i    = -1;   // index of open menu (-1 = none)
    int64_t _hovered_i = -1;   // index of hovered title (-1 = none)
    bool    _active    = false; // bar has keyboard focus
    // theme colours -- populated from theme on attach
    ::std::string _bg, _text, _hover_bg, _hover_text;
    ::std::string _drop_bg, _drop_border, _drop_text, _drop_hover, _drop_disabled, _drop_shortcut;
    /// Add a top-level menu to the bar.

    YEET_API_AS("addMenu:")
    void addMenu(Menu m) { _menus.push_back(::std::move(m)); }

    // Keyboard activation (Return/space) records the chosen item's key here
    // instead of publishing it; Window drains it right after handleKey and
    // fires the window-level menu-select handler, so keyboard and mouse
    // activation share one dispatch path and the bus is never touched.
    ::std::string _pending_select;
    ::std::string takePendingSelect() {
        ::std::string k = _pending_select; _pending_select.clear(); return k;
    }

    // -- Runtime handles & state (operate on the bar's OWNED menus) --------
    // Items are shared_ptr, so itemWithKey returns the live object the bar
    // renders even though Menu is copied in by value.
    /// The menu item registered under the given key across the bar's menus, or null.
    YEET_API_AS("itemWithKey:")
    ::std::shared_ptr<MenuItem> itemWithKey(const ::std::string& key) {
        for (auto& m : _menus) { auto it = m.itemWithKey(key); if (it) return it; }
        return nullptr;
    }
    /// Enable or disable the item with the given key.
    YEET_API_AS("setItemEnabled:enabled:")
    void setItemEnabled(const ::std::string& key, bool en) {
        for (auto& m : _menus) for (auto& it : m._items) if (it->item_key == key) it->enabled = en;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    /// Set the checked state of the item with the given key.
    YEET_API_AS("setItemChecked:checked:")
    void setItemChecked(const ::std::string& key, bool ch) {
        for (auto& m : _menus) for (auto& it : m._items) if (it->item_key == key) it->checked = ch;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    /// Toggle the checked state of the item with the given key.
    YEET_API_AS("toggleItemChecked:")
    void toggleItemChecked(const ::std::string& key) {
        for (auto& m : _menus) for (auto& it : m._items) if (it->item_key == key) it->checked = !it->checked;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // Show/hide a whole top-level column by its stable id. Mutates the owned copy.
    /// Show or hide the named top-level menu.
    YEET_API_AS("setMenuVisible:visible:")
    void setMenuVisible(const ::std::string& id, bool v) {
        for (auto& m : _menus) if (m.id == id) m._visible = v;
        closeAll();
        if (_yeet_wake_hook) _yeet_wake_hook();
    }

    // Compute bar_x/bar_w for each menu title given window width
    void _layout(int64_t win_w) {
        int64_t cx = 0;
        for (auto& m : _menus) {
            if (!m._visible) { m._bar_x = cx; m._bar_w = 0; continue; }
            int64_t tw = RenderContext::_width(m._title, (double)_fs, ::std::string(), 400) + _hpad * 2;
            m._bar_x = cx; m._bar_w = tw;
            cx += tw;
        }
    }

    // Returns index of menu whose title cell contains (wx, wy), or -1
    int64_t _hitTitle(int64_t wx, int64_t wy) const {
        if (wy < 0 || wy >= _height) return -1;
        for (int64_t i = 0; i < (int64_t)_menus.size(); ++i) {
            auto& m = _menus[i];
            if (!m._visible) continue;
            if (wx >= m._bar_x && wx < m._bar_x + m._bar_w) return i;
        }
        return -1;
    }

    // Open menu i: compute dropdown position clamped to window
    void _openMenu(int64_t i, int64_t win_w, int64_t win_h) {
        if (i < 0 || i >= (int64_t)_menus.size() || !_menus[i]._visible) { _open_i = -1; return; }
        _open_i = i;
        auto& m = _menus[i];
        int64_t needed = 180;
        for (auto& it : m._items) {
            int64_t lw = RenderContext::_width(it->label, (double)m._fs, ::std::string(), 400) + m._pad * 2 + 18;
            if (!it->shortcut.empty()) lw += RenderContext::_width(it->shortcut, (double)(m._fs - 1), ::std::string(), 400) + m._pad * 2;
            if (lw > needed) needed = lw;
        }
        m._drop_w = needed;
        m._drop_x = m._bar_x;
        m._drop_y = _height;
        if (m._drop_x + m._drop_w > win_w) m._drop_x = win_w - m._drop_w - 2;
        if (m._drop_x < 0) m._drop_x = 0;
        m._hovered_i = -1;
    }

    void closeAll() { _open_i = -1; _hovered_i = -1; _active = false; }

    // Returns item_key if a dropdown item was clicked, else empty
    ::std::string onClick(int64_t wx, int64_t wy, int64_t win_w, int64_t win_h) {
        if (wy >= 0 && wy < _height) {
            int64_t i = _hitTitle(wx, wy);
            if (i >= 0) {
                if (_open_i == i) { closeAll(); }
                else { _openMenu(i, win_w, win_h); _active = true; }
            } else { closeAll(); }
            return ::std::string();
        }
        if (_open_i >= 0) {
            auto& m = _menus[_open_i];
            if (m.dropContains(wx, wy)) {
                int64_t i = m._hitItem(wx - m._drop_x, wy - m._drop_y);
                if (i >= 0 && m._items[i]->enabled) {
                    ::std::string key = m._items[i]->item_key;
                    closeAll();
                    return key;
                }
            } else { closeAll(); }
        }
        return ::std::string();
    }

    void onHover(int64_t wx, int64_t wy, int64_t win_w, int64_t win_h) {
        if (wy >= 0 && wy < _height) {
            _hovered_i = _hitTitle(wx, wy);
            if (_open_i >= 0 && _hovered_i >= 0 && _hovered_i != _open_i)
                _openMenu(_hovered_i, win_w, win_h);
        } else {
            _hovered_i = -1;
            if (_open_i >= 0) {
                auto& m = _menus[_open_i];
                m._hovered_i = m._hitItem(wx - m._drop_x, wy - m._drop_y);
            }
        }
    }

    // Keyboard: Left/Right navigate VISIBLE titles, Escape closes, Enter/Space opens
    bool handleKey(const ::std::string& key) {
        if (!_active && _open_i < 0) return false;
        int64_t n = (int64_t)_menus.size();
        if (n == 0) return true;
        if (key == "Escape") { closeAll(); return true; }
        if (key == "Left") {
            int64_t cur = _open_i >= 0 ? _open_i : 0;
            for (int64_t s = 0; s < n; ++s) { cur = (cur - 1 + n) % n; if (_menus[cur]._visible) break; }
            _open_i = cur; _active = true;
            return true;
        }
        if (key == "Right") {
            int64_t cur = _open_i >= 0 ? _open_i : -1;
            for (int64_t s = 0; s < n; ++s) { cur = (cur + 1) % n; if (_menus[cur]._visible) break; }
            _open_i = cur; _active = true;
            return true;
        }
        if ((key == "Return" || key == "space") && _open_i < 0 && _active) {
            for (int64_t i = 0; i < n; ++i) if (_menus[i]._visible) { _open_i = i; break; }
            return true;
        }
        // Up/Down navigate items in open dropdown
        if (_open_i >= 0 && (key == "Up" || key == "Down")) {
            auto& m = _menus[_open_i];
            int64_t ni = (int64_t)m._items.size();
            if (ni == 0) return true;
            int64_t next = m._hovered_i + (key == "Down" ? 1 : -1);
            next = ::std::max(int64_t(0), ::std::min(ni-1, next));
            while (next >= 0 && next < ni && m._items[next]->is_separator)
                next += (key == "Down" ? 1 : -1);
            if (next >= 0 && next < ni) m._hovered_i = next;
            return true;
        }
        if ((key == "Return" || key == "space") && _open_i >= 0) {
            auto& m = _menus[_open_i];
            if (m._hovered_i >= 0 && m._items[m._hovered_i]->enabled) {
                ::std::string k = m._items[m._hovered_i]->item_key;
                closeAll();
                _pending_select = k;
            }
            return true;
        }
        return false;
    }

    bool isOpen() const { return _open_i >= 0; }
    bool containsPoint(int64_t wx, int64_t wy) const {
        if (wy >= 0 && wy < _height) return true;
        if (_open_i >= 0) return _menus[_open_i].dropContains(wx, wy);
        return false;
    }

    void render(BLContext& bl, int64_t win_w,
        const ::std::function<::std::shared_ptr<RenderContext>(int64_t,int64_t,int64_t,int64_t)>& make_ctx) {
        _layout(win_w);
        // Bar background
        auto bar_ctx = make_ctx(0, 0, win_w, _height);
        bar_ctx->fillRect(0, 0, win_w, _height, _bg);
        // Bottom border
        bar_ctx->fillRect(0, _height-2, win_w, 2, _drop_border);
        // Title cells
        for (int64_t i = 0; i < (int64_t)_menus.size(); ++i) {
            auto& m = _menus[i];
            if (!m._visible) continue;
            bool hi = (i == _open_i || (i == _hovered_i && _open_i < 0));
            if (hi) bar_ctx->fillRoundedRect(m._bar_x + 2, 2, m._bar_w - 4, _height - 4, 4, _hover_bg);
            ::std::string tc = hi ? _hover_text : _text;
            bar_ctx->drawText(m._title, m._bar_x + _hpad, _height/2 + _fs/3, (double)_fs, tc, ::std::string(""), 0);
        }
        // Open dropdown
        if (_open_i >= 0) {
            _menus[_open_i].renderDrop(bl, make_ctx, _drop_bg, _drop_border,
                _drop_text, _drop_hover, _drop_disabled, _drop_shortcut);
        }
    }
};

// ── ContextMenu ──────────────────────────────────────────────
/// A pop-up menu shown at the pointer, e.g. on right-click.
class ContextMenu {
public:
    // ContextMenu is not a UIElement — it is a value member of Window,
    // outside the widget tree — so it has no _autoRole path and _reapplyRoles
    // never reaches it. Window::_applyThemeToChrome() fills this in from
    // the "ContextMenu" role instead, on load and on every theme switch.
    //
    // The defaults below come from uiDefaults() so an UNTHEMED menu matches
    // the rest of the toolkit. They replace seven hardcoded literals in a
    // navy palette (#1e2535/#3a4a6a/#2a4a7a/#c8d8f0/#4a5a6a) that belonged to
    // no theme at all and rendered identically under every one of them.
    // Exposed as a function, not just an initialiser, because the chrome
    // theming path must RESET to it before applying a role — otherwise a
    // theme that omits the ContextMenu role inherits the previous theme's
    // menu, which is the same stale-value bug _base_style fixes for widgets.
    static Style defaultStyle() {
        Style st;
        const UIDefaults& d = uiDefaults();
        st.backgroundColor   = d.bg;
        st.borderColor       = d.border;
        st.borderWidth       = 1;
        st.borderRadius      = 6;
        st.textColor         = d.defaultText;
        st.hoverColor        = d.defaultAccent;
        st.hoverTextColor    = d.onAccent;
        st.disabledTextColor = d.defaultDisabledText;
        st.shadowColor       = "#00000055";
        st.fontSize          = 13;
        st.padding           = 8;
        return st;
    }
    Style style = defaultStyle();
    struct Item {
        ::std::string label;
        ::std::string item_key;
        bool is_separator = false;
        bool enabled = true;
    };
    ::std::vector<Item> _items;
    bool    _open   = false;
    int64_t _x = 0, _y = 0;        // window-absolute spawn position
    int64_t _hovered_i = -1;        // index of hovered item (-1 = none)
    int64_t _w = 180;               // fixed width
    int64_t _item_h = 26;           // height per item
    int64_t _sep_h  = 8;            // height of separator
    int64_t _pad    = 8;            // horizontal text padding (role: padding)
    int64_t _fs     = 13;           // font size (role: fontSize)
    /// Append an item with a display label and a key used to identify it when selected.

    YEET_API_AS("addItem:itemKey:")
    void addItem(const ::std::string& label, const ::std::string& item_key) {
        _items.push_back({label, item_key, false, true});
    }
    /// Append a separator line between items.
    YEET_API_AS("addSeparator")
    void addSeparator() {
        _items.push_back({"", "", true, false});
    }
    /// Remove all items from the menu.
    YEET_API_AS("clear")
    void clear() { _items.clear(); }
    void show(int64_t x, int64_t y, int64_t win_w, int64_t win_h) {
        _open = true; _hovered_i = -1;
        // Edge clamp: keep menu inside window
        int64_t h = _totalH();
        _x = (x + _w > win_w) ? win_w - _w - 2 : x;
        _y = (y + h > win_h) ? win_h - h - 2 : y;
        if (_x < 2) _x = 2;  if (_y < 2) _y = 2;
    }
    void hide() { _open = false; _hovered_i = -1; }

    int64_t _totalH() const {
        int64_t h = 4;  // top+bottom padding
        for (auto& item : _items) h += item.is_separator ? _sep_h : _item_h;
        return h;
    }
    // Returns item index at local y, or -1
    int64_t _hitItem(int64_t lx, int64_t ly) const {
        if (lx < 0 || lx >= _w || ly < 0 || ly >= _totalH()) return -1;
        int64_t cy = 2;
        for (int64_t i = 0; i < (int64_t)_items.size(); ++i) {
            int64_t ih = _items[i].is_separator ? _sep_h : _item_h;
            if (ly >= cy && ly < cy + ih) return _items[i].is_separator ? -1 : i;
            cy += ih;
        }
        return -1;
    }
    // Returns true if (wx,wy) in window coords is inside the menu
    bool contains(int64_t wx, int64_t wy) const {
        return wx >= _x && wx < _x + _w && wy >= _y && wy < _y + _totalH();
    }
    void onHover(int64_t wx, int64_t wy) {
        _hovered_i = _hitItem(wx - _x, wy - _y);
    }

    // Returns item_key of selected item, or empty string
    ::std::string onClick(int64_t wx, int64_t wy) {
        int64_t i = _hitItem(wx - _x, wy - _y);
        if (i >= 0 && i < (int64_t)_items.size() && _items[i].enabled) {
            return _items[i].item_key;
        }
        return ::std::string();
    }

    void render(BLContext& bl, int64_t win_w, int64_t win_h,
                const ::std::function<::std::shared_ptr<RenderContext>(int64_t,int64_t,int64_t,int64_t)>& make_ctx) {
        if (!_open || _items.empty()) return;
        int64_t h = _totalH();
        auto ctx = make_ctx(_x, _y, _w, h);
        int64_t r = style.borderRadius;
        // Shadow
        if (!style.shadowColor.empty())
            ctx->fillRoundedRect(3, 3, _w, h, r, style.shadowColor);
        // Background
        ctx->fillRoundedRect(0, 0, _w, h, r, style.backgroundColor);
        if (style.borderWidth > 0 && !style.borderColor.empty())
            ctx->drawRoundedRect(0, 0, _w, h, r, (double)style.borderWidth, style.borderColor);
        // Items
        int64_t cy = 2;
        for (int64_t i = 0; i < (int64_t)_items.size(); ++i) {
            auto& item = _items[i];
            if (item.is_separator) {
                ctx->fillRect(_pad, cy + _sep_h/2, _w - _pad*2, 1, style.borderColor);
                cy += _sep_h;
            } else {
                // Hover highlight
                bool hot = (i == _hovered_i && item.enabled);
                if (hot) ctx->fillRoundedRect(2, cy, _w-4, _item_h, 4, style.hoverColor);
                ::std::string tc = !item.enabled ? style.disabledTextColor
                                 : hot           ? style.hoverTextColor
                                                 : style.textColor;
                ctx->drawText(item.label, _pad, cy + _item_h/2 + _fs/3, (double)_fs, tc,
                              style.fontPath, 0, style.fontWeight);
                cy += _item_h;
            }
        }
    }
};

class FileDialog {
public:
    enum Mode { OPEN, SAVE, DIRECTORY };
    struct Entry {
        ::std::string name;
        bool is_dir = false;
        int64_t size = 0;
    };

    bool        _open      = false;
    Mode        _mode      = OPEN;
    ::std::string _current_path;
    ::std::string _filter;          // e.g. '.txt' or empty = all
    // Selectable filters. Empty = no filter UI at all (the dialog looks exactly
    // as it did before). One entry = an indicator, so the user can SEE why a
    // directory looks empty. Two or more = a dropdown.
    //
    // Labels are derived rather than carried alongside: ".yeet" renders as
    // "*.yeet", and "*" or "" renders as "All files". A parallel label list, or
    // a "Label|.ext" encoding, would both need a parsing rule and a way to be
    // inconsistent with the extension it describes.
    ::std::vector<::std::string> _filters;
    int64_t _filter_idx  = 0;
    bool    _filter_open = false;   // dropdown popup showing

    static ::std::string _filterLabel(const ::std::string& f) {
        if (f.empty() || f == "*") return "All files";
        return "*" + f;
    }
    ::std::string _activeFilter() const {
        if (_filters.empty()) return _filter;
        if (_filter_idx < 0 || _filter_idx >= (int64_t)_filters.size()) return "";
        const ::std::string& f = _filters[(size_t)_filter_idx];
        return (f == "*") ? ::std::string() : f;
    }
    bool _hasFilterRow() const { return !_filters.empty(); }
    // Result handler, set per-open by Window's show* methods. Fired on
    // confirm with the chosen path in UIEvent.stringValue, and on cancel with an
    // empty stringValue. Replaces the former ControlBus publish to _result_key.
    ::std::shared_ptr<EventHandler> _on_result;
    void setOnResult(::std::shared_ptr<EventHandler> h) { _on_result = ::std::move(h); }
    ::std::vector<Entry> _entries;
    int64_t     _hovered   = -1;   // hovered entry index
    int64_t     _selected  = -1;   // selected entry index
    int64_t     _scroll_y  = 0;
    ::std::string _filename_buf;   // save mode filename input
    int64_t     _fname_cursor = 0;
    ::std::vector<int64_t> _fname_x_offsets;   // x of each char boundary of _filename_buf, built in render()
    bool        _fname_focused = false;  // filename field has keyboard focus
    int64_t     _last_click_row = -1;    // for double-click detection
    ::std::chrono::steady_clock::time_point _last_click_time;  // time of last click

    // Layout constants (px)
    static constexpr int64_t DLG_W    = 640;
    static constexpr int64_t DLG_H    = 440;
    static constexpr int64_t TITLE_H  = 44;
    static constexpr int64_t NAV_H    = 36;
    static constexpr int64_t LIST_ITEM = 28;
    static constexpr int64_t FNAME_H  = 40;
    static constexpr int64_t BTN_H    = 44;
    static constexpr int64_t PAD      = 12;

    // BODY_PAD insets the list inside the dialog body, so the list reads as a
    // control sitting IN the dialog rather than as the dialog's middle third.
    // Previously the rows ran flush to the frame on all four sides and the
    // dialog had no visible body at all -- just header, list, footer stacked.
    static constexpr int64_t BODY_PAD = 10;
    int64_t _body_y() const { return TITLE_H + NAV_H; }
    int64_t _list_x() const { return BODY_PAD; }
    int64_t _list_w() const { return DLG_W - BODY_PAD * 2; }
    int64_t _list_y() const { return _body_y() + BODY_PAD; }
    static constexpr int64_t FILTER_H = 34;
    int64_t _list_h() const {
        int64_t h = DLG_H - TITLE_H - NAV_H - BTN_H - BODY_PAD * 2;
        if (_mode == SAVE) h -= FNAME_H;
        if (_hasFilterRow()) h -= FILTER_H;
        return h;
    }
    // Filter row geometry, shared by render and hit-testing.
    int64_t _filter_y() const {
        int64_t y = _list_y() + _list_h() + BODY_PAD;
        if (_mode == SAVE) y += FNAME_H;
        return y;
    }
    int64_t _filter_ctl_x() const { return _list_x() + 60; }
    int64_t _filter_ctl_w() const { return 200; }
    bool _inFilterCtl(int64_t lx, int64_t ly) const {
        if (!_hasFilterRow()) return false;
        return lx >= _filter_ctl_x() && lx < _filter_ctl_x() + _filter_ctl_w()
            && ly >= _filter_y() && ly < _filter_y() + FILTER_H - 8;
    }
    // The popup opens UPWARD so it stays inside the dialog frame -- opening
    // downward from a row this close to the bottom would push it past the
    // footer and, inside the RoundedClip scope, straight into the crop.
    int64_t _popup_row_h() const { return 26; }
    int64_t _popup_h() const { return (int64_t)_filters.size() * _popup_row_h(); }
    int64_t _popup_y() const { return _filter_y() - _popup_h() - 2; }
    int64_t _popupRowAt(int64_t lx, int64_t ly) const {
        if (!_filter_open) return -1;
        if (lx < _filter_ctl_x() || lx >= _filter_ctl_x() + _filter_ctl_w()) return -1;
        if (ly < _popup_y() || ly >= _popup_y() + _popup_h()) return -1;
        return (ly - _popup_y()) / _popup_row_h();
    }

    int64_t _dlg_x(int64_t win_w) const { return (win_w - DLG_W) / 2; }
    int64_t _dlg_y(int64_t win_h) const { return (win_h - DLG_H) / 2; }

    // Close button geometry, shared by render() and onClick(). The two used to
    // disagree: a bare "X" glyph was drawn at DLG_W-26 while the hit test took
    // the whole rightmost 44px of the title bar, so a click well clear of the
    // glyph still closed the dialog. One source now feeds both.
    static constexpr int64_t CLOSE_SZ = TITLE_H - 18;
    int64_t _close_x() const { return DLG_W - CLOSE_SZ - PAD; }
    int64_t _close_y() const { return (TITLE_H - CLOSE_SZ) / 2; }
    bool _inClose(int64_t lx, int64_t ly) const {
        return lx >= _close_x() && lx < _close_x() + CLOSE_SZ
            && ly >= _close_y() && ly < _close_y() + CLOSE_SZ;
    }

    // Nav "up one level" button. Same shared-geometry treatment as the close
    // button: it used to be a bare "<" glyph at x=14 while the hit test took
    // the whole leftmost 44px of the nav row.
    static constexpr int64_t NAV_BTN = NAV_H - 10;
    int64_t _back_x() const { return BODY_PAD; }
    int64_t _back_y() const { return TITLE_H + (NAV_H - NAV_BTN) / 2; }
    bool _inBack(int64_t lx, int64_t ly) const {
        return lx >= _back_x() && lx < _back_x() + NAV_BTN
            && ly >= _back_y() && ly < _back_y() + NAV_BTN;
    }

    void _load_entries() {
        _entries.clear();
        _hovered = -1; _selected = -1; _scroll_y = 0;
        namespace fs = ::std::filesystem;
        // Always add '..' unless we're at root
        fs::path p(_current_path);
        if (p.has_parent_path() && p != p.root_path()) {
            _entries.push_back({"..", true, 0});
        }
        ::std::vector<Entry> dirs, files;
        try {
            for (auto& de : fs::directory_iterator(p,
                 fs::directory_options::skip_permission_denied)) {
                auto fname = de.path().filename().string();
                if (fname.empty() || fname[0] == '.') continue;  // skip hidden
                // ADV-§6b Low: a throwing is_directory() (broken symlink, a race) must
                // not abort the whole listing — use the non-throwing overload and skip
                // just the offending entry.
                ::std::error_code _de_ec;
                bool _is_dir = de.is_directory(_de_ec);
                if (_de_ec) continue;
                if (_is_dir) {
                    dirs.push_back({fname, true, 0});
                } else if (_mode != DIRECTORY) {
                    // Filter check
                    ::std::string _f = _activeFilter();
                    if (!_f.empty()) {
                        ::std::string n = fname;
                        ::std::transform(n.begin(), n.end(), n.begin(), ::tolower);
                        ::std::string f = _f;
                        ::std::transform(f.begin(), f.end(), f.begin(), ::tolower);
                        if (n.size() < f.size() || n.substr(n.size()-f.size()) != f) continue;
                    }
                    int64_t sz = 0;
                    try { sz = (int64_t)fs::file_size(de.path()); } catch (...) {}
                    files.push_back({fname, false, sz});
                }
            }
        } catch (...) {}
        // Sort: dirs alpha, then files alpha
        ::std::sort(dirs.begin(), dirs.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
        ::std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
        for (auto& d : dirs)  _entries.push_back(d);
        for (auto& f : files) _entries.push_back(f);
    }

    void show(Mode mode, const ::std::string& start,
              const ::std::string& filter,
              const ::std::string& default_name = "",
              const ::std::vector<::std::string>& filters = {}) {
        _mode = mode; _filter = filter;
        _filters = filters; _filter_idx = 0; _filter_open = false;
        _filename_buf = default_name; _fname_cursor = (int64_t)default_name.size(); _replace_pending.clear();
        _fname_focused = (mode == SAVE);  // auto-focus filename field in save mode
        namespace fs = ::std::filesystem;
        _current_path = start.empty() ?
            fs::path(::getenv("HOME") ? ::getenv("HOME") : "/").string() : start;
        // U-8: the dialog opened wherever it was told, directory or not — on a file, a
        // path that does not exist or a relative one it showed that text in the path bar
        // over an empty list, and Save then returned a path under it. Open on the
        // nearest directory that exists: the file's folder, else the closest ancestor,
        // else the home directory. A path with a NUL in it names nothing.
        {
            ::std::error_code ec;
            fs::path p(_current_path.find('\0') == ::std::string::npos && _current_path.size() < 4096 ? _current_path : ::std::string());
            if (!p.empty() && p.is_relative()) { auto abs = fs::absolute(p, ec); if (!ec) p = abs; }
            for (int up = 0; up < 256 && !p.empty() && !fs::is_directory(p, ec); ++up) {
                fs::path parent = p.parent_path();
                if (parent == p) { p.clear(); break; }
                p = parent;
            }
            if (p.empty() || !fs::is_directory(p, ec)) p = fs::path(::getenv("HOME") ? ::getenv("HOME") : "/");
            if (!fs::is_directory(p, ec)) p = fs::path("/");
            _current_path = p.lexically_normal().string();
        }
        _load_entries();
        _open = true;
    }
    void hide() { _open = false; }

    void _navigate(const ::std::string& name) {
        namespace fs = ::std::filesystem;
        fs::path p(_current_path);
        if (name == "..") p = p.parent_path();
        else p /= name;
        _current_path = p.lexically_normal().string();
        _load_entries();
    }

    void _confirm() {
        namespace fs = ::std::filesystem;
        ::std::string result;
        if (_mode == DIRECTORY) {
            result = _current_path;
        } else if (_mode == SAVE) {
            if (_filename_buf.empty()) return;  // require filename
            // ADV-§6b Low: a save filename must be a bare name, not a path. A path
            // separator (or an absolute name) would escape the chosen directory via
            // operator/, and "."/".." would traverse out of it.
            if (_filename_buf.find('/') != ::std::string::npos
                || _filename_buf.find('\\') != ::std::string::npos
                || _filename_buf == "." || _filename_buf == "..") return;
            result = (fs::path(_current_path) / _filename_buf).string();
            // saving over something that exists is
            // asked about, by the dialog, so that no program has to remember to. The
            // first confirm arms the question (the button reads "Replace"); a second,
            // with the name unchanged, answers yes. Escape, Cancel, or any change to the
            // name or the folder withdraws it. A name that is a folder opens the folder.
            ::std::error_code ec;
            if (fs::is_directory(result, ec)) { _replace_pending.clear(); _navigate(_filename_buf); _filename_buf.clear(); _fname_cursor = 0; return; }
            if (fs::exists(fs::symlink_status(result, ec)) && _replace_pending != result) { _replace_pending = result; return; }
        } else {  // OPEN
            if (_selected < 0 || _selected >= (int64_t)_entries.size()) return;
            auto& e = _entries[_selected];
            if (e.is_dir) { _navigate(e.name); return; }
            result = (fs::path(_current_path) / e.name).string();
        }
        _replace_pending.clear();
        if (_on_result) {
            UIEvent ev; ev.type = UIEventType::SelectionChanged; ev.stringValue = result;
            _on_result->fire(ev);
        }
        _open = false;
    }
    // The path a Save is waiting to be told it may replace ("" when no question is open).
    ::std::string _replace_pending;
    bool awaitingReplace() const { return !_replace_pending.empty(); }

    void _cancel() {
        _replace_pending.clear();
        if (_on_result) {
            UIEvent ev; ev.type = UIEventType::SelectionChanged; ev.stringValue = ::std::string();
            _on_result->fire(ev);
        }
        _open = false;
    }

    bool contains(int64_t wx, int64_t wy, int64_t win_w, int64_t win_h) const {
        if (!_open) return false;
        return true;  // modal — captures all clicks
    }

    bool onClick(int64_t wx, int64_t wy, int64_t win_w, int64_t win_h) {
        if (!_open) return false;
        int64_t dx = _dlg_x(win_w), dy = _dlg_y(win_h);
        int64_t lx = wx - dx, ly = wy - dy;

        // Click outside dialog — swallow the click but don't close (modal)
        if (lx < 0 || lx >= DLG_W || ly < 0 || ly >= DLG_H) { return true; }
        // U-13: a click anywhere but the button row withdraws a pending "replace?"
        if (ly < DLG_H - BTN_H) _replace_pending.clear();

        // Filter popup FIRST: it overlays the list, the filename field and the
        // button row, so any later hit test would steal clicks meant for it.
        if (_filter_open) {
            int64_t row = _popupRowAt(lx, ly);
            if (row >= 0 && row < (int64_t)_filters.size()) {
                _filter_idx = row;
                _filter_open = false;
                _load_entries();          // re-filter with the new selection
                return true;
            }
            _filter_open = false;         // click anywhere else dismisses
            return true;
        }
        if (_filters.size() > 1 && _inFilterCtl(lx, ly)) {
            _filter_open = true;
            return true;
        }

        // Title bar close button — matches the drawn rect exactly (_inClose).
        if (_inClose(lx, ly)) { _cancel(); return true; }
        // Rest of the title bar swallows the click without closing.
        if (ly < TITLE_H) return true;

        // Nav bar back button — matches the drawn rect exactly (_inBack).
        if (_inBack(lx, ly)) { _navigate(".."); return true; }
        // Rest of the nav strip swallows the click.
        if (ly >= TITLE_H && ly < TITLE_H + NAV_H) return true;

        // File list area — bounded on x as well now that the list is inset;
        // clicking the body padding beside it must not select a row.
        int64_t list_top = _list_y();
        int64_t lh = _list_h();
        if (ly >= list_top && ly < list_top + lh
            && lx >= _list_x() && lx < _list_x() + _list_w()) {
            _fname_focused = false;
            int64_t row = (ly - list_top + _scroll_y) / LIST_ITEM;
            if (row >= 0 && row < (int64_t)_entries.size()) {
                auto& e = _entries[row];
                // Single click: highlight only
                // Double click: navigate into dir or confirm file selection
                auto now = ::std::chrono::steady_clock::now();
                auto ms = ::std::chrono::duration_cast<::std::chrono::milliseconds>(now - _last_click_time).count();
                bool dbl = (row == _last_click_row && ms < 400);
                _last_click_row = row;
                _last_click_time = now;
                _selected = row;
                if (_mode == SAVE) _filename_buf = e.name;
                if (dbl) {
                    if (e.is_dir) _navigate(e.name);
                    else _confirm();
                }
            }
            return true;
        }

        // Filename input area (SAVE mode) — must check BEFORE button row
        if (_mode == SAVE) {
            int64_t fy = list_top + lh + BODY_PAD;
            if (ly >= fy && ly < fy + FNAME_H - 12) {
                _fname_focused = true;
                // Approximate cursor position from click x
                int64_t fin_x = _list_x() + 72;
                int64_t char_x = lx - fin_x - 6;
                if (char_x < 0) char_x = 0;
                // The boundary nearest the click, from the table render() measured. (This
                // was char_x / 7: seven pixels a BYTE, for a 13px face that advances 7.8.)
                int64_t new_cursor = (int64_t)_filename_buf.size();
                if (_fname_x_offsets.size() == _filename_buf.size() + 1) {
                    for (size_t i = 0; i + 1 < _fname_x_offsets.size(); ++i) {
                        if (char_x <= (_fname_x_offsets[i] + _fname_x_offsets[i+1]) / 2) { new_cursor = (int64_t)i; break; }
                    }
                } else {
                    new_cursor = char_x / 8;   // not rendered yet: nothing to measure against
                }
                _fname_cursor = _ui_u8_snap(_filename_buf, ::std::max(int64_t(0), ::std::min(new_cursor, (int64_t)_filename_buf.size())));
                return true;
            }
        }

        // Buttons row
        int64_t btn_top = DLG_H - BTN_H;  // always at bottom — list_h() already accounts for FNAME_H
        if (ly >= btn_top) {
            // Cancel button occupies left half, Confirm right half
            if (lx < DLG_W / 2) { if (awaitingReplace()) _replace_pending.clear(); else _cancel(); }
            else _confirm();
            return true;
        }
        return true;  // swallow all other clicks inside dialog
    }

    bool onScroll(int64_t delta, int64_t win_w, int64_t win_h) {
        if (!_open) return false;
        int64_t max_scroll = ::std::max(int64_t(0),
            (int64_t)_entries.size() * LIST_ITEM - _list_h());
        // Ignore inputs that push further into a hard stop (prevents recoil)
        if (_scroll_y <= 0 && delta < 0) return true;
        if (_scroll_y >= max_scroll && delta > 0) return true;
        _scroll_y = ::std::max(int64_t(0), ::std::min(_scroll_y + delta * LIST_ITEM, max_scroll));
        return true;
    }

    bool handleKey(const ::std::string& key) {
        if (!_open) return false;
        // U-13: Escape first withdraws a pending "replace?"; Return answers it; any other
        // key (it may edit the name or move the selection) withdraws it.
        if (key == "Escape") { if (awaitingReplace()) { _replace_pending.clear(); return true; } _cancel(); return true; }
        if (key != "Return") _replace_pending.clear();
        if (key == "Return") { _confirm(); return true; }

        // Arrow navigation in list (only when filename field not focused)
        if (!_fname_focused) {
            if (key == "Up") {
                if (_selected > 0) --_selected;
                // No wrap — stop at top
                _scrollToSelected();
                if (_mode == SAVE && _selected >= 0 && !_entries[_selected].is_dir)
                    _filename_buf = _entries[_selected].name;
                return true;
            }
            if (key == "Down") {
                if (_selected < (int64_t)_entries.size() - 1) ++_selected;
                // No wrap — stop at bottom
                _scrollToSelected();
                if (_mode == SAVE && _selected >= 0 && !_entries[_selected].is_dir)
                    _filename_buf = _entries[_selected].name;
                return true;
            }
        }

        // Filename text editing (SAVE mode, field focused)
        if (_mode == SAVE && _fname_focused) {
            // The name can be replaced under the cursor (a click on a file in the list
            // copies its name here), so bring the cursor back inside it, on a character
            // boundary, before anything indexes with it. Movement and deletion are by
            // whole characters (U-3): file names are not ASCII.
            _fname_cursor = _ui_u8_snap(_filename_buf, ::std::max(int64_t(0), ::std::min(_fname_cursor, (int64_t)_filename_buf.size())));
            if (key == "Backspace") {
                if (_fname_cursor > 0) { int64_t b = _ui_u8_prev(_filename_buf, _fname_cursor); _filename_buf.erase((size_t)b, (size_t)(_fname_cursor - b)); _fname_cursor = b; }
                return true;
            }
            if (key == "Delete") {
                if (_fname_cursor < (int64_t)_filename_buf.size()) _filename_buf.erase((size_t)_fname_cursor, (size_t)(_ui_u8_next(_filename_buf, _fname_cursor) - _fname_cursor));
                return true;
            }
            if (key == "Left"  && _fname_cursor > 0) { _fname_cursor = _ui_u8_prev(_filename_buf, _fname_cursor); return true; }
            if (key == "Right" && _fname_cursor < (int64_t)_filename_buf.size()) { _fname_cursor = _ui_u8_next(_filename_buf, _fname_cursor); return true; }
            if (key == "Home") { _fname_cursor = 0; return true; }
            if (key == "End")  { _fname_cursor = (int64_t)_filename_buf.size(); return true; }
            // Handle Shift+x -> uppercase, plain chars, Space
            ::std::string ch;
            if (key == "Space") ch = " ";
            else if (_ui_u8_one_printable(key)) ch = key;
            else if (key.size() == 7 && key.substr(0,6) == "Shift+") {
                char c = key[6];
                if (c >= 'a' && c <= 'z') { ch = ::std::string(1, (char)(c - 32)); }
                else { switch (c) {
                case '1': ch="!"; break; case '2': ch="@"; break; case '3': ch="#"; break;
                case '4': ch="$"; break; case '5': ch="%"; break; case '6': ch="^"; break;
                case '7': ch="&"; break; case '8': ch="*"; break; case '9': ch="("; break;
                case '0': ch=")"; break; case '-': ch="_"; break; case '=': ch="+"; break;
                case '[': ch="{"; break; case ']': ch="}"; break; case ';': ch=":"; break;
                case ',': ch="<"; break; case '.': ch=">"; break; case '/': ch="?"; break;
                case '`': ch="~"; break; default: ch=::std::string(1,c); break;
                } }
            }
            // 255 bytes is the longest name a Linux file system takes (NAME_MAX)
            if (!ch.empty() && _filename_buf.size() + ch.size() <= 255) { _filename_buf.insert((size_t)_fname_cursor, ch); _fname_cursor += (int64_t)ch.size(); return true; }
        }
        return true;  // swallow all keys while open
    }

    void _scrollToSelected() {
        if (_selected < 0) return;
        int64_t item_y = _selected * LIST_ITEM;
        if (item_y < _scroll_y) _scroll_y = item_y;
        if (item_y + LIST_ITEM > _scroll_y + _list_h()) _scroll_y = item_y + LIST_ITEM - _list_h();
    }

    // _styleFrom — ComponentStyle -> Style, so the dialog can hand a role to
    // drawSurface instead of hand-rolling fills. FileDialog is not a UIElement
    // and has no _autoRole path, but applyComponentVisuals is a free function
    // precisely so window chrome is themed by the same code as the tree. No
    // pinning applies here: chrome has no per-widget setters to protect.
    static Style _styleFrom(const ::Yeet::Graphics::Theme::ComponentStyle& cs) {
        Style s;
        applyComponentVisuals(cs, s, [&](const char* k){ return cs.isSet(k); });
        return s;
    }

    // _drawIcon — folder / page glyphs drawn as vectors, in a 16x13 box.
    //
    // Deliberately NOT a font glyph. The only faces resolveFontPath() reaches
    // are DejaVu and Liberation, neither of which carries U+1F4C1/U+1F4C4, so
    // an emoji renders as .notdef. drawText also estimates advance width from
    // text.size() -- a BYTE count -- so any multi-byte codepoint misaligns
    // centred text as well. Vectors avoid both and let a theme restyle them.
    void _drawIcon(const ::std::shared_ptr<RenderContext>& ctx,
                   int64_t x, int64_t y, bool is_dir, bool outline_only,
                   const ::std::string& fill, const ::std::string& line) {
        if (is_dir) {
            ::std::vector<int64_t> p = {
                x,     y + 12, x,      y + 1,  x + 6,  y + 1,
                x + 8, y + 4,  x + 16, y + 4,  x + 16, y + 12
            };
            if (!outline_only && !fill.empty()) ctx->fillPoly(p, fill);
            if (!line.empty()) ctx->drawPoly(p, line);
        } else {
            ::std::vector<int64_t> p = {
                x + 2,  y,      x + 10, y,      x + 14, y + 4,
                x + 14, y + 13, x + 2,  y + 13
            };
            if (!outline_only && !fill.empty()) ctx->fillPoly(p, fill);
            if (!line.empty()) {
                ctx->drawPoly(p, line);
                ctx->drawLine(x + 10, y,     x + 10, y + 4, line);
                ctx->drawLine(x + 10, y + 4, x + 14, y + 4, line);
            }
        }
    }

    // Full-width band. Corner rounding is no longer this function's problem:
    // the dialog wraps its whole render in RenderContext::RoundedClip, so a
    // band simply draws square and gets cropped to the frame. That replaced a
    // draw-rounded-then-square-the-inner-edge trick which had to be repeated,
    // correctly, by every element that happened to touch an edge.
    void _fillStrip(const ::std::shared_ptr<RenderContext>& ctx,
                    int64_t y, int64_t h, const ::std::string& color) {
        if (color.empty()) return;
        ctx->fillRect(0, y, DLG_W, h, color);
    }

    void render(BLContext& bl, int64_t win_w, int64_t win_h,
                const ::std::function<::std::shared_ptr<RenderContext>(int64_t,int64_t,int64_t,int64_t)>& make_ctx) {
        if (!_open) return;

        // ── Theme colors ─────────────────────────────────────────────────
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_panel = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("panel");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_sl    = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("selectList");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_tb    = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("toolbar");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_ti    = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("textInput");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_pb    = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("primaryButton");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_sb2   = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("secondaryButton");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_lbl   = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("label");
        const ::Yeet::Graphics::Theme::ComponentStyle& _t_dd    = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("Dropdown");
        // fileDialog — an OPTIONAL role owning the dialog's own surface, so a
        // theme can colour the body independently of `panel`. Without it the
        // body was always panel-coloured, which forced a theme to choose
        // between the dialog looking right and every other panel looking
        // right. Header and footer stay on `toolbar`: they are strips, and a
        // theme that wants body and chrome to match simply gives this role the
        // same value -- two roles agreeing, rather than one role guessing.
        ::Yeet::Graphics::Theme::ComponentStyle _t_dlg = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("fileDialog");
        // isSet, NOT emptiness. styleFor() returns a DEFAULT-CONSTRUCTED
        // ComponentStyle for a role a theme does not define, and most colour
        // fields have non-empty defaults (backgroundColor "#2d3748",
        // accentColor "#4299e1", textColor "#e2e8f0"). Testing emptiness
        // therefore always succeeds, the fallback never fires, and every theme
        // WITHOUT the optional role silently gets the hardcoded default --
        // which is exactly how eight of nine themes ended up with a slate-grey
        // dialog body that belonged to none of them.
        //
        // Fields whose default IS empty (borderColor, topColor, bottomColor)
        // happen to work either way; using isSet uniformly means the reader
        // does not have to know which is which.
        ::std::string c_dlg_bg   = _t_dlg.isSet("backgroundColor")
                                 ? _t_dlg.backgroundColor : _t_panel.backgroundColor;
        ::std::string c_dlg_bdr  = _t_dlg.isSet("borderColor") ? _t_dlg.borderColor
                                 : (!_t_panel.borderColor.empty() ? _t_panel.borderColor
                                                                  : _t_panel.accentColor);
        ::std::string c_title_bg = _t_tb.backgroundColor;
        ::std::string c_divider  = c_dlg_bdr;
        ::std::string c_title_txt = _t_tb.textColor.empty() ? _t_panel.textColor : _t_tb.textColor;
        // The nav strip belongs to the HEADER, not the list. It used to take
        // selectList's fill, which made the path bar read as the top of the
        // list rather than the bottom of the title bar.
        ::std::string c_nav_bg   = c_title_bg;
        ::std::string c_path_txt = _t_lbl.textColor;
        ::std::string c_sel_bg   = _t_sl.activeColor;
        ::std::string c_hover_bg = _t_sl.hoverColor;
        // fileIcon — an OPTIONAL role that owns the row icons. A theme that
        // defines it controls fill, outline, and (via an explicit borderWidth
        // of 0) whether icons are filled or outline-only. A theme that omits
        // it still gets working icons, derived from selectList, so no theme
        // has to know the role exists in order to render correctly.
        //
        // isSet is what makes "borderWidth: 0" distinguishable from "unset" --
        // ComponentStyle defaults borderWidth to 0, so the value alone cannot
        // carry the choice.
        ::Yeet::Graphics::Theme::ComponentStyle _t_icon = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("fileIcon");
        ::std::string c_icon_dir  = _t_icon.isSet("backgroundColor")
                                  ? _t_icon.backgroundColor : _t_sl.accentColor;
        ::std::string c_icon_file = _t_icon.isSet("accentColor")
                                  ? _t_icon.accentColor : _t_sl.borderColor;
        ::std::string c_icon_line = _t_icon.isSet("borderColor")
                                  ? _t_icon.borderColor : _t_sl.borderColor;
        bool icon_outline_only = _t_icon.isSet("borderWidth") && _t_icon.borderWidth == 0;

        // Directory and file rows share one text colour. accentColor is a
        // fill/selection token in every other role, and drawing it as text put
        // directory names at 1.75:1 against the list -- and at 1.00:1 on the
        // selected row, where activeColor is ALSO the accent, so the name
        // vanished outright. Folders are distinguished by their icon instead.
        //
        // No per-theme override for directory text yet, deliberately: a theme
        // that emits every ComponentStyle key (as a generated theme does)
        // cannot express "unset", so an override keyed on non-emptiness would
        // fire for every theme that defines the role at all.
        ::std::string c_dir_txt  = _t_sl.textColor;
        ::std::string c_file_txt = _t_sl.textColor;
        ::std::string c_size_txt = _t_lbl.textColor;
        ::std::string c_dd_txt   = _t_dd.isSet("textColor") ? _t_dd.textColor : _t_lbl.textColor;
        ::std::string c_scrollbar = c_divider;
        ::std::string c_fname_bg  = _t_ti.backgroundColor;
        ::std::string c_fname_txt = _t_ti.textColor;
        ::std::string c_fname_bdr = _t_ti.borderColor.empty() ? c_divider : _t_ti.borderColor;
        ::std::string c_fname_foc = _t_pb.backgroundColor;
        ::std::string c_btn_bg    = _t_sb2.backgroundColor;
        ::std::string c_btn_txt   = _t_sb2.textColor;
        ::std::string c_ok_bg     = _t_pb.backgroundColor;
        ::std::string c_ok_txt    = _t_pb.textColor;

        // Dim backdrop, from the SAME role the window-level modal scrim uses.
        // This was 0x88000000 hardcoded, so a theme that set modalScrim got one
        // dimming level for a window modal and a different one for the file
        // dialog -- in the same app, from the same theme. Still two separate
        // modal implementations (the dialog is not a UIElement, so setModal
        // cannot take it), but at least they now agree on how dark dim is.
        {
            const ::Yeet::Graphics::Theme::ComponentStyle& _t_scrim = ::Yeet::Graphics::Theme::ThemeRegistry::instance().styleFor("modalScrim");
            ::std::string scrim = _t_scrim.isSet("backgroundColor")
                                ? _t_scrim.backgroundColor : ::std::string("#0000008c");
            bl.set_fill_style(RenderContext::_parse(scrim));
            bl.set_comp_op(BL_COMP_OP_SRC_OVER);
            bl.fill_rect(BLRect(0, 0, (double)win_w, (double)win_h));
        }

        int64_t dx = _dlg_x(win_w), dy = _dlg_y(win_h);
        auto ctx = make_ctx(dx, dy, DLG_W, DLG_H);

        // Radius comes from the panel role. It used to be a literal 10 here
        // and 6/4/2 further down, which meant a square-cornered theme (win95,
        // terminal, blendy -- all borderRadius 0) could not square the dialog.
        // ComponentStyle carries per-corner radii; fillRoundedRect takes one
        // value, so use the top-left corner as the representative. A dialog
        // with genuinely asymmetric corners would need the per-corner painter.
        // isSet must be asked about the CANONICAL field, not the shorthand.
        // kExpand maps "borderRadius" onto borderRadiusTL/TR/BL/BR and records
        // only those in _setKeys, so isSet("borderRadius") is always false --
        // this silently fell back to panel's radius and blendy's dialog stayed
        // square while its theme plainly said 6. Same trap the kExpand comment
        // warns about, approached from the reading side rather than writing.
        int64_t dlg_r = _t_dlg.isSet("borderRadiusTL") ? _t_dlg.borderRadiusTL
                                                       : _t_panel.borderRadiusTL;
        // Drop shadow OUTSIDE the clip -- it is meant to fall beyond the
        // frame, so cropping it to the frame would erase it entirely.
        //
        // Was a hardcoded #00000066 offset a flat 4,4. Now the shared painter,
        // driven by the role's shadowColor / shadowBlur / shadowOffsetX/Y, so a
        // theme can soften it, harden it, move it, or drop it entirely. A theme
        // that names no shadowColor gets no shadow, which is the same opt-in
        // rule every other widget follows.
        {
            Style s_shadow = _styleFrom(_t_dlg);
            ctx->drawShadow(s_shadow, 0, 0, DLG_W, DLG_H, dlg_r);
        }

        // Everything from here to the end of render() is cropped to the
        // dialog's own rounded frame. Children draw square and in ignorance of
        // the radius; the container does the cropping. At radius 0 the scope
        // allocates nothing and is a straight pass-through.
        RenderContext::RoundedClip _clip(*ctx, 0, 0, DLG_W, DLG_H, dlg_r);

        ctx->fillRect(0, 0, DLG_W, DLG_H, c_dlg_bg);

        // Title bar
        ::std::string title = (_mode == SAVE) ? "Save File" : (_mode == DIRECTORY) ? "Select Folder" : "Open File";
        _fillStrip(ctx, 0, TITLE_H, c_title_bg);
        ctx->fillRect(0, TITLE_H - 1, DLG_W, 1, c_divider);
        ctx->drawText(title, PAD, TITLE_H/2 + 6, 14.0, c_title_txt, ::std::string(""), 0);
        // Close button: a real surface from the secondaryButton role rather
        // than a bare "X" glyph, so it reads as pressable and picks up the
        // theme's button treatment like every other control.
        // No hover state yet: _hovered indexes list rows only, so there is no
        // pointer tracking for chrome inside the dialog. Resting fill for now.
        Style s_close = _styleFrom(_t_sb2);
        ctx->drawSurface(s_close, _close_x(), _close_y(), CLOSE_SZ, CLOSE_SZ, c_btn_bg);
        ctx->drawText("X", _close_x() + CLOSE_SZ/2, _close_y() + CLOSE_SZ/2 + 5,
                      13.0, c_btn_txt, "", 1);

        // Nav bar
        int64_t nav_y = TITLE_H;
        ctx->fillRect(0, nav_y, DLG_W, NAV_H, c_nav_bg);
        ctx->fillRect(0, nav_y + NAV_H - 1, DLG_W, 1, c_divider);
        // Up-one-level. Was drawText("<") in primaryButton.backgroundColor --
        // a FILL token used as a text colour, the same category error that made
        // directory names vanish. On blendy that put it at 1.06:1 against the
        // nav strip. Now a real surface with a solid triangle, so it carries
        // mass and takes its colour from the button role's TEXT field.
        Style s_back = _styleFrom(_t_sb2);
        ctx->drawSurface(s_back, _back_x(), _back_y(), NAV_BTN, NAV_BTN, c_btn_bg);
        int64_t bcx = _back_x() + NAV_BTN / 2, bcy = _back_y() + NAV_BTN / 2;
        ::std::vector<int64_t> tri = {
            bcx - 5, bcy,      bcx + 4, bcy - 6,  bcx + 4, bcy + 6
        };
        ctx->fillPoly(tri, c_btn_txt);
        // The path, shortened from the left to the width there is for it. (It was cut to
        // its last 57 BYTES, wherever that fell — in the middle of a character, too.)
        ::std::string disp_path = _current_path;
        {
            const int64_t avail = DLG_W - PAD - (_back_x() + NAV_BTN + 10);
            ::std::vector<int64_t> po;
            RenderContext::_measure(disp_path, 12.0, ::std::string(), 400, &po);
            if (po.back() > avail) {
                const int64_t room = avail - RenderContext::_width("...", 12.0, ::std::string(), 400);
                size_t cut = disp_path.size();
                for (size_t k = 0; k < disp_path.size(); ++k) {
                    if (((unsigned char)disp_path[k] & 0xC0) == 0x80) continue;       // a character's start only
                    if (po.back() - po[k] <= room) { cut = k; break; }
                }
                disp_path = "..." + disp_path.substr(cut);
            }
        }
        ctx->drawText(disp_path, _back_x() + NAV_BTN + 10, nav_y + NAV_H/2 + 5, 12.0,
                      c_path_txt, ::std::string(""), 0);

        // File list — inset into the body by BODY_PAD on every side, with its
        // own surface and border so it reads as a control the dialog contains.
        int64_t list_top = _list_y();
        int64_t list_x = _list_x(), list_w = _list_w();
        int64_t lh = _list_h();
        // The list region had NO fill of its own: rows were painted straight
        // onto the dialog background, so the "list" was only ever implied by
        // its rows. wellColor gives a theme the recessed-area vocabulary from
        // the Checkbox convention; backgroundColor is the fallback.
        ::std::string c_list_bg = !_t_sl.wellColor.empty()
                                ? _t_sl.wellColor : _t_sl.backgroundColor;
        int64_t list_r = _t_sl.borderRadiusTL;
        if (!c_list_bg.empty())
            ctx->fillRoundedRect(list_x, list_top, list_w, lh, list_r, c_list_bg);
        // Through the RenderContext, not the raw BLContext: inside the
        // RoundedClip scope the rows are drawn into an offscreen buffer, and
        // clipping the window context would clip the wrong surface.
        ctx->pushClip(list_x, list_top, list_w, lh);
        int64_t first = _scroll_y / LIST_ITEM;
        int64_t last  = ::std::min((int64_t)_entries.size(), first + lh / LIST_ITEM + 2);
        for (int64_t i = first; i < last; ++i) {
            auto& e = _entries[i];
            int64_t iy = list_top + i * LIST_ITEM - _scroll_y;
            if (i == _selected) {
                ctx->fillRect(list_x, iy, list_w, LIST_ITEM, c_sel_bg);
            } else if (i == _hovered) {
                ctx->fillRect(list_x, iy, list_w, LIST_ITEM, c_hover_bg);
            }
            ::std::string tc = e.is_dir ? c_dir_txt : c_file_txt;
            // The row fill is known here, so an icon that would land on a
            // same-coloured background falls back to the row's text colour.
            // Without it an accent-filled folder disappears on the accent-
            // filled selected row -- the same collision the [D] prefix had.
            ::std::string row_bg = (i == _selected) ? c_sel_bg
                                 : (i == _hovered)  ? c_hover_bg : c_list_bg;
            ::std::string ifill = e.is_dir ? c_icon_dir : c_icon_file;
            if (!ifill.empty() && ifill == row_bg) ifill = tc;
            ::std::string iline = (!c_icon_line.empty() && c_icon_line == row_bg)
                                ? tc : c_icon_line;
            _drawIcon(ctx, list_x + PAD, iy + (LIST_ITEM - 13) / 2, e.is_dir,
                      icon_outline_only, ifill, iline);
            ctx->drawText(e.name, list_x + PAD + 22, iy + LIST_ITEM/2 + 5, 13.0, tc, ::std::string(""), 0);
            if (!e.is_dir && e.size > 0) {
                ::std::string sz;
                if (e.size >= 1024*1024) sz = ::std::to_string(e.size/1024/1024) + " MB";
                else if (e.size >= 1024) sz = ::std::to_string(e.size/1024) + " KB";
                else sz = ::std::to_string(e.size) + " B";
                ctx->drawText(sz, list_x + list_w - PAD, iy + LIST_ITEM/2 + 5, 11.0, c_size_txt, "", 2);
            }
        }
        ctx->popClip();
        int64_t total_h = (int64_t)_entries.size() * LIST_ITEM;
        if (total_h > lh) {
            int64_t sbH = ::std::max(int64_t(20), lh * lh / total_h);
            int64_t sbY = list_top + (lh - sbH) * _scroll_y / ::std::max(int64_t(1), total_h - lh);
            ctx->fillRoundedRect(list_x + list_w - 6, sbY, 4, sbH, 2, c_scrollbar);
        }
        // The list's own frame, replacing the full-width rule that used to sit
        // under it. Drawn last so rows cannot paint over the border.
        if (!c_divider.empty())
            ctx->drawRoundedRect(list_x, list_top, list_w, lh, list_r, 1.0, c_divider);

        int64_t btn_top = DLG_H - BTN_H;
        if (_mode == SAVE) {
            // Sits in the body, so it aligns with the list rather than running
            // edge to edge, and takes the body fill instead of the header's.
            int64_t fy = list_top + lh + BODY_PAD;
            ctx->drawText("Filename:", list_x, fy + FNAME_H/2 - 4, 12.0, c_path_txt, ::std::string(""), 0);
            int64_t fin_x = list_x + 72, fin_w = list_x + list_w - fin_x;
            Style s_field = _styleFrom(_t_ti);
            ctx->drawSurface(s_field, fin_x, fy, fin_w, FNAME_H - 12, c_fname_bg);
            if (_fname_focused)
                ctx->drawRoundedRect(fin_x, fy, fin_w, FNAME_H - 12,
                                     _t_ti.borderRadiusTL, 2.0, c_fname_foc);
            ctx->drawText(_filename_buf, fin_x + 6, fy + (FNAME_H - 12)/2 + 5, 13.0, c_fname_txt, ::std::string(""), 0);
            // The x of every character boundary, measured from the face the name is drawn
            // in (13px, regular) — was 7px a cell. Built focused or not: the click that
            // focuses the field places the caret from it.
            RenderContext::_measure(_filename_buf, 13.0, ::std::string(), 400, &_fname_x_offsets);
            if (_fname_focused) {
                int64_t fc = ::std::max(int64_t(0), ::std::min(_fname_cursor, (int64_t)_filename_buf.size()));
                int64_t cx = fin_x + 6 + _fname_x_offsets[(size_t)fc];
                ctx->drawLine(cx, fy + 4, cx, fy + FNAME_H - 16, c_fname_foc);
            }
        }

        // Button row
        _fillStrip(ctx, btn_top, BTN_H, c_title_bg);
        ctx->fillRect(0, btn_top, DLG_W, 1, c_divider);
        int64_t bw = DLG_W / 2 - PAD * 2;
        int64_t by = btn_top + (BTN_H - 30) / 2;
        // drawSurface, not fillRoundedRect: the hand-rolled fill discarded
        // topColor/bottomColor, per-edge borders, bevels and the role's own
        // borderRadius, so a dialog button could not match the same role
        // rendered in the widget tree. It also drew a border on Cancel and
        // none on OK -- an asymmetry that read as a theme bug.
        Style s_cancel = _styleFrom(_t_sb2);
        Style s_ok     = _styleFrom(_t_pb);
        ctx->drawSurface(s_cancel, PAD, by, bw, 30, c_btn_bg);
        ctx->drawText(awaitingReplace() ? "Keep" : "Cancel", PAD + bw/2, by + 20, 13.0, c_btn_txt, "", 1);
        ::std::string ok_label = (_mode == SAVE) ? (awaitingReplace() ? "Replace" : "Save") : (_mode == DIRECTORY) ? "Select" : "Open";
        if (awaitingReplace()) {
            // the question, across the foot of the list
            ::std::string q = "\"" + _filename_buf + "\" already exists. Replace it?";
            if (q.size() > 80) q = "A file with this name already exists. Replace it?";
            ctx->fillRect(list_x, list_top + lh - 28, list_w, 28, c_title_bg);
            ctx->fillRect(list_x, list_top + lh - 28, list_w, 1, c_divider);
            ctx->drawText(q, list_x + 8, list_top + lh - 9, 13.0, c_fname_txt, ::std::string(""), 0);
        }
        int64_t ok_x = DLG_W / 2 + PAD;
        ctx->drawSurface(s_ok, ok_x, by, bw, 30, c_ok_bg);
        ctx->drawText(ok_label, ok_x + bw/2, by + 20, 13.0, c_ok_txt, "", 1);

        // ── Filter row ───────────────────────────────────────────────────
        // Present only when the caller supplied filters. One filter renders as
        // a plain indicator; more than one gets a chevron and is clickable.
        // Without this a filter that matches nothing looks like a broken
        // dialog -- folders and no files, with nothing on screen explaining
        // why. Communicating the filter IS the feature.
        if (_hasFilterRow()) {
            int64_t fy = _filter_y();
            ctx->drawText("Filter:", _list_x(), fy + (FILTER_H - 8)/2 + 4, 12.0,
                          c_path_txt, ::std::string(""), 0);
            Style s_ctl = _styleFrom(_t_dd);
            int64_t cx = _filter_ctl_x(), cw = _filter_ctl_w(), ch = FILTER_H - 8;
            ctx->drawSurface(s_ctl, cx, fy, cw, ch, _t_dd.backgroundColor);
            ::std::string lbl = _filterLabel(
                _filters.empty() ? ::std::string()
                                 : _filters[(size_t)::std::max<int64_t>(0, _filter_idx)]);
            ctx->drawText(lbl, cx + 8, fy + ch/2 + 4, 12.0, c_dd_txt, ::std::string(""), 0);
            if (_filters.size() > 1) {
                int64_t ax = cx + cw - 16, ay = fy + ch/2 - 2;
                ::std::vector<int64_t> chev = { ax - 4, ay, ax + 4, ay, ax, ay + 5 };
                ctx->fillPoly(chev, c_dd_txt);
            }
        }

        // Popup last, so it paints over the footer and buttons.
        if (_filter_open && _filters.size() > 1) {
            int64_t px = _filter_ctl_x(), pw = _filter_ctl_w();
            int64_t py = _popup_y(), ph = _popup_h(), rh = _popup_row_h();
            ctx->fillRect(px, py, pw, ph, _t_sl.backgroundColor);
            for (size_t i = 0; i < _filters.size(); ++i) {
                int64_t ry = py + (int64_t)i * rh;
                if ((int64_t)i == _filter_idx)
                    ctx->fillRect(px, ry, pw, rh, _t_sl.activeColor);
                ctx->drawText(_filterLabel(_filters[i]), px + 8, ry + rh/2 + 4, 12.0,
                              _t_sl.textColor, ::std::string(""), 0);
            }
            if (!c_divider.empty())
                ctx->drawRect(px, py, pw, ph, c_divider);
        }

        // Frame LAST. It used to be stroked right after the body fill, before
        // the header and footer bands were painted -- and those bands are full
        // width, so they covered the frame's top and bottom edges. Invisible at
        // radius 0, where the covered pixels were straight anyway; at any
        // rounding the arc gets chewed off. Stroking last is the fix, and it
        // costs nothing.
        if (!c_dlg_bdr.empty())
            ctx->drawRoundedRect(0, 0, DLG_W, DLG_H, dlg_r, 1.0, c_dlg_bdr);
    }
};

// ── FileDialogOverlay — the file dialog as a capturing Overlay (WINDOW-OVERLAYS) ──
// The file dialog, lifted off Window into the overlay stack. It wraps a FileDialog
// wholesale (the ToastOverlay/ToastManager pattern) and presents it through the
// stack, so a dialog now rides the modality queue arbiter — opened while another
// modal is up, it stands in line instead of erupting over it — and its input
// flows through the one overlay path rather than a welded `_file_dialog._open`
// gate in each backend. Window's `showFileDialog`/`showSaveDialog`/… create one,
// set its `onResult` continuation, and `attach:` it; the dialog's `_confirm`/
// `_cancel` fire that continuation and clear `_open`, so `wantsDismiss()` goes true
// and the stack detaches it (promoting the next queued modal).
//
// A self-drawing modal: it owns all input (default `passesPointToTree` == false, so
// the whole tree behind is inert) and draws its own content, exactly as the welded
// dialog did. Input hit-tests need the window size, which only `render` is handed,
// so the last-rendered size is recorded for onClick/onKey/onScroll.
class FileDialogOverlay : public Overlay {
public:
    FileDialog _dlg;
    int64_t _win_w = 0, _win_h = 0;   // recorded at render, used by input hit-tests

    // Pass-throughs mirroring the Window show* entry points, so the backend sets the
    // dialog up and attaches this overlay with one object.
    void setOnResult(::std::shared_ptr<EventHandler> h) { _dlg.setOnResult(::std::move(h)); }
    void show(FileDialog::Mode mode, const ::std::string& start,
              const ::std::string& filter,
              const ::std::string& default_name = "",
              const ::std::vector<::std::string>& filters = {}) {
        _dlg.show(mode, start, filter, default_name, filters);
    }

    bool capturesInput() override { return true; }   // a modal dialog blocks the tree

    void render(const ::std::shared_ptr<RenderContext>& octx) override {
        if (!octx) return;
        BLContext* bl = octx->_ctx;
        if (!bl) return;
        _win_w = octx->width();
        _win_h = octx->height();
        // A per-sub-context at window scale, exactly the shape Window built when it
        // owned the dialog, so FileDialog::render is reused unchanged.
        auto make_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
            return ::std::make_shared<RenderContext>(
                bl, (double)tx, (double)ty, (double)tx, (double)ty,
                (double)(tx + tw), (double)(ty + th));
        };
        _dlg.render(*bl, _win_w, _win_h, make_ctx);
    }

    // Input forwards to the dialog's existing window-coord handlers; a modal
    // consumes everything (the click/key/scroll never reaches the tree).
    bool onClick(UIEvent e) override { _dlg.onClick(e.wx, e.wy, _win_w, _win_h); return true; }
    bool onKey(UIEvent e)   override { _dlg.handleKey(e.stringValue); return true; }
    bool onScroll(int64_t dir, int64_t wx, int64_t wy) override {
        (void)wx; (void)wy; _dlg.onScroll(dir, _win_w, _win_h); return true;
    }
    // _confirm/_cancel fire onResult and clear _open, so the stack detaches us then.
    bool wantsDismiss() override { return !_dlg._open; }

    // ── Yeet constructors ────────────────────────────────────────────────────
    // A program builds one of these and presents it with `[win attach:dlg]`, the
    // same shape as every other overlay — there is no `[win showFileDialog:]`
    // launch verb on Window any more. Each factory makes the overlay, installs the
    // per-open result continuation, and opens the dialog in the right mode; the
    // result arrives in the handler's UIEvent.stringValue (empty on cancel).
    static ::std::shared_ptr<FileDialogOverlay> makeOpen(
            ::std::shared_ptr<EventHandler> h,
            const ::std::string& filter = "", const ::std::string& start = "") {
        auto ov = ::std::make_shared<FileDialogOverlay>();
        ov->setOnResult(::std::move(h));
        ov->show(FileDialog::OPEN, start, filter);
        return ov;
    }
    static ::std::shared_ptr<FileDialogOverlay> makeOpenFiltered(
            ::std::shared_ptr<EventHandler> h,
            const ::std::vector<::std::string>& filters, const ::std::string& start = "") {
        auto ov = ::std::make_shared<FileDialogOverlay>();
        ov->setOnResult(::std::move(h));
        ov->show(FileDialog::OPEN, start, ::std::string(), ::std::string(), filters);
        return ov;
    }
    static ::std::shared_ptr<FileDialogOverlay> makeSave(
            ::std::shared_ptr<EventHandler> h,
            const ::std::string& filename = "", const ::std::string& start = "") {
        auto ov = ::std::make_shared<FileDialogOverlay>();
        ov->setOnResult(::std::move(h));
        ov->show(FileDialog::SAVE, start, "", filename);
        return ov;
    }
    static ::std::shared_ptr<FileDialogOverlay> makeDirectory(
            ::std::shared_ptr<EventHandler> h, const ::std::string& start = "") {
        auto ov = ::std::make_shared<FileDialogOverlay>();
        ov->setOnResult(::std::move(h));
        ov->show(FileDialog::DIRECTORY, start, "");
        return ov;
    }
};

// ── One way to walk the tree ────────────────────
// The window code had a dozen hand-written recursive walks, each naming the container
// kinds it knew about, and they disagreed: copy, cut and paste never looked inside a
// TabView, and the pass that closes an open Dropdown looked only inside plain lists.
// These visit the children of EVERY container kind (all tabs of a TabView, shown or
// not), so a walk that only needs "every element" cannot leave one out.
template <class F>
inline void _ui_each_child(UIElement* el, F&& fn) {
    if (!el) return;
    if (auto* c = dynamic_cast<UIContainerBase*>(el)) for (auto& k : c->_kids) if (k.elem) fn(k.elem);
    if (auto* t = dynamic_cast<TabView*>(el))         for (auto& tb : t->_tabs) if (tb.panel) fn(tb.panel);
    if (auto* z = dynamic_cast<ZStack*>(el)) {
        for (auto& k : z->_kids)      if (k.elem) fn(k.elem);
        for (auto& k : z->_flex_kids) if (k.elem) fn(k.elem);
    }
    if (auto* sv = dynamic_cast<ScrollView*>(el)) if (sv->_child) fn(sv->_child);
    if (auto* sp = dynamic_cast<Splitter*>(el)) { if (sp->_first) fn(sp->_first); if (sp->_second) fn(sp->_second); }
}
inline void _ui_walk(const ::std::shared_ptr<UIElement>& el,
                     const ::std::function<void(const ::std::shared_ptr<UIElement>&)>& fn, int depth = 0) {
    if (!el || depth > 512) return;          // a tree is never this deep; a cycle would be
    fn(el);
    _ui_each_child(el.get(), [&](const ::std::shared_ptr<UIElement>& k) { _ui_walk(k, fn, depth + 1); });
}


// ── Canonical click hit-test ──────────────────────────────────────────────
// The single source of truth for "which widget should receive this click?".
// Every path that locates a clickable under a point and fires onClick
// immediately — the programmatic fireClick(), the modal-input guard, and the
// headless backend — routes through this, so the widget-tree walk cannot drift
// between them again. (The interactive XCB press path and hover keep their own
// walks on purpose: they do more than locate a clickable — press/drag
// bookkeeping, divider-hover state — so they are different operations, not
// copies of this one.) Returns the deepest ENABLED UIClickable under (lx,ly),
// with the point translated into that widget's local space via out_lx/out_ly;
// nullptr if the point hits nothing clickable. Mirrors the _find_ctrl hover
// traversal so the two stay in agreement about the geometry.
// ── Shared tree walks over recorded geometry (UI-HITTEST-PROPOSAL Part 1b) ───────────────────
// These read the _abs_*/_clip/_geom_frame that every container writes at render (Part 1a), so no
// walk re-derives per-container offsets — the drift that let dropdowns in split panes and scrolled
// views land in the wrong place. Free functions (not harvested into the manifest), defined after
// all widget classes so the dynamic_casts see complete types.

// The painted children of a container, in paint order. A container not listed here has none.
inline void _ui_children(UIElement* el, ::std::vector<UIElement*>& out) {
    if (auto* tv = dynamic_cast<TabView*>(el)) {
        if (tv->_active >= 0 && tv->_active < (int64_t)tv->_tabs.size() && tv->_tabs[tv->_active].panel)
            out.push_back(tv->_tabs[tv->_active].panel.get());   // only the active panel is painted
        return;
    }
    if (auto* zst = dynamic_cast<ZStack*>(el)) {
        for (auto& k : zst->_kids)      out.push_back(k.elem.get());
        for (auto& k : zst->_flex_kids) out.push_back(k.elem.get());
        return;
    }
    if (auto* spl = dynamic_cast<Splitter*>(el)) {
        if (spl->_first)  out.push_back(spl->_first.get());
        if (spl->_second) out.push_back(spl->_second.get());
        return;
    }
    if (auto* sv = dynamic_cast<ScrollView*>(el)) {
        if (sv->_child) out.push_back(sv->_child.get());
        return;
    }
    if (auto* ctr = dynamic_cast<UIContainerBase*>(el)) {
        for (auto& k : ctr->_kids) out.push_back(k.elem.get());
        return;
    }
}

// Visit el and every descendant that was painted THIS frame (pre-order). A subtree not painted
// this frame — an inactive tab panel, a child clipped entirely away — carries a stale _geom_frame
// and is skipped, so a reader never hits geometry that isn't on screen.
template <class F>
inline void _ui_walk_painted(UIElement* el, F fn) {
    if (!el || !el->_visible || el->_geom_frame != _ui_geom_frame()) return;
    fn(el);
    ::std::vector<UIElement*> kids;
    _ui_children(el, kids);
    for (auto* k : kids) _ui_walk_painted(k, fn);
}

// The open Dropdown whose popup area contains (ax, ay), or nullptr. The popup sits directly below
// the widget, at the widget's RECORDED absolute origin — so this is correct wherever the dropdown
// lives (split pane, scrolled view, tab), with no offset arithmetic here. Deepest painted match
// wins (pre-order visits ancestors first). Replaces find_open_dd / dd_abs_y / find_popup_click.
inline Dropdown* _ui_open_popup_at(const ::std::vector<ElementEntry>& elems, int64_t ax, int64_t ay) {
    Dropdown* hit = nullptr;
    for (auto& e : elems)
        _ui_walk_painted(e.elem.get(), [&](UIElement* el) {
            auto* dd = dynamic_cast<Dropdown*>(el);
            if (!dd || !dd->_open) return;
            int64_t x0 = dd->_abs_x, y0 = dd->_abs_y + dd->_frame_h;
            int64_t x1 = x0 + dd->_frame_w, y1 = y0 + dd->_popupH();
            if (ax >= x0 && ax < x1 && ay >= y0 && ay < y1) hit = dd;
        });
    return hit;
}

// Scroll chain (UI-HITTEST-PROPOSAL Phase 4): the scrollables (ScrollView / SelectList /
// NumberInput) under a point, outermost first, from recorded geometry — so no walk re-derives
// offsets. The wheel dispatchers iterate it innermost-first and hand off outward at a limit.
inline void _ui_scroll_chain(const ::std::vector<ElementEntry>& elems, int64_t x, int64_t y,
                             ::std::vector<UIElement*>& out) {
    for (auto& e : elems)
        _ui_walk_painted(e.elem.get(), [&](UIElement* el) {
            if (!(dynamic_cast<ScrollView*>(el) || dynamic_cast<SelectList*>(el) || dynamic_cast<NumberInput*>(el)
                  || dynamic_cast<MultiLineTextInput*>(el)))
                return;
            if (x >= el->_clip_x0 && x < el->_clip_x1 && y >= el->_clip_y0 && y < el->_clip_y1)
                out.push_back(el);   // pre-order: ancestors before descendants (outermost first)
        });
}

// Deliver a notch wheel to the innermost scrollable under the point that can move in that
// direction, handing off outward at a limit (Phase 4). `natural` flips ScrollView/SelectList
// (not NumberInput, matching the prior behaviour). Returns true if something consumed it.
inline bool _ui_scroll_notch(const ::std::vector<ElementEntry>& elems, int64_t x, int64_t y,
                             int64_t dir, bool natural) {
    ::std::vector<UIElement*> chain;
    _ui_scroll_chain(elems, x, y, chain);
    int64_t sd = natural ? -dir : dir;
    for (int64_t i = (int64_t)chain.size() - 1; i >= 0; --i) {       // innermost first
        UIElement* el = chain[i];
        if (auto* sv = dynamic_cast<ScrollView*>(el))      { if (sv->kick(sd)) return true; }           // hands off at its limit
        else if (auto* sl = dynamic_cast<SelectList*>(el)) { sl->scrollWheel(sd); return true; }          // void: always consumes
        else if (auto* ni = dynamic_cast<NumberInput*>(el)) { if (ni->scrollWheel(dir)) return true; }    // bool: consumes if the value moved
        else if (auto* ml = dynamic_cast<MultiLineTextInput*>(el)) { if (ml->scrollWheel(sd)) return true; }   // hands off at its limit
    }
    return false;
}

// Smooth (trackpad) scroll — like _ui_scroll_notch but pixel deltas, and only ScrollViews respond
// (matching the prior XI2 path). Hands off outward when the inner view is at its limit.
inline bool _ui_scroll_smooth(const ::std::vector<ElementEntry>& elems, int64_t x, int64_t y,
                              double dpx, bool natural) {
    ::std::vector<UIElement*> chain;
    _ui_scroll_chain(elems, x, y, chain);
    double sd = natural ? -dpx : dpx;
    for (int64_t i = (int64_t)chain.size() - 1; i >= 0; --i) {
        if (auto* sv = dynamic_cast<ScrollView*>(chain[i])) { if (sv->kickBy(sd)) return true; }
        else if (auto* ml = dynamic_cast<MultiLineTextInput*>(chain[i])) {
            if (::std::isfinite(sd) && ml->_scrollPixels((int64_t)::std::max(-1e9, ::std::min(1e9, sd)))) return true;
        }
    }
    return false;
}

// The popup layer (UI-HITTEST-PROPOSAL Phase 3): after the main tree has painted, draw each open
// dropdown's popup at its RECORDED absolute origin, clipped only to the window. Popups then sit on
// top and escape ancestor clipping, so one at the bottom of a ScrollView shows its whole list. Both
// render loops call this as the last step of the main pass (with _ui_defer_popups() held true over
// the tree so render() didn't already draw these inline). Overlay popups are NOT handled here — an
// overlay paints under its own full-window clip, so its dropdowns draw inline and correctly.
inline void _ui_draw_popup_layer(BLContext* bl, const ::std::vector<ElementEntry>& elems,
                                  int64_t win_w, int64_t win_h) {
    for (auto& e : elems)
        _ui_walk_painted(e.elem.get(), [&](UIElement* el) {
            auto* dd = dynamic_cast<Dropdown*>(el);
            if (!dd || !dd->_open || dd->_items.empty()) return;
            auto ctx = ::std::make_shared<RenderContext>(
                bl, dd->_abs_x, dd->_abs_y, 0.0, 0.0, (double)win_w, (double)win_h);
            dd->renderPopup(ctx);
        });
}

inline UIClickable* _ui_hit_clickable(const ::std::shared_ptr<UIElement>& elem,
                                      int64_t lx, int64_t ly,
                                      int64_t& out_lx, int64_t& out_ly) {
    if (!elem || !elem->_visible) return nullptr;  // invisible subtree: no pointer events

    // TabView: the bar switches tabs via handleClick (not onClick), so it is not
    // a target here; recurse into the active panel's content instead.
    if (auto* tv = dynamic_cast<TabView*>(elem.get())) {
        if (!(lx >= 0 && lx < tv->_frame_w && ly >= 0 && ly < tv->_tab_h)
            && !tv->_tabs.empty() && tv->_tabs[tv->_active].panel) {
            int64_t py = ly - tv->_tab_h;
            if (py >= 0) return _ui_hit_clickable(tv->_tabs[tv->_active].panel, lx, py, out_lx, out_ly);
        }
        return nullptr;
    }
    // ZStack: topmost-first — flex children, then fixed children.
    if (auto* zst = dynamic_cast<ZStack*>(elem.get())) {
        int64_t W = zst->_frame_w, H = zst->_frame_h;
        for (int64_t i = (int64_t)zst->_flex_kids.size() - 1; i >= 0; --i) {
            auto& k = zst->_flex_kids[i];
            int64_t kx=(int64_t)(k.fx*W), ky=(int64_t)(k.fy*H), kw=(int64_t)(k.fw*W), kh=(int64_t)(k.fh*H);
            if (lx>=kx && lx<kx+kw && ly>=ky && ly<ky+kh)
                if (auto* r = _ui_hit_clickable(k.elem, lx-kx, ly-ky, out_lx, out_ly)) return r;
        }
        for (int64_t i = (int64_t)zst->_kids.size() - 1; i >= 0; --i) {
            auto& k = zst->_kids[i];
            if (lx>=k.x && lx<k.x+k.w && ly>=k.y && ly<k.y+k.h)
                if (auto* r = _ui_hit_clickable(k.elem, lx-k.x, ly-k.y, out_lx, out_ly)) return r;
        }
        return nullptr;
    }
    // Splitter: delegate to whichever pane the point lands in (the divider is a
    // drag handle, not a click target).
    if (auto* spl = dynamic_cast<Splitter*>(elem.get())) {
        if (spl->_horizontal) {
            if (lx < spl->_div_pos && spl->_first)
                return _ui_hit_clickable(spl->_first, lx, ly, out_lx, out_ly);
            if (lx >= spl->_div_pos + spl->_div_w && spl->_second)
                return _ui_hit_clickable(spl->_second, lx - spl->_div_pos - spl->_div_w, ly, out_lx, out_ly);
        } else {
            if (ly < spl->_div_pos && spl->_first)
                return _ui_hit_clickable(spl->_first, lx, ly, out_lx, out_ly);
            if (ly >= spl->_div_pos + spl->_div_w && spl->_second)
                return _ui_hit_clickable(spl->_second, lx, ly - spl->_div_pos - spl->_div_w, out_lx, out_ly);
        }
        return nullptr;
    }
    // ScrollView: translate through the scroll offset into the child's space.
    if (auto* sv = dynamic_cast<ScrollView*>(elem.get())) {
        if (sv->_child) {
            int64_t clx, cly;
            if (sv->_hitScroll(lx, ly, clx, cly))
                return _ui_hit_clickable(sv->_child, clx, cly, out_lx, out_ly);
        }
        return nullptr;
    }
    // Generic container: recurse into the child under the point.
    if (auto* ctr = dynamic_cast<UIContainerBase*>(elem.get())) {
        int64_t ci = ctr->_hitChild(lx, ly);
        if (ci >= 0) {
            auto& kid = ctr->_kids[ci];
            if (auto* r = _ui_hit_clickable(kid.elem, lx - kid.x, ly - kid.y, out_lx, out_ly)) return r;
        }
    }
    // Leaf: an enabled clickable is a hit.
    if (auto* cl = dynamic_cast<UIClickable*>(elem.get())) {
        if (elem->_enabled) { out_lx = lx; out_ly = ly; return cl; }
    }
    return nullptr;
}

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#undef YEET_GET
#undef YEET_SET

}  // namespace Yeet::Graphics::UI
