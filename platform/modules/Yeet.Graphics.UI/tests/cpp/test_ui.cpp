// test_ui.cpp — C++ unit tests for the UI module
//   (yeet_graphics_ui_widgets.h + the headless yeet_graphics_ui_headless.h)
//
// Two layers are covered:
//   • Widget state logic — Slider/SelectList/Button/Label/Checkbox/Toggle/Splitter.
//     These need no window and no rendering. Widgets are created with make_shared
//     (so shared_from_this works inside _ui_post), and queued setters (e.g.
//     Slider::setValue, Label::setText) are flushed with UIQueue::drain() before
//     the getter is read — the C++ analogue of the Yeet "drainQueue" step.
//   • Rendering — the headless Window renders widgets to an in-memory Blend2D
//     image; a custom element fills a known colour and pixelAt() reads it back
//     exactly. Pixels are 0xAARRGGBB; an opaque #RRGGBB reads as 0xFFRRGGBB.
//
// This is the C++ oracle for the Yeet headless UI suites (WidgetState/Selection/
// WidgetBoundary/RenderContext): same behaviour, asserted without the transpiler.
// Requires Blend2D (and links the headless backend, never the XCB one).
//
// Note: the headless _dispatch_key is still a stub (onFocus only, no key routing
// to the focused control — bug C2), so keyboard-driven widgets are not exercised
// here; that is covered by the bug-fix handoff, not worked around.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_headless.h"

#include <memory>
#include <string>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::Bitmap;
using namespace ::Yeet::Foundation::ControlBus;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Graphics::Theme;
using namespace ::Yeet::Foundation::Timer;
using namespace ::Yeet::Graphics::UI;

static void drainUI() { UIQueue::instance().drain(); }

// ── Slider ────────────────────────────────────────────────────────────────────

TEST_CASE("Slider — setValue clamps within [min, max]", "[ui]") {
    auto s = std::make_shared<Slider>();
    s->setMin(10);
    s->setMax(50);

    s->setValue(999);
    drainUI();
    REQUIRE(s->getValue() == Catch::Approx(50.0));   // above max -> max

    s->setValue(0);
    drainUI();
    REQUIRE(s->getValue() == Catch::Approx(10.0));   // below min -> min

    s->setValue(30);
    drainUI();
    REQUIRE(s->getValue() == Catch::Approx(30.0));   // in range -> unchanged
}

TEST_CASE("Slider — degenerate and inverted ranges are graceful", "[ui]") {
    auto deg = std::make_shared<Slider>();
    deg->setMin(40);
    deg->setMax(40);          // min == max
    deg->setValue(100);
    drainUI();
    REQUIRE(deg->getValue() == Catch::Approx(40.0));

    auto inv = std::make_shared<Slider>();
    inv->setMin(80);
    inv->setMax(20);          // min > max
    inv->setValue(50);
    drainUI();
    // the double math flips sign twice, so an in-"range" value passes through
    REQUIRE(inv->getValue() == Catch::Approx(50.0));
}

// ── SelectList ────────────────────────────────────────────────────────────────

TEST_CASE("SelectList — setSelected within range exposes index and item", "[ui]") {
    auto list = std::make_shared<SelectList>();
    list->addItem("English");
    list->addItem("French");
    list->addItem("German");

    list->setSelected(1);
    REQUIRE(list->selectedIndex() == 1);
    REQUIRE(list->selectedItem() == "French");
}

TEST_CASE("SelectList — out-of-range and negative selections clamp to -1", "[ui]") {
    auto list = std::make_shared<SelectList>();
    list->addItem("a");
    list->addItem("b");

    list->setSelected(999);
    REQUIRE(list->selectedIndex() == -1);
    list->setSelected(-3);
    REQUIRE(list->selectedIndex() == -1);
}

TEST_CASE("SelectList — empty list and clearItems report no selection", "[ui]") {
    auto list = std::make_shared<SelectList>();
    REQUIRE(list->selectedIndex() == -1);
    REQUIRE(list->selectedItem() == "");

    list->addItem("only");
    list->setSelected(0);
    REQUIRE(list->selectedIndex() == 0);

    list->clearItems();
    REQUIRE(list->selectedIndex() == -1);
    REQUIRE(list->selectedItem() == "");
}

