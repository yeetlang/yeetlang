// yeet_graphics_ui_overlay.h — the overlay abstraction and its modality arbiter.
// WINDOW-OVERLAYS design.
//
// Deliberately BACKEND-FREE: no Blend2D, no windowing. It forward-declares
// RenderContext and only passes a `shared_ptr<RenderContext>` through to each
// overlay's `render` — it never constructs or dereferences one. The modality
// policy (what happens when modals collide) is therefore pure, self-contained
// logic that a backend embeds (`OverlayStack _overlay_stack;`) and unit tests can
// exercise without a GUI toolkit. Separating "modality policy" from "how a
// backend draws" is the right seam: the policy is identical on every backend.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include <vector>
#include <memory>
#include "yeet_graphics_ui_event.h"   // UIEvent — COMPLETE here (by-value input virtuals)

namespace Yeet::Graphics::UI {

class RenderContext;  // defined in yeet_graphics_ui_widgets.h; overlays receive one by shared_ptr

// ── Overlay — a window's ordered top-layer abstraction ───────────────────────
// A window-scale layer drawn AFTER the widget tree, over the shared render
// surface. The ONE addition to window-core; presentation features (toast, modal,
// later context-menu/tooltip) become opt-in overlays rather than members welded
// into the renderer. Mirrors UIElement's proven custom-draw contract — a
// pure-virtual `render(ctx)` a Yeet subclass overrides, dispatched C++→Yeet (see
// RenderContextTests / WidgetBoundaryTests) — so a Yeet overlay is written
// `class ToastOverlay <Overlay> { - (void) render:(RenderContext)ctx { … } }`.
// `ctx` is window-scale; the overlay reads size from ctx.width()/height() and its
// timing from a monotonic clock, so the virtual stays single-arg like UIElement's.
class Overlay {
public:
    virtual ~Overlay() = default;
    // Draw on top. `ctx` is a window-scale RenderContext.
    virtual void render(const ::std::shared_ptr<RenderContext>& ctx) = 0;
    // Input interest: true blocks input to the widgets below (modal); false is a
    // passive display layer (toast). Default passive.
    //
    // NOTE ON SIGNATURES: every virtual a Yeet `class <Overlay>` may override is
    // declared here exactly as codegen emits the override — NON-const, and taking
    // UIEvent BY VALUE (the same convention as UIElement::onClick(UIEvent) in
    // yeet_graphics_ui_widgets.h). Yeet methods are never const and value-form
    // types (UIEvent) pass by value, so a `const` or `const&` base virtual would
    // not be overridden by the generated method and `override` would fail to
    // compile. Keep these in lockstep with _ui_proto_methods["Overlay"] in
    // codegen_classes.py.
    virtual bool capturesInput() { return false; }
    // Modality arbitration: when a capturing overlay is attached while another
    // modal is already active, false (default) QUEUES it (presented when the
    // active modal dismisses — an async credential/confirm prompt stands in line
    // behind an open file dialog); true STACKS it on top as a genuine sub-dialog.
    virtual bool stacksOverActiveModal() { return false; }
    // Input delivery (only ever called on the active modal — OverlayStack routes
    // it there). Return true when the event is consumed. `UIEvent` is the same
    // value type UIElement::onClick takes; it carries window-absolute wx/wy for
    // hit-testing at window scale. A passive overlay never receives these.
    virtual bool onClick(UIEvent e) { (void)e; return false; }
    virtual bool onKey(UIEvent e)   { (void)e; return false; }
    // After delivering input, the stack dismisses (detaches, promoting the next in
    // the queue) any active modal that now reports it is done — e.g. a confirm
    // dialog whose OK/Cancel button was clicked.
    virtual bool wantsDismiss() { return false; }
    // Lifecycle when joining/leaving a window's overlay stack.
    virtual void onAttach() {}
    virtual void onDetach() {}
    // Pointer pass-through for a backend's motion/release (and non-left press)
    // gate. When THIS overlay is the active modal, should a pointer event at window
    // point (wx,wy) be forwarded to the widget tree below? Default false: a
    // self-drawing modal (e.g. a confirm dialog) owns all input, so nothing reaches
    // the tree. A panel-wrapping ModalOverlay overrides this to return true inside
    // its panel rect, so the panel's own tree widgets still get hover/click — the
    // native replacement for Window's old rect-gate. This is a C++-ONLY virtual,
    // deliberately NOT in the Yeet-overridable set (_ui_proto_methods["Overlay"]): a
    // Yeet overlay that draws its own content wants the default, and the native
    // ModalOverlay is the one that needs the panel-aware behaviour.
    virtual bool passesPointToTree(int64_t wx, int64_t wy) { (void)wx; (void)wy; return false; }
    // Scroll delivery to the active modal (its own list may scroll — e.g. a file
    // dialog's directory listing). `dir` is +1/-1 (down/up), the same signal the
    // backends pass their widgets. Returns true when consumed. C++-ONLY, like
    // passesPointToTree — a self-drawing modal that scrolls overrides it; most
    // overlays don't and keep the no-op default. `wx`/`wy` are the window-absolute
    // pointer position, for a modal that scrolls only when the pointer is over it.
    virtual bool onScroll(int64_t dir, int64_t wx, int64_t wy) { (void)dir; (void)wx; (void)wy; return false; }
    // Set by OverlayStack so a walk can skip a detached overlay still held elsewhere.
    bool _attached = false;
};

// ── OverlayStack — the single modality arbiter ───────────────────────────────
// Every overlay presentation funnels through here (nothing bypasses attach), so
// one consistent rule governs modal collisions — which the old welded
// toast/scrim/modal/dialog members could never provide. The rule:
//   * a PASSIVE overlay (toast) always goes live and renders;
//   * a MODAL (capturing) overlay goes live only if no modal is active, or it
//     opts to stack over one; otherwise it QUEUES (FIFO) and is presented when
//     the active modal dismisses;
//   * input routes to the TOPMOST live capturing overlay (activeModal);
//   * a still-queued overlay can be detached (cancelled) before it ever shows.
// Single-threaded by construction: every call is on the UI lane (lane 0), so this
// is an ordinary queue with no locking.
class OverlayStack {
public:
    ::std::vector<::std::shared_ptr<Overlay>> _live;    // z-order: passive layers + active modal(s) on top
    ::std::vector<::std::shared_ptr<Overlay>> _queue;   // modals waiting behind the active one (FIFO)

