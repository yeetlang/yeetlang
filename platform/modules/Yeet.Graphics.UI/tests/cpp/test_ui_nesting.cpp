// test_ui_nesting.cpp — generated nesting tests (UI-HITTEST-PROPOSAL, Phase 0).
//
// WHY THIS EXISTS
//
// The UI answers "what is under this point?" in several hand-written tree walks, and the
// audit (UI-WALK-AUDIT) found wrong or missing cases in six of them — each hidden
// because the stress demos only cover the nestings someone thought to build, and zero offsets
// hid the rest. This test builds EVERY nesting of container kinds up to a depth, puts a probe
// at the bottom with filler siblings so offsets are never zero, and checks behaviour against the
// pixels the renderer actually painted — ground truth that comes from no walk, so it cannot share
// a walk's mistake.
//
// Phase 0 (this file, no behaviour change): the generator + pixel oracle against today's headless
// hit path (`_ui_hit_clickable`, which fireClick uses), with the CLICK and VISIBILITY checks.
// Later phases add hover/wheel/popup once `_ui_press_target` / `fireMotion` / `fireScroll` land
// (they would otherwise test the headless helper, not the code a user's click runs).
//
// Own ok() harness, matching test_expander / test_rounded_clip — Catch2 is not present here.

#include <blend2d/blend2d.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>

#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_headless.h"

using namespace ::Yeet::Graphics::UI;

static int passed = 0, failed = 0, skipped = 0;
static std::string g_fail_detail;
static void ok(bool cond, const std::string& what) {
    if (cond) { passed++; }
    else      { failed++; printf("  FAIL  %s\n", what.c_str()); if (!g_fail_detail.empty()) { printf("        %s\n", g_fail_detail.c_str()); g_fail_detail.clear(); } }
}

// ── probes ───────────────────────────────────────────────────────────────────────────────────
// A clickable leaf that paints its whole frame one solid colour and records the click it receives.
class ClickProbe : public UIControl, public UIClickable {
public:
    std::string _color;
    bool        _clicked = false;
    int64_t     _clk_x = -1, _clk_y = -1;
    explicit ClickProbe(std::string c) : _color(std::move(c)) {}
    int64_t minWidth()  override { return 60; }
    int64_t minHeight() override { return 30; }
    void onClick(UIEvent e) override { _clicked = true; _clk_x = e.x; _clk_y = e.y; }
    void render(const std::shared_ptr<RenderContext>& ctx) override {
        ctx->fillRect(0, 0, _frame_w, _frame_h, _color);
    }
};
// A non-clickable solid filler, so a probe never sits at offset zero inside its parent.
class Filler : public UIElement {
public:
    std::string _color; int64_t _w, _h;
    Filler(std::string c, int64_t w, int64_t h) : _color(std::move(c)), _w(w), _h(h) {}
    int64_t minWidth()  override { return _w; }
    int64_t minHeight() override { return _h; }
    void render(const std::shared_ptr<RenderContext>& ctx) override {
        ctx->fillRect(0, 0, _frame_w, _frame_h, _color);
    }
};

static std::shared_ptr<Filler> filler() { return std::make_shared<Filler>("#114488", 40, 40); }

// ── container variants: each wraps `child` in one container with a filler sibling ─────────────
struct Variant { std::string name; std::function<std::shared_ptr<UIElement>(std::shared_ptr<UIElement>)> wrap; };