// ── Button / Label ────────────────────────────────────────────────────────────

TEST_CASE("Button — setActive round-trips through isActive", "[ui]") {
    auto b = std::make_shared<Button>();
    REQUIRE(b->isActive() == false);
    b->setActive(true);
    REQUIRE(b->isActive() == true);
    b->setActive(false);
    REQUIRE(b->isActive() == false);
}

TEST_CASE("Label — setText round-trips after drain; setAlign sticks", "[ui]") {
    auto l = std::make_shared<Label>();
    l->setText("updated");
    drainUI();                       // setText is queued
    REQUIRE(l->getText() == "updated");
    l->setAlign(2);                  // immediate
    // (no public getter for align; round-trip is exercised by render — asserted
    //  here only that the call is accepted without disturbing the text)
    REQUIRE(l->getText() == "updated");
}

// ── Checkbox / Toggle ─────────────────────────────────────────────────────────

TEST_CASE("Checkbox — setChecked round-trips after drain", "[ui]") {
    auto c = std::make_shared<Checkbox>();
    REQUIRE(c->checked() == false);
    c->setChecked(true);
    drainUI();
    REQUIRE(c->checked() == true);
}

TEST_CASE("Toggle — setOn round-trips after drain", "[ui]") {
    auto t = std::make_shared<Toggle>();
    REQUIRE(t->isOn() == false);
    t->setOn(true);
    drainUI();
    REQUIRE(t->isOn() == true);
}

// ── Splitter ──────────────────────────────────────────────────────────────────

TEST_CASE("Splitter — setSplitRatio clamps to [0.05, 0.95]", "[ui]") {
    auto sp = std::make_shared<Splitter>();
    sp->setSplitRatio(0.30);
    REQUIRE(sp->getSplitRatio() == Catch::Approx(0.30));
    sp->setSplitRatio(0.001);
    REQUIRE(sp->getSplitRatio() == Catch::Approx(0.05));   // clamped low
    sp->setSplitRatio(0.999);
    REQUIRE(sp->getSplitRatio() == Catch::Approx(0.95));   // clamped high
}

// ── Headless rendering ────────────────────────────────────────────────────────

namespace {
// A minimal element that fills its whole area with one colour. The RenderContext
// is clipped to the element bounds, so an oversized rect is fine.
struct ColorFill : public UIElement {
    std::string color;
    explicit ColorFill(std::string c) : color(std::move(c)) {}
    void render(const std::shared_ptr<RenderContext>& ctx) override {
        ctx->fillRect(0, 0, 10000, 10000, color);
    }
};
// A passthrough child that reports minHeight == the viewport (like hexed's HexView,
// which fills the frame and manages its own row offset). Its minHeight must NOT be
// used as the scroll extent — setContentHeight is the real extent.
struct ViewportChild : public UIElement {
    int64_t mh;
    explicit ViewportChild(int64_t h) : mh(h) {}
    int64_t minHeight() override { return mh; }
    void render(const std::shared_ptr<RenderContext>&) override {}
};
} // namespace

TEST_CASE("Window — setBackground fills the canvas", "[ui]") {
    auto win = Window::create("", 64, 64);
    win->setBackground("#101010");
    win->run();                                  // drains + redraws
    REQUIRE(win->pixelAt(2, 2) == 0xFF101010u);  // opaque dark grey
}

TEST_CASE("RenderContext — fillRect renders the exact colour through a window", "[ui]") {
    auto win = Window::create("", 80, 80);
    win->setBackground("#000000");
    auto fill = std::make_shared<ColorFill>("#cc2244");
    win->addChild(fill, 10, 10, 60, 60);
    win->run();

    // inside the element -> the fill colour, opaque
    REQUIRE(win->pixelAt(40, 40) == 0xFFCC2244u);
    // outside the element -> the background
    REQUIRE(win->pixelAt(1, 1) == 0xFF000000u);
}

// ── ScrollView — direct onScroll handler (replaces the old bus publish) ─────────

