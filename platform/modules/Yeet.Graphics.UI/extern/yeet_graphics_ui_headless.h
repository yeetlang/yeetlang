// yeet_graphics_ui_headless.h — Yeet Standard Library: Yeet.Graphics.UI (headless windowing backend)
// Requires: import Yeet.Graphics.UI: <names>;
// Platform: backend-agnostic widgets + an offscreen Blend2D Window (no XCB).
//
// The backend-agnostic widgets live in yeet_graphics_ui_widgets.h (included below).
// This file is the headless Window: it renders to an in-memory BLImage and
// exposes renderToPng()/pixelAt()/fireClick()/fireKey() for snapshot tests —
// no window, no display, no blocking event loop. It is the headless twin of
// yeet_graphics_ui.h (the XCB Window); both share the one widget source.
// Dependencies: yeet_graphics_ui_widgets.h (+ its deps), Bitmap (PNG encoding)
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_backend.h"   // WindowBackend seam (T5) — headless implements it
#include "yeet_graphics_ui_present.h"   // prgb32_to_bitmap — UI → GL present bridge
#include "yeet_graphics_bitmap.h"       // renderToPng encodes through Bitmap (UI depends on it)
#include <fstream>
#include <stdexcept>

namespace Yeet::Graphics::UI {
class Window : public IFocusManager, public backend::WindowBackend {
public:
    // ── Focus authority (C2) ─────────────────────────────────────────────────
    // Widgets route every focus change through the global _yeet_focus_manager
    // (IFocusManager), which only the XCB Window installed: headless,
    // [input focus] / a click on a TextInput reached a null manager and did
    // nothing, so no control was ever _focused and no key could route. Same
    // choke point as the XCB Window's, installed by create().
    ::std::weak_ptr<UIControl> _focus_owner;
    void setFocus(const ::std::shared_ptr<UIControl>& w) override {
        auto cur = _focus_owner.lock();
        if (cur == w) {
            // Re-assert focus when _focus_owner has gone stale (w owned but no longer
            // _focused); see the XCB Window's setFocus for the full rationale. Mirrors
            // that choke point so headless behaves identically.
            if (w && !w->_focused) {
                w->_focused = true; w->_onGainFocus(); w->_fireFocus();
                _bg_dirty = true;   // repaint the focus border (see XCB setFocus)
                if (_yeet_wake_hook) _yeet_wake_hook();
            }
            return;
        }
        if (cur) { cur->_focused = false; cur->_onResignFocus(); cur->_fireBlur(); }
        _focus_owner = w;
        if (w) { w->_focused = true; w->_onGainFocus(); w->_fireFocus(); }
        _bg_dirty = true;   // repaint the focus transition (see XCB setFocus)
        if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void requestBlur(UIControl* w) override {
        if (_focus_owner.lock().get() == w) setFocus(nullptr);
    }

    // ── WindowBackend (T5 Step 2b): the headless backend ─────────────────────
    // Headless has no display fd and no blocking wait — run() is drain+redraw and
    // input is injected via fireClick()/fireKey(), not decoded from an fd. So the
    // seam methods are trivial; they exist so the headless Window is a real
    // WindowBackend the shared driver (Step 2c) can drive uniformly. Existing
    // headless behaviour (run/_redraw/fireClick/…) is unchanged.
    ::std::vector<int> inputFds() override { return {}; }
    backend::WaitPlan  beginWait() override { return backend::WaitPlan::ReadyToBlock; }
    void               endWait(bool /*inputReadable*/) override {}
    bool               drainEvents() override { return false; }
    bool               shouldClose() override { return _close_requested; }  // set by close()
    void               present(const backend::FrameBuffer& /*frame*/) override {}

    struct Rect {
        double x, y, w, h;
        ::std::string color;
        ::std::function<void()> cb;
    };

    // ── Headless-only: no XCB fields ──────────────────────────────────────
    BLImageData         _img_data {};
    BLImage             _bl_image;
    BLContext           _bl_ctx;
    int64_t             _win_w = 0, _win_h = 0;
    ::std::string         _bg_color = "#000000";
    ::std::vector<Rect> _rects;
    ::std::vector<ElementEntry> _elements;
    UIControl* _hover_ctrl = nullptr;
    int64_t _mouse_x = 0, _mouse_y = 0;
    Tooltip _tooltip;
    ContextMenu _ctx_menu;
    // ── Window-level modal scrim ─────────────────────────────────────────
    // Window-level modal scrim is gone (WINDOW-OVERLAYS): the welded
    // setModal:/setScrim:/clearModal + _renderScrim were replaced by the generic
    // native ModalOverlay (widgets.h), presented through the overlay stack via
    // [win attach:modal] / [win detach:modal]. Its scrim colour resolves from the
    // modalScrim theme role inside the overlay.

    // Chrome sits outside the widget tree, so _reapplyRoles cannot reach it;
    // its roles are applied directly. Mirrors Window::_applyThemeToChrome
    // in the XCB backend — both exist because the two backends are separate
    // classes, not a base and a subclass.
    void _applyThemeToChrome() {
        auto& tr = ::Yeet::Graphics::Theme::ThemeRegistry::instance();
        auto fill = [&](const char* role, Style& st, Style base) {
            // Reset FIRST. A theme that omits this role must fall back to the
            // built-in default, not silently keep the outgoing theme's chrome.
            st = base;
            if (!tr.hasRole(role)) return;
            ::Yeet::Graphics::Theme::ComponentStyle cs = tr.styleFor(role);
            applyComponentVisuals(cs, st, [&](const char* k) { return cs.isSet(k); });
        };
        // (The modalScrim role is now resolved inside ModalOverlay, not here.)
        fill("ContextMenu", _ctx_menu.style, ContextMenu::defaultStyle());
        fill("Tooltip",     _tooltip.style,   Tooltip::defaultStyle());
    }
    // ── Overlay stack ───────────────────────────
    // Ordered top layers drawn after the widget tree, with the modality queue
    // policy centralized in OverlayStack (the single arbiter — see widgets.h).
    // Opt-in: an empty stack draws and links nothing. Toast and modal/scrim are now
    // overlays (ToastOverlay / ModalOverlay); only the generic stack remains.
    OverlayStack _overlay_stack;
    void attachOverlay(::std::shared_ptr<Overlay> o) {
        _overlay_stack.attach(o);
        _bg_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    void detachOverlay(const ::std::shared_ptr<Overlay>& o) {
        _overlay_stack.detach(o);
        _bg_dirty = true; if (_yeet_wake_hook) _yeet_wake_hook();
    }
    // True when a modal overlay is active: the event loop gates widget-tree input
    // on this, and routes input to _overlay_stack.activeModal() (host wiring).
    bool _overlayCapturesInput() const { return _overlay_stack.capturesInput(); }
    void _renderOverlays() {
        if (_overlay_stack.empty()) return;
        auto octx = ::std::make_shared<RenderContext>(
            &_bl_ctx, 0.0, 0.0, 0.0, 0.0, (double)_win_w, (double)_win_h);
        _overlay_stack.render(octx);
    }
    MenuBar* _menubar = nullptr;
    int64_t _menubar_h() const { return _menubar ? _menubar->_height : 0; }
    UIControl* _drag_ctrl  = nullptr;
    ScrollView* _sv_drag   = nullptr;
    Splitter*   _spl_drag  = nullptr;
    int64_t _spl_drag_start_mouse = 0;
    double  _spl_drag_start_ratio  = 0.0;
    int64_t _drag_origin_x = 0, _drag_origin_y = 0;
    bool _bg_dirty = true;
    bool _close_requested = false;
    ::std::string _pending_theme;
    Style _style = _yeetDefaultStyle();

    void showContextMenu(const ContextMenu& menu) {
        // Lane funnel (serialized Window, C.5 native tail) — mirrors the windowed
        // backend so the retired guard's safety holds in both. Headless drains
        // UIQueue synchronously and runs single-threaded on the UI thread, so the
        // fast path is taken; the marshal branch exists for cross-lane callers.
        if (!UIQueue::instance().on_ui_thread()) {
            ContextMenu menuCopy = menu;
            UIQueue::instance().push([this, menuCopy]() mutable { this->showContextMenu(menuCopy); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        _ctx_menu = menu;
        _ctx_menu.show(_mouse_x, _mouse_y, _win_w, _win_h);
        _tooltip.hide();
        _bg_dirty = true; _redraw();
    }

    // File dialog stubs — no-op in headless mode. Signatures track the windowed
    // Window: the result handler is first (was a ControlBus key string).
    // The file-dialog launch verbs are gone from Window (WINDOW-OVERLAYS) — build a
    // FileDialogOverlay and [win attach:] it, same as the windowed backend. The
    // overlay draws through RenderContext (which headless supports), so fireKey/
    // fireClick drive it; the headless overlay test exercises exactly that.

    // Window-level menu-select handler — settable so setup-phase calls compile;
    // headless has no interactive dispatch, so it never fires.
    void setOnMenuSelect(::std::shared_ptr<EventHandler>) {}

    void setMenuBar(MenuBar& bar) {
        // Lane funnel (serialized Window, C.5 native tail) — see windowed backend.
        if (!UIQueue::instance().on_ui_thread()) {
            MenuBar* barPtr = &bar;
            UIQueue::instance().push([this, barPtr]() { this->setMenuBar(*barPtr); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        _menubar = &bar;
        _bg_dirty = true;
    }

    void reloadTheme(const ::std::string& path) {
        _pending_theme = path;
    }

    void close() { _close_requested = true; }

    // ── Parity with the windowed Window ─────────────────────────
    // A program that draws window rectangles, registers a window timer or a
    // right-click handler must build headless too — otherwise no pipeline can
    // build and open it (the GUI demos gate). Rectangles draw as they do in
    // a window. A timer is recorded and never fires by itself: run() renders
    // one frame and returns, so there is no loop to fire it. A test fires it
    // with tickTimers(), and a right-click with fireRightClick().
    struct _WinTimerEntry {
        ::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> handler;
        int64_t interval_ms = 0;
        bool    running = false;
    };
    ::std::vector<_WinTimerEntry> _timers;
    ::std::vector<::std::function<void()>> _right_click_handlers;

    void registerTimer_withInterval(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h, int64_t ms) {
        cancelTimer(h);
        _timers.push_back({ h, ms, false });
    }
    void startTimer(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h) {
        for (auto& e : _timers) if (e.handler == h) { e.running = true; break; }
    }
    void stopTimer(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h) {
        for (auto& e : _timers) if (e.handler == h) { e.running = false; break; }
    }
    void cancelTimer(::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler> h) {
        _timers.erase(::std::remove_if(_timers.begin(), _timers.end(),
            [&](const _WinTimerEntry& e){ return e.handler == h; }), _timers.end());
    }
    // Test API: every running timer ticks once (a handler may register or cancel
    // timers while it runs, so the due list is taken first). Returns how many ticked.
    int64_t tickTimers() {
        ::std::vector<::std::shared_ptr<::Yeet::Foundation::Timer::TimerHandler>> due;
        for (auto& e : _timers) if (e.running && e.handler) due.push_back(e.handler);
        for (auto& h : due) {
            try { h->onTick(); }
            catch (...) { ::Yeet::Core::rt::report_dispatch_exception("Window timer onTick"); }
        }
        UIQueue::instance().drain();
        _redraw();
        return (int64_t)due.size();
    }

    void fillRect(int64_t x, int64_t y, int64_t w, int64_t h, const ::std::string& color) {
        _rects.push_back({ (double)x,(double)y,(double)w,(double)h, color, {} });
        _bg_dirty = true;
    }
    void fillRectClick(int64_t x, int64_t y, int64_t w, int64_t h, const ::std::string& color, ::std::function<void()> cb) {
        _rects.push_back({ (double)x,(double)y,(double)w,(double)h, color, ::std::move(cb) });
        _bg_dirty = true;
    }

    void onRightClick(::std::function<void()> cb) {
        _right_click_handlers.push_back(::std::move(cb));
    }
    // Test API: deliver a right-click to the window's handlers (a copy is walked: a
    // handler may register another).
    void fireRightClick() {
        auto hs = _right_click_handlers;
        for (auto& h : hs) if (h) h();
        UIQueue::instance().drain();
        _redraw();
    }

    // Tests create and drop many headless windows in one process: never leave
    // the global focus manager pointing at a destroyed one.
    ~Window() { if (_yeet_focus_manager == this) _yeet_focus_manager = nullptr; }

    // ── Headless create — no XCB, just allocate BLImage ───────────────────
    static ::std::shared_ptr<Window> create(const ::std::string& /*title*/,
                                                int64_t w, int64_t h) {
        auto win = ::std::make_shared<Window>();
        // ADV-§8 Med: w/h come from user code. A zero or negative size makes an
        // empty BLImage, and begin() then renders into nothing (UB); an enormous
        // size asks Blend2D for gigabytes. Require a sane range and verify the
        // allocation before begin() ever touches the image.
        if (w < 1 || h < 1 || w > 16384 || h > 16384)
            throw ::std::runtime_error("UI: window size out of range (1..16384)");
        win->_win_w = w; win->_win_h = h;
        if (win->_bl_image.create((int)w, (int)h, BL_FORMAT_PRGB32) != BL_SUCCESS)
            throw ::std::runtime_error("UI: failed to allocate window backing image");
        win->_bl_ctx.begin(win->_bl_image, _yeet_render_ctx_info());
        win->_bl_ctx.set_rendering_quality(BL_RENDERING_QUALITY_ANTIALIAS);
        // Install wake hook (no-op for headless — UIQueue drained synchronously)
        _yeet_wake_hook = [](){};
        _yeet_focus_manager = win.get();   // focus authority (C2), as the XCB Window installs itself
        win->_applyThemeToChrome();
        return win;
    }

    void setBackground(const ::std::string& color) {
        _bg_color = color; _bg_dirty = true;
    }

    void setNaturalScroll(bool) {}  // no-op headless (no wheel events)

    void setMinSize(int64_t, int64_t) {}  // no-op headless

    void addChild(::std::shared_ptr<UIElement> elem,
                  int64_t x, int64_t y, int64_t w, int64_t h) {
        // Lane funnel (serialized Window, C.5 native tail) — see windowed backend.
        if (!UIQueue::instance().on_ui_thread()) {
            UIQueue::instance().push([this, elem, x, y, w, h]() { this->addChild(elem, x, y, w, h); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        x = _ui_px(x); y = _ui_px(y); w = _ui_px0(w); h = _ui_px0(h);   // U-1: bounded where they come in
        elem->_frame_x = x; elem->_frame_y = y;
        elem->_frame_w = w; elem->_frame_h = h;
        _elements.push_back({elem, x, y, w, h, false});
    }

    void addChildFlex(::std::shared_ptr<UIElement> elem,
                      double fx, double fy, double fw, double fh) {
        // Lane funnel (serialized Window, C.5 native tail) — marshal before the
        // geometry reads of _win_w/_win_h so they happen on the UI thread.
        if (!UIQueue::instance().on_ui_thread()) {
            UIQueue::instance().push([this, elem, fx, fy, fw, fh]() { this->addChildFlex(elem, fx, fy, fw, fh); });
            if (_yeet_wake_hook) _yeet_wake_hook();
            return;
        }
        {   // U-1: a fraction that is not finite, or absurdly large, cannot be cast to pixels
            auto fr = [](double v) { return _ui_finite(v) ? ::std::max(-1024.0, ::std::min(1024.0, v)) : 0.0; };
            fx = fr(fx); fy = fr(fy); fw = fr(fw); fh = fr(fh);
        }
        int64_t x = (int64_t)(fx * _win_w);
        int64_t y = (int64_t)(fy * _win_h);
        int64_t w = (int64_t)(fw * _win_w);
        int64_t h = (int64_t)(fh * _win_h);
        addChild(elem, x, y, w, h);
    }

    // ── _redraw — same as production but no xcb_put_image ─────────────────
    void _redraw() {
        bool need_repaint = _bg_dirty || !_rects.empty();
        if (!need_repaint) {
            for (auto& entry : _elements)
                if (_isDirty(entry.elem)) { need_repaint = true; break; }
        }
        if (!need_repaint) return;

        _bl_ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
        _bl_ctx.set_fill_style(_parse_color(_bg_color));
        _bl_ctx.fill_all();
        _bl_ctx.set_comp_op(BL_COMP_OP_SRC_OVER);
        _bg_dirty = false;

        for (const auto& r : _rects) {
            _bl_ctx.set_fill_style(_parse_color(r.color));
            _bl_ctx.fill_rect(BLRect(r.x, r.y, r.w, r.h));
        }

        ++_ui_geom_frame();  // new render pass — stamps each element's recorded geometry (1a)
        _ui_defer_popups() = true;   // main-pass dropdowns defer their popup to the layer (Phase 3)
        for (auto& entry : _elements) {
            if (!entry.elem->_visible) continue;
            entry.elem->_frame_x = entry.x; entry.elem->_frame_y = entry.y;
            entry.elem->_frame_w = entry.w; entry.elem->_frame_h = entry.h;
            _bl_ctx.save();
            _bl_ctx.clip_to_rect(BLRect(entry.x - 1, entry.y - 1, entry.w + 2, entry.h + 2));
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

        if (_menubar) {
            auto _make_mb_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
                return ::std::make_shared<RenderContext>(
                    &_bl_ctx, (double)tx, (double)ty, (double)tx, (double)ty,
                    (double)(tx+tw), (double)(ty+th));
            };
            _menubar->render(_bl_ctx, _win_w, _make_mb_ctx);
        }

        // (The modal scrim is no longer drawn here — it is a ModalOverlay drawn by
        //  _renderOverlays() below. WINDOW-OVERLAYS.)

        if (_tooltip._visible) {
            auto _make_tip_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
                return ::std::make_shared<RenderContext>(
                    &_bl_ctx, (double)tx, (double)ty, (double)tx, (double)ty,
                    (double)(tx+tw), (double)(ty+th));
            };
            _tooltip.render(_bl_ctx, _win_w, _win_h, _make_tip_ctx);
        }

        // The headless backend never drew the context menu, so no test could
        // check it at pixel level — only its style values. Mirrors the XCB
        // backend's block, and sits after the scrim so a menu opened from a
        // modal is above it.
        if (_ctx_menu._open) {
            auto _make_cm_ctx = [&](int64_t tx, int64_t ty, int64_t tw, int64_t th) {
                return ::std::make_shared<RenderContext>(
                    &_bl_ctx, (double)tx, (double)ty, (double)tx, (double)ty,
                    (double)(tx+tw), (double)(ty+th));
            };
            _ctx_menu.render(_bl_ctx, _win_w, _win_h, _make_cm_ctx);
        }

        // Toasts now render via the attached ToastOverlay (see _renderOverlays).

        // Attached overlays draw last, on top of all chrome, at window scale.
        _renderOverlays();

        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
        // ── Headless: no xcb_put_image here ───────────────────────────────
    }

    // ── run — drain queue, render once, return ─────────────────────────────
    void run() {
        UIQueue::instance().mark_ui_thread();
        if (!_pending_theme.empty()) {
            ::Yeet::Graphics::Theme::ThemeRegistry::instance().loadFromFile(_pending_theme);
            _pending_theme.clear();
            _bg_dirty = true;
        }
        UIQueue::instance().drain();
        _redraw();
    }

    // ── Test API ──────────────────────────────────────────────────────────

    // Drain the UIQueue synchronously (apply all pending _ui_post mutations)
    void drainQueue() {
        UIQueue::instance().drain();
    }

    // Render the current state to a PNG file. Bitmap encodes it, as it does
    // every image (imports step 3-8b: UI's own copy of stb_image_write went,
    // and with it its 16 unprefixed symbols, contract R2).
    void renderToPng(const ::std::string& path) {
        drainQueue();
        _redraw();
        // Multithreaded contexts render asynchronously and _redraw() returns
        // early when nothing is dirty — sync before reading the pixel buffer.
        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
        _bl_image.get_data(&_img_data);
        int w = (int)_win_w, h = (int)_win_h;
        intptr_t stride = _img_data.stride;
        // BL_FORMAT_PRGB32 is stored BGRA in memory; a Bitmap is RGBA.
        // Convert row by row, un-premultiplying alpha and swapping R/B.
        ::Yeet::Graphics::Bitmap::Bitmap rgba(w, h);
        const uint8_t* src = (const uint8_t*)_img_data.pixel_data;
        uint8_t* dst = rgba._rgba.data();
        for (int y = 0; y < h; ++y) {
            const uint8_t* row = src + y * stride;
            uint8_t* out = dst + y * w * 4;
            for (int x = 0; x < w; ++x) {
                uint8_t b = row[x*4+0];
                uint8_t g = row[x*4+1];
                uint8_t r = row[x*4+2];
                uint8_t a = row[x*4+3];
                // Un-premultiply
                if (a > 0 && a < 255) {
                    r = (uint8_t)::std::min(255, (int)r * 255 / a);
                    g = (uint8_t)::std::min(255, (int)g * 255 / a);
                    b = (uint8_t)::std::min(255, (int)b * 255 / a);
                }
                out[x*4+0] = r;
                out[x*4+1] = g;
                out[x*4+2] = b;
                out[x*4+3] = a;
            }
        }
        ::Yeet::Core::Bytes png = rgba.toBytes("png");
        if (png._buf.empty()) return;      // a 0×0 window has no PNG: no file
        ::std::ofstream out(path, ::std::ios::binary);
        out.write(reinterpret_cast<const char*>(png._buf.data()), (::std::streamsize)png._buf.size());
    }

    // Render the current state to an opaque RGBA8 Bitmap for GL presentation —
    // the headless renderer feeding GLWindow::presentBitmap (UI hosted in GL).
    ::Yeet::Graphics::Bitmap::BitmapPtr renderToBitmap() {
        drainQueue();
        _redraw();
        // Sync: workers may still be rasterizing this frame (see renderToPng).
        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
        _bl_image.get_data(&_img_data);
        if (!_img_data.pixel_data) return ::Yeet::Graphics::Bitmap::Bitmap::blank(_win_w, _win_h);
        return prgb32_to_bitmap((const uint32_t*)_img_data.pixel_data, _win_w, _win_h, _img_data.stride);
    }

    // Read a pixel at (x, y) — returns 0xAARRGGBB
    uint32_t pixelAt(int64_t x, int64_t y) {
        // Sync: reads the pixel buffer directly, with no _redraw() in between.
        _bl_ctx.flush(BL_CONTEXT_FLUSH_SYNC);
        _bl_image.get_data(&_img_data);
        if (x < 0 || y < 0 || x >= _win_w || y >= _win_h) return 0;
        const uint8_t* row = (const uint8_t*)_img_data.pixel_data + y * _img_data.stride;
        uint8_t b = row[x*4+0], g = row[x*4+1], r = row[x*4+2], a = row[x*4+3];
        return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    }

    // Fire a left-click at window coordinates (x, y)
    void fireClick(int64_t x, int64_t y) {
        x = _ui_px(x); y = _ui_px(y);
        _mouse_x = x; _mouse_y = y;
        UIEvent ev; ev.type = UIEventType::Click; ev.x = x; ev.y = y; ev.wx = x; ev.wy = y;
        // Overlay modals capture clicks first (WINDOW-OVERLAYS); a dismissing modal
        // promotes the next queued one. Tree stays blocked while a modal is up.
        if (_overlay_stack.deliverClick(ev)) { UIQueue::instance().drain(); _redraw(); return; }
        _dispatch_click(x, y, ev);
        // a clickable window rectangle (fillRectClick), as in the windowed Window. The
        // callback is copied out first: it may add rectangles.
        {
            ::std::function<void()> hit;
            for (const auto& r : _rects)
                if (r.cb && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) { hit = r.cb; break; }
            if (hit) hit();
        }
        UIQueue::instance().drain();
        _redraw();
    }

    // Window-level key handlers — the headless twin of the XCB Window's
    // addKeyHandler / addKeyHandlerRaw / clearKeyHandlers, so a program that
    // registers [win onKey:…] compiles and is exercised headless too. fireKey:
    // delivers to them after the focused control has had the key (C2).
    ::std::vector<::std::function<void(UIEvent)>> _key_handlers;
    void addKeyHandler(::std::function<void(UIEvent)> cb) {
        _key_handlers.push_back(::std::move(cb));
    }
    template<typename F>
    void addKeyHandlerRaw(F fn) {
        _key_handlers.push_back(
            ::std::function<void(UIEvent)>([fn = ::std::move(fn)](UIEvent ev) mutable { fn(ev); }));
    }
    void clearKeyHandlers() { _key_handlers.clear(); }

    // Fire a key press (key string, e.g. "Return", "Backspace", "a", "Ctrl+v" —
    // the same spellings the XCB Window's key translation produces).
    // Headless wheel: deliver `direction` notches (-1 up / +1 down) at (x,y) through the same
    // shared path (_ui_scroll_notch) the windowed window uses — innermost scrollable first, with
    // hand-off outward at a limit. Returns whether something consumed it. Needs a prior render so
    // the recorded geometry it reads is current. No natural-scroll inversion here (traditional).
    bool fireScroll(int64_t x, int64_t y, int64_t direction) {
        x = _ui_px(x); y = _ui_px(y);
        return _ui_scroll_notch(_elements, x, y, direction, /*natural=*/false);
    }

    void fireKey(const ::std::string& key) {
        UIEvent ev; ev.type = UIEventType::KeyPress; ev.stringValue = key;
        // Overlay modals capture keys first (WINDOW-OVERLAYS) — e.g. Esc/Enter.
        if (_overlay_stack.deliverKey(ev)) { UIQueue::instance().drain(); _redraw(); return; }
        _dispatch_key(key, ev);
        UIQueue::instance().drain();
        _redraw();
    }

    // ── Internal helpers (shared with XCB version) ─────────────────────────

    void _dispatch_click(int64_t x, int64_t y, UIEvent& ev) {
        // Same canonical hit-test as the real backend, so headless click tests
        // exercise nested layouts (ZStack/Splitter/ScrollView/TabView) too.
        for (auto& entry : _elements) {
            if (!entry.elem->_enabled || !entry.elem->_visible) continue;
            if (x >= entry.x && x < entry.x + entry.w &&
                y >= entry.y && y < entry.y + entry.h) {
                int64_t olx = 0, oly = 0;
                if (auto* cl = _ui_hit_clickable(entry.elem, x - entry.x, y - entry.y, olx, oly)) {
                    ev.x = olx; ev.y = oly; cl->onClick(ev);
                    break;
                }
            }
        }
    }

// Key routing (C2) — mirrors the XCB Window's XCB_KEY_PRESS path
// (yeet_graphics_ui.h, `route_key`): the focused TextInput / NumberInput /
// SelectList / MultiLineTextInput gets the key first, found by walking the
// element tree through every container kind (UIContainerBase, TabView,
// ZStack, ScrollView, Splitter); then the window-level [win onKey:] handlers
// always receive it. The key string uses the XCB translation's spellings
// ("Return", "Backspace", "Left", single characters, "Ctrl+v", …). Until this
// routing existed, fireKey: only focused the hovered control, so no headless
// test could type into a TextInput. Not mirrored: Tab / Shift+Tab focus
// cycling and the window's clipboard shortcuts, which live in the XCB loop.
void _dispatch_key(const ::std::string& key, UIEvent& ev) {
    ::std::function<bool(const ::std::shared_ptr<UIElement>&)> route_key;
    route_key = [&](const ::std::shared_ptr<UIElement>& el) -> bool {
        if (!el) return false;
        auto* ti = dynamic_cast<TextInput*>(el.get());
        if (ti && ti->_focused) return ti->handleKey(key);
        auto* ni = dynamic_cast<NumberInput*>(el.get());
        if (ni && ni->_focused) return ni->handleKey(key);
        auto* sl = dynamic_cast<SelectList*>(el.get());
        if (sl && sl->_focused) return sl->handleKey(key);
        auto* ml = dynamic_cast<MultiLineTextInput*>(el.get());
        if (ml && ml->_focused) return ml->handleKey(key);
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
        auto* spl = dynamic_cast<Splitter*>(el.get());
        if (spl) { if (spl->_first && route_key(spl->_first)) return true; if (spl->_second && route_key(spl->_second)) return true; }
        return false;
    };
    for (auto& entry : _elements) {
        if (route_key(entry.elem)) { entry.elem->_dirty = true; break; }
    }
    // Window-level key handlers always receive the key (as in the XCB loop).
    for (auto& h : _key_handlers) h(ev);
}

bool _isDirty(const ::std::shared_ptr<UIElement>& e) { return e->_dirty; }
void _clearDirty(const ::std::shared_ptr<UIElement>& e) { e->_dirty = false; }
static BLRgba32 _parse_color(const ::std::string& hex) { return RenderContext::_parse(hex); }
static int64_t _now_ms() {
    using namespace ::std::chrono;
    return (int64_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
};  // class Window (headless)

}  // namespace Yeet::Graphics::UI