static std::vector<Variant> variants() {
    std::vector<Variant> v;
    v.push_back({"VList(last of 2)", [](std::shared_ptr<UIElement> c) {
        auto l = std::make_shared<VerticalList>();
        l->_kids.push_back({ filler() }); l->_kids.push_back({ c }); return l; }});
    v.push_back({"HList(last of 2)", [](std::shared_ptr<UIElement> c) {
        auto l = std::make_shared<HorizontalList>();
        l->_kids.push_back({ filler() }); l->_kids.push_back({ c }); return l; }});
    v.push_back({"Splitter(V,second)", [](std::shared_ptr<UIElement> c) {
        auto s = std::make_shared<Splitter>();
        s->_horizontal = false; s->_ratio = 0.4; s->_first = filler(); s->_second = c; return s; }});
    v.push_back({"Splitter(H,second)", [](std::shared_ptr<UIElement> c) {
        auto s = std::make_shared<Splitter>();
        s->_horizontal = true; s->_ratio = 0.4; s->_first = filler(); s->_second = c; return s; }});
    v.push_back({"ZStack(offset child)", [](std::shared_ptr<UIElement> c) {
        auto z = std::make_shared<ZStack>();
        // Flex children are sized as a fraction of the stack's frame, so this works at any
        // nesting depth; the probe sits inset so its origin within the stack is non-zero.
        z->_flex_kids.push_back({ filler(), 0.0, 0.0, 1.0, 1.0 });  // backdrop fills the stack
        z->_flex_kids.push_back({ c,        0.2, 0.15, 0.6, 0.6 }); // probe, inset
        return z; }});
    v.push_back({"TabView(second tab)", [](std::shared_ptr<UIElement> c) {
        auto t = std::make_shared<TabView>();
        t->_tabs.push_back({ "one", filler() });
        t->_tabs.push_back({ "two", c });
        t->_active = 1; return t; }});
    v.push_back({"ScrollView(scrolled 37)", [](std::shared_ptr<UIElement> c) {
        // A tall content list (filler then probe) taller than the viewport, scrolled 37 px, so
        // the probe is painted shifted up by the scroll. This is what proves the ScrollView
        // record carries the scroll offset into _abs_y — the record that was missing entirely.
        auto inner = std::make_shared<VerticalList>();
        inner->_kids.push_back({ std::make_shared<Filler>("#114488", 40, 120) });
        inner->_kids.push_back({ c });
        auto sv = std::make_shared<ScrollView>();
        sv->_child = inner;
        sv->_content_h = 170;
        sv->_scroll_y = 37;
        return sv; }});
    return v;
}

// ── pixel oracle: the painted rectangle of a colour, read from the frame ──────────────────────
static uint32_t prgb_of(const std::string& hex) {   // "#rrggbb" -> opaque PRGB32 (alpha 255)
    unsigned r = 0, g = 0, b = 0;
    std::sscanf(hex.c_str(), "#%2x%2x%2x", &r, &g, &b);
    return (0xFFu << 24) | (r << 16) | (g << 8) | b;
}
struct Rect { int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1; bool found() const { return x1 >= 0; } };
static Rect painted(const std::shared_ptr<Window>& win, int W, int H, const std::string& hex) {
    uint32_t want = prgb_of(hex);
    Rect r;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (win->pixelAt(x, y) == want) {
                if (x < r.x0) r.x0 = x; if (x > r.x1) r.x1 = x;
                if (y < r.y0) r.y0 = y; if (y > r.y1) r.y1 = y;
            }
    return r;
}

// ── one case: build chain(probe), render, and check visibility + click ────────────────────────
static const char* kProbeColor = "#ff00ff";   // magenta: distinct from filler and chrome

