// test_overlay_stack.cpp — the overlay modality arbiter.
//
// OverlayStack is the single place that decides what happens when overlays — and
// especially modals — collide. Because the event loop is never suspended, an async
// handler can try to present a modal while one is already up; the stack's queue is
// what keeps that safe. This pins the policy. It needs no Blend2D: the overlay
// header is backend-free and the stub overlays never touch RenderContext.
#include <catch2/catch_all.hpp>
#include <memory>
// overlay.h now pulls in the real UIEvent through the backend-free
// yeet_graphics_ui_event.h, so this test uses the genuine value type (no stub) —
// and the include compiles ALONE, which is exactly what T3 header-isolation checks.
#include "yeet_graphics_ui_overlay.h"

using ::Yeet::Graphics::UI::Overlay;
using ::Yeet::Graphics::UI::OverlayStack;

namespace {

struct Probe : Overlay {
    bool captures;
    bool stacks;
    int  attached = 0;
    int  detached = 0;
    explicit Probe(bool cap = false, bool st = false) : captures(cap), stacks(st) {}
    void render(const ::std::shared_ptr<::Yeet::Graphics::UI::RenderContext>&) override {}
    bool capturesInput() override { return captures; }
    bool stacksOverActiveModal() override { return stacks; }
    void onAttach() override { ++attached; }
    void onDetach() override { ++detached; }
};

std::shared_ptr<Probe> passive() { return std::make_shared<Probe>(false, false); }
std::shared_ptr<Probe> modal()   { return std::make_shared<Probe>(true,  false); }
std::shared_ptr<Probe> subModal(){ return std::make_shared<Probe>(true,  true);  }

// A modal that dismisses itself on the first click — the confirm-dialog shape.
struct DismissOnClick : Probe {
    DismissOnClick() : Probe(true, false) {}
    bool _done = false;
    bool onClick(::Yeet::Graphics::UI::UIEvent) override { _done = true; return true; }
    bool wantsDismiss() override { return _done; }
};

// A panel-wrapping modal: it declines clicks inside its "panel" rect so they fall
// through to the widget tree, and passes those same points to the tree for the
// backends' motion/release gate — the ModalOverlay shape, modelled without Blend2D.
struct PanelModal : Probe {
    PanelModal() : Probe(true, false) {}
    int64_t px = 100, py = 100, pw = 200, ph = 80;
    bool _in(int64_t x, int64_t y) const {
        return !(x < px || y < py || x >= px + pw || y >= py + ph);
    }
    bool onClick(::Yeet::Graphics::UI::UIEvent e) override { return !_in(e.wx, e.wy); }
    bool passesPointToTree(int64_t wx, int64_t wy) override { return _in(wx, wy); }
};

} // namespace

TEST_CASE("a passive overlay always goes live and never captures input", "[overlay]") {
    OverlayStack s;
    auto t1 = passive(), t2 = passive();
    s.attach(t1);
    s.attach(t2);
    REQUIRE(s._live.size() == 2);
    REQUIRE(s._queue.empty());
    REQUIRE_FALSE(s.capturesInput());
    REQUIRE(s.activeModal() == nullptr);
    REQUIRE(t1->attached == 1);
}

TEST_CASE("a second modal queues behind the active one (no modal-over-modal)", "[overlay]") {
    OverlayStack s;
    auto fileDialog = modal();
    auto confirm    = modal();        // e.g. an async confirmation arriving mid-dialog
    s.attach(fileDialog);
    s.attach(confirm);
    REQUIRE(s.activeModal() == fileDialog);   // the first is active
    REQUIRE(s._queue.size() == 1);            // the second stands in line
    REQUIRE(s._queue.front() == confirm);
    REQUIRE(confirm->attached == 1);          // it DID join (onAttach), it just isn't shown
    // Only the active modal renders; the queued one is not live.
    REQUIRE(s._live.size() == 1);
}

TEST_CASE("dismissing the active modal promotes the next in line (FIFO)", "[overlay]") {
    OverlayStack s;
    auto a = modal(), b = modal(), c = modal();
    s.attach(a); s.attach(b); s.attach(c);
    REQUIRE(s.activeModal() == a);
    REQUIRE(s._queue.size() == 2);
    s.detach(a);
    REQUIRE(s.activeModal() == b);            // b promoted
    REQUIRE(s._queue.size() == 1);
    s.detach(b);
    REQUIRE(s.activeModal() == c);            // then c
    REQUIRE(s._queue.empty());
    s.detach(c);
    REQUIRE_FALSE(s.capturesInput());         // nothing left
}

