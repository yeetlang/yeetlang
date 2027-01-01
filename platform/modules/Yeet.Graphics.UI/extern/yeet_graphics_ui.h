// yeet_graphics_ui.h — Yeet Standard Library: Yeet.Graphics.UI (XCB windowing backend)
// Requires: import Yeet.Graphics.UI: <names>;
// Platform: Linux (XCB + Blend2D)
//
// The backend-agnostic widgets now live in yeet_graphics_ui_widgets.h (included
// below). This file is the XCB-specific Window: window/connection setup, the
// event loop, input handling, and presenting the rendered surface to X.
// Dependencies: yeet_graphics_ui_widgets.h (+ its deps)
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_frame.h"     // decide_frame() — pure per-frame scheduler (T5)
#include "yeet_graphics_ui_backend.h"   // WindowBackend seam (T5) — the XCB Window implements it
#include "yeet_graphics_ui_driver.h"    // FrameDriver — backend↔EventLoop merge (T5 Step 3c; opt-in)
#include "yeet_graphics_ui_present.h"   // prgb32_to_bitmap — UI → GL present bridge
#include "yeet_graphics_ui_keymap.h"    // the user's keyboard layout (libxkbcommon, loaded at run time) — U-12
#include <optional>                     // run()'s lazily-created FrameDriver (driver path)
#include <map>                          // _xi_scroll (Sieve: Core no longer includes <regex>, which had supplied <map> transitively)
#include <cstdlib>                      // getenv — YEET_UI_LOOP loop-path toggle

// XCB windowing headers — must precede namespace.
//
// NOTE — libxcb-xinput-dev is a hard *compile-time* dependency of the windowed
// UI backend because <xcb/xinput.h> is included here UNCONDITIONALLY. The
// XInput2 *usage* further down is all #ifdef HAVE_XCB_XINPUT-guarded, and yeetc
// only defines that flag (and links -lxcb-xinput) when it detects the header —
// so the feature and the library link are optional, but this include is not.
//
// This is deliberate: we keep XInput required rather than truly optional.
// Gating this include behind #ifdef HAVE_XCB_XINPUT would let windowed UI build
// without the header, at the cost of coarse button-4/5 wheel scroll instead of
// smooth XInput2 trackpad scroll. Keeping it unconditional means every windowed
// build has smooth scroll and one uniform dependency set (install_deps.sh
// installs it; check_deps.sh flags it). Headless builds are unaffected — they
// use yeet_graphics_ui_headless.h, which has no XCB dependency at all.
#include <xcb/xcb.h>
#include <xcb/xinput.h>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9); widgets.h (included above)
// defines and #undefs its own copy, so these are redefined here for this header's Window marks.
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

namespace Yeet::Graphics::UI {
class Window : public IFocusManager, public backend::WindowBackend {
public:
    struct Rect {
        double x, y, w, h;
        ::std::string color;
        ::std::function<void()> cb;
    };