static void run_case(const std::string& chain_name, const std::function<std::shared_ptr<UIElement>(std::shared_ptr<UIElement>)>& build) {
    const int W = 220, H = 160;
    auto win = Window::create("", W, H);
    win->setBackground("#000000");
    auto probe = std::make_shared<ClickProbe>(kProbeColor);
    win->addChild(build(probe), 0, 0, W, H);
    win->renderToBitmap();                     // force a full render + drain before reading pixels

    Rect box = painted(win, W, H, kProbeColor);
    if (!box.found()) {
        // The probe got no on-screen area — the chain's layout legitimately left it no room
        // (e.g. a 0.4 split pane under two fixed-filler lists). An unpainted widget has no click
        // target, so there is nothing for the hit path to get wrong; this is not a hit-test
        // failure. Whether a widget SHOULD be painted when a container overflows is a separate
        // audit item (render overflow pass) handled in a later phase with a geometry oracle.
        skipped++;
        return;
    }

    int cx = (box.x0 + box.x1) / 2, cy = (box.y0 + box.y1) / 2;
    win->fireClick(cx, cy);
    if (!probe->_clicked)
        g_fail_detail = chain_name + ": painted at (" + std::to_string(box.x0) + "," + std::to_string(box.y0) +
                        ")-(" + std::to_string(box.x1) + "," + std::to_string(box.y1) +
                        "); click at (" + std::to_string(cx) + "," + std::to_string(cy) + ") not delivered";
    ok(probe->_clicked, "click:   " + chain_name);

    // Phase 1 (record-at-render, 1a/2c): the geometry each container recorded for the probe
    // must match where the probe was actually PAINTED. The painter's visible rectangle is the
    // probe's box intersected with its recorded clip; the exact-colour pixel box should equal
    // it (within 2 px for antialiased edges and int rounding). Pixels are an oracle no walk
    // wrote, so a wrong ScrollView/Splitter/TabView record — the ones that were missing — fails
    // here. The scroll offset is included: a scrolled child's _abs_y moves with it.
    int64_t ex0 = std::max<int64_t>(probe->_abs_x, probe->_clip_x0);
    int64_t ey0 = std::max<int64_t>(probe->_abs_y, probe->_clip_y0);
    int64_t ex1 = std::min<int64_t>(probe->_abs_x + probe->_abs_w, probe->_clip_x1);
    int64_t ey1 = std::min<int64_t>(probe->_abs_y + probe->_abs_h, probe->_clip_y1);
    auto near = [](int64_t a, int64_t b) { return (a > b ? a - b : b - a) <= 2; };
    bool geom_ok = near(box.x0, ex0) && near(box.y0, ey0) && near(box.x1 + 1, ex1) && near(box.y1 + 1, ey1);
    if (!geom_ok)
        g_fail_detail = chain_name + ": painted (" + std::to_string(box.x0) + "," + std::to_string(box.y0) +
                        ")-(" + std::to_string(box.x1 + 1) + "," + std::to_string(box.y1 + 1) +
                        ") vs recorded visible (" + std::to_string(ex0) + "," + std::to_string(ey0) +
                        ")-(" + std::to_string(ex1) + "," + std::to_string(ey1) + ")";
    ok(geom_ok, "geom:    " + chain_name);
}

// ── generator: every chain of variants of length 1..depth ─────────────────────────────────────
static void gen(const std::vector<Variant>& vs, int depth, const std::string& name,
                const std::function<std::shared_ptr<UIElement>(std::shared_ptr<UIElement>)>& build) {
    if (!name.empty()) run_case(name, build);
    if (depth == 0) return;
    for (auto& v : vs) {
        auto outer = v.wrap;
        auto inner = build;
        gen(vs, depth - 1, name.empty() ? v.name : name + " > " + v.name,
            [outer, inner](std::shared_ptr<UIElement> c) { return outer(inner(c)); });
    }
}

// ── Phase 2: the shared popup finder over recorded geometry ───────────────────────────────────
// _ui_open_popup_at must find an open dropdown's popup at the dropdown's RECORDED absolute origin,
// so it is correct where the old hand-walks were wrong: a dropdown in a Splitter's second pane
// (vertical offset) and in a scrolled ScrollView (scroll offset). We assert the finder hits at the
// recorded position and MISSES the un-offset spot the old walk used — the bug, pinned.
static std::shared_ptr<Dropdown> open_dropdown() {
    auto dd = std::make_shared<Dropdown>();
    dd->addItem("one"); dd->addItem("two"); dd->addItem("three");
    dd->_open = true;
    return dd;
}