TEST_CASE("the sequential case: attach a then b enqueues both, FIFO", "[overlay]") {
    // [window attach:a]; [window attach:b] — neither blocks; b shows when a closes.
    OverlayStack s;
    auto a = modal(), b = modal();
    s.attach(a);
    s.attach(b);
    REQUIRE(s.activeModal() == a);
    s.detach(a);
    REQUIRE(s.activeModal() == b);
}

TEST_CASE("stacksOverActiveModal presents a sub-dialog on top instead of queuing", "[overlay]") {
    OverlayStack s;
    auto base = modal();
    auto sub  = subModal();
    s.attach(base);
    s.attach(sub);
    REQUIRE(s._queue.empty());                // not queued
    REQUIRE(s._live.size() == 2);             // both live
    REQUIRE(s.activeModal() == sub);          // topmost captures input
    s.detach(sub);
    REQUIRE(s.activeModal() == base);         // base is active again
}

TEST_CASE("a queued modal can be cancelled before it ever shows", "[overlay]") {
    OverlayStack s;
    auto active = modal();
    auto queued = modal();
    s.attach(active);
    s.attach(queued);
    REQUIRE(s._queue.size() == 1);
    s.detach(queued);                         // reason evaporated (e.g. reconnect succeeded)
    REQUIRE(s._queue.empty());
    REQUIRE(queued->detached == 1);
    s.detach(active);
    REQUIRE_FALSE(s.capturesInput());         // nothing promoted — the queue was emptied
}

TEST_CASE("deliverClick routes to the active modal, auto-dismisses it, promotes the next", "[overlay]") {
    OverlayStack s;
    auto a = std::make_shared<DismissOnClick>();
    auto b = modal();
    s.attach(a);
    s.attach(b);                                 // b queues behind a
    REQUIRE(s.activeModal() == a);
    ::Yeet::Graphics::UI::UIEvent e;
    REQUIRE(s.deliverClick(e) == true);          // consumed by the active modal
    REQUIRE(a->_done == true);                   // the event reached it
    REQUIRE(s.activeModal() == b);               // a dismissed itself -> b promoted
}

TEST_CASE("deliverClick with no active modal is not consumed (the tree handles it)", "[overlay]") {
    OverlayStack s;
    s.attach(passive());                         // a toast never captures
    ::Yeet::Graphics::UI::UIEvent e;
    REQUIRE(s.deliverClick(e) == false);
    REQUIRE(s.deliverKey(e) == false);
}

TEST_CASE("a panel-wrapping modal lets an in-panel click fall through to the tree", "[overlay]") {
    // The generic ModalOverlay shape: deliverClick returns what the modal reports,
    // so an in-panel click is NOT consumed (the backend routes it to the panel's own
    // tree widgets), while an out-of-panel click IS consumed (swallowed by the scrim).
    OverlayStack s;
    auto m = std::make_shared<PanelModal>();
    s.attach(m);
    ::Yeet::Graphics::UI::UIEvent inside;  inside.wx = 150; inside.wy = 130;   // on the panel
    ::Yeet::Graphics::UI::UIEvent outside; outside.wx = 10;  outside.wy = 10;  // on the scrim
    REQUIRE(s.deliverClick(inside)  == false);   // fall through to the tree
    REQUIRE(s.deliverClick(outside) == true);    // swallowed, tree blocked
    REQUIRE(s.activeModal() == m);               // neither dismisses the modal
}

TEST_CASE("passesPointToTree delegates to the active modal (gates motion/release)", "[overlay]") {
    OverlayStack s;
    REQUIRE(s.passesPointToTree(150, 130) == true);   // no modal: the tree sees everything
    auto m = std::make_shared<PanelModal>();
    s.attach(m);
    REQUIRE(s.passesPointToTree(150, 130) == true);    // inside the panel -> tree
    REQUIRE(s.passesPointToTree(10, 10)   == false);   // outside -> swallowed
    // A self-drawing modal (default passesPointToTree == false) blocks everything.
    auto dlg = modal();
    s.detach(m);
    s.attach(dlg);
    REQUIRE(s.passesPointToTree(150, 130) == false);
}

TEST_CASE("passive overlays coexist with a modal and never gate input alone", "[overlay]") {
    OverlayStack s;
    auto toast = passive();
    auto dlg   = modal();
    s.attach(toast);
    REQUIRE_FALSE(s.capturesInput());         // a toast alone doesn't capture
    s.attach(dlg);
    REQUIRE(s.capturesInput());               // the modal does
    REQUIRE(s.activeModal() == dlg);
    REQUIRE(s._live.size() == 2);             // both draw
}