TEST_CASE("ScrollView — onScroll fires with the resulting offset in intValue", "[ui]") {
    auto sv = std::make_shared<ScrollView>();
    sv->setContentHeight(600);

    int     fires = 0;
    int64_t seen  = -1;
    sv->setOnScroll(std::make_shared<EventHandler>([&](UIEvent e) {
        ++fires;
        REQUIRE(e.type == UIEventType::ScrollChanged);
        seen = e.intValue;
    }));

    sv->scrollTo(150);
    drainUI();
    REQUIRE(fires == 1);
    REQUIRE(seen == sv->scrollY());   // handler saw the new offset
    REQUIRE(seen == 150);

    sv->scrollTo(40);
    drainUI();
    REQUIRE(fires == 2);
    REQUIRE(seen == 40);
}

TEST_CASE("ScrollView — a scroll with no onScroll handler just updates the offset", "[ui]") {
    // Regression guard for the scroll migration: the old code published
    // _scroll_y here. A scroll with NO onScroll handler must simply update the
    // offset — no publish, no throw. (setMsgKey was deleted in T1.)
    auto sv = std::make_shared<ScrollView>();
    sv->setContentHeight(600);
    sv->scrollTo(90);
    drainUI();
    REQUIRE(sv->scrollY() == 90);
}

TEST_CASE("ScrollView — momentum (kickBy + tick) fires onScroll as the offset advances", "[ui]") {
    // The REAL input path: a wheel/trackpad push adds velocity (kickBy), then the
    // window's momentum timer advances _scroll_y over frames (tick). A consumer
    // driven purely by onScroll (e.g. hexed's passthrough HexView) must see the
    // offset advance to where it settles — not just the pre-scroll value.
    auto sv = std::make_shared<ScrollView>();
    sv->setContentHeight(2000);

    std::vector<int64_t> seen;
    sv->setOnScroll(std::make_shared<EventHandler>([&](UIEvent e) { seen.push_back(e.intValue); }));

    sv->kickBy(60);                                   // one push
    for (int i = 0; i < 120 && sv->tick(); ++i) {}    // let momentum settle

    REQUIRE(sv->scrollY() > 0);                        // the view actually moved
    REQUIRE(!seen.empty());
    REQUIRE(seen.back() == sv->scrollY());             // last event == settled offset
}

TEST_CASE("ScrollView — passthrough scroll uses content height, not child minHeight", "[ui]") {
    // hexed's regression: the passthrough child fills the viewport (minHeight ==
    // frame), so the scroll extent MUST come from setContentHeight. If any method
    // computed the extent from the child's minHeight first, max_offset would be 0
    // and the offset would snap to the top — resetting hexed's view to line 1.
    auto win = Window::create("", 300, 360);
    auto sv  = std::make_shared<ScrollView>();
    win->addChild(sv, 0, 0, 300, 360);                 // SV frame 300x360
    auto child = std::make_shared<ViewportChild>(360);  // child fills the viewport
    sv->setChild(child);
    sv->setPassthrough(true);
    sv->setContentHeight(2000);                          // the real scrollable extent
    win->run();                                          // layout + a render (re-clamp runs)

    // A scrollTo far down must survive the render re-clamp (was resetting to 0).
    sv->scrollTo(900);
    win->run();
    REQUIRE(sv->scrollY() == 900);

    // And a wheel push + momentum must advance, not collapse to the top.
    std::vector<int64_t> seen;
    sv->setOnScroll(std::make_shared<EventHandler>([&](UIEvent e){ seen.push_back(e.intValue); }));
    sv->kickBy(60);
    for (int i = 0; i < 120 && sv->tick(); ++i) {}
    win->run();

    REQUIRE(sv->scrollY() > 900);              // advanced further down
    REQUIRE(!seen.empty());
    REQUIRE(seen.back() == sv->scrollY());     // onScroll followed to the settled offset
}

// ── Click dispatch — the traversal must recurse into nested layouts ─────────