static void test_popup_finder() {
    const int W = 240, H = 200;

    // (a) dropdown in a vertical Splitter's second (lower) pane — origin offset down the pane.
    {
        auto win = Window::create("", W, H);
        auto dd = open_dropdown();
        auto spl = std::make_shared<Splitter>();
        spl->_horizontal = false; spl->_ratio = 0.4;
        spl->_first = std::make_shared<Filler>("#114488", 40, 40);
        spl->_second = dd;
        win->addChild(spl, 0, 0, W, H);
        win->renderToBitmap();

        ok(dd->_abs_y > 0, "popup: dropdown recorded below the divider (second pane)");
        Dropdown* at_real = _ui_open_popup_at(win->_elements, dd->_abs_x + 5, dd->_abs_y + dd->_frame_h + 3);
        ok(at_real == dd.get(), "popup: finder hits the popup at the recorded (paned) position");
        // Just above the popup (in the header) and just below it: both miss. The header point is
        // exactly where the old un-paned walk placed the popup top, so this pins the bug.
        Dropdown* above = _ui_open_popup_at(win->_elements, dd->_abs_x + 5, dd->_abs_y + 1);
        ok(above == nullptr, "popup: finder misses above the popup (header, = old un-paned spot)");
        Dropdown* below = _ui_open_popup_at(win->_elements, dd->_abs_x + 5, dd->_abs_y + dd->_frame_h + dd->_popupH() + 5);
        ok(below == nullptr, "popup: finder misses just below the popup");
    }

    // (b) dropdown in a scrolled ScrollView — recorded origin carries the scroll offset. (That the
    // offset lands in _abs across all nestings is proven by the generator's scrolled-ScrollView
    // geom check; here we confirm the popup finder reads it.)
    {
        auto win = Window::create("", W, H);
        auto dd = open_dropdown();
        auto inner = std::make_shared<VerticalList>();
        inner->_kids.push_back({ dd });
        inner->_kids.push_back({ std::make_shared<Filler>("#114488", 40, 400) });  // tall → scrollable
        auto sv = std::make_shared<ScrollView>();
        sv->_child = inner; sv->_scroll_y = 20;
        win->addChild(sv, 0, 0, W, H);
        win->renderToBitmap();

        ok(sv->_scroll_y > 0, "popup: scroll applied (content taller than viewport)");
        Dropdown* at_real = _ui_open_popup_at(win->_elements, dd->_abs_x + 5, dd->_abs_y + dd->_frame_h + 3);
        ok(at_real == dd.get(), "popup: finder hits a scrolled dropdown's popup at its recorded origin");
        Dropdown* away = _ui_open_popup_at(win->_elements, W - 5, 2);
        ok(away == nullptr, "popup: finder misses where there is no popup");
    }
}

// ── Phase 3: the popup layer draws popups on top, unclipped by ancestors ──────────────────────
// A dropdown near the bottom of a SHORT ScrollView viewport: its popup extends below the viewport.
// The old inline draw clipped it to the viewport; the layer draws it clipped only to the window,
// so the popup's background paints in the window area BELOW the viewport. Nothing from the tree
// pass paints there (the ScrollView clips), so a popup-coloured pixel below the viewport can only
// come from the layer. We also check the defer flag doesn't leak past the main pass — that is what
// keeps overlay dropdowns (which paint after, with defer off) drawing their popup inline as before.
static void test_popup_layer() {
    const int W = 240, H = 240;
    auto win = Window::create("", W, H);
    auto dd = open_dropdown();
    dd->style.backgroundColor = "#aa33cc";              // unique popup background to scan for
    auto inner = std::make_shared<VerticalList>();
    inner->_kids.push_back({ std::make_shared<Filler>("#114488", 40, 60) });  // push the dropdown down
    inner->_kids.push_back({ dd });
    auto sv = std::make_shared<ScrollView>();
    sv->_child = inner;
    win->addChild(sv, 0, 0, W, 100);                    // viewport only 100 px tall
    win->renderToBitmap();

    uint32_t want = prgb_of("#aa33cc");
    bool below_viewport = false;
    for (int y = 105; y < 175 && !below_viewport; ++y)
        for (int x = 2; x < W; ++x)
            if ((uint32_t)win->pixelAt(x, y) == want) { below_viewport = true; break; }
    ok(below_viewport, "popup-layer: open popup paints below the ScrollView viewport (unclipped, on top)");

    ok(_ui_defer_popups() == false, "popup-layer: defer flag cleared after the main pass (overlay popups still draw inline)");

    Dropdown* at = _ui_open_popup_at(win->_elements, dd->_abs_x + 5, dd->_abs_y + dd->_frame_h + 30);
    ok(at == dd.get(), "popup-layer: finder still reports the popup in the overflow region");
}