    bool hasActiveModal() const {
        for (auto& o : _live) if (o && o->capturesInput()) return true;
        return false;
    }
    // The topmost live capturing overlay — where input is routed — or null.
    ::std::shared_ptr<Overlay> activeModal() const {
        for (auto it = _live.rbegin(); it != _live.rend(); ++it)
            if (*it && (*it)->capturesInput()) return *it;
        return nullptr;
    }
    bool capturesInput() const { return hasActiveModal(); }
    bool empty() const { return _live.empty(); }

    // When a modal is active, should a pointer event at window point (wx,wy) reach
    // the widget tree below? Delegates to the active modal (default: no — a modal
    // blocks the tree). With no modal active, the tree sees everything. The backends
    // use this for their motion/release and non-left-press gates: a panel-wrapping
    // ModalOverlay passes points inside its panel so the panel's widgets still work,
    // and swallows the rest so the UI behind the scrim is inert, not merely dimmed.
    bool passesPointToTree(int64_t wx, int64_t wy) const {
        auto m = activeModal();
        if (!m) return true;
        return m->passesPointToTree(wx, wy);
    }

    void attach(const ::std::shared_ptr<Overlay>& o) {
        if (!o) return;
        o->_attached = true;
        o->onAttach();
        if (!o->capturesInput()) { _live.push_back(o); return; }   // passive: always live
        if (!hasActiveModal() || o->stacksOverActiveModal()) _live.push_back(o);  // present now
        else _queue.push_back(o);                                  // stand in line
    }

    void detach(const ::std::shared_ptr<Overlay>& o) {
        if (!o) return;
        bool wasActiveModal = false;
        for (auto it = _live.begin(); it != _live.end(); ++it)
            if (*it == o) { wasActiveModal = (*it)->capturesInput(); _live.erase(it); break; }
        for (auto it = _queue.begin(); it != _queue.end(); ++it)
            if (*it == o) { _queue.erase(it); break; }   // cancel while queued
        o->_attached = false;
        o->onDetach();
        // Dismissing the active modal promotes the next one in line.
        if (wasActiveModal && !hasActiveModal() && !_queue.empty()) {
            auto next = _queue.front();
            _queue.erase(_queue.begin());
            _live.push_back(next);
        }
    }

    // Draw every live overlay in z-order. The caller (a Window backend, which owns
    // the draw surface) builds the window-scale `octx`; this stays backend-free.
    void render(const ::std::shared_ptr<RenderContext>& octx) {
        for (auto& o : _live) if (o && o->_attached) o->render(octx);
    }

    // Input gate + routing. The backend calls these at the TOP of its click/key
    // dispatch: when a modal is active the event is delivered to it (the topmost
    // capturing overlay) and NOT forwarded to the widget tree, so the tree below is
    // blocked. A modal that reports wantsDismiss() after handling the event is
    // detached here, which promotes the next queued modal — closing the loop that
    // lets a confirm dialog dismiss itself and the queue advance. Returns true when
    // consumed (the backend should then stop and not route to the tree).
    // Returns what the modal's handler reported: true when CONSUMED (the backend
    // stops and does not route to the tree), false when the modal declined it (e.g.
    // a panel-wrapping ModalOverlay letting an in-panel click fall through to the
    // panel's own widgets). A self-drawing modal returns true, so the tree stays
    // blocked exactly as before.
    bool deliverClick(const UIEvent& e) {
        auto m = activeModal();
        if (!m) return false;
        bool consumed = m->onClick(e);
        if (m->wantsDismiss()) detach(m);
        return consumed;
    }
    bool deliverKey(const UIEvent& e) {
        auto m = activeModal();
        if (!m) return false;
        bool consumed = m->onKey(e);
        if (m->wantsDismiss()) detach(m);
        return consumed;
    }
    // Scroll gate + routing: when a modal is active, a scroll is delivered to it (so
    // its own list scrolls) and NOT forwarded to the widget tree. `dir` is +1/-1;
    // `wx`/`wy` are the pointer position. Returns true when a modal consumed it.
    bool deliverScroll(int64_t dir, int64_t wx, int64_t wy) {
        auto m = activeModal();
        if (!m) return false;
        m->onScroll(dir, wx, wy);
        return true;   // a modal swallows scroll regardless, so the tree stays inert
    }
};

}  // namespace Yeet::Graphics::UI