TEST_CASE("Window — fireClick reaches a Button nested in a Splitter", "[ui]") {
    // Regression guard for the click-dispatch cleanup. fireClick(), the modal
    // input guard, and this headless backend now share ONE _ui_hit_clickable
    // traversal. The old headless _dispatch_click fired onClick only on DIRECT
    // window children, so a Button inside a Splitter (or any container) was
    // unreachable — and "nested" click tests silently passed by never touching
    // the nesting. A click in the pane holding the button must now reach it,
    // and a click in the other pane must not.
    auto win = Window::create("", 200, 200);

    auto btn = std::make_shared<Button>();
    int fired = 0;
    btn->setEventHandler(std::make_shared<EventHandler>([&](UIEvent e) {
        REQUIRE(e.type == UIEventType::Click);
        ++fired;
    }));

    auto split = std::make_shared<Splitter>();
    split->_horizontal = false;                         // vertical: first pane on top
    split->_ratio      = 0.5;                           // top half / bottom half
    split->_first      = btn;                           // button fills the top pane
    split->_second     = std::make_shared<ColorFill>("#222222");

    win->addChild(split, 0, 0, 200, 200);               // splitter fills the window
    win->run();                                         // layout runs (_div_pos set)

    win->fireClick(100, 40);                            // top pane -> the button
    REQUIRE(fired == 1);

    win->fireClick(100, 170);                           // bottom pane -> the ColorFill
    REQUIRE(fired == 1);                                // unchanged: not clickable
}

// ── UIStyleable (R0 base class, step 2c) ──────────────────────────────────────
// UIStyleable is the real abstract base behind the Yeet name; UIElement
// implements its six colour setters. Driving them through a UIStyleable&
// proves the virtual dispatch reaches the widget and pins each field.

TEST_CASE("UIStyleable — abstract base of UIElement and every widget", "[ui][styleable]") {
    STATIC_REQUIRE(std::is_abstract_v<UIStyleable>);
    STATIC_REQUIRE(std::is_base_of_v<UIStyleable, UIElement>);
    STATIC_REQUIRE(std::is_base_of_v<UIStyleable, Label>);
    STATIC_REQUIRE(std::is_base_of_v<UIStyleable, Button>);
}

TEST_CASE("UIStyleable — setters dispatch to the widget and pin the field", "[ui][styleable]") {
    auto l = std::make_shared<Label>();
    UIStyleable& s = *l;
    s.setBackgroundColor("#010101");
    s.setHoverColor("#020202");
    s.setActiveColor("#030303");
    s.setTextColor("#040404");
    s.setBorderColor("#050505");
    s.setAccentColor("#060606");
    drainUI();
    REQUIRE(l->style.backgroundColor == "#010101");
    REQUIRE(l->style.hoverColor      == "#020202");
    REQUIRE(l->style.activeColor     == "#030303");
    REQUIRE(l->style.textColor       == "#040404");
    REQUIRE(l->style.borderColor     == "#050505");
    REQUIRE(l->style.accentColor     == "#060606");
    // Written to the baseline too, and pinned so a theme switch can't undo it.
    REQUIRE(l->_base_style.textColor == "#040404");
    for (const char* f : {"backgroundColor", "hoverColor", "activeColor",
                          "textColor", "borderColor", "accentColor"}) {
        INFO(f);
        REQUIRE(l->_user_pins.count(f) == 1);
    }
}

// ── WindowBackend seam (T5 Step 2b) ─────────────────────────────────────────
// The headless Window is the first real WindowBackend implementor. This drives
// the actual Window (not a mock) through the interface and asserts the trivial
// headless contract — no display fd, no read-barrier wait, fd-less input,
// no-op present — so Step 2c's shared driver can rely on it.
TEST_CASE("WindowBackend — the headless Window satisfies the seam contract", "[ui]") {
    auto win = Window::create("", 64, 64);
    backend::WindowBackend& be = *win;   // a headless Window IS a WindowBackend
    REQUIRE(be.inputFds().empty());                                // no display fd
    REQUIRE(be.beginWait() == backend::WaitPlan::ReadyToBlock);    // no read-barrier
    REQUIRE(backend::prepare_to_wait(be) == 0);                    // X11/headless shape: no retry
    REQUIRE(be.drainEvents() == false);                            // input is injected, not fd-driven
    be.endWait(false);                                             // no-op, must not throw
    backend::FrameBuffer fb{nullptr, 0, 0, 0};
    be.present(fb);                                                // no-op (headless never blits), must not throw
    REQUIRE(be.shouldClose() == false);                            // not closing yet
    win->close();                                                  // programmatic close()
    REQUIRE(be.shouldClose() == true);                             // surfaced through the seam
    SUCCEED();
}