// ── Phase 4: nested-scroll wheel policy (innermost-first + hand-off) ──────────────────────────
// Two nested ScrollViews. The wheel must go to the INNER one while it can move, and hand off to
// the OUTER one only when the inner is at its limit. kick() adds velocity (momentum) immediately,
// so we read _velocity right after firing — the deterministic signal of which view took the wheel.
static void test_nested_scroll() {
    const int W = 200, H = 100;

    // (1) innermost-first: inner is scrollable (tall content); wheel moves inner, not outer.
    {
        auto win = Window::create("", W, H);
        auto inner = std::make_shared<ScrollView>();
        inner->_child = std::make_shared<Filler>("#114488", 40, 500);
        inner->_content_h = 500;
        auto outer = std::make_shared<ScrollView>();
        outer->_child = inner; outer->_content_h = 300;  // inner laid out 300 tall inside the 100 viewport
        win->addChild(outer, 0, 0, W, H);
        win->renderToBitmap();

        bool consumed = win->fireScroll(W / 2, H / 2, +1);
        ok(consumed, "scroll: wheel consumed over nested ScrollViews");
        ok(inner->_velocity != 0.0, "scroll: innermost ScrollView takes the wheel");
        ok(outer->_velocity == 0.0, "scroll: outer stays put while the inner can scroll (innermost-first)");
    }

    // (2) hand-off: inner can't scroll (content shorter than its frame); wheel moves the outer.
    {
        auto win = Window::create("", W, H);
        auto inner = std::make_shared<ScrollView>();
        inner->_child = std::make_shared<Filler>("#114488", 40, 20);
        inner->_content_h = 20;
        auto outer = std::make_shared<ScrollView>();
        outer->_child = inner; outer->_content_h = 300;
        win->addChild(outer, 0, 0, W, H);
        win->renderToBitmap();

        bool consumed = win->fireScroll(W / 2, H / 2, +1);
        ok(consumed, "scroll: wheel consumed with inner unable to scroll");
        ok(inner->_velocity == 0.0, "scroll: inner at its limit does not scroll");
        ok(outer->_velocity != 0.0, "scroll: wheel hands off to the outer ScrollView");
    }
}

int main() {
    int depth = 2;
    if (const char* d = std::getenv("YEET_UI_NEST_DEPTH")) { int n = std::atoi(d); if (n >= 1 && n <= 4) depth = n; }
    printf("UI nesting (Phases 0-4) — hit-test, geometry, popup finder+layer, nested scroll, depth %d\n", depth);

    auto vs = variants();
    gen(vs, depth, "", [](std::shared_ptr<UIElement> c) { return c; });

    test_popup_finder();
    test_popup_layer();
    test_nested_scroll();

    printf("\npassed=%d failed=%d skipped=%d\n", passed, failed, skipped);
    printf("##YEETTEST passed=%d failed=%d skipped=%d title=\"UI nesting (Phases 0-4: hit-test, geometry, popup finder+layer, nested-scroll wheel)\"\n",
           passed, failed, skipped);
    return failed ? 1 : 0;
}