    xcb_connection_t*   _conn = nullptr;
    xcb_window_t        _win  = 0;
    xcb_screen_t*       _screen = nullptr;
    xcb_atom_t          _wm_delete_window = 0;
    xcb_atom_t          _wm_protocols     = 0;
    // Clipboard atoms
    xcb_atom_t          _atom_clipboard = 0;   // CLIPBOARD selection
    xcb_atom_t          _atom_utf8      = 0;   // UTF8_STRING type
    xcb_atom_t          _atom_targets   = 0;   // TARGETS (capability query)
    xcb_atom_t          _atom_xsel_data = 0;   // XSEL_DATA — our paste property
    ::std::string         _clipboard_text;       // text we own on the clipboard
    // Blend2D XCB surface + context for all drawing
    BLImageData         _img_data {};
    BLImage             _bl_image;
    BLContext           _bl_ctx;
    int64_t             _win_w = 0, _win_h = 0;
    bool                _headless = false;
    ::std::string         _bg_color = "#000000";
    bool                _natural_scroll = false;  // mouse-wheel direction: false = traditional (wheel forward scrolls toward top), true = macOS-style natural
    xcb_gcontext_t      _gc = 0;  // kept for xcb_put_image
    ::std::vector<Rect> _rects;
    ::std::vector<ElementEntry> _elements;  // protocol-based UI elements
    UIControl*   _hover_ctrl  = nullptr;  // deepest hovered UIControl leaf
    UIClickable* _press_ctrl  = nullptr;  // widget currently being pressed (BUTTON_PRESS → BUTTON_RELEASE)
    // Owning shared_ptrs that keep _hover_ctrl / _press_ctrl alive while the window
    // tracks them. Without these, replacing a vlist (e.g. convList reload) frees the
    // UIControl while the raw pointer still dangles → SIGSEGV on next mouse event.
    ::std::shared_ptr<UIElement> _hover_ctrl_owner;
    ::std::shared_ptr<UIElement> _press_ctrl_owner;
    int64_t _press_lx = 0, _press_ly = 0;  // widget-local coords at press time
    int64_t _mouse_x = 0, _mouse_y = 0;  // last known cursor position
    ::std::atomic<bool> _modal_active{false};  // when true: only topmost element gets input; atomic for thread-safe setModalActive
    Tooltip _tooltip;
    ContextMenu _ctx_menu;  // window-owned context menu
    // The file dialog is no longer a welded member (WINDOW-OVERLAYS): it is a
    // FileDialogOverlay on the overlay stack, created and attached by the show*
    // methods above.
    // ── Overlay stack ───────────────────────────
    // Modality queue policy centralized in OverlayStack (widgets.h); this backend
    // just embeds it and supplies the draw surface + wake. Mirrors the headless
    // backend (both are separate classes, not a base + subclass).
    OverlayStack _overlay_stack;
    void attachOverlay(::std::shared_ptr<Overlay> o) {
        _overlay_stack.attach(o);
        _bg_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void detachOverlay(const ::std::shared_ptr<Overlay>& o) {
        _overlay_stack.detach(o);
        _bg_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    bool _overlayCapturesInput() const { return _overlay_stack.capturesInput(); }
    void _renderOverlays() {
        if (_overlay_stack.empty()) return;
        auto octx = ::std::make_shared<RenderContext>(
            &_bl_ctx, 0.0, 0.0, 0.0, 0.0, (double)_win_w, (double)_win_h);
        _overlay_stack.render(octx);
    }
    MenuBar* _menubar = nullptr;  // optional top menu bar (not owned)
    int64_t _menubar_h() const { return _menubar ? _menubar->_height : 0; }
    UIControl*   _drag_ctrl  = nullptr;  // control currently being dragged
    ScrollView*  _sv_drag    = nullptr;  // scrollbar being dragged
    Splitter*    _spl_drag   = nullptr;  // splitter being dragged
    ::std::shared_ptr<UIElement> _drag_ctrl_owner;
    ::std::shared_ptr<UIElement> _sv_drag_owner;
    ::std::shared_ptr<UIElement> _spl_drag_owner;
    int64_t _spl_drag_start_mouse = 0;  // mouse coord at drag start
    double  _spl_drag_start_ratio  = 0.0;  // ratio at drag start

    // ── XInput2 smooth scroll tracking ───────────────────────────────────
    int _xi_opcode = 0;  // XI2 major opcode (0 = extension unavailable)
    struct XiScrollInfo {
        double   increment  = 1.0;  // valuator units per 'click' (from device info)
        bool     is_vertical = true;
        double   last_value  = 0.0;
        bool     initialized = false;
    };
    // device_id → valuator_number → scroll info
    ::std::map<uint16_t, ::std::map<uint16_t, XiScrollInfo>> _xi_scroll;

    int64_t _drag_origin_x = 0, _drag_origin_y = 0;  // window coords of mousedown
    bool _bg_dirty = true;  // background color changed — force full repaint
    bool _close_requested = false;  // set by close() to exit the event loop
    bool _close_on_escape  = false; // opt-in Escape-to-close (setCloseOnEscape)
    ::std::string _pending_theme;          // non-empty = reload this theme at top of next loop iteration
    ::std::string _pending_theme_content;  // non-empty = reload from embedded string at top of next loop
    void showContextMenu(const ContextMenu& menu) {
        // Lane funnel (serialized Window, C.5 native tail): off the UI thread,
        // marshal to the main lane instead of mutating _ctx_menu and calling
        // _redraw() against the render walk. `menu` is copied by value into the
        // closure so the queued apply never outlives the caller's reference.
        if (!UIQueue::instance().on_ui_thread()) {
            ContextMenu menuCopy = menu;
            UIQueue::instance().push([this, menuCopy]() mutable { this->showContextMenu(menuCopy); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        _ctx_menu = menu;
        _ctx_menu.show(_mouse_x, _mouse_y, _win_w, _win_h);
        _tooltip.hide();  // hide tooltip when context menu opens
        _bg_dirty = true; _redraw();
    }

    // The dialog result is delivered to the per-call `onResult` handler instead
    // of a ControlBus topic: the chosen path arrives in UIEvent.stringValue, and
    // an empty stringValue signals cancel. Passing the handler at the call site
    // (rather than a persistent setter) preserves the old per-open routing — each
    // open/save/directory request carries its own continuation.
    // The file-dialog launch verbs are gone from Window (WINDOW-OVERLAYS): a program
    // builds a FileDialogOverlay (its static makeOpen/makeSave/makeDirectory
    // factories, exposed to Yeet as [FileDialogOverlay open:…]/save:/directory:) and
    // presents it with [win attach:dlg], like every other overlay. The dialog rides
    // the overlay stack's queue arbiter; its result arrives via the overlay's own
    // onResult continuation.
    // setModalActive: safe to call from any thread.
    // Atomically sets the modal flag and wakes the event loop for a repaint.
    void setModalActive(bool active) {
        _modal_active.store(active, ::std::memory_order_release);
        _bg_dirty = true;
        if (_wake_fd >= 0) _wake();
    }
    void setMenuBar(MenuBar& bar) {
        // Lane funnel (serialized Window, C.5 native tail): off the UI thread,
        // marshal. `bar` is captured by pointer — it must outlive the window,
        // which is already the contract for _menubar (a borrowed pointer held
        // for the window's life; see the original body below).
        if (!UIQueue::instance().on_ui_thread()) {
            MenuBar* barPtr = &bar;
            UIQueue::instance().push([this, barPtr]() { this->setMenuBar(*barPtr); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        _menubar = &bar;
        // Apply theme colours from ThemeRegistry if available
        auto& _treg = ::Yeet::Graphics::Theme::ThemeRegistry::instance();
        {
            auto applyRole = [&](const ::std::string& role, ::std::string& out_bg, ::std::string& out_text,
                ::std::string& out_hover_bg, ::std::string& out_hover_text) {
                if (!_treg.hasRole(role)) return;
                ::Yeet::Graphics::Theme::ComponentStyle cs = _treg.styleFor(role);
                if (!cs.backgroundColor.empty()) out_bg        = cs.backgroundColor;
                if (!cs.textColor.empty())       out_text       = cs.textColor;
                if (!cs.hoverColor.empty())      out_hover_bg   = cs.hoverColor;
                if (!cs.hoverTextColor.empty())  out_hover_text = cs.hoverTextColor;
            };
            // bar background/text
            applyRole("menuBar", bar._bg, bar._text, bar._hover_bg, bar._hover_text);
            // dropdown colours from menuBarDropdown role
            if (_treg.hasRole("menuBarDropdown")) {
                ::Yeet::Graphics::Theme::ComponentStyle dc = _treg.styleFor("menuBarDropdown");
                if (!dc.backgroundColor.empty()) bar._drop_bg       = dc.backgroundColor;
                if (!dc.borderColor.empty())     bar._drop_border    = dc.borderColor;
                if (!dc.textColor.empty())       bar._drop_text      = dc.textColor;
                if (!dc.hoverColor.empty())      bar._drop_hover     = dc.hoverColor;
                if (!dc.disabledColor.empty())   bar._drop_disabled  = dc.disabledColor;
                if (!dc.accentColor.empty())     bar._drop_shortcut  = dc.accentColor;
            }
            // fallbacks if roles not defined
            if (bar._bg.empty())           bar._bg           = "#252f42";
            if (bar._text.empty())         bar._text         = "#dde6f5";
            if (bar._hover_bg.empty())     bar._hover_bg     = "#3a4a6a";
            if (bar._hover_text.empty())   bar._hover_text   = "#ffffff";
            if (bar._drop_bg.empty())      bar._drop_bg      = "#1e2535";
            if (bar._drop_border.empty())  bar._drop_border  = "#4a5a7a";
            if (bar._drop_text.empty())    bar._drop_text    = "#dde6f5";
            if (bar._drop_hover.empty())   bar._drop_hover   = "#2a4a7a";
            if (bar._drop_disabled.empty()) bar._drop_disabled = "#555566";
            if (bar._drop_shortcut.empty()) bar._drop_shortcut = "#6a8aaa";
        }
        _bg_dirty = true;
    }
    int _wake_fd = -1;  // eventfd — async threads write here to wake the event loop
    Style _style = _yeetDefaultStyle();  // propagated to all children on addChild

    void reloadTheme(const ::std::string& path) {
        _pending_theme = path;  // defer to top of next event loop iteration
        if (_wake_fd >= 0) _wake();  // ensure event loop wakes up
    }
    // reloadThemeStr: load a theme from an embedded JSON string (e.g. Payload::get()).
    // Deferred to the top of the event loop — safe to call from any thread.
    void reloadThemeStr(const ::std::string& json) {
        if (json.empty()) return;
        _pending_theme_content = json;
        _pending_theme.clear();  // content takes priority over path
        if (_wake_fd >= 0) _wake();
    }
    // toast() retired (WINDOW-OVERLAYS): toast is now ToastOverlay, an attached
    // Overlay — Window no longer owns it.
    void onRightClick(::std::function<void()> cb) {
        _right_click_handlers.push_back(::std::move(cb));
    }

    // Window-level menu selection handler. Menubar and context-menu item
    // activation (mouse or keyboard) both funnel here; the chosen item's key is
    // delivered in UIEvent.stringValue. This replaces the former per-item
    // ControlBus publish of the key: the menu no longer touches the bus, and a
    // single window-owned handler switches on the globally-unique item key,
    // exactly as subscribers keyed on that topic did before.
    ::std::shared_ptr<EventHandler> _on_menu_select;
    void setOnMenuSelect(::std::shared_ptr<EventHandler> h) { _on_menu_select = ::std::move(h); }
    void _fireMenuSelect(const ::std::string& key) {
        if (!_on_menu_select) return;
        UIEvent ev; ev.type = UIEventType::SelectionChanged; ev.stringValue = key;
        _on_menu_select->fire(ev);
    }
    void _doReloadTheme() {
        // ── Content path (reloadThemeStr) ────────────────────────
        if (!_pending_theme_content.empty()) {
            ::std::string content = _pending_theme_content; _pending_theme_content.clear();
            ::Yeet::Graphics::Theme::ThemeRegistry::clearStyles();
            ::Yeet::Graphics::Theme::ThemeRegistry::instance().loadFromString(content);
            _applyThemeToMenubar();
            _applyThemeToChrome();
            { ::std::unordered_set<UIElement*> _visited;
              for (auto& entry : _elements) _reapplyRoles(entry.elem, _visited); }
            for (auto& entry : _elements) _markAllDirty(entry.elem);
            _bg_dirty = true; _redraw(); return;
        }
        // ── File path (reloadTheme) ───────────────────────────────
        if (_pending_theme.empty()) return;
        ::std::string path = _pending_theme; _pending_theme.clear();
        ::Yeet::Graphics::Theme::ThemeRegistry::instance().loadFromFile(path);
        _applyThemeToMenubar();
        _applyThemeToChrome();
        { ::std::unordered_set<UIElement*> _visited;
          for (auto& entry : _elements) _reapplyRoles(entry.elem, _visited); }
        for (auto& entry : _elements) _markAllDirty(entry.elem);
        _bg_dirty = true; _redraw();
    }
    // Apply current ThemeRegistry colours to the menubar (if attached).
    // Theme the window chrome that lives OUTSIDE the widget tree. MenuBar has
    // had this treatment for a while; ContextMenu/Tooltip/ToastManager/
    // FileDialog are in the same position — value members of Window, not
    // UIElements — so _reapplyRoles cannot reach them either. Rather than
    // promote them (which would mean heap allocation, layout participation and
    // hit-testing for things that only ever draw on top), they get their roles
    // applied here, through the same applyComponentVisuals the widget tree uses.

    // Window-level modal scrim is gone (WINDOW-OVERLAYS): the welded
    // setModal:/setScrim:/clearModal + _renderScrim were replaced by the generic
    // native ModalOverlay (widgets.h), presented through the overlay stack via
    // [win attach:modal] / [win detach:modal]. The scrim colour it draws still
    // resolves from the modalScrim theme role, now inside the overlay itself, so a
    // live theme switch applies there instead of here.

    void _applyThemeToChrome() {
        auto& tr = ::Yeet::Graphics::Theme::ThemeRegistry::instance();
        auto fill = [&](const char* role, Style& st, Style base) {
            // Reset FIRST. A theme that omits this role must fall back to the
            // built-in default, not silently keep the outgoing theme's chrome.
            st = base;
            if (!tr.hasRole(role)) return;
            ::Yeet::Graphics::Theme::ComponentStyle cs = tr.styleFor(role);
            // Chrome has no per-widget setters, so nothing can be pinned and
            // the predicate is a plain presence test.
            applyComponentVisuals(cs, st, [&](const char* k) { return cs.isSet(k); });
        };
        fill("ContextMenu", _ctx_menu.style, ContextMenu::defaultStyle());
        fill("Tooltip",     _tooltip.style,   Tooltip::defaultStyle());
    }

    void _applyThemeToMenubar() {
        if (!_menubar) return;
        auto& tr = ::Yeet::Graphics::Theme::ThemeRegistry::instance();
        auto pick = [&](const ::std::string& role, ::std::string& bg, ::std::string& text,
                        ::std::string& hbg, ::std::string& htext) {
            if (!tr.hasRole(role)) return;
            auto cs = tr.styleFor(role);
            if (!cs.backgroundColor.empty()) bg    = cs.backgroundColor;
            if (!cs.textColor.empty())       text  = cs.textColor;
            if (!cs.hoverColor.empty())      hbg   = cs.hoverColor;
            if (!cs.hoverTextColor.empty())  htext = cs.hoverTextColor;
        };
        pick("menuBar", _menubar->_bg, _menubar->_text, _menubar->_hover_bg, _menubar->_hover_text);
        if (tr.hasRole("menuBarDropdown")) {
            auto dc = tr.styleFor("menuBarDropdown");
            if (!dc.backgroundColor.empty()) _menubar->_drop_bg      = dc.backgroundColor;
            if (!dc.borderColor.empty())     _menubar->_drop_border   = dc.borderColor;
            if (!dc.textColor.empty())       _menubar->_drop_text     = dc.textColor;
            if (!dc.hoverColor.empty())      _menubar->_drop_hover    = dc.hoverColor;
            if (!dc.disabledColor.empty())   _menubar->_drop_disabled = dc.disabledColor;
            if (!dc.accentColor.empty())     _menubar->_drop_shortcut = dc.accentColor;
        }
    }
    void setStyle(const Style& s) { _style = s; }

    // _wake: called from any thread to interrupt the event loop's select().
    // Uses the eventfd (_wake_fd) created in create().
    void _wake() {
        if (_wake_fd < 0) return;
        uint64_t v = 1;
        (void)write(_wake_fd, &v, sizeof(v));
    }

    // Recursively check if an element or any of its container children is dirty.
    static bool _isDirty(const ::std::shared_ptr<UIElement>& elem) {
        if (elem->_dirty) return true;
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) for (auto& k : ctr->_kids) if (_isDirty(k.elem)) return true;
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) { for (auto& k : zst->_kids) if (_isDirty(k.elem)) return true;
                 for (auto& k : zst->_flex_kids) if (_isDirty(k.elem)) return true; }
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) { for (auto& t : tv->_tabs) if (t.panel && _isDirty(t.panel)) return true; }
        auto* sv = dynamic_cast<ScrollView*>(elem.get());
        if (sv && sv->_child && _isDirty(sv->_child)) return true;
        auto* spl = dynamic_cast<Splitter*>(elem.get());
        if (spl) { if (spl->_first && _isDirty(spl->_first)) return true;
                  if (spl->_second && _isDirty(spl->_second)) return true; }
        return false;
    }

    // Clear dirty flags recursively after a repaint.
    static void _clearDirty(const ::std::shared_ptr<UIElement>& elem) {
        elem->_dirty = false;
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) for (auto& k : ctr->_kids) _clearDirty(k.elem);
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) { for (auto& k : zst->_kids) _clearDirty(k.elem);
                 for (auto& k : zst->_flex_kids) _clearDirty(k.elem); }
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) { for (auto& t : tv->_tabs) if (t.panel) _clearDirty(t.panel); }
        auto* sv = dynamic_cast<ScrollView*>(elem.get());
        if (sv && sv->_child) _clearDirty(sv->_child);
        auto* spl = dynamic_cast<Splitter*>(elem.get());
        if (spl) { if (spl->_first) _clearDirty(spl->_first); if (spl->_second) _clearDirty(spl->_second); }
    }

    // Mark dirty recursively (e.g. after a resize).
    static void _markAllDirty(const ::std::shared_ptr<UIElement>& elem) {
        if (!elem) return;
        elem->_dirty = true;
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) for (auto& k : ctr->_kids) _markAllDirty(k.elem);
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) { for (auto& k : zst->_kids) _markAllDirty(k.elem);
                 for (auto& k : zst->_flex_kids) _markAllDirty(k.elem); }
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) { for (auto& t : tv->_tabs) if (t.panel) _markAllDirty(t.panel); }
        auto* sv = dynamic_cast<ScrollView*>(elem.get());
        if (sv && sv->_child) _markAllDirty(sv->_child);
        auto* spl = dynamic_cast<Splitter*>(elem.get());
        if (spl) { if (spl->_first) _markAllDirty(spl->_first); if (spl->_second) _markAllDirty(spl->_second); }
    }
    // Recursively re-apply stored roles after a theme change.
    static void _reapplyRoles(const ::std::shared_ptr<UIElement>& elem,
        ::std::unordered_set<UIElement*>& visited) {
        if (!elem) return;
        if (!visited.insert(elem.get()).second) return;  // already visited
        if (!elem->_role.empty()) elem->applyRole(elem->_role);
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) for (auto& k : ctr->_kids) if (k.elem) _reapplyRoles(k.elem, visited);
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) { for (auto& k : zst->_kids) if (k.elem) _reapplyRoles(k.elem, visited);
                  for (auto& k : zst->_flex_kids) if (k.elem) _reapplyRoles(k.elem, visited); }
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) for (auto& t : tv->_tabs) if (t.panel) _reapplyRoles(t.panel, visited);
        auto* sv = dynamic_cast<ScrollView*>(elem.get());
        if (sv && sv->_child) _reapplyRoles(sv->_child, visited);
        auto* sp = dynamic_cast<Splitter*>(elem.get());
        if (sp) { if (sp->_first)  _reapplyRoles(sp->_first,  visited);
                  if (sp->_second) _reapplyRoles(sp->_second, visited); }
    }

    // ── Window timer registry ────────────────────────────────────────────
    // Each registered handler fires onTick() at its interval.
    // WindowTimerHandler conformers also get onWindowClose() before shutdown.
    struct _WinTimerEntry {
        ::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> handler;
        int64_t interval_ms;
        int64_t next_ms;
        bool    running = false;
    };
    ::std::vector<_WinTimerEntry> _timers;

    static int64_t _now_ms() {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
    }

    void registerTimer_withInterval(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h, int64_t ms) {
        // Remove any existing entry for this handler
        _timers.erase(::std::remove_if(_timers.begin(), _timers.end(),
            [&](const auto& e){ return e.handler == h; }), _timers.end());
        _timers.push_back({ h, ms, _now_ms() + ms, false });
    }

    void startTimer(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h) {
        for (auto& e : _timers)
            if (e.handler == h) { e.running = true; e.next_ms = _now_ms() + e.interval_ms; break; }
    }

    void stopTimer(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h) {
        for (auto& e : _timers)
            if (e.handler == h) { e.running = false; break; }
    }

    void cancelTimer(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h) {
        _timers.erase(::std::remove_if(_timers.begin(), _timers.end(),
            [&](const auto& e){ return e.handler == h; }), _timers.end());
    }

    // close() — signal the event loop to exit on its next iteration.
    void close() { _close_requested = true; }
    // Opt-in Escape-to-close. Off by default so apps that register no key
    // handler aren't surprised by Escape quitting the window.
    void setCloseOnEscape(bool v) { _close_on_escape = v; }

    // Key handlers — called on every key press with a human-readable key name.
    ::std::vector<::std::function<void(UIEvent)>> _key_handlers;
    // U-12: the server's keymap. When it is available keys are named from it; when it is
    // not (no libxkbcommon, no XKB) `_keycode_to_string` below — a US layout — is used.
    UIKeymap _keymap;
    int64_t  _keymap_checked_ms = 0;
    ::std::vector<::std::function<void()>> _right_click_handlers;
    void addKeyHandler(::std::function<void(UIEvent)> cb) {
        _key_handlers.push_back(::std::move(cb));
    }

    // addKeyHandlerRaw: type-erases a generic lambda (auto& ev) into
    // ::std::function<void(UIEvent)> via an explicit capturing wrapper.
    template<typename F>
    void addKeyHandlerRaw(F fn) {
        _key_handlers.push_back(
            ::std::function<void(UIEvent)>([fn = ::std::move(fn)](UIEvent ev) mutable { fn(ev); }));
    }
    // [win onKey:null] — drop every window-level key handler, the same explicit
    // `:null` clear the widget on<Event>: selectors have (there was no clear
    // before: handlers only ever accumulated). The focused-control routing and
    // Tab cycling are unaffected; they don't live in _key_handlers.
    void clearKeyHandlers() { _key_handlers.clear(); }

    // _keycode_to_string: translate an X11 keycode + modifier state to a string.
    // shift=true when Shift is held (kp->state & 0x1).
    // caps=true when CapsLock is active (kp->state & 0x2).
    static ::std::string _keycode_to_string(uint8_t kc, bool shift, bool caps = false) {
    // CapsLock inverts letter case but not symbols — treat as shift for letters only
    bool letter_shift = shift ^ caps;  // XOR: caps inverts shift for letters
        // Symbols: only Shift (not CapsLock) affects these
        if (shift) {
            switch (kc) {
            case 10: return "!"; case 11: return "@"; case 12: return "#";
            case 13: return "$"; case 14: return "%"; case 15: return "^";
            case 16: return "&"; case 17: return "*"; case 18: return "(";
            case 19: return ")"; case 20: return "_"; case 21: return "+";
            case 34: return "{"; case 35: return "}";
            case 47: return ":"; case 48: return "\""; case 51: return "|";
            case 59: return "<"; case 60: return ">"; case 61: return "?";
            default: break;
            }
        }
        // Letters: Shift XOR CapsLock
        if (letter_shift) {
            switch (kc) {
            case 24: return "Q"; case 25: return "W"; case 26: return "E";
            case 27: return "R"; case 28: return "T"; case 29: return "Y";
            case 30: return "U"; case 31: return "I"; case 32: return "O";
            case 33: return "P";
            case 38: return "A"; case 39: return "S"; case 40: return "D";
            case 41: return "F"; case 42: return "G"; case 43: return "H";
            case 44: return "J"; case 45: return "K"; case 46: return "L";
            case 52: return "Z"; case 53: return "X"; case 54: return "C";
            case 55: return "V"; case 56: return "B"; case 57: return "N";
            case 58: return "M";
            default: break;
            }
        }
        // Unshifted (or shift doesn't change the key)
        switch (kc) {
        // Number row
        case 10: return "1"; case 11: return "2"; case 12: return "3";
        case 13: return "4"; case 14: return "5"; case 15: return "6";
        case 16: return "7"; case 17: return "8"; case 18: return "9";
        case 19: return "0"; case 20: return "-"; case 21: return "=";
        // QWERTY row
        case 24: return "q"; case 25: return "w"; case 26: return "e";
        case 27: return "r"; case 28: return "t"; case 29: return "y";
        case 30: return "u"; case 31: return "i"; case 32: return "o";
        case 33: return "p"; case 34: return "["; case 35: return "]";
        // Home row
        case 38: return "a"; case 39: return "s"; case 40: return "d";
        case 41: return "f"; case 42: return "g"; case 43: return "h";
        case 44: return "j"; case 45: return "k"; case 46: return "l";
        case 47: return ";"; case 48: return "'"; case 51: return "\\";
        // Bottom row
        case 52: return "z"; case 53: return "x"; case 54: return "c";
        case 55: return "v"; case 56: return "b"; case 57: return "n";
        case 58: return "m"; case 59: return ","; case 60: return ".";
        case 61: return "/";
        // Special keys — unaffected by shift
        case  9: return "Escape";
        case 22: return "Backspace";
        case 23: return "Tab";
        case 36: return "Return";
        case 65: return "Space";
        case 66: return "CapsLock";
        case 119: return "Delete";
        case 110: return "Home";
        case 115: return "End";
        case 112: return "PageUp";
        case 117: return "PageDown";
        case 111: return "Up";
        case 116: return "Down";
        case 113: return "Left";
        case 114: return "Right";
        case 67: return "F1";  case 68: return "F2";  case 69: return "F3";
        case 70: return "F4";  case 71: return "F5";  case 72: return "F6";
        case 73: return "F7";  case 74: return "F8";  case 75: return "F9";
        case 76: return "F10"; case 95: return "F11"; case 96: return "F12";
        default: { char buf[8]; snprintf(buf, sizeof(buf), "#%d", (int)kc); return buf; }
        }
    }
    ~Window() {
        if (_yeet_focus_manager == this) {
            _yeet_focus_manager = nullptr;   // never dangle
            // A.2 / L1.4: this (active) window installed the main lane's wake and the
            // global wake hook, both capturing a raw Window*. Clear them so a publish
            // or markDirty after the window is gone can't call _wake() on freed memory.
            ::Yeet::Core::rt::LaneRegistry::instance().main().clear_wake();
            _yeet_wake_hook = nullptr;
        }
        _bl_ctx.end();
        // ADV-§6b Low: the wake eventfd was never closed — one fd leaked per Window.
        if (_wake_fd >= 0) { ::close(_wake_fd); _wake_fd = -1; }
        if (_conn) xcb_disconnect(_conn);
    }

    static BLRgba32 _parse_color(const ::std::string& hex) {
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

    // NOTE: whoever adds a new chrome widget must remember create() as well as
    // the two switch sites — a theme is normally loaded BEFORE the window
    // exists, so chrome themed only on switch stays unthemed until the user
    // changes theme, which looks exactly like the role being ignored.
    /// The top-level application window that hosts and renders the UI.
    static ::std::shared_ptr<Window> create(const ::std::string& title, int64_t w, int64_t h) {
        auto win = ::std::make_shared<Window>();
        // ADV-§8 Med: w/h come from user code. A zero or negative size makes an
        // empty BLImage, and begin() then renders into nothing (UB); an enormous
        // size asks Blend2D for gigabytes. Require a sane range up front, before
        // either backend allocates the backing image.
        if (w < 1 || h < 1 || w > 16384 || h > 16384)
            throw ::std::runtime_error("UI: window size out of range (1..16384)");
        win->_win_w = w; win->_win_h = h;

        // Headless mode — empty title means no X11 window, just a Blend2D buffer.
        if (title.empty()) {
            win->_headless = true;
            if (win->_bl_image.create((int)w, (int)h, BL_FORMAT_PRGB32) != BL_SUCCESS)
                throw ::std::runtime_error("UI: failed to allocate window backing image");
            win->_bl_ctx.begin(win->_bl_image, _yeet_render_ctx_info());
            win->_bl_ctx.set_rendering_quality(BL_RENDERING_QUALITY_ANTIALIAS);
            win->_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
            _yeet_wake_hook = [ww = win.get()]() { ww->_wake(); };
            _yeet_focus_manager = win.get();
            // A.2: give the main lane a wake so an off-main publish (now posted to the
            // lane mailbox, not a stored ControlBus hook) rouses this window to drain it.
            ::Yeet::Core::rt::LaneRegistry::instance().main().set_wake([ww = win.get()]() { ww->_wake(); });
            win->_applyThemeToChrome();
            return win;
        }

        win->_conn = xcb_connect(nullptr, nullptr);
        if (xcb_connection_has_error(win->_conn))
            throw ::std::runtime_error("UI: cannot connect to X server. Is DISPLAY set?");
        win->_keymap.attach(win->_conn);          // U-12 (false is fine: the US table is the fallback)

        const xcb_setup_t*    setup = xcb_get_setup(win->_conn);
        xcb_screen_iterator_t iter  = xcb_setup_roots_iterator(setup);
        win->_screen = iter.data;

        win->_win = xcb_generate_id(win->_conn);
        uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK;
        uint32_t vals[2] = { win->_screen->black_pixel,
            XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_KEY_PRESS |
            XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
            XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_POINTER_MOTION |
            XCB_EVENT_MASK_LEAVE_WINDOW };
        xcb_create_window(win->_conn, XCB_COPY_FROM_PARENT, win->_win,
            win->_screen->root, 0, 0, (uint16_t)w, (uint16_t)h, 0,
            XCB_WINDOW_CLASS_INPUT_OUTPUT,
            win->_screen->root_visual, mask, vals);

        // GC for xcb_put_image (plain blit — no drawing via XCB)
        win->_gc = xcb_generate_id(win->_conn);
        xcb_create_gc(win->_conn, win->_gc, win->_win, 0, nullptr);

        // Set window title — use _NET_WM_NAME (UTF-8) to handle all chars
        {
            auto net_name_cookie = xcb_intern_atom(win->_conn, 0, 12, "_NET_WM_NAME");
            auto utf8_cookie      = xcb_intern_atom(win->_conn, 0, 11, "UTF8_STRING");
            auto net_name_reply   = xcb_intern_atom_reply(win->_conn, net_name_cookie, nullptr);
            auto utf8_reply       = xcb_intern_atom_reply(win->_conn, utf8_cookie, nullptr);
            if (net_name_reply && utf8_reply) {
                xcb_change_property(win->_conn, XCB_PROP_MODE_REPLACE, win->_win,
                    net_name_reply->atom, utf8_reply->atom, 8,
                    (uint32_t)title.size(), title.c_str());
            }
            // Also set the legacy WM_NAME for compatibility
            xcb_change_property(win->_conn, XCB_PROP_MODE_REPLACE, win->_win,
                XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
                (uint32_t)title.size(), title.c_str());
            free(net_name_reply); free(utf8_reply);
        }

        auto proto_cookie = xcb_intern_atom(win->_conn, 1, 12, "WM_PROTOCOLS");
        auto del_cookie   = xcb_intern_atom(win->_conn, 0, 16, "WM_DELETE_WINDOW");
        auto proto_reply  = xcb_intern_atom_reply(win->_conn, proto_cookie, nullptr);
        auto del_reply    = xcb_intern_atom_reply(win->_conn, del_cookie,   nullptr);
        win->_wm_protocols     = proto_reply ? proto_reply->atom : 0;
        win->_wm_delete_window = del_reply   ? del_reply->atom   : 0;
        free(proto_reply); free(del_reply);
        if (win->_wm_protocols && win->_wm_delete_window) {
            xcb_change_property(win->_conn, XCB_PROP_MODE_REPLACE, win->_win,
                win->_wm_protocols, XCB_ATOM_ATOM, 32, 1, &win->_wm_delete_window);
        }

        // Clipboard atoms
        {
            auto c1 = xcb_intern_atom(win->_conn, 0,  9, "CLIPBOARD");
            auto c2 = xcb_intern_atom(win->_conn, 0, 11, "UTF8_STRING");
            auto c3 = xcb_intern_atom(win->_conn, 0,  7, "TARGETS");
            auto c4 = xcb_intern_atom(win->_conn, 0,  9, "XSEL_DATA");
            auto r1 = xcb_intern_atom_reply(win->_conn, c1, nullptr);
            auto r2 = xcb_intern_atom_reply(win->_conn, c2, nullptr);
            auto r3 = xcb_intern_atom_reply(win->_conn, c3, nullptr);
            auto r4 = xcb_intern_atom_reply(win->_conn, c4, nullptr);
            win->_atom_clipboard = r1 ? r1->atom : 0;
            win->_atom_utf8      = r2 ? r2->atom : 0;
            win->_atom_targets   = r3 ? r3->atom : 0;
            win->_atom_xsel_data = r4 ? r4->atom : 0;
            free(r1); free(r2); free(r3); free(r4);
        }

        // Blend2D offscreen image — PRGB32 matches xcb_put_image 32bpp format.
        // Size was range-checked at entry; still verify the allocation (it can
        // fail under memory pressure) before begin() touches the image.
        if (win->_bl_image.create((int)w, (int)h, BL_FORMAT_PRGB32) != BL_SUCCESS)
            throw ::std::runtime_error("UI: failed to allocate window backing image");
        win->_bl_ctx.begin(win->_bl_image, _yeet_render_ctx_info());
        win->_bl_ctx.set_rendering_quality(BL_RENDERING_QUALITY_ANTIALIAS);

        // eventfd for async-thread → UI-thread wake-ups (markDirty from workers)
        win->_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        // Register the global wake hook so markDirty() can reach the event loop
        // from any thread without holding a reference to the window.
        _yeet_wake_hook = [w = win.get()]() { w->_wake(); };
        _yeet_focus_manager = win.get();
        // A.2: off-main sync publishes are posted to the main lane's mailbox; give the
        // lane a wake so such a publish rouses this window to drain it. ControlBusImpl
        // no longer stores a UI-post hook (and so no longer holds a raw Window*, L1.4).
        ::Yeet::Core::rt::LaneRegistry::instance().main().set_wake([w = win.get()]() { w->_wake(); });

        #ifdef HAVE_XCB_XINPUT
        {
            // Detect XInput2 extension for smooth trackpad scroll
            const xcb_query_extension_reply_t* xi =
                xcb_get_extension_data(win->_conn, &xcb_input_id);
            win->_xi_opcode = xi ? xi->major_opcode : 0;
            if (win->_xi_opcode) {
                auto* ver = xcb_input_xi_query_version_reply(win->_conn,
                    xcb_input_xi_query_version(win->_conn, 2, 2), nullptr);
                free(ver);
                // Enumerate master pointer devices and record scroll valuators
                auto* devs = xcb_input_xi_query_device_reply(win->_conn,
                    xcb_input_xi_query_device(win->_conn,
                        XCB_INPUT_DEVICE_ALL_MASTER), nullptr);
                if (devs) {
                    auto dit = xcb_input_xi_query_device_infos_iterator(devs);
                    for (; dit.rem; xcb_input_xi_device_info_next(&dit)) {
                        auto* dev = dit.data;
                        auto cit = xcb_input_xi_device_info_classes_iterator(dev);
                        for (; cit.rem; xcb_input_device_class_next(&cit)) {
                            if (cit.data->type != XCB_INPUT_DEVICE_CLASS_TYPE_SCROLL) continue;
                            auto* sc = (xcb_input_scroll_class_t*)cit.data;
                            XiScrollInfo info;
                            info.increment = sc->increment.integral
                                + sc->increment.frac / 4294967296.0;
                            if (info.increment == 0.0) info.increment = 1.0;
                            info.is_vertical =
                                (sc->scroll_type == XCB_INPUT_SCROLL_TYPE_VERTICAL);
                            win->_xi_scroll[dev->deviceid][sc->number] = info;
                        }
                    }
                    free(devs);
                }
                // Subscribe to XI_Motion on this window
                struct { xcb_input_event_mask_t head; uint32_t mask; } ev_mask;
                ev_mask.head.deviceid = XCB_INPUT_DEVICE_ALL_MASTER;
                ev_mask.head.mask_len = 1;
                ev_mask.mask = XCB_INPUT_XI_EVENT_MASK_MOTION;
                xcb_input_xi_select_events(win->_conn, win->_win, 1,
                    &ev_mask.head);
            }
        }
        #endif  // HAVE_XCB_XINPUT

        xcb_map_window(win->_conn, win->_win);
        xcb_flush(win->_conn);
        return win;
    }

    // ── Clipboard helpers ─────────────────────────────────────────────
    // _getSelectedText: returns selected text from the focused TextInput/MLTI,
    // or empty string if nothing focused or nothing selected.
    ::std::string _getSelectedText() {
        ::std::string result;
        ::std::function<void(::std::shared_ptr<UIElement>)> find;
        find = [&](::std::shared_ptr<UIElement> el) {
            if (!result.empty()) return;
            auto* ti = dynamic_cast<TextInput*>(el.get());
            if (ti && ti->_focused && ti->_hasSelection()) {
                result = ti->_text.substr(ti->_selLo(), ti->_selHi() - ti->_selLo());
                return;
            }
            auto* ml = dynamic_cast<MultiLineTextInput*>(el.get());
            if (ml && ml->_focused && ml->_hasSelection()) {
                int64_t lo_l = ml->_selLoLine(), lo_c = ml->_selLoCol();
                int64_t hi_l = ml->_selHiLine(), hi_c = ml->_selHiCol();
                if (lo_l == hi_l) {
                    result = ml->_lines[lo_l].substr(lo_c, hi_c - lo_c);
                } else {
                    result = ml->_lines[lo_l].substr(lo_c);
                    for (int64_t i = lo_l + 1; i < hi_l; ++i) result += '\n' + ml->_lines[i];
                    result += '\n' + ml->_lines[hi_l].substr(0, hi_c);
                }
                return;
            }
            auto* ctr = dynamic_cast<UIContainerBase*>(el.get());
            if (ctr) for (auto& k : ctr->_kids) find(k.elem);
            auto* zst = dynamic_cast<ZStack*>(el.get());
            if (zst) { for (auto& k:zst->_kids) find(k.elem); for (auto& k:zst->_flex_kids) find(k.elem); }
            auto* sv  = dynamic_cast<ScrollView*>(el.get());
            if (sv && sv->_child) find(sv->_child);
            auto* spl = dynamic_cast<Splitter*>(el.get());
            if (spl) { if (spl->_first) find(spl->_first); if (spl->_second) find(spl->_second); }
        };
        // U-4: the focused field is known — ask it, instead of searching the tree with a
        // walk that never looked inside a TabView (copy and cut did nothing there).
        if (auto f = _focus_owner.lock()) find(f);
        else for (auto& entry : _elements) find(entry.elem);
        return result;
    }

    // _deleteSelectedText: deletes selection in focused widget (for Ctrl+X)
    void _deleteSelectedText() {
        ::std::function<void(::std::shared_ptr<UIElement>)> find;
        find = [&](::std::shared_ptr<UIElement> el) {
            auto* ti = dynamic_cast<TextInput*>(el.get());
            // U-4: a cut is an edit — it can be undone, and the program hears of it
            if (ti && ti->_focused && ti->_hasSelection()) { ti->_push_undo(TextInput::_EditKind::OTHER); ti->_deleteSelection(); ti->_emitChange(); ti->_dirty=true; return; }
            auto* ml = dynamic_cast<MultiLineTextInput*>(el.get());
            if (ml && ml->_focused && ml->_hasSelection()) { ml->_push_undo(MultiLineTextInput::_EditKind::OTHER); ml->_deleteSelection(); ml->_emitChange(); ml->_dirty=true; return; }
            auto* ctr = dynamic_cast<UIContainerBase*>(el.get());
            if (ctr) for (auto& k : ctr->_kids) find(k.elem);
            auto* zst = dynamic_cast<ZStack*>(el.get());
            if (zst) { for (auto& k:zst->_kids) find(k.elem); for (auto& k:zst->_flex_kids) find(k.elem); }
            auto* sv  = dynamic_cast<ScrollView*>(el.get());
            if (sv && sv->_child) find(sv->_child);
            auto* spl = dynamic_cast<Splitter*>(el.get());
            if (spl) { if (spl->_first) find(spl->_first); if (spl->_second) find(spl->_second); }
        };
        if (auto f = _focus_owner.lock()) find(f);          // U-4
        else for (auto& entry : _elements) find(entry.elem);
    }

    // _pasteText: insert text into focused widget at cursor (replaces selection)
    void _pasteText(const ::std::string& text_in) {
        // ADV-§8 Med: the clipboard is attacker-influenced and effectively
        // unbounded. The single-line path is already capped by _max_len, but the
        // multi-line path inserts the whole payload char by char — a huge paste
        // blows up memory and freezes the UI. Cap the incoming text here so every
        // target is bounded.
        static constexpr ::std::size_t YEET_UI_MAX_PASTE_BYTES = ::std::size_t(1) << 20; // 1 MiB
        const ::std::string text = text_in.size() > YEET_UI_MAX_PASTE_BYTES
            ? text_in.substr(0, YEET_UI_MAX_PASTE_BYTES) : text_in;
        ::std::function<void(::std::shared_ptr<UIElement>)> find;
        find = [&](::std::shared_ptr<UIElement> el) {
            auto* ti = dynamic_cast<TextInput*>(el.get());
            if (ti && ti->_focused) {
                ti->_push_undo(TextInput::_EditKind::PASTE);  // paste always gets its own undo step
                if (ti->_hasSelection()) ti->_deleteSelection();
                // Insert text (single-line: filter out newlines)
                ::std::string flat;
                for (char c : text) if (c != '\n' && c != '\r') flat += c;
                int64_t space = ti->_max_len - (int64_t)ti->_text.size();
                // U-3: cut at a character boundary, not in the middle of one
                if (space > 0) { flat = flat.substr(0, (size_t)_ui_u8_snap(flat, space)); ti->_text.insert(ti->_cursor, flat); ti->_cursor += (int64_t)flat.size(); }
                ti->_emitChange();                           // U-4: a paste changes the text
                ti->_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
                return;
            }
            auto* ml = dynamic_cast<MultiLineTextInput*>(el.get());
            if (ml && ml->_focused) {
                ml->_push_undo(MultiLineTextInput::_EditKind::PASTE);
                if (ml->_hasSelection()) ml->_deleteSelection();
                // Insert text preserving newlines
                for (char c : text) {
                    if (c == '\n') {
                        ::std::string& ln = ml->_lines[ml->_cur_line];
                        ::std::string rest = ln.substr(ml->_cur_col);
                        ln = ln.substr(0, ml->_cur_col);
                        ml->_lines.insert(ml->_lines.begin() + ml->_cur_line + 1, rest);
                        ++ml->_cur_line; ml->_cur_col = 0;
                    } else {
                        ml->_lines[ml->_cur_line].insert(ml->_cur_col, 1, c);
                        ++ml->_cur_col;
                    }
                }
                ml->_emitChange();                           // U-4
                ml->_scrollToCursor();
                ml->_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
                return;
            }
            auto* ctr = dynamic_cast<UIContainerBase*>(el.get());
            if (ctr) for (auto& k : ctr->_kids) find(k.elem);
            auto* zst = dynamic_cast<ZStack*>(el.get());
            if (zst) { for (auto& k:zst->_kids) find(k.elem); for (auto& k:zst->_flex_kids) find(k.elem); }
            auto* sv  = dynamic_cast<ScrollView*>(el.get());
            if (sv && sv->_child) find(sv->_child);
            auto* spl = dynamic_cast<Splitter*>(el.get());
            if (spl) { if (spl->_first) find(spl->_first); if (spl->_second) find(spl->_second); }
        };
        if (auto f = _focus_owner.lock()) find(f);          // U-4
        else for (auto& entry : _elements) find(entry.elem);
    }

    // _copyToClipboard: claim CLIPBOARD ownership, store text locally
    void _copyToClipboard(const ::std::string& text) {
        if (text.empty() || !_atom_clipboard) return;
        _clipboard_text = text;
        xcb_set_selection_owner(_conn, _win, _atom_clipboard, XCB_CURRENT_TIME);
        xcb_flush(_conn);
    }

    // _requestPaste: ask the clipboard owner to give us the text
    void _requestPaste() {
        if (!_atom_clipboard || !_atom_utf8 || !_atom_xsel_data) return;
        xcb_convert_selection(_conn, _win, _atom_clipboard, _atom_utf8,
            _atom_xsel_data, XCB_CURRENT_TIME);
        xcb_flush(_conn);
    }

    void setBackground(const ::std::string& color) {
        _bg_color = color;
        _bg_dirty = true;
    }

    // Mouse-wheel scroll direction. false (default) = traditional:
    // rolling the wheel forward scrolls content toward the top of the
    // document. true = natural/macOS-style (forward scrolls toward bottom).
    void setNaturalScroll(bool n) { _natural_scroll = n; }

    void setMinSize(int64_t min_w, int64_t min_h) {
        // U-10: a window made with an empty title has no X connection, and these two
        // calls dereferenced it (SIGSEGV). There is no window manager to hint; and a
        // hint is a CARD32 a size has to fit.
        if (_headless || !_conn) return;
        min_w = ::std::max<int64_t>(0, ::std::min<int64_t>(min_w, 32767)); min_h = ::std::max<int64_t>(0, ::std::min<int64_t>(min_h, 32767));
        // Set WM_NORMAL_HINTS so the window manager enforces a minimum size.
        // xcb_size_hints_t is 18 CARD32 values; flags at [0], min_w at [5], min_h at [6].
        uint32_t hints[18] = {};
        hints[0] = (1 << 4);  // PMinSize flag
        hints[5] = (uint32_t)min_w;  // min_width
        hints[6] = (uint32_t)min_h;  // min_height
        xcb_intern_atom_cookie_t ck = xcb_intern_atom(_conn, 0, 15, "WM_NORMAL_HINTS");
        xcb_intern_atom_reply_t* ar = xcb_intern_atom_reply(_conn, ck, nullptr);
        if (ar) {
            xcb_change_property(_conn, XCB_PROP_MODE_REPLACE, _win,
                ar->atom, XCB_ATOM_WM_SIZE_HINTS, 32, 18, hints);
            free(ar);
            xcb_flush(_conn);
        }
    }

    void setFixedSize(int64_t w, int64_t h) {
        if (_headless || !_conn) return;          // U-10
        w = ::std::max<int64_t>(1, ::std::min<int64_t>(w, 32767)); h = ::std::max<int64_t>(1, ::std::min<int64_t>(h, 32767));
        // Set both min and max to the same value — WM cannot resize the window.
        uint32_t hints[18] = {};
        hints[0] = (1 << 4) | (1 << 5);  // PMinSize | PMaxSize
        hints[5] = (uint32_t)w;  // min_width
        hints[6] = (uint32_t)h;  // min_height
        hints[7] = (uint32_t)w;  // max_width
        hints[8] = (uint32_t)h;  // max_height
        xcb_intern_atom_cookie_t ck = xcb_intern_atom(_conn, 0, 15, "WM_NORMAL_HINTS");
        xcb_intern_atom_reply_t* ar = xcb_intern_atom_reply(_conn, ck, nullptr);
        if (ar) {
            xcb_change_property(_conn, XCB_PROP_MODE_REPLACE, _win,
                ar->atom, XCB_ATOM_WM_SIZE_HINTS, 32, 18, hints);
            free(ar);
            xcb_flush(_conn);
        }
    }

    void fillRect(int64_t x, int64_t y, int64_t w, int64_t h, const ::std::string& color) {
        _rects.push_back({ (double)x,(double)y,(double)w,(double)h, color, {} });
    }

    void fillRectClick(int64_t x, int64_t y, int64_t w, int64_t h, const ::std::string& color, ::std::function<void()> cb) {
        _rects.push_back({ (double)x,(double)y,(double)w,(double)h, color, cb });
    }

    void addChild(::std::shared_ptr<UIElement> elem, int64_t x, int64_t y, int64_t w, int64_t h) {
        // Lane funnel (serialized Window, C.5 native tail): off the UI thread,
        // marshal the whole add. `elem` is held by shared_ptr in the closure, so
        // it stays alive until the queued apply runs on the UI thread, serialized
        // with the render walk. On the UI thread this is a no-op fast path.
        if (!UIQueue::instance().on_ui_thread()) {
            UIQueue::instance().push([this, elem, x, y, w, h]() { this->addChild(elem, x, y, w, h); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        x = _ui_px(x); y = _ui_px(y); w = _ui_px0(w); h = _ui_px0(h);   // U-1: bounded where they come in
        // Enforce minimums: never give less than the element asked for.
        w = ::std::max(w, elem->minWidth());
        h = ::std::max(h, elem->minHeight());
        elem->_frame_x = x; elem->_frame_y = y;
        elem->_frame_w = w; elem->_frame_h = h;
        // Propagate window style to child unless it has a custom style.
        if (elem->style.backgroundColor == _yeetDefaultStyle().backgroundColor)
            elem->_adoptStyle(_style);
        // Store as fixed pixels (fx=-1 means no fraction rule)
        _elements.push_back({ elem, x, y, w, h, -1.0, -1.0, -1.0, -1.0 });
    }

    // addChildFlex: element resizes proportionally with the window.
    // fx,fy,fw,fh are fractions of window width/height (0.0-1.0).
    void addChildFlex(::std::shared_ptr<UIElement> elem,
                      double fx, double fy, double fw, double fh) {
        // Lane funnel (serialized Window, C.5 native tail): off the UI thread,
        // marshal the whole add (the geometry is computed on the UI thread so it
        // reads _win_w/_win_h/_menubar_h there, not racing the render walk).
        if (!UIQueue::instance().on_ui_thread()) {
            UIQueue::instance().push([this, elem, fx, fy, fw, fh]() { this->addChildFlex(elem, fx, fy, fw, fh); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        {   // U-1: a fraction that is not finite, or absurdly large, cannot be cast to pixels
            auto fr = [](double v) { return _ui_finite(v) ? ::std::max(-1024.0, ::std::min(1024.0, v)) : 0.0; };
            fx = fr(fx); fy = fr(fy); fw = fr(fw); fh = fr(fh);
        }
        int64_t mh = _menubar_h();
        int64_t x = (int64_t)(fx * _win_w), y = (int64_t)(fy * (_win_h - mh)) + mh;
        int64_t w = (int64_t)(fw * _win_w), h = (int64_t)(fh * (_win_h - mh));
        w = ::std::max(w, elem->minWidth());
        h = ::std::max(h, elem->minHeight());
        elem->_frame_x = x; elem->_frame_y = y;
        elem->_frame_w = w; elem->_frame_h = h;
        if (elem->style.backgroundColor == _yeetDefaultStyle().backgroundColor)
            elem->_adoptStyle(_style);
        _elements.push_back({ elem, x, y, w, h, fx, fy, fw, fh });
    }

    // ── Clear focus on all focusable widgets ─────────────────────────
    static void _clearAllFocus(const ::std::shared_ptr<UIElement>& elem) {
        if (!elem) return;
        // Focusable types
        auto* ti = dynamic_cast<TextInput*>(elem.get());            if (ti) ti->_focused = false;
        auto* ni = dynamic_cast<NumberInput*>(elem.get());          if (ni) { ni->_focused = false; ni->_editing = false; }
        auto* ml = dynamic_cast<MultiLineTextInput*>(elem.get());   if (ml) ml->_focused = false;
        auto* sl = dynamic_cast<SelectList*>(elem.get());           if (sl) sl->_focused = false;
        // Recurse
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) for (auto& k : ctr->_kids) if (k.elem) _clearAllFocus(k.elem);
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) {
            for (auto& k : zst->_kids)      if (k.elem) _clearAllFocus(k.elem);
            for (auto& k : zst->_flex_kids) if (k.elem) _clearAllFocus(k.elem);
        }
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) for (auto& t : tv->_tabs) if (t.panel) _clearAllFocus(t.panel);
        auto* sv = dynamic_cast<ScrollView*>(elem.get());
        if (sv && sv->_child) _clearAllFocus(sv->_child);
        auto* spl = dynamic_cast<Splitter*>(elem.get());
        if (spl) { if (spl->_first) _clearAllFocus(spl->_first); if (spl->_second) _clearAllFocus(spl->_second); }
    }

    // ── Focus authority (Gap 2) — the single setFocus choke point ───────
    ::std::weak_ptr<UIControl> _focus_owner;       // canonical focus owner
    bool _focus_touched_this_click = false;        // set inside setFocus during a click
    void setFocus(const ::std::shared_ptr<UIControl>& w) override {
        _focus_touched_this_click = true;
        auto cur = _focus_owner.lock();
        if (cur == w) {
            // _focus_owner is the canonical owner, but w->_focused is the state that
            // actually drives rendering and key routing. The two can diverge: a path
            // that clears w->_focused without routing through this choke point leaves
            // us still "owning" a w that is no longer focused. The old `return` here
            // then made every later [w setFocus] a silent no-op (symptom: the first
            // Ctrl+F focuses the field, none after it do). Re-assert focus when that
            // has happened; a genuinely-still-focused w stays a no-op (no churn), and
            // we never fire a spurious blur on w itself.
            if (w && !w->_focused) {
                w->_focused = true; w->_onGainFocus(); w->_fireFocus();
                // A focus change repaints the focus border, but _redraw() early-exits
                // unless something is marked dirty. setFocus is driven purely by state
                // (no widget mutation), so without this a programmatic focus (e.g. the
                // Ctrl+F → [field setFocus] path) painted nothing until the next event
                // dirtied the tree — the field appeared to focus only after an arrow key.
                _bg_dirty = true;
                if (_yeet_wake_hook) _yeet_wake_hook();
            }
            return;
        }
        if (cur) { cur->_focused = false; cur->_onResignFocus(); cur->_fireBlur(); }
        _focus_owner = w;
        if (w) { w->_focused = true; w->_onGainFocus(); w->_fireFocus(); }
        // Repaint the focus transition (old border clears, new border draws); _redraw()
        // would otherwise early-exit when focus changed with nothing else dirtied.
        _bg_dirty = true;
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void requestBlur(UIControl* w) override {
        if (_focus_owner.lock().get() == w) setFocus(nullptr);
    }

    // ── Deep layout propagation — handles ZStack, TabView, ScrollView ──
    static void _deepLayout(const ::std::shared_ptr<UIElement>& elem, int64_t w, int64_t h) {
        if (!elem) return;
        elem->_frame_w = w; elem->_frame_h = h;
        // UIContainerBase (VerticalList, HorizontalList, Grid)
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) {
            ctr->layout();
            for (auto& k : ctr->_kids) _deepLayout(k.elem, k.w, k.h);
            return;
        }
        // ZStack — lay out absolute kids, then flex kids
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) {
            for (auto& k : zst->_kids) {
                k.elem->_frame_x = k.x; k.elem->_frame_y = k.y;
                _deepLayout(k.elem, k.w, k.h);
            }
            for (auto& k : zst->_flex_kids) {
                int64_t kx=(int64_t)(k.fx*w), ky=(int64_t)(k.fy*h);
                int64_t kw=(int64_t)(k.fw*w), kh=(int64_t)(k.fh*h);
                k.elem->_frame_x=kx; k.elem->_frame_y=ky;
                _deepLayout(k.elem, kw, kh);
            }
            return;
        }
        // TabView — lay out the active panel + all panels for routing
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) {
            int64_t ph = h - tv->_tab_h;
            for (auto& t : tv->_tabs) {
                if (t.panel) {
                    t.panel->_frame_x = 0; t.panel->_frame_y = tv->_tab_h;
                    _deepLayout(t.panel, w, ph);
                }
            }
            return;
        }
        // ScrollView — lay out its child at content size
        auto* sv = dynamic_cast<ScrollView*>(elem.get());
        if (sv && sv->_child) {
            if (sv->_horizontal) {
                int64_t cw = sv->_child->minWidth() > 0 ? sv->_child->minWidth() : (sv->_content_w > 0 ? sv->_content_w : w);
                if (!sv->_passthrough && cw < w) cw = w;   // fill the viewport when content is short
                _deepLayout(sv->_child, cw, h);
            } else {
                int64_t ch = sv->_child->minHeight() > 0 ? sv->_child->minHeight() : (sv->_content_h > 0 ? sv->_content_h : h);
                if (!sv->_passthrough && ch < h) ch = h;   // fill the viewport when content is short
                _deepLayout(sv->_child, w, ch);
            }
            return;
        }
        // Splitter — compute pane sizes and recurse into both children
        auto* spl = dynamic_cast<Splitter*>(elem.get());
        if (spl) {
            spl->_doLayout();
            if (spl->_first)  _deepLayout(spl->_first,  spl->_first->_frame_w,  spl->_first->_frame_h);
            if (spl->_second) _deepLayout(spl->_second, spl->_second->_frame_w, spl->_second->_frame_h);
            return;
        }
    }

    void _relayout() {
        for (auto& entry : _elements) {
            if (entry.fx < 0) {
                // Fixed pixel element
                _deepLayout(entry.elem, entry.w, entry.h);
            } else {
                // Flex element — recompute from fractions
                int64_t mh = _menubar_h();
                int64_t x = (int64_t)(entry.fx * _win_w);
                int64_t y = (int64_t)(entry.fy * (_win_h - mh)) + mh;
                int64_t w = (int64_t)(entry.fw * _win_w);
                int64_t h = (int64_t)(entry.fh * (_win_h - mh));
                w = ::std::max(w, entry.elem->minWidth());
                h = ::std::max(h, entry.elem->minHeight());
                entry.x = x; entry.y = y; entry.w = w; entry.h = h;
                entry.elem->_frame_x = x; entry.elem->_frame_y = y;
                _deepLayout(entry.elem, w, h);
            }
            _markAllDirty(entry.elem);
        }
    }

    // ── _redraw: the full render pipeline ───────────────────────────────
    // Called from the event loop whenever _bg_dirty is set or a widget
    // has _dirty = true. This is the ONLY place pixels get written.
    //
    // Pipeline (in order):
    //  1. Dirty check    — exit early if nothing changed (CPU saver)
    //  2. Background     — fill entire image with window background color
    //                     using BL_COMP_OP_SRC_COPY (no alpha blending)
    //  3. Legacy rects   — any raw fillRect() calls from Yeet code
    //  4. UI elements    — each widget renders into a clipped RenderContext
    //  5. MenuBar        — drawn above content (its own clipped context)
    //  6. Overlays       — context menus, tooltips, toasts — topmost layer
    //  7. Push to X11    — xcb_put_image sends the Blend2D pixel buffer
    //                     to the X server socket
    //
    // All rendering happens into a single BLImage (_bl_img). Blend2D
    // rasterizes into this CPU-side buffer; xcb_put_image then copies
    // it to the X server via the socket. There is no GPU, no OpenGL,
    // no compositor — just a bitmap copy over a Unix socket.
    void _redraw() {
        // ── Early exit if nothing is dirty ───────────────────
        bool need_repaint = _bg_dirty || !_rects.empty();
        if (!need_repaint) {
            for (auto& entry : _elements)
                if (_isDirty(entry.elem)) { need_repaint = true; break; }
        }
        if (!need_repaint) return;

        // ── Draw into Blend2D offscreen image ────────────────
        // Background fill — use SRC_COPY to fully replace pixels (no blending)
        _bl_ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
        _bl_ctx.set_fill_style(_parse_color(_bg_color));
        _bl_ctx.fill_all();
        // Restore SRC_OVER for element rendering (AA blends against background)
        _bl_ctx.set_comp_op(BL_COMP_OP_SRC_OVER);
        _bg_dirty = false;

        // Legacy fillRect rects
        for (const auto& r : _rects) {
            _bl_ctx.set_fill_style(_parse_color(r.color));
            _bl_ctx.fill_rect(BLRect(r.x, r.y, r.w, r.h));
        }

        // UIElement children — each gets a clipped RenderContext
        ++_ui_geom_frame();  // new render pass — stamps each element's recorded geometry (1a)
        _ui_defer_popups() = true;   // main-pass dropdowns defer their popup to the layer (Phase 3)
        for (auto& entry : _elements) {
            if (!entry.elem->_visible) continue;
            entry.elem->_frame_x = entry.x; entry.elem->_frame_y = entry.y;
            entry.elem->_frame_w = entry.w; entry.elem->_frame_h = entry.h;
            _bl_ctx.save();
            // Expand clip by 1px so AA edge pixels aren't truncated at element boundaries.
            _bl_ctx.clip_to_rect(BLRect(entry.x - 1, entry.y - 1, entry.w + 2, entry.h + 2));
            // Pass absolute clip bounds so nested containers can intersect correctly.
            double ex1 = entry.x + entry.w, ey1 = entry.y + entry.h;
            auto ctx = ::std::make_shared<RenderContext>(
                &_bl_ctx, entry.x, entry.y, entry.x, entry.y, ex1, ey1);
            entry.elem->_recordGeom(entry.x, entry.y, entry.w, entry.h,
                                    entry.x, entry.y, entry.x + entry.w, entry.y + entry.h);  // record-at-render (1a)
            entry.elem->render(ctx);
            _bl_ctx.restore();
            _clearDirty(entry.elem);
        }

        // Popup layer (Phase 3): draw open dropdown popups on top of the tree, clipped only to the
        // window. Then stop deferring, so any overlay dropdowns below draw their popup inline.
        _ui_draw_popup_layer(&_bl_ctx, _elements, _win_w, _win_h);
        _ui_defer_popups() = false;

        // ── MenuBar — rendered above content, below dropdowns/toasts ──
        if (_menubar) {
            auto _make_mb_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
                return ::std::make_shared<RenderContext>(
                    &_bl_ctx, (double)tx, (double)ty, (double)tx, (double)ty,
                    (double)(tx+tw), (double)(ty+th));
            };
            _menubar->render(_bl_ctx, _win_w, _make_mb_ctx);
        }

        // ── Tooltip — rendered on top of everything else ──
        // (The modal scrim is no longer drawn here — it is a ModalOverlay drawn by
        //  _renderOverlays() below, on top of all chrome. WINDOW-OVERLAYS.)
        if (_tooltip._visible) {
            auto _make_tip_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
                return ::std::make_shared<RenderContext>(
                    &_bl_ctx, (double)tx, (double)ty, (double)tx, (double)ty,
                    (double)(tx+tw), (double)(ty+th));
            };
            _tooltip.render(_bl_ctx, _win_w, _win_h, _make_tip_ctx);
        }
        // Render context menu on top of everything including tooltip
        if (_ctx_menu._open) {
            auto _make_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
                return ::std::make_shared<RenderContext>(
                    &_bl_ctx, (double)tx, (double)ty, (double)tx, (double)ty,
                    (double)(tx+tw), (double)(ty+th));
            };
            _ctx_menu.render(_bl_ctx, _win_w, _win_h, _make_ctx);
        }

        // The file dialog now renders via its attached FileDialogOverlay (see
        // _renderOverlays, below) — no longer a welded Window member.

        // Toasts now render via the attached ToastOverlay (see _renderOverlays).

        // Attached overlays draw last, on top of all chrome, at window scale
        //
        _renderOverlays();

        // ── Blit Blend2D image to XCB window via xcb_put_image ──
        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
        _bl_image.get_data(&_img_data);
        intptr_t stride = _img_data.stride;
        intptr_t row_bytes = _win_w * 4;
        if (!_headless && _img_data.pixel_data) {
            // ADV-§6b Low: a single xcb_put_image of the whole frame exceeds the X
            // server's maximum request length above ~2048² (fails with BadLength, so
            // nothing paints). Send the image in horizontal bands that each fit the
            // server limit. (With the BIG-REQUESTS extension the limit is large and
            // this is a single band, as before.)
            uint32_t max_words = xcb_get_maximum_request_length(_conn);   // 4-byte units
            uint64_t max_bytes = (uint64_t)(max_words > 16 ? max_words - 16 : 1) * 4; // header headroom
            int64_t rows_per_band = (row_bytes > 0) ? (int64_t)(max_bytes / (uint64_t)row_bytes) : _win_h;
            if (rows_per_band < 1) rows_per_band = 1;

            const uint8_t* src2 = (const uint8_t*)_img_data.pixel_data;
            const bool contiguous = (stride == row_bytes);
            ::std::vector<uint8_t> band;   // used only for the non-contiguous case
            for (int64_t y0 = 0; y0 < _win_h; y0 += rows_per_band) {
                int64_t bh = ::std::min<int64_t>(rows_per_band, _win_h - y0);
                const uint8_t* band_ptr;
                if (contiguous) {
                    band_ptr = src2 + y0 * stride;
                } else {
                    band.resize((size_t)(row_bytes * bh));
                    for (int64_t r = 0; r < bh; ++r)
                        ::std::memcpy(band.data() + r * row_bytes, src2 + (y0 + r) * stride, row_bytes);
                    band_ptr = band.data();
                }
                xcb_put_image(_conn, XCB_IMAGE_FORMAT_Z_PIXMAP, _win, _gc,
                    (uint16_t)_win_w, (uint16_t)bh, 0, (int16_t)y0, 0, 24,
                    (uint32_t)(row_bytes * bh), band_ptr);
            }
            xcb_flush(_conn);
        }
    }

    // ── Headless test API ────────────────────────────────────────────────
    void _headless_render() {
        UIQueue::instance().drain();  // apply pending _ui_post mutations before layout/paint
        _relayout();
        _bg_dirty = true;
        _redraw();
        // Mandatory under a multithreaded context: draw calls are queued and
        // finished by workers, so the image is not final until a sync flush.
        // Every _bl_image reader below (renderToPng / renderToBitmap / pixelAt)
        // goes through here, which is what makes those reads safe.
        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
    }

    void renderToPng(const ::std::string& path) {
        _headless_render();
        BLImageCodec codec;
        codec.find_by_name("PNG");
        _bl_image.write_to_file(path.c_str(), codec);
    }

    // Render the current widget tree and return it as an opaque RGBA8 Bitmap —
    // the bridge for hosting the UI in a GL window: feed the result straight to
    // GLWindow::presentBitmap. (Renders into the same CPU buffer used by the XCB
    // blit; conversion matches the depth-24 xcb_put_image behaviour.)
    ::Yeet::Graphics::Bitmap::BitmapPtr renderToBitmap() {
        _headless_render();
        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
        BLImageData data;
        _bl_image.get_data(&data);
        if (!data.pixel_data) return ::Yeet::Graphics::Bitmap::Bitmap::blank(_win_w, _win_h);
        return prgb32_to_bitmap((const uint32_t*)data.pixel_data, _win_w, _win_h, data.stride);
    }

    int64_t pixelAt(int64_t x, int64_t y) {
        _headless_render();
        BLImageData data;
        _bl_image.get_data(&data);
        if (!data.pixel_data || x < 0 || y < 0 || x >= _win_w || y >= _win_h) return 0;
        const uint32_t* row = (const uint32_t*)((const uint8_t*)data.pixel_data + y * data.stride);
        return (int64_t)row[x];
    }

    void fireClick(int64_t mx, int64_t my) {
        _headless_render();
        // Walk _elements (fixed and flex) and dispatch a synthetic click through
        // the canonical hit-test so nested layouts (ZStack/Splitter/ScrollView/
        // TabView) resolve exactly as they do interactively.
        for (auto& entry : _elements) {
            if (!entry.elem->_enabled || !entry.elem->_visible) continue;
            if (mx >= entry.x && mx < entry.x + entry.w && my >= entry.y && my < entry.y + entry.h) {
                int64_t olx = 0, oly = 0;
                if (auto* cl = _ui_hit_clickable(entry.elem, mx - entry.x, my - entry.y, olx, oly)) {
                    UIEvent ev; ev.type = UIEventType::Click; ev.x = olx; ev.y = oly;
                    cl->onClick(ev);
                    break;
                }
            }
        }
        // a clickable window rectangle (fillRectClick), as a real click finds
        // it. The callback is copied out first: it may add rectangles.
        {
            ::std::function<void()> hit;
            for (const auto& r : _rects)
                if (r.cb && mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) { hit = r.cb; break; }
            if (hit) hit();
        }
    }

    void drainQueue() { UIQueue::instance().drain(); }

    // Test API, the twins of the headless Window's: deliver a right-click to
    // the window's handlers, and tick every running window timer once — without a
    // pointer or a clock. Copies are walked: a handler may register or cancel.
    void fireRightClick() {
        auto hs = _right_click_handlers;
        for (auto& h : hs) if (h) h();
        UIQueue::instance().drain();
    }
    int64_t tickTimers() {
        ::std::vector<::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler>> due;
        for (auto& e : _timers) if (e.running && e.handler) due.push_back(e.handler);
        for (auto& h : due) {
            try { h->onTick(); }
            catch (...) { ::Yeet::Core::rt::report_dispatch_exception("Window timer onTick"); }
        }
        UIQueue::instance().drain();
        return (int64_t)due.size();
    }

    void fireKey(const ::std::string& key) {
        UIEvent _kev; _kev.type = UIEventType::KeyPress; _kev.stringValue = key;
        // ADV-§8 Med: a handler may add or drop key handlers mid-dispatch
        // ([win onKey:...] / [win onKey:null]), which would reallocate the vector
        // and dangle this loop's references. Iterate a snapshot.
        auto _hs = _key_handlers;
        for (auto& h : _hs) h(_kev);
    }

        UIControl* _find_ctrl(::std::shared_ptr<UIElement> elem, int64_t lx, int64_t ly, int64_t& out_lx, int64_t& out_ly) {
        if (!elem || !elem->_visible) return nullptr;  // invisible subtree: never receives pointer events
        // TabView: hover in bar triggers header hover, in content recurses
        auto* tv = dynamic_cast<TabView*>(elem.get());
        if (tv) {
            if (lx >= 0 && lx < tv->_frame_w && ly >= 0 && ly < tv->_tab_h) {
                out_lx = lx; out_ly = ly; return dynamic_cast<UIControl*>(tv);
            } else if (!tv->_tabs.empty() && tv->_tabs[tv->_active].panel) {
                auto& panel = tv->_tabs[tv->_active].panel;
                int64_t py = ly - tv->_tab_h;
                if (py >= 0) { auto* r = _find_ctrl(panel, lx, py, out_lx, out_ly); if (r) return r; }
            }
            return nullptr;
        }
        auto* zst = dynamic_cast<ZStack*>(elem.get());
        if (zst) {
            int64_t W = zst->_frame_w, H = zst->_frame_h;
            for (int64_t i=(int64_t)zst->_flex_kids.size()-1; i>=0; --i) {
                auto& k=zst->_flex_kids[i]; int64_t kx=(int64_t)(k.fx*W),ky=(int64_t)(k.fy*H),kw=(int64_t)(k.fw*W),kh=(int64_t)(k.fh*H);
                if (lx>=kx&&lx<kx+kw&&ly>=ky&&ly<ky+kh) { auto* r=_find_ctrl(k.elem,lx-kx,ly-ky,out_lx,out_ly); if(r) return r; }
            }
            for (int64_t i=(int64_t)zst->_kids.size()-1; i>=0; --i) {
                auto& k=zst->_kids[i];
                if (lx>=k.x&&lx<k.x+k.w&&ly>=k.y&&ly<k.y+k.h) { auto* r=_find_ctrl(k.elem,lx-k.x,ly-k.y,out_lx,out_ly); if(r) return r; }
            }
            return nullptr;
        }
        auto* spl5 = dynamic_cast<Splitter*>(elem.get());
        if (spl5) {
            bool hit_div = spl5->_hitDivider(lx, ly);
            if (hit_div != spl5->_div_hovered) { spl5->_div_hovered = hit_div; spl5->_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook(); }
            if (spl5->_horizontal) {
                if (lx < spl5->_div_pos && spl5->_first) { auto* r=_find_ctrl(spl5->_first,lx,ly,out_lx,out_ly); if(r) return r; }
                if (lx >= spl5->_div_pos+spl5->_div_w && spl5->_second) { auto* r=_find_ctrl(spl5->_second,lx-spl5->_div_pos-spl5->_div_w,ly,out_lx,out_ly); if(r) return r; }
            } else {
                if (ly < spl5->_div_pos && spl5->_first) { auto* r=_find_ctrl(spl5->_first,lx,ly,out_lx,out_ly); if(r) return r; }
                if (ly >= spl5->_div_pos+spl5->_div_w && spl5->_second) { auto* r=_find_ctrl(spl5->_second,lx,ly-spl5->_div_pos-spl5->_div_w,out_lx,out_ly); if(r) return r; }
            }
            return nullptr;
        }
        // ScrollView: translate to scroll-adjusted content coords, then recurse.
        // Mirrors the click path's _hitScroll handling so hover works on
        // widgets inside a scrolled viewport.
        auto* sv6 = dynamic_cast<ScrollView*>(elem.get());
        if (sv6) {
            if (sv6->_child) {
                int64_t clx, cly;
                if (sv6->_hitScroll(lx, ly, clx, cly)) {
                    auto* r = _find_ctrl(sv6->_child, clx, cly, out_lx, out_ly);
                    if (r) return r;
                }
            }
            return nullptr;
        }
        auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
        if (ctr) {
            int64_t ci = ctr->_hitChild(lx, ly);
            if (ci >= 0) {
                auto& kid = ctr->_kids[ci];
                auto* r = _find_ctrl(kid.elem, lx - kid.x, ly - kid.y, out_lx, out_ly);
                if (r) return r;
            }
        }
        auto* ctrl = dynamic_cast<UIControl*>(elem.get());
        if (ctrl && elem->_enabled) { out_lx = lx; out_ly = ly; return ctrl; }
        return nullptr;
    }

    // _apply_hover: recalculate which UIControl is under (mx,my) and send hover/hoverEnd.
    // Call from both MOTION_NOTIFY and BUTTON_RELEASE so hover is always current.
    void _apply_hover(int16_t mx, int16_t my) {
        // Find the open dropdown whose popup is under the mouse, from recorded geometry (Part 1b).
        // One shared finder, correct wherever the dropdown lives — in a split pane or a scrolled
        // view — where the old hand-walked find_open_dd missed the pane/scroll offsets.
        Dropdown* _popup_dd = _ui_open_popup_at(_elements, mx, my);
        if (_popup_dd) {
            // Mouse is over an open popup — compute hovered row and update highlight.
            int64_t rh = _popup_dd->_rowH();
            // The popup's absolute top is the widget's recorded origin plus its height — no second
            // walk to reconstruct it (Part 1a records _abs_y at render, with every ancestor's
            // pane/scroll/tab offset already folded in).
            int64_t row_y = my - (_popup_dd->_abs_y + _popup_dd->_frame_h) - 2;
            int64_t new_hov = (rh > 0 && row_y >= 0) ? (row_y / rh) : -1;
            if (new_hov >= (int64_t)_popup_dd->_items.size()) new_hov = -1;
            if (new_hov != _popup_dd->_hovered_i) { _popup_dd->_hovered_i = new_hov; _popup_dd->_dirty = true; _redraw(); }
            // Block normal hover while over popup
            if (_hover_ctrl) { UIEvent ev; ev.type = UIEventType::HoverEnd; _hover_ctrl->onHover(ev); _tooltip.hide(); }
            _hover_ctrl = nullptr; _hover_ctrl_owner = nullptr;
            return;
        }
        UIControl* new_ctrl = nullptr; int64_t new_lx = 0, new_ly = 0;
        for (auto& entry : _elements) {
            if (!entry.elem->_enabled || !entry.elem->_visible) continue;
            if (mx >= entry.x && mx < entry.x + entry.w && my >= entry.y && my < entry.y + entry.h) {
                new_ctrl = _find_ctrl(entry.elem, mx - entry.x, my - entry.y, new_lx, new_ly);
                break;
            }
        }
        if (new_ctrl != _hover_ctrl) {
            if (_hover_ctrl) { UIEvent ev; ev.type = UIEventType::HoverEnd; _hover_ctrl->onHover(ev); _tooltip.hide(); }
            if (new_ctrl)   { UIEvent ev; ev.type = UIEventType::HoverStart; ev.x = new_lx; ev.y = new_ly; new_ctrl->onHover(ev); }
            _hover_ctrl = new_ctrl;
            _hover_ctrl_owner = new_ctrl ? new_ctrl->shared_from_this() : nullptr;
            // Start tooltip delay if the new control has tooltip text
            if (new_ctrl && !new_ctrl->_tooltip_text.empty()) {
                struct timespec _tts; clock_gettime(CLOCK_MONOTONIC, &_tts);
                int64_t _tnow = _tts.tv_sec * 1000LL + _tts.tv_nsec / 1000000LL;
                _tooltip.show(new_ctrl->_tooltip_text, _mouse_x, _mouse_y, _tnow);
            } else { _tooltip.hide(); }
            _bg_dirty = true;  // hover changed — force full repaint so dirty propagation can't silently drop it
            _redraw();
        } else if (new_ctrl) {
            UIEvent ev; ev.type = UIEventType::HoverStart; ev.x = new_lx; ev.y = new_ly;
            new_ctrl->onHover(ev);
            if (new_ctrl->_dirty) _redraw();
        }
    }

    void _handle_pointer_motion(int16_t mx, int16_t my) {
        _mouse_x = mx; _mouse_y = my;  // track last position for tooltip
        // Context menu hover. The row index must be diffed and _bg_dirty set,
        // exactly as the MenuBar block below does: onHover mutates only
        // _hovered_i, and _redraw() early-exits when nothing is marked dirty —
        // so the new row was computed every time and then never painted. That
        // is why the context menu had no mouseover highlight while the menu bar
        // and its dropdowns did. Diffing also avoids a full repaint on every
        // motion event that stays within the same row.
        if (_ctx_menu._open) {
            int64_t _cm_before = _ctx_menu._hovered_i;
            _ctx_menu.onHover(mx, my);
            if (_ctx_menu._hovered_i != _cm_before) { _bg_dirty = true; _redraw(); }
        }
        // MenuBar hover -- update title highlight and dropdown row highlight
        if (_menubar) {
            int64_t _mb_hov_before = _menubar->_hovered_i, _mb_open_before = _menubar->_open_i;
            // Also track the open menu's highlighted popup row -- moving between
            // dropdown rows changes neither _hovered_i nor _open_i, so without
            // this the row highlight would not repaint.
            int64_t _mb_row_before = (_menubar->_open_i >= 0) ? _menubar->_menus[_menubar->_open_i]._hovered_i : -1;
            _menubar->onHover(mx, my, _win_w, _win_h);
            int64_t _mb_row_after = (_menubar->_open_i >= 0) ? _menubar->_menus[_menubar->_open_i]._hovered_i : -1;
            if (_menubar->_hovered_i != _mb_hov_before || _menubar->_open_i != _mb_open_before || _mb_row_after != _mb_row_before) { _bg_dirty = true; _redraw(); }
        }
        // Drag: if a draggable is captured, send move and skip hover logic.
        if (_spl_drag) {
            int64_t mouse_pos = _spl_drag->_horizontal ? mx : my;
            int64_t delta = mouse_pos - _spl_drag_start_mouse;
            int64_t total = _spl_drag->_horizontal ? _spl_drag->_frame_w : _spl_drag->_frame_h;
            int64_t avail = total - _spl_drag->_div_w;
            if (avail > 0) {
                double new_ratio = _spl_drag_start_ratio + (double)delta / avail;
                _spl_drag->setSplitRatio(new_ratio);
                _spl_drag->_doLayout();
                if (_spl_drag->_first)  _deepLayout(_spl_drag->_first,  _spl_drag->_first->_frame_w,  _spl_drag->_first->_frame_h);
                if (_spl_drag->_second) _deepLayout(_spl_drag->_second, _spl_drag->_second->_frame_w, _spl_drag->_second->_frame_h);
                // Mark splitter and both panes dirty to force full repaint
                _spl_drag->_dirty = true;
                if (_spl_drag->_first)  _markAllDirty(_spl_drag->_first);
                if (_spl_drag->_second) _markAllDirty(_spl_drag->_second);
                for (auto& entry : _elements) _markAllDirty(entry.elem);
                _bg_dirty = true; _redraw();
            }
            return;  // splitter drag handled -- skip hover logic
        } else if (_sv_drag && _sv_drag->_sb_drag) {
            if (_sv_drag->_horizontal) {
                int64_t dx = mx - _sv_drag->_sb_drag_start_y;
                int64_t cw = (_sv_drag->_child && _sv_drag->_child->minWidth() > 0) ? _sv_drag->_child->minWidth() : (_sv_drag->_content_w > 0 ? _sv_drag->_content_w : _sv_drag->_frame_w);
                int64_t maxOff = ::std::max(int64_t(0), cw - _sv_drag->_frame_w);
                if (maxOff > 0 && _sv_drag->_frame_w > 0) {
                    int64_t sbW = ::std::max(int64_t(20), _sv_drag->_frame_w * _sv_drag->_frame_w / cw);
                    double trackW = (double)(_sv_drag->_frame_w - sbW);
                    int64_t newScroll = _sv_drag->_sb_drag_start_scroll + (int64_t)(dx / trackW * maxOff);
                    _sv_drag->_scroll_y = ::std::max(int64_t(0), ::std::min(newScroll, maxOff));
                    _sv_drag->_velocity = 0; _sv_drag->_dirty = true;
                    _redraw();
                }
            } else {
                int64_t dy = my - _sv_drag->_sb_drag_start_y;
                int64_t ch = (_sv_drag->_child && _sv_drag->_child->minHeight() > 0) ? _sv_drag->_child->minHeight() : (_sv_drag->_content_h > 0 ? _sv_drag->_content_h : _sv_drag->_frame_h);
                int64_t maxOff = ::std::max(int64_t(0), ch - _sv_drag->_frame_h);
                if (maxOff > 0 && _sv_drag->_frame_h > 0) {
                    int64_t sbH = ::std::max(int64_t(20), _sv_drag->_frame_h * _sv_drag->_frame_h / ch);
                    double trackH = (double)(_sv_drag->_frame_h - sbH);
                    int64_t newScroll = _sv_drag->_sb_drag_start_scroll + (int64_t)(dy / trackH * maxOff);
                    _sv_drag->_scroll_y = ::std::max(int64_t(0), ::std::min(newScroll, maxOff));
                    _sv_drag->_velocity = 0; _sv_drag->_dirty = true;
                    _redraw();
                }
            }
            return;
        }
        if (_drag_ctrl) {
            auto* draggable = dynamic_cast<UIDraggable*>(_drag_ctrl);
            if (draggable) {
                UIEvent ev; ev.type = UIEventType::DragMove; ev.x = mx; ev.y = my;
                draggable->onDragMove(ev);
                _redraw();
            }
            return;
        }
        // While a menubar menu or context menu is open, the popup owns all
        // hover -- suppress widget hover so buttons/inputs beneath the open
        // list do not highlight through the overlay.
        if ((_menubar && _menubar->_open_i >= 0) || _ctx_menu._open) {
            if (_hover_ctrl) {
                UIEvent ev; ev.type = UIEventType::HoverEnd; _hover_ctrl->onHover(ev);
                _tooltip.hide();
                _hover_ctrl = nullptr; _hover_ctrl_owner = nullptr;
                _bg_dirty = true; _redraw();
            }
            return;
        }
        _apply_hover(mx, my);
    }

    // ── WindowBackend (T5 Step 2c-ii): the XCB / X11 backend ─────────────────
    // The live windowed Window IS a WindowBackend, so Step 3's shared driver can
    // drive it through the same seam as the headless (2b) and future Wayland
    // backends. ADDITIVE ONLY: run() is unchanged and still owns its select() +
    // _pollAndDispatch() loop; these overrides are not yet on the live path (they
    // mirror 2a/2b's additive shape). Each is a thin wrapper over existing XCB
    // machinery. X11 has no prepare_read barrier, so beginWait() just flushes and
    // returns ReadyToBlock and endWait() is a no-op.
    //
    // Close channel (resolved, T5 Step 3a): WindowBackend now has shouldClose(),
    // which the driver queries each turn after drainEvents(). A native quit
    // (WM_DELETE / Escape) sets _close_requested inside _pollAndDispatch() and is
    // surfaced through shouldClose(); run() still also observes close via its own
    // direct _pollAndDispatch() return (unchanged) until Step 3c rewires it.
    ::std::vector<int> inputFds() override {
        return { xcb_get_file_descriptor(_conn) };          // the X11 display socket
    }
    backend::WaitPlan beginWait() override {
        xcb_flush(_conn);                                   // push queued frames before blocking
        return backend::WaitPlan::ReadyToBlock;             // X11: no read barrier / retry
    }
    void endWait(bool /*inputReadable*/) override {}        // X11 needs no post-wait step
    bool drainEvents() override {
        // Decode + dispatch pending XCB events. _pollAndDispatch() self-presents
        // (each handler calls _redraw()), so nothing is left for the driver to
        // re-present → return false. A native close (WM_DELETE / Escape) is now
        // recorded in _close_requested by _pollAndDispatch() and surfaced via
        // shouldClose() below — the driver queries that, not this return.
        (void)_pollAndDispatch();
        return false;
    }
    bool shouldClose() override { return _close_requested; }  // native quit or close()
    void present(const backend::FrameBuffer& frame) override {
        // Blit an already-rendered PRGB32 frame via xcb_put_image (same idiom as
        // _redraw()'s present: 24-bit TrueColor visual, 32-bit storage). Separate
        // from rendering — the driver/renderer produced `frame`.
        if (!frame.pixels) return;
        xcb_put_image(_conn, XCB_IMAGE_FORMAT_Z_PIXMAP, _win, _gc,
                      (uint16_t)frame.width, (uint16_t)frame.height, 0, 0, 0, 24,
                      (uint32_t)(frame.stride * frame.height),
                      reinterpret_cast<const uint8_t*>(frame.pixels));
        xcb_flush(_conn);
    }

    // ── _pollAndDispatch: drain all pending XCB events (non-blocking) ─────
    // Extracted verbatim from run()'s inner event-drain loop (T5 Step 2c-i, a
    // pure code move — no behaviour change). Returns true iff a close was
    // requested (WM_DELETE or Escape-to-close); run() then exits immediately,
    // exactly as the former inline `return;` did (skipping onWindowClose,
    // unchanged). All dispatch lambdas and member access are byte-identical.
    bool _pollAndDispatch() {
            xcb_generic_event_t* event;
            while ((event = xcb_poll_for_event(_conn))) {
                switch (event->response_type & ~0x80) {
                case XCB_EXPOSE: {
                    auto* ev = reinterpret_cast<xcb_expose_event_t*>(event);
                    if (ev->count == 0) _redraw();  // count==0 means last in series
                break;
                }
                case XCB_CLIENT_MESSAGE: {
                    auto* cm = reinterpret_cast<xcb_client_message_event_t*>(event);
                    if (cm->data.data32[0] == _wm_delete_window) {
                        free(event); _close_requested = true; return true;
                    }
                break;
                }
                case XCB_MAPPING_NOTIFY: {
                    if (_keymap.ok()) _keymap.refresh();                    // U-12: the keyboard mapping changed
                break;
                }
                case XCB_KEY_PRESS: {
                    auto* kp = reinterpret_cast<xcb_key_press_event_t*>(event);
                    bool _shift = (kp->state & 0x1) != 0;
                    bool _caps  = (kp->state & 0x2) != 0;
                    bool _ctrl  = (kp->state & 0x4) != 0;
                    // U-12: name the key from the user's layout. (The table is a US keyboard:
                    // it called a German "z" "y", and had no accented letter on any layout.)
                    ::std::string key_name;
                    bool _named_key; uint32_t _keysym = 0;
                    if (_keymap.ok()) {
                        // the layout can be changed while the program runs: look again when
                        // a key arrives after a pause (one round trip, at most every 2 s)
                        int64_t _now = (int64_t)::std::chrono::duration_cast<::std::chrono::milliseconds>(
                            ::std::chrono::steady_clock::now().time_since_epoch()).count();
                        if (_now - _keymap_checked_ms > 2000) { _keymap.refresh(); _keymap_checked_ms = _now; }
                        UIKey _uk = _keymap.translate(kp->detail, kp->state);
                        if (_uk.swallow) { free(event); continue; }       // a dead key, waiting for its letter
                        key_name = _uk.name; _named_key = _uk.named; _keysym = _uk.sym;
                        // A shortcut on a keyboard with no Latin layout at all (Russian only):
                        // Ctrl+C is the key in the C position, as every toolkit has it.
                        if (_ctrl && !_named_key && !key_name.empty() && (unsigned char)key_name[0] >= 0x80) {
                            ::std::string _us = _keycode_to_string(kp->detail, _shift, false);
                            if (_us.size() == 1) key_name = _us;
                        }
                        if (key_name.empty()) {                            // a modifier, or a key with no character
                            char _kb[8]; snprintf(_kb, sizeof(_kb), "#%d", (int)kp->detail);
                            key_name = _kb; _named_key = true;
                        }
                    } else {
                        key_name = _keycode_to_string(kp->detail, _shift, _caps);
                        _named_key = key_name.size() > 1;
                    }
                    const bool _is_alt_key = _keymap.ok() ? (_keysym == UIKeymap::K_Alt_L || _keysym == UIKeymap::K_Alt_R) : (kp->detail == 64);
                    bool _alt = (kp->state & 0x8) != 0;  // Mod1 = Alt
                    // Build modifier-prefixed key name for widget dispatch
                    // e.g. Shift+Left, Ctrl+a, Ctrl+Shift+Left
                    ::std::string mod_key = key_name;
                    if (_ctrl || _shift) {
                        ::std::string prefix;
                        if (_ctrl) prefix += "Ctrl+";
                        // Only add Shift+ for named keys ("Left", "Home", "F1", etc.).
                        // For single printable chars, _keycode_to_string already returned
                        // the shifted glyph ("#", "A", etc.) — prepending Shift+ again
                        // produces "Shift+#" or "Shift+A" which widgets can't insert.
                        // (a named key, not "longer than one byte": "é" is two bytes and a character)
                        if (_shift && _named_key) prefix += "Shift+";
                        mod_key = prefix + key_name;
                    }
                    // Overlay modals capture keys first (WINDOW-OVERLAYS): e.g. Esc
                    // to cancel, Enter to confirm. A dismissing modal promotes the
                    // next queued one. Tree/menubar stay blocked while a modal is up.
                    {
                        UIEvent _oe; _oe.type = UIEventType::KeyPress;
                        _oe.stringValue = mod_key.empty() ? key_name : mod_key;
                        if (_overlay_stack.deliverKey(_oe)) {
                            _bg_dirty = true; _redraw(); free(event); continue;
                        }
                    }
                    // Alt alone (keycode 64) toggles menubar focus
                    if (_menubar && _is_alt_key && !_alt) {
                        if (_menubar->_active || _menubar->isOpen()) { _menubar->closeAll(); }
                        else { _menubar->_active = true; _menubar->_hovered_i = 0; }
                        _bg_dirty = true; _redraw(); free(event); continue;
                    }
                    // F10 also activates menubar
                    if (_menubar && key_name == "F10" && !_menubar->isOpen()) {
                        _menubar->_active = true; _menubar->_hovered_i = 0;
                        _bg_dirty = true; _redraw(); free(event); continue;
                    }
                    // MenuBar key routing — takes priority when active or open
                    if (_menubar && (_menubar->isOpen() || _menubar->_active)) {
                        if (_menubar->handleKey(key_name)) {
                            // Keyboard activation stashes the chosen key rather
                            // than dispatching itself; drain it here so mouse and
                            // keyboard both flow through the one window handler.
                            ::std::string _msel = _menubar->takePendingSelect();
                            if (!_msel.empty()) _fireMenuSelect(_msel);
                            _bg_dirty = true; _redraw(); free(event); continue;
                        }
                    }
                    // Dismiss context menu on any key
                    if (_ctx_menu._open) { _ctx_menu.hide(); _bg_dirty = true; _redraw(); }
                    // (The file dialog captures keys via the overlay deliverKey gate
                    //  above — it is a FileDialogOverlay now, not a welded member.)
                    // ── Clipboard shortcuts — handled before route_key ──────────
                    if (mod_key == "Ctrl+c" || mod_key == "Ctrl+C") {
                        ::std::string sel = _getSelectedText();
                        if (!sel.empty()) _copyToClipboard(sel);
                        free(event); continue;
                    }
                    if (mod_key == "Ctrl+x" || mod_key == "Ctrl+X") {
                        ::std::string sel = _getSelectedText();
                        if (!sel.empty()) { _copyToClipboard(sel); _deleteSelectedText(); _bg_dirty=true; _redraw(); }
                        free(event); continue;
                    }
                    if (mod_key == "Ctrl+v" || mod_key == "Ctrl+V") {
                        _requestPaste();  // async: SelectionNotify will call _pasteText()
                        free(event); continue;
                    }

                    // Auto-route to focused TextInput / NumberInput
                    bool _key_handled = false;
                    ::std::function<bool(::std::shared_ptr<UIElement>)> route_key;
                    route_key = [&](::std::shared_ptr<UIElement> el) -> bool {
                        auto* ti = dynamic_cast<TextInput*>(el.get());
                        if (ti && ti->_focused) return ti->handleKey(mod_key);
                        auto* ni = dynamic_cast<NumberInput*>(el.get());
                        if (ni && ni->_focused) return ni->handleKey(key_name);
                        auto* sl = dynamic_cast<SelectList*>(el.get());
                        if (sl && sl->_focused) return sl->handleKey(key_name);
                        auto* ml = dynamic_cast<MultiLineTextInput*>(el.get());
                        if (ml && ml->_focused) return ml->handleKey(mod_key);
                        auto* ctr = dynamic_cast<UIContainerBase*>(el.get());
                        if (ctr) for (auto& k : ctr->_kids) if (route_key(k.elem)) return true;
                        auto* tv = dynamic_cast<TabView*>(el.get());
                        if (tv) for (auto& t : tv->_tabs) if (t.panel && route_key(t.panel)) return true;
                        auto* zst = dynamic_cast<ZStack*>(el.get());
                        if (zst) {
                            for (auto& k : zst->_kids) if (k.elem && route_key(k.elem)) return true;
                            for (auto& k : zst->_flex_kids) if (k.elem && route_key(k.elem)) return true;
                        }
                        auto* sv = dynamic_cast<ScrollView*>(el.get());
                        if (sv && sv->_child) if (route_key(sv->_child)) return true;
                        auto* spl4 = dynamic_cast<Splitter*>(el.get());
                        if (spl4) { if (spl4->_first && route_key(spl4->_first)) return true; if (spl4->_second && route_key(spl4->_second)) return true; }
                        return false;
                    };
                    for (auto& entry : _elements) if (route_key(entry.elem)) { _key_handled = true; break; }

                    // Tab / Shift+Tab: cycle focus through all enabled text inputs in document order
                    if (!_key_handled && (mod_key == "Tab" || mod_key == "Shift+Tab")) {
                        ::std::vector<UIElement*> _focusables;
                        ::std::function<void(::std::shared_ptr<UIElement>)> _collect_inputs;
                        _collect_inputs = [&](::std::shared_ptr<UIElement> el) {
                            if (!el || !el->_visible) return;
                            auto* ti = dynamic_cast<TextInput*>(el.get());
                            if (ti && ti->_enabled) { _focusables.push_back(el.get()); return; }
                            auto* ni = dynamic_cast<NumberInput*>(el.get());
                            if (ni && ni->_enabled) { _focusables.push_back(el.get()); return; }
                            auto* ml = dynamic_cast<MultiLineTextInput*>(el.get());
                            if (ml && ml->_enabled) { _focusables.push_back(el.get()); return; }
                            auto* ctr = dynamic_cast<UIContainerBase*>(el.get());
                            if (ctr) for (auto& k : ctr->_kids) _collect_inputs(k.elem);
                            auto* tv = dynamic_cast<TabView*>(el.get());
                            if (tv && tv->_active >= 0 && tv->_active < (int64_t)tv->_tabs.size() && tv->_tabs[tv->_active].panel)
                                _collect_inputs(tv->_tabs[tv->_active].panel);
                            auto* zst = dynamic_cast<ZStack*>(el.get());
                            if (zst) { for (auto& k : zst->_kids) _collect_inputs(k.elem); for (auto& k : zst->_flex_kids) _collect_inputs(k.elem); }
                            auto* sv = dynamic_cast<ScrollView*>(el.get());
                            if (sv && sv->_child) _collect_inputs(sv->_child);
                            auto* spl = dynamic_cast<Splitter*>(el.get());
                            if (spl) { if (spl->_first) _collect_inputs(spl->_first); if (spl->_second) _collect_inputs(spl->_second); }
                        };
                        for (auto& _entry : _elements) _collect_inputs(_entry.elem);

                        if (!_focusables.empty()) {
                            int64_t _cur_focus = -1;
                            for (int64_t _fi = 0; _fi < (int64_t)_focusables.size(); ++_fi) {
                                auto* _fti = dynamic_cast<TextInput*>(_focusables[_fi]);
                                if (_fti && _fti->_focused) { _cur_focus = _fi; break; }
                                auto* _fni = dynamic_cast<NumberInput*>(_focusables[_fi]);
                                if (_fni && _fni->_focused) { _cur_focus = _fi; break; }
                                auto* _fml = dynamic_cast<MultiLineTextInput*>(_focusables[_fi]);
                                if (_fml && _fml->_focused) { _cur_focus = _fi; break; }
                            }
                            if (_cur_focus >= 0) {
                                auto* _bti = dynamic_cast<TextInput*>(_focusables[_cur_focus]);
                                if (_bti) _bti->blur();
                                auto* _bni = dynamic_cast<NumberInput*>(_focusables[_cur_focus]);
                                if (_bni) _bni->blur();
                                auto* _bml = dynamic_cast<MultiLineTextInput*>(_focusables[_cur_focus]);
                                if (_bml) _bml->blur();
                            }
                            bool _tab_back = (mod_key == "Shift+Tab");
                            int64_t _n_foc = (int64_t)_focusables.size();
                            int64_t _next_focus = (_cur_focus < 0)
                                ? (_tab_back ? _n_foc - 1 : 0)
                                : (_tab_back ? (_cur_focus - 1 + _n_foc) % _n_foc : (_cur_focus + 1) % _n_foc);
                            auto* _nti = dynamic_cast<TextInput*>(_focusables[_next_focus]);
                            if (_nti) _nti->setFocus();
                            auto* _nni = dynamic_cast<NumberInput*>(_focusables[_next_focus]);
                            if (_nni) _nni->setFocus();
                            auto* _nml = dynamic_cast<MultiLineTextInput*>(_focusables[_next_focus]);
                            if (_nml) _nml->setFocus();
                            _key_handled = true;
                            _redraw();
                        }
                    }

                    // Window-level key handlers always receive the key.
                    if (!_key_handlers.empty()) {
                        UIEvent _kev;
                        _kev.type = UIEventType::KeyPress;
                        _kev.stringValue = mod_key;
                        // ADV-§8 Med: snapshot — a handler may add/drop key
                        // handlers mid-dispatch and dangle this loop.
                        auto _hs = _key_handlers;
                        for (auto& h : _hs) h(_kev);
                    }
                    // Escape-to-close is opt-in via setCloseOnEscape(); off by
                    // default so an app that registers no key handler isn't
                    // surprised by Escape quitting the window. A focused element
                    // that consumed the key (_key_handled) suppresses it.
                    if (_close_on_escape && !_key_handled && key_name == "Escape") {
                        free(event); _close_requested = true; return true;
                    }
                    _redraw();
                break;
                }
                case XCB_BUTTON_PRESS: {
                    auto* bp = reinterpret_cast<xcb_button_press_event_t*>(event);
                    int16_t mx = bp->event_x, my = bp->event_y;

                    // ── Overlay modal gate (WINDOW-OVERLAYS) ─────────────
                    // Replaces the welded [win setModal:panel] rect-gate. A modal
                    // overlay takes priority over the whole tree AND the chrome
                    // (menubar, context menu), so it is handled here, first. A LEFT
                    // press is delivered to the active modal via the stack: a
                    // panel-wrapping ModalOverlay reports "not consumed" for an
                    // in-panel point, so that click falls through to the panel's own
                    // tree widgets; anything the modal consumes (an out-of-panel
                    // click, or a self-drawing modal's own hit) is swallowed. A
                    // non-left press the modal does not pass to the tree is swallowed
                    // too, so the UI behind the scrim is inert, not merely dimmed.
                    // (_abs_*-based point tests live in the overlay; see
                    // ModalOverlay::passesPointToTree.)
                    if (_overlay_stack.capturesInput()) {
                        if (bp->detail == 1) {
                            UIEvent _oe; _oe.type = UIEventType::Click;
                            _oe.wx = mx; _oe.wy = my; _oe.x = mx; _oe.y = my;
                            if (_overlay_stack.deliverClick(_oe)) {
                                _bg_dirty = true; _redraw(); free(event); continue;
                            }
                            // not consumed: the modal passes this point to the tree
                        } else if (!_overlay_stack.passesPointToTree(mx, my)) {
                            free(event); continue;
                        }
                    }
                    // ── Modal guard: when active, only dispatch to topmost element ──
                    if (_modal_active.load(::std::memory_order_acquire)) {
                        if (bp->detail == 1 && !_elements.empty()) {
                            auto& top = _elements.back();
                            if (top.elem->_visible) {
                                int64_t olx = 0, oly = 0;
                                if (auto* cl = _ui_hit_clickable(top.elem, mx - top.x, my - top.y, olx, oly)) {
                                    UIEvent ev; ev.type = UIEventType::Click; ev.x = olx; ev.y = oly;
                                    cl->onClick(ev);
                                }
                                _redraw();
                            }
                        }
                        free(event); continue;
                    }

                    // ── Right-click: show context menu ──────────────────────
                    if (bp->detail == 3) {
                        // Fire right-click handlers. ADV-§8 Med: snapshot — a
                        // handler may register/clear right-click handlers
                        // mid-dispatch and dangle this loop.
                        auto _rs = _right_click_handlers;
                        for (auto& h : _rs) h();
                        _bg_dirty = true; _redraw();
                        free(event); continue;
                    }
                    // ── Left-click: menubar takes priority ──────────────────
                    if (bp->detail == 1 && _menubar) {
                        if (_menubar->containsPoint(mx, my) || _menubar->isOpen()) {
                            ::std::string key = _menubar->onClick(mx, my, _win_w, _win_h);
                            if (!key.empty()) _fireMenuSelect(key);
                            _bg_dirty = true; _redraw(); free(event); continue;
                        }
                    }
                    // ── Left-click: handle context menu first ────────────────
                    if (bp->detail == 1 && _ctx_menu._open) {
                        if (_ctx_menu.contains(mx, my)) {
                            ::std::string key = _ctx_menu.onClick(mx, my);
                            _ctx_menu.hide();
                            if (!key.empty()) _fireMenuSelect(key);
                            _redraw(); free(event); continue;
                        } else {
                            // Click outside menu — dismiss
                            _ctx_menu.hide(); _redraw();
                            // Fall through to normal click handling
                        }
                    }

                    // ── Scroll wheel: buttons 4 (up) and 5 (down) ──────────
                    if (bp->detail == 4 || bp->detail == 5) {
                        int64_t direction = (bp->detail == 4) ? -1 : 1;  // 4=wheel up → scroll up (content moves up); 5=wheel down → scroll down
                        // An active modal overlay (e.g. the file dialog) captures
                        // scroll for its own list; the tree below stays inert.
                        if (_overlay_stack.deliverScroll(direction, mx, my)) {
                            _bg_dirty = true; _redraw(); free(event); continue;
                        }
                        // Deliver the wheel to the INNERMOST scrollable under the cursor, handing
                        // off outward only when the inner one is at its limit (Phase 4). One shared
                        // walk over recorded geometry — the old lambda checked the outermost first
                        // and never descended a ScrollView's child, so a nested list never scrolled.
                        if (_ui_scroll_notch(_elements, mx, my, direction, _natural_scroll)) _redraw();
                        free(event); continue;  // scroll handled — don't fall through
                    }

                    if (bp->detail == 1) {  // left button only
                        // (Overlay modals — including the file dialog, now a
                        // FileDialogOverlay — are handled at the top of BUTTON_PRESS,
                        // so they take priority over the menubar/context menu and
                        // consume the click there; see the overlay modal gate above.
                        // WINDOW-OVERLAYS.)
                        // Legacy fillRect click
                        for (auto& r : _rects) {
                            if (r.cb && mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) {
                                r.cb();
                                _redraw();
                                break;
                            }
                        }
                        // UIElement onClick dispatch — recurses into containers
                        // Helper lambda: given a point in container-local coords, find the
                        // deepest clickable element and fire onClick on it.
                        Dropdown* _clicked_dd = nullptr;        // the Dropdown this press was delivered to (U-6)
                        ::std::function<bool(::std::shared_ptr<UIElement>, int64_t, int64_t)> dispatch_click;
                        dispatch_click = [&](::std::shared_ptr<UIElement> elem, int64_t lx, int64_t ly) -> bool {
                            if (!elem || !elem->_visible) return false;  // invisible subtree: never receives pointer events
                            // Dropdown: extended hit area when open includes popup rows below.
                            auto* dd = dynamic_cast<Dropdown*>(elem.get());
                            if (dd) {
                                bool in_header = (lx >= 0 && lx < dd->_frame_w && ly >= 0 && ly < dd->_frame_h);
                                bool in_popup  = dd->_open && lx >= 0 && lx < dd->_frame_w
                                    && ly >= dd->_frame_h && ly < dd->_frame_h + dd->_popupH();
                                if (in_header || in_popup) {
                                    UIEvent ev; ev.type = UIEventType::Click; ev.x = lx; ev.y = ly;
                                    _clicked_dd = dd;
                                    dd->onClick(ev); _redraw(); return true;
                                } else if (dd->_open) {
                                    dd->_open = false; dd->_dirty = true; _redraw();
                                }
                                return false;
                            }
                            // ScrollView: check scrollbar first, then pass to child.
                            auto* sv = dynamic_cast<ScrollView*>(elem.get());
                            if (sv) {
                                if (sv->_inScrollbar(lx, ly)) {
                                    // Click on scrollbar — jump to position and begin drag
                                    sv->_scrollbarJump(sv->_horizontal ? lx : ly);
                                    sv->_sb_drag = true; sv->_sb_drag_start_y = sv->_horizontal ? mx : my; sv->_sb_drag_start_scroll = sv->_scroll_y;
                                    _sv_drag = sv;  // track at window level for MOTION_NOTIFY
                                    _sv_drag_owner = sv ? sv->shared_from_this() : nullptr;
                                    _drag_ctrl = nullptr; _drag_ctrl_owner = nullptr;  // prevent normal drag from firing
                                    _redraw(); return true;
                                }
                                if (sv->_child) {
                                    int64_t clx, cly;
                                    if (sv->_hitScroll(lx, ly, clx, cly))
                                        return dispatch_click(sv->_child, clx, cly);
                                }
                            }
                            // TabView: header click changes tab, content click recurses into active panel
                            auto* tv = dynamic_cast<TabView*>(elem.get());
                            if (tv) {
                                if (ly >= 0 && ly < tv->_tab_h) {
                                    // Click in tab bar — switch tab
                                    tv->handleClick(lx, ly);
                                    _redraw(); return true;
                                } else if (!tv->_tabs.empty() && tv->_tabs[tv->_active].panel) {
                                    // Click in content — recurse into active panel
                                    auto& panel = tv->_tabs[tv->_active].panel;
                                    int64_t py = ly - tv->_tab_h;
                                    if (lx >= 0 && lx < tv->_frame_w && py >= 0)
                                        return dispatch_click(panel, lx, py);
                                }
                                return false;
                            }
                            // ZStack: hit-test its children and recurse.
                            auto* zst = dynamic_cast<ZStack*>(elem.get());
                            if (zst) {
                                int64_t W = zst->_frame_w, H = zst->_frame_h;
                                // Flex kids on top — check them first (reverse order)
                                for (int64_t i = (int64_t)zst->_flex_kids.size()-1; i >= 0; --i) {
                                    auto& k = zst->_flex_kids[i];
                                    int64_t kx=(int64_t)(k.fx*W), ky=(int64_t)(k.fy*H);
                                    int64_t kw=(int64_t)(k.fw*W), kh=(int64_t)(k.fh*H);
                                    if (lx>=kx && lx<kx+kw && ly>=ky && ly<ky+kh)
                                        if (dispatch_click(k.elem, lx-kx, ly-ky)) return true;
                                }
                                for (int64_t i = (int64_t)zst->_kids.size()-1; i >= 0; --i) {
                                    auto& k = zst->_kids[i];
                                    if (lx>=k.x && lx<k.x+k.w && ly>=k.y && ly<k.y+k.h)
                                        if (dispatch_click(k.elem, lx-k.x, ly-k.y)) return true;
                                }
                                return false;
                            }
                            // Splitter: check divider drag or delegate to pane
                            auto* spl = dynamic_cast<Splitter*>(elem.get());
                            if (spl) {
                                spl->_doLayout();  // ensure _div_pos is current before hit test
                                if (spl->_hitDivider(lx, ly)) {
                                    // Start drag on divider
                                    _spl_drag = spl;
                                    _spl_drag_owner = spl ? spl->shared_from_this() : nullptr;
                                    _spl_drag_start_mouse = spl->_horizontal ? mx : my;
                                    _spl_drag_start_ratio  = spl->_ratio;
                                    _drag_ctrl = nullptr; _drag_ctrl_owner = nullptr;
                                    return true;
                                }
                                // Delegate to first or second pane
                                if (spl->_horizontal) {
                                    if (lx < spl->_div_pos && spl->_first)
                                        return dispatch_click(spl->_first, lx, ly);
                                    if (lx >= spl->_div_pos + spl->_div_w && spl->_second)
                                        return dispatch_click(spl->_second, lx - spl->_div_pos - spl->_div_w, ly);
                                } else {
                                    if (ly < spl->_div_pos && spl->_first)
                                        return dispatch_click(spl->_first, lx, ly);
                                    if (ly >= spl->_div_pos + spl->_div_w && spl->_second)
                                        return dispatch_click(spl->_second, lx, ly - spl->_div_pos - spl->_div_w);
                                }
                                return false;
                            }
                            // Is it a container? Try children first (depth-first).
                            auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
                            if (ctr) {
                                // Check open dropdowns first — their popup extends below frame
                                for (auto& kid : ctr->_kids) {
                                    auto* dd = dynamic_cast<Dropdown*>(kid.elem.get());
                                    if (dd && dd->_open) {
                                        int64_t popup_bottom = kid.y + kid.h + dd->_popupH();
                                        if (lx >= kid.x && lx < kid.x + kid.w && ly >= kid.y && ly < popup_bottom) {
                                            if (dispatch_click(kid.elem, lx - kid.x, ly - kid.y)) return true;
                                        }
                                    }
                                }
                                int64_t ci = ctr->_hitChild(lx, ly);
                                if (ci >= 0) {
                                    auto& kid = ctr->_kids[ci];
                                    if (dispatch_click(kid.elem, lx - kid.x, ly - kid.y)) return true;
                                }
                            }
                            // Try the element itself.
                            auto* draggable = dynamic_cast<UIDraggable*>(elem.get());
                            if (draggable && dynamic_cast<UIControl*>(elem.get()) && dynamic_cast<UIControl*>(elem.get())->_enabled) {
                                _drag_ctrl = dynamic_cast<UIControl*>(elem.get());
                                _drag_ctrl_owner = elem;  // keep alive while dragging
                                _drag_origin_x = lx; _drag_origin_y = ly;
                                // Give slider (and future draggables) both local and window coords.
                                auto* sl = dynamic_cast<Slider*>(elem.get());
                                if (sl) { sl->_drag_elem_x = lx; sl->_drag_win_x = mx; sl->_drag_elem_y = ly; sl->_drag_win_y = my; }
                                UIEvent ev; ev.type = UIEventType::DragStart; ev.x = lx; ev.y = ly; ev.wx = mx; ev.wy = my;
                                draggable->onDragStart(ev);
                                _redraw();
                                return true;
                            }
                            auto* clickable = dynamic_cast<UIClickable*>(elem.get());
                            if (clickable) {
                                // Visual press only — onClick fires on BUTTON_RELEASE
                                clickable->setPressed(true);
                                _press_ctrl = clickable; _press_lx = lx; _press_ly = ly;  // save local coords for onClick
                                { auto* _pe = dynamic_cast<UIElement*>(clickable); _press_ctrl_owner = _pe ? _pe->shared_from_this() : nullptr; }
                                _redraw();
                                return true;
                            }
                            return false;
                        };
                        // Close any open dropdowns that weren't clicked.
                        // abs_x/abs_y carry the accumulated window-absolute offset for correct hit-testing.
                        ::std::function<void(::std::shared_ptr<UIElement>, int64_t, int64_t)> close_dropdowns;
                        close_dropdowns = [&](::std::shared_ptr<UIElement> el, int64_t abs_x, int64_t abs_y) {
                            auto* dd = dynamic_cast<Dropdown*>(el.get());
                            if (dd && dd->_open) {
                                bool hit = (mx >= abs_x && mx < abs_x + dd->_frame_w
                                    && my >= abs_y && my < abs_y + dd->_frame_h + dd->_popupH());
                                if (!hit) { dd->_open = false; dd->_dirty = true; }
                            }
                            auto* ctr = dynamic_cast<UIContainerBase*>(el.get());
                            if (ctr) for (auto& k : ctr->_kids) close_dropdowns(k.elem, abs_x + k.x, abs_y + k.y);
                        };
                        for (auto& entry : _elements) close_dropdowns(entry.elem, entry.x, entry.y);
                        // U-6: that pass only looks inside plain lists. A Dropdown in a TabView,
                        // ScrollView, ZStack or Splitter stayed open when the click went
                        // elsewhere. Note every one still open; whichever of them this click
                        // is not for is closed once the click has been delivered.
                        ::std::vector<::std::shared_ptr<UIElement>> _open_dds;
                        for (auto& entry : _elements)
                            _ui_walk(entry.elem, [&](const ::std::shared_ptr<UIElement>& e) {
                                auto* d = dynamic_cast<Dropdown*>(e.get()); if (d && d->_open) _open_dds.push_back(e); });
                        auto _close_other_dds = [&](Dropdown* keep) {
                            bool any = false;
                            for (auto& e : _open_dds) { auto* d = static_cast<Dropdown*>(e.get());
                                if (d != keep && d->_open) { d->_open = false; d->_dirty = true; any = true; } }
                            if (any) { _bg_dirty = true; _redraw(); }
                        };

                        // Dedicated popup-click pass: walk the full tree with window-absolute coords.
                        // If the click lands inside any open dropdown popup, claim it immediately.
                        // This handles dropdowns nested arbitrarily deep inside containers.
                        // Dedicated popup-click pass, from recorded geometry (Part 1b): if the click
                        // lands in any open dropdown's popup, claim it. The dropdown's recorded
                        // _abs_* already carry every ancestor offset, so the local coords (and thus
                        // the hit row) are right in split panes and scrolled views — where the old
                        // hand-walk put the popup at the unscrolled / un-paned spot.
                        bool _popup_claimed = false;
                        if (Dropdown* _pdd = _ui_open_popup_at(_elements, mx, my)) {
                            _press_ctrl = dynamic_cast<UIClickable*>(_pdd);
                            _press_ctrl_owner = _pdd->shared_from_this();
                            _press_lx = mx - _pdd->_abs_x;   // local x within the dropdown
                            _press_ly = my - _pdd->_abs_y;   // local y (>= frame_h = popup area)
                            _popup_claimed = true;
                        }
                        if (_popup_claimed) { _close_other_dds(dynamic_cast<Dropdown*>(_press_ctrl)); _redraw(); free(event); continue; }

                        // Gap 2: route focus through the choke point. Widgets self-focus
                        // via onClick; if the click lands on nothing focusable, blur below.
                        _focus_touched_this_click = false;
                        for (auto& entry : _elements) {
                            if (!entry.elem->_enabled || !entry.elem->_visible) continue;
                            if (mx >= entry.x && mx < entry.x + entry.w && my >= entry.y && my < entry.y + entry.h) {
                                if (dispatch_click(entry.elem, mx - entry.x, my - entry.y)) break;
                            }
                        }
                        if (!_focus_touched_this_click) setFocus(nullptr);
                        _close_other_dds(_clicked_dd);          // U-6
                    }
                break;
                }
                case XCB_BUTTON_RELEASE: {
                    // Overlay modal gate — see XCB_BUTTON_PRESS. Without this the
                    // widgets behind the scrim still complete a click or drag, so
                    // the modal would be modal only by appearance. A point the
                    // active modal passes to the tree (inside a panel-wrapping
                    // ModalOverlay's panel) is let through so the panel's own widgets
                    // complete their click; everything else is swallowed.
                    {
                        auto* _re = reinterpret_cast<xcb_button_release_event_t*>(event);
                        if (_overlay_stack.capturesInput() &&
                            !_overlay_stack.passesPointToTree((int64_t)_re->event_x,
                                                              (int64_t)_re->event_y)) {
                            break;
                        }
                    }
                    auto* br = reinterpret_cast<xcb_button_release_event_t*>(event);
                    int16_t mx = br->event_x, my = br->event_y;
                    if (_sv_drag) {
                        _sv_drag->_sb_drag = false; _sv_drag = nullptr; _sv_drag_owner = nullptr; _redraw();
                    }
                    if (_spl_drag) { _spl_drag = nullptr; _spl_drag_owner = nullptr; _redraw(); }
                    if (_drag_ctrl) {
                        auto* draggable = dynamic_cast<UIDraggable*>(_drag_ctrl);
                        if (draggable) {
                            auto* br = reinterpret_cast<xcb_button_release_event_t*>(event);
                            UIEvent ev; ev.type = UIEventType::DragEnd; ev.x = br->event_x; ev.y = br->event_y;
                            draggable->onDragEnd(ev);
                        }
                        _drag_ctrl = nullptr; _drag_ctrl_owner = nullptr;
                        _redraw();
                    }
                    // Fire onClick on release if mouse is still over the pressed widget,
                    // then recalculate hover — matching correct button behaviour.
                    if (br->detail == 1 && _press_ctrl) {
                        _press_ctrl->setPressed(false);
                        // Always fire onClick on release — the press began on this widget.
                        { UIEvent ev; ev.type = UIEventType::Click; ev.x = _press_lx; ev.y = _press_ly; _press_ctrl->onClick(ev); }  // local coords from press
                        _press_ctrl = nullptr;
                        _press_ctrl_owner = nullptr;
                        // Recalculate hover from release position so button returns to hover state immediately.
                        _hover_ctrl = nullptr;  // reset so _apply_hover sees a fresh state
                        _hover_ctrl_owner = nullptr;
                        _apply_hover(mx, my);
                        _redraw();
                    }
                break;
                }
                case XCB_MOTION_NOTIFY: {
                    // Overlay modal gate — see XCB_BUTTON_PRESS. Without this the
                    // widgets behind the scrim still highlight on hover, so the modal
                    // would be modal only by appearance. A point the active modal
                    // passes to the tree (inside a panel-wrapping ModalOverlay's
                    // panel) is let through so the panel's own widgets hover.
                    {
                        auto* _mg = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                        if (_overlay_stack.capturesInput() &&
                            !_overlay_stack.passesPointToTree((int64_t)_mg->event_x,
                                                              (int64_t)_mg->event_y)) {
                            break;
                        }
                    }
                    auto* mn = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                    _handle_pointer_motion(mn->event_x, mn->event_y);
                break;
                }
                case XCB_LEAVE_NOTIFY: {
                    // Mouse left the window — clear hover state so buttons don't stay
                    // highlighted after the pointer exits (no further MOTION_NOTIFY arrives).
                    // Filter to XCB_NOTIFY_MODE_NORMAL to ignore grab/ungrab transitions
                    // that X11 fires internally during button press/release.
                    auto* ln = reinterpret_cast<xcb_leave_notify_event_t*>(event);
                    if (ln->mode == XCB_NOTIFY_MODE_NORMAL && _hover_ctrl) {
                        UIEvent ev; ev.type = UIEventType::HoverEnd; _hover_ctrl->onHover(ev); _tooltip.hide();
                        _hover_ctrl = nullptr;
                        _hover_ctrl_owner = nullptr;
                        _bg_dirty = true;
                        _redraw();
                    }
                break;
                }
                case XCB_CONFIGURE_NOTIFY: {
                    auto* cn = reinterpret_cast<xcb_configure_notify_event_t*>(event);
                    int64_t nw = cn->width, nh = cn->height;
                    if (nw > 0 && nh > 0 && (nw != _win_w || nh != _win_h)) {
                        _win_w = nw; _win_h = nh;
                        // Recreate Blend2D image at new size
                        _bl_ctx.end();
                        _bl_image.create((int)nw, (int)nh, BL_FORMAT_PRGB32);
                        _bl_ctx.begin(_bl_image, _yeet_render_ctx_info());
                        _bl_ctx.set_rendering_quality(BL_RENDERING_QUALITY_ANTIALIAS);
                        // Dismiss context menu on resize
                        if (_ctx_menu._open) { _ctx_menu.hide(); }
                        if (_menubar) { _menubar->closeAll(); }
                        // Recompute element frames from layout rules, then repaint
                        _relayout();
                        // Force full repaint
                        _bg_dirty = true;
                        for (auto& entry : _elements) _markAllDirty(entry.elem);
                        _redraw();
                    }
                break;
                }
                // ── SelectionRequest: another app wants our clipboard data ─────
                case XCB_SELECTION_REQUEST: {
                    auto* sr = reinterpret_cast<xcb_selection_request_event_t*>(event);
                    xcb_selection_notify_event_t notify = {};
                    notify.response_type = XCB_SELECTION_NOTIFY;
                    notify.requestor  = sr->requestor;
                    notify.selection  = sr->selection;
                    notify.target     = sr->target;
                    notify.property   = XCB_ATOM_NONE;  // default: refuse
                    notify.time       = sr->time;
                    if (sr->target == _atom_targets && sr->property != XCB_ATOM_NONE) {
                        // Advertise that we support UTF8_STRING and STRING
                        xcb_atom_t supported[] = { _atom_utf8, XCB_ATOM_STRING };
                        xcb_change_property(_conn, XCB_PROP_MODE_REPLACE, sr->requestor,
                            sr->property, XCB_ATOM_ATOM, 32, 2, supported);
                        notify.property = sr->property;
                    } else if ((sr->target == _atom_utf8 || sr->target == XCB_ATOM_STRING)
                             && sr->property != XCB_ATOM_NONE && !_clipboard_text.empty()) {
                        xcb_change_property(_conn, XCB_PROP_MODE_REPLACE, sr->requestor,
                            sr->property, _atom_utf8, 8,
                            (uint32_t)_clipboard_text.size(), _clipboard_text.c_str());
                        notify.property = sr->property;
                    }
                    xcb_send_event(_conn, 0, sr->requestor, 0,
                        reinterpret_cast<const char*>(&notify));
                    xcb_flush(_conn);
                break;
                }

                // ── SelectionNotify: clipboard owner delivered data to us ──────
                case XCB_SELECTION_NOTIFY: {
                    auto* sn = reinterpret_cast<xcb_selection_notify_event_t*>(event);
                    if (sn->property != XCB_ATOM_NONE && sn->property == _atom_xsel_data) {
                        // Read the pasted data from our window property
                        auto ck = xcb_get_property(_conn, 1, _win, _atom_xsel_data,
                            XCB_ATOM_ANY, 0, UINT32_MAX / 4);
                        auto* reply = xcb_get_property_reply(_conn, ck, nullptr);
                        if (reply && reply->type != XCB_ATOM_NONE && xcb_get_property_value_length(reply) > 0) {
                            const char* data = (const char*)xcb_get_property_value(reply);
                            int len = xcb_get_property_value_length(reply);
                            ::std::string pasted(data, (size_t)len);
                            _pasteText(pasted);
                            _bg_dirty = true; _redraw();
                        }
                        free(reply);
                    }
                break;
                }

                default: break;
                #ifdef HAVE_XCB_XINPUT
                case XCB_GE_GENERIC: {
                    auto* ge = reinterpret_cast<xcb_ge_generic_event_t*>(event);
                    if (!_xi_opcode || ge->extension != _xi_opcode
                        || ge->event_type != XCB_INPUT_MOTION)
                        { free(event); continue; }
                    auto* me = reinterpret_cast<xcb_input_motion_event_t*>(event);
                    int16_t mx = (int16_t)(me->event_x >> 16);
                    int16_t my = (int16_t)(me->event_y >> 16);
                    auto dev_it = _xi_scroll.find(me->deviceid);
                    if (dev_it != _xi_scroll.end()) {
                        // Decode valuator mask and compute scroll delta
                        // Access valuator data via wire-format pointer arithmetic —
                        // more portable than xcb_input_motion_* accessors which vary by version.
                        // Layout after the fixed struct: [button_mask] [valuator_mask] [axis_values]
                        uint32_t* btn_mask = (uint32_t*)(me + 1);
                        uint32_t* vmask    = btn_mask + me->buttons_len;
                        xcb_input_fp3232_t* vals = (xcb_input_fp3232_t*)(vmask + me->valuators_len);
                        // ADV-§6b Low: bound every wire-format region against the event's
                        // real size (32-byte base + ge->length*4). A malformed
                        // buttons_len/valuators_len, or more set mask bits than axis
                        // values present, would otherwise read past the event.
                        const uint8_t* ev_base = (const uint8_t*)me;
                        size_t ev_size   = (size_t)32 + (size_t)ge->length * 4u;
                        size_t off_vmask = (size_t)((const uint8_t*)vmask - ev_base);
                        size_t off_vals  = (size_t)((const uint8_t*)vals  - ev_base);
                        int vmask_avail  = (off_vmask <= ev_size) ? (int)((ev_size - off_vmask) / 4) : 0;
                        int max_vals     = (off_vals  <= ev_size) ? (int)((ev_size - off_vals) / sizeof(xcb_input_fp3232_t)) : 0;
                        int mask_len = (int)me->valuators_len;
                        if (mask_len > vmask_avail) mask_len = vmask_avail;
                        int vi = 0;
                        double dy = 0.0;
                        for (int w = 0; w < mask_len; ++w) {
                            for (int b = 0; b < 32; ++b) {
                                if (!(vmask[w] & (1u << b))) continue;
                                if (vi >= max_vals) break;   // out of axis values — truncated/malformed
                                double v = vals[vi].integral + vals[vi].frac / 4294967296.0;
                                ++vi;
                                int vnum = w * 32 + b;
                                auto si = dev_it->second.find((uint16_t)vnum);
                                if (si == dev_it->second.end()) continue;
                                auto& info = si->second;
                                if (info.initialized) {
                                    double delta = v - info.last_value;
                                    double px = (delta / info.increment) * 40.0;
                                    if (info.is_vertical) dy += px;
                                }
                                info.last_value = v; info.initialized = true;
                            }
                        }
                        if (dy != 0.0) {
                            // An active modal overlay (e.g. the file dialog) captures XI2 smooth
                            // scroll; otherwise deliver it to the INNERMOST ScrollView under the
                            // cursor, handing off outward at a limit (Phase 4) — the same shared
                            // walk over recorded geometry the notch wheel uses.
                            int64_t dir = (dy > 0) ? 1 : -1;
                            if (_overlay_stack.deliverScroll(dir, mx, my)) {
                                _bg_dirty = true; _redraw();
                            } else if (_ui_scroll_smooth(_elements, mx, my, dy, _natural_scroll)) {
                                _redraw();
                            }
                        }
                    }
                    // XI2 is the only motion stream while XInput2 is active --
                    // drive widget hover and drag from it too.
                    _handle_pointer_motion(mx, my);
                    free(event); continue;
                }
                #endif  // HAVE_XCB_XINPUT
                }
                free(event);
            }  // inner xcb_poll_for_event loop
        return false;
    }

    void run() {
        // This thread owns rendering and the event loop from here on. Stamp it
        // so widget mutations from worker threads marshal here instead of racing.
        UIQueue::instance().mark_ui_thread();
        // ═══════════════════════════════════════════════════════════════════
        // Window::run() — The main event loop
        // ═══════════════════════════════════════════════════════════════════
        //
        // This loop runs on the main thread for the lifetime of the window.
        // It has five responsibilities, executed in order each iteration:
        //
        //  1. THEME RELOAD  — apply any pending theme change from reloadTheme()
        //  2. UI QUEUE      — drain mutations posted from background threads
        //                     (e.g. setText() called from subscribeAsync)
        //  3. TIMERS        — fire any due repeating timers, update next wake
        //  4. SCROLL        — tick scroll momentum physics at ~60fps
        //  5. TOOLTIP       — check if hover delay has expired, show if so
        //  6. XCB EVENTS    — drain all pending X11 events (non-blocking)
        //  7. SLEEP         — call select() to sleep until:
        //                     a) next XCB event arrives on xcb_fd
        //                     b) async thread wakes us via eventfd (_wake_fd)
        //                     c) next timer/scroll deadline expires
        //
        // Threading: ONLY this loop calls _redraw(), xcb_flush(), or xcb_put_image.
        // Background threads must use _ui_post() or the eventfd wake mechanism.
        // ═══════════════════════════════════════════════════════════════════
        int xcb_fd = xcb_get_file_descriptor(_conn);  // X11 socket fd for select()
        int64_t _momentum_next = 0;  // next time to tick scroll momentum (ms)
        // ── Loop-path toggle (T5 Step 3c) ──────────────────────────────────────
        // Default (env unset) = the legacy select() path below, byte-unchanged.
        // YEET_UI_LOOP=driver opts into the FrameDriver path: the window's fds join
        // the shared EventLoop so sockets/timers/HTTP are serviced in the same
        // runOnce() turn (the Phase-2 merge). Kept side-by-side for A/B; once the
        // driver path is proven on real windows the select() branch can be removed.
        const char* _loopenv = ::getenv("YEET_UI_LOOP");
        // A.3 / L0.5: the FrameDriver path is now the DEFAULT — the window's fds join the
        // shared EventLoop so sockets, BackgroundTimers and HTTP are serviced in the same
        // runOnce() turn as the window instead of starving while it is open. The legacy
        // select()-only loop remains as an opt-out (YEET_UI_LOOP=select) until the driver
        // path is validated on real windows across backends, after which it is removed.
        const bool  _use_driver = !(_loopenv && ::std::string(_loopenv) == "select");
        ::std::optional<driver::FrameDriver> _drv;  // created lazily on the driver path
        // Wait for the initial XCB_EXPOSE event so the window is
        // fully visible before we paint. Without this the first
        // xcb_put_image arrives before the window is realized.
        xcb_flush(_conn);
        {
            xcb_generic_event_t* ev = nullptr;
            while ((ev = xcb_wait_for_event(_conn)) != nullptr) {
                uint8_t t = ev->response_type & ~0x80;
                free(ev);
                if (t == XCB_EXPOSE) break;  // window is ready
            }
        }
        _relayout();  // ensure menubar height is applied before first paint
        _redraw();  // paint initial frame now that window is visible
        // Mark everything dirty so the first expose in the event loop
        // also repaints — the initial _redraw clears dirty flags but
        // xcb_put_image may not be visible until expose confirms.
        _bg_dirty = true;
        for (auto& entry : _elements) _markAllDirty(entry.elem);
        while (!_close_requested) {
            // ── Apply deferred theme reload ──────────────────────
            _doReloadTheme();
            // ── Drain UI mutation queue (from background threads) ─
            UIQueue::instance().drain();
            // ── Schedule this frame (timers, scroll momentum, tooltip) ───
            // The scheduling DECISION (what's due + the next wake deadline) is
            // the pure, unit-tested decide_frame() (yeet_graphics_ui_frame.h,
            // test_ui_frame.cpp); the SIDE EFFECTS stay here. This is a faithful
            // 1:1 replacement of the former inline blocks, same clock (_now_ms
            // and the tooltip both use CLOCK_MONOTONIC), same ordering, same
            // per-timer _redraw(), and the same momentum "no deadline when not
            // due" behaviour (T5 Step 1b).
            int64_t now = _now_ms();
            ::std::vector<frame::TimerState> _ts;
            _ts.reserve(_timers.size());
            for (auto& t : _timers) _ts.push_back({ t.running, t.next_ms, t.interval_ms });
            frame::Decision _fd = frame::decide_frame(
                now, _ts, _momentum_next,
                _tooltip._pending, _tooltip._visible,
                _tooltip._hover_start, _tooltip._delay_ms);
            int64_t next_wake = _fd.next_wake;
            // ── Fire due timers (same effect + per-timer redraw as before) ─
            // ADV-§6b High: a handler is Yeet-exposed and may registerTimer /
            // cancelTimer during onTick(), which push_back/erase on _timers and
            // reallocate or shift it. Holding `auto& t = _timers[_i]` across the
            // call made next_ms a write-after-free, and a later _fd.due_timers
            // index could exceed size(). Snapshot the due handler pointers first,
            // fire them, then re-find each entry by pointer to reschedule it
            // (skipping any the handler cancelled).
            {
                ::std::vector<::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler>> _due;
                _due.reserve(_fd.due_timers.size());
                for (size_t _i : _fd.due_timers)
                    if (_i < _timers.size()) _due.push_back(_timers[_i].handler);
                for (auto& _h : _due) {
                    // A.5 / L1.1: a throwing window-timer handler must not escape the run loop.
                    try { _h->onTick(); }
                    catch (...) { ::Yeet::Core::rt::report_dispatch_exception("Window timer onTick"); }
                    for (auto& t : _timers)
                        if (t.handler == _h) { t.next_ms = now + t.interval_ms; break; }
                    _redraw();
                }
            }
            // ── Tick scroll momentum at ~60fps ───────────────────
            if (_fd.momentum_due) {
                bool any_moved = false;
                ::std::function<void(::std::shared_ptr<UIElement>)> tick_scroll;
                tick_scroll = [&](::std::shared_ptr<UIElement> elem) {
                    auto* sv = dynamic_cast<ScrollView*>(elem.get());
                    if (sv) any_moved |= sv->tick();
                    auto* ctr = dynamic_cast<UIContainerBase*>(elem.get());
                    if (ctr) for (auto& k : ctr->_kids) tick_scroll(k.elem);
                    auto* zst = dynamic_cast<ZStack*>(elem.get());
                    if (zst) { for (auto& k : zst->_kids) tick_scroll(k.elem);
                               for (auto& k : zst->_flex_kids) tick_scroll(k.elem); }
                    auto* tv = dynamic_cast<TabView*>(elem.get());
                    if (tv) for (auto& t : tv->_tabs) if (t.panel) tick_scroll(t.panel);
                    auto* spl = dynamic_cast<Splitter*>(elem.get());
                    if (spl) { if (spl->_first) tick_scroll(spl->_first);
                               if (spl->_second) tick_scroll(spl->_second); }
                };
                for (auto& entry : _elements) tick_scroll(entry.elem);
                if (any_moved) _redraw();
                _momentum_next = now + 16;  // ~60fps
            }
            // ── Show pending tooltip once its delay has elapsed ──
            if (_fd.tooltip_due) {
                _tooltip._x = _mouse_x; _tooltip._y = _mouse_y;
                _tooltip._visible = true; _bg_dirty = true; _redraw();
            }
            if (_use_driver) {
                // ── Driver path (T5 Step 3c) — opt-in via YEET_UI_LOOP=driver ──
                // One shared EventLoop services the window + the UI-wake eventfd +
                // any sockets/timers/HTTP, all in one runOnce() turn (the Phase-2
                // merge). pumpOnce: beginWait(xcb_flush) → runOnce(timeout) →
                // endWait → drainEvents(=_pollAndDispatch, self-presents) →
                // !shouldClose(). NOTE: unlike the legacy path's native-close
                // `return;`, close here `break;`s, so onWindowClose() IS notified on
                // WM_DELETE/Escape too (the legacy asymmetry is unified here).
                if (!_drv) {
                    _drv.emplace(*this, ::Yeet::Foundation::EventLoop::EventLoop::shared(), _wake_fd);
                    _drv->registerFds();
                }
                now = _now_ms();
                int64_t timeout_ms = (next_wake == INT64_MAX) ? 50 : (next_wake - now);
                if (timeout_ms < 1) timeout_ms = 1;
                if (!_drv->pumpOnce((int)timeout_ms)) break;  // close requested → onWindowClose below
                if (xcb_connection_has_error(_conn)) break;
                if (_drv->dirty()) {                          // async UI-wake asked for a repaint
                    UIQueue::instance().drain();
                    _redraw();
                    _drv->clearDirty();
                }
            } else {
            // ── Drain all pending XCB events (non-blocking) ──────
            if (_pollAndDispatch()) return;  // close requested (WM_DELETE / Escape): exit run(), unchanged
            xcb_flush(_conn);  // flush any xcb_put_image calls made during event handling
            // ─────────────────────────────────────────────────────────────────
            // WHY xcb_flush() is here and not inside the event handler:
            // xcb_put_image (used by Blend2D to push pixels to the X server)
            // writes to a socket buffer. If we call select() before flushing,
            // the pixels sit in the buffer and the screen doesn't update until
            // the next event. Flushing here guarantees the frame is sent before
            // we sleep, so the display is always current when we block.
            // ─────────────────────────────────────────────────────────────────
            if (xcb_connection_has_error(_conn)) break;

            // ── Sleep until next timer, XCB event, or async wake ──
            // select() monitors two file descriptors simultaneously:
            //   xcb_fd   — the X11 server socket. Becomes readable when a new
            //              event (mouse click, key press, expose) arrives.
            //   _wake_fd — an eventfd. Background threads call _wake() which
            //              writes 1 byte here, waking select() immediately so
            //              the main thread can drain _ui_post mutations and repaint.
            // The timeout ensures timers and scroll momentum fire even with no
            // events. Without a timeout, a completely idle window would never
            // tick its timers.
            now = _now_ms();
            int64_t timeout_ms = (next_wake == INT64_MAX) ? 50 : (next_wake - now);
            if (timeout_ms < 1) timeout_ms = 1;
            fd_set fds; FD_ZERO(&fds); FD_SET(xcb_fd, &fds);
            int max_fd = xcb_fd;
            if (_wake_fd >= 0) { FD_SET(_wake_fd, &fds); if (_wake_fd > max_fd) max_fd = _wake_fd; }
            struct timeval tv = {
                (long)(timeout_ms / 1000),
                (long)((timeout_ms % 1000) * 1000)
            };
            select(max_fd + 1, &fds, nullptr, nullptr, &tv);
            // Drain the eventfd and redraw if an async thread rang the bell
            // The read() is required to reset the eventfd counter to 0;
            // without it, select() would return immediately on every call.
            if (_wake_fd >= 0 && FD_ISSET(_wake_fd, &fds)) {
                uint64_t v; (void)read(_wake_fd, &v, sizeof(v));
                UIQueue::instance().drain();  // apply any pending _ui_post mutations before painting
                _redraw();
            }
            }  // end loop-path toggle
        }  // outer while(true)
        // ── Notify window timer handlers of close ────────────────
        for (auto& t : _timers) {
            auto* wh = dynamic_cast<::Yeet::Foundation::Timer::WindowTimerHandler*>(t.handler.get());
            // A.5 / L1.1: a throwing onWindowClose must not escape run() at teardown.
            if (wh) {
                try { wh->onWindowClose(); }
                catch (...) { ::Yeet::Core::rt::report_dispatch_exception("Window onWindowClose"); }
            }
        }
    }

};

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#undef YEET_GET
#undef YEET_SET

}  // namespace Yeet::Graphics::UI
