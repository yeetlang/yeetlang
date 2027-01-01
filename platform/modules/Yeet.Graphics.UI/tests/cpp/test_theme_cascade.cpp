// test_theme_cascade.cpp — regression cover for the theme-cascade and widget
// geometry fixes. Driven through the headless backend so it runs in CI with no
// display server. Every check below fails on the pre-fix tree.
//
//   1. a role that OMITS a key no longer inherits the previous theme's value
//      (the bug that rendered a Warm rust gradient under the Ocean theme)
//   2. an explicit per-widget setter outranks a later theme switch
//   3. [Spacer fixed:N] is not resized by the Spacer role on a switch
//   4. ScrollView / TextInput auto-apply their theme role
//   5. Slider knob + track come from the theme, and clamp sanely
//   6. borderWidth 0 draws no border (it used to substitute 1px)
//   7. a part-full ProgressBar has a square trailing edge, not a rounded one
#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_headless.h"
#include <cstdio>
#include <string>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::Bitmap;
using namespace ::Yeet::Foundation::ControlBus;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Graphics::Theme;
using namespace ::Yeet::Foundation::Timer;
using namespace ::Yeet::Graphics::UI;

// Locate a shipped theme file regardless of how the binary was invoked.
// CTest runs from the build tree, not from demos/themes, so a bare filename
// resolved for a hand-run and failed under ctest. YEET_THEMES_DIR is injected
// by CMake; the relative candidates keep a hand-run working from several
// plausible directories.
static ::std::string findTheme(const char* name) {
    ::std::vector<::std::string> dirs = {
#ifdef YEET_THEMES_DIR
        ::std::string(YEET_THEMES_DIR) + "/",
#endif
        "", "themes/", "demos/themes/", "../demos/themes/",
        "../../demos/themes/", "../../../demos/themes/", "../../../../demos/themes/",
    };
    for (const auto& d : dirs) {
        ::std::string path = d + name;
        FILE* f = fopen(path.c_str(), "rb");
        if (f) { fclose(f); return path; }
    }
    return ::std::string();
}

static int fails = 0, checks = 0;
static void ok(bool cond, const char* what) {
    ++checks;
    if (!cond) { ++fails; printf("  FAIL  %s\n", what); }
    else       { printf("  pass  %s\n", what); }
}

static const char* WARM = R"({
  "primaryButton": { "backgroundColor": "#6b3010", "topColor": "#8b4020",
                     "bottomColor": "#4a2008", "disabledColor": "#2a1808",
                     "minHeight": 52, "maxHeight": 52 },
  "Spacer":        { "minHeight": 6, "maxHeight": 6 },
  "ScrollView":    { "accentColor": "#f5b544", "backgroundColor": "#120b04" },
  "TextInput":     { "backgroundColor": "#120b04", "borderColor": "#4a3420", "borderWidth": 2 },
  "Slider":        { "thumbRadius": 8, "trackThickness": 4, "minHeight": 24, "maxHeight": 24 }
})";

static const char* OCEAN = R"({
  "primaryButton": { "backgroundColor": "#0369a1", "topColor": "", "bottomColor": "",
                     "disabledColor": "#143254", "minHeight": 36, "maxHeight": 36 },
  "Spacer":        { "minHeight": 6, "maxHeight": 6 },
  "ScrollView":    { "accentColor": "#3f6285", "backgroundColor": "#071020" },
  "TextInput":     { "backgroundColor": "#071020", "borderColor": "#1e3a5f", "borderWidth": 2 },
  "Slider":        { "thumbRadius": 8, "trackThickness": 4, "minHeight": 24, "maxHeight": 24 }
})";

int main() {
    auto& reg = ThemeRegistry::instance();

    // ── 1. theme-switch leak ────────────────────────────────────────────
    printf("\n[1] theme-switch leak\n");
    reg.loadFromString(WARM);
    auto btn = ::std::make_shared<Button>();
    btn->applyRole("primaryButton");
    ok(btn->style.backgroundColor == "#6b3010", "warm applied");
    ok(btn->style.topColor == "#8b4020",        "warm gradient applied");
    ok(btn->_min_h == 52,                       "warm height applied");

    reg.loadFromString(OCEAN);
    btn->applyRole("primaryButton");
    ok(btn->style.backgroundColor == "#0369a1", "ocean backgroundColor wins");
    ok(btn->style.topColor.empty(),             "warm topColor did NOT survive");
    ok(btn->style.bottomColor.empty(),          "warm bottomColor did NOT survive");
    ok(btn->style.disabledColor == "#143254",   "ocean disabledColor wins");
    ok(btn->_min_h == 36,                       "ocean height wins");

    // The real showcase bug: a theme that OMITS keys the previous one set.
    // ocean_theme.json declared no topColor/bottomColor/disabledColor, so the
    // Warm rust gradient survived and drawStyle stayed on its gradient branch,
    // rendering an orange button under the Ocean theme.
    reg.loadFromString(WARM);
    auto b3 = ::std::make_shared<Button>();
    b3->applyRole("primaryButton");
    reg.loadFromString(R"({"primaryButton":{"backgroundColor":"#0369a1","minHeight":36}})");
    b3->applyRole("primaryButton");
    ok(b3->style.topColor.empty() && b3->style.bottomColor.empty(),
       "OMITTED gradient keys do not survive (the orange-button bug)");
    ok(b3->style.disabledColor == Style{}.disabledColor,
       "omitted disabledColor reverts to baseline, not previous theme");
    ok(b3->_max_h == 99999,
       "omitted maxHeight reverts to baseline, not previous theme");

    // ── 2. explicit setter outranks the theme ───────────────────────────
    printf("\n[2] explicit override survives a switch\n");
    reg.loadFromString(WARM);
    auto b2 = ::std::make_shared<Button>();
    b2->applyRole("primaryButton");
    b2->setBackgroundColor("#00ff00");
    reg.loadFromString(OCEAN);
    b2->applyRole("primaryButton");
    ok(b2->style.backgroundColor == "#00ff00", "pinned colour not re-themed");
    ok(b2->style.topColor.empty(),             "unpinned field still refreshes");

    // ── 3. Spacer fixed size survives a switch ──────────────────────────
    printf("\n[3] Spacer fixed:N survives a switch\n");
    auto sp = ::std::make_shared<Spacer>();
    sp->setFixed(12);
    ok(sp->_min_h == 12, "setFixed applied");
    reg.loadFromString(OCEAN);
    sp->applyRole("Spacer");
    ok(sp->_min_h == 12 && sp->_max_h == 12, "role did not shrink it to 6");

    // ── 4. auto-roles that were missing ─────────────────────────────────
    printf("\n[4] ScrollView / TextInput auto-roles\n");
    reg.loadFromString(OCEAN);
    auto sv = ::std::make_shared<ScrollView>();
    ok(sv->style.accentColor == "#3f6285", "ScrollView themed (was pink #e94560)");
    ok(sv->style.accentColor != "#e94560", "ScrollView thumb no longer default pink");
    auto ti = ::std::make_shared<TextInput>();
    ok(ti->style.backgroundColor == "#071020", "TextInput themed");
    ok(ti->style.borderColor == "#1e3a5f",     "TextInput border themed");

    // ── 5. slider geometry from the theme ───────────────────────────────
    printf("\n[5] slider thumb / track from theme\n");
    auto sl = ::std::make_shared<Slider>();
    sl->_frame_w = 200; sl->_frame_h = 24;
    ok(sl->_thumbRadius() == 8, "thumbRadius honoured (auto would be 10)");
    ok(sl->_trackHalf()   == 2, "trackThickness honoured (auto would be 4)");
    sl->style.thumbRadius = 999;                       // must clamp to auto
    ok(sl->_thumbRadius() == sl->_autoThumbRadius(), "oversized thumb clamps to frame");
    sl->style.thumbRadius = 0; sl->style.trackThickness = 0;
    ok(sl->_thumbRadius() == 10 && sl->_trackHalf() == 4, "0 restores auto sizing");

    // ── 6. pixels: borderWidth 0 draws no border ────────────────────────
    printf("\n[6] rendered pixels\n");
    auto win = Window::create("t", 200, 120);
    reg.loadFromString(R"({
      "noBorder": {"backgroundColor":"#202020","borderColor":"#ff0000","borderWidth":0,"borderRadius":0},
      "yesBorder":{"backgroundColor":"#202020","borderColor":"#ff0000","borderWidth":2,"borderRadius":0}
    })");
    auto nb = ::std::make_shared<Button>(); nb->applyRole("noBorder");
    win->addChild(nb, 10, 10, 80, 40);
    auto yb = ::std::make_shared<Button>(); yb->applyRole("yesBorder");
    win->addChild(yb, 110, 10, 80, 40);
    win->renderToBitmap();
    uint32_t nb_edge = win->pixelAt(10, 30) & 0x00FFFFFF;
    uint32_t yb_edge = win->pixelAt(110, 30) & 0x00FFFFFF;
    ok(nb_edge != 0xFF0000, "borderWidth 0 -> no border pixel");
    ok(yb_edge == 0xFF0000, "borderWidth 2 -> border pixel present");

    // ── 7. pixels: ProgressBar trailing edge is square, not rounded ─────
    auto win2 = Window::create("t2", 200, 60);
    reg.loadFromString(R"({"ProgressBar":{"backgroundColor":"#000000","accentColor":"#00ff00",
                           "borderRadius":10,"borderColor":"","borderWidth":0}})");
    auto pb = ::std::make_shared<ProgressBar>();
    pb->applyRole("ProgressBar");
    pb->setShowLabel(false);
    pb->_value = 0.5;
    win2->addChild(pb, 0, 0, 200, 20);
    win2->renderToBitmap();
    // fillW = (200-2)*0.5 = 99 -> fill spans x=1..99. With a square trailing
    // edge the fill reaches full height right up to the cut; a rounded one
    // would have background at the top-right corner of the fill.
    uint32_t near_edge_top = win2->pixelAt(97, 3)  & 0x00FFFFFF;
    uint32_t past_edge     = win2->pixelAt(101, 10) & 0x00FFFFFF;
    ok(near_edge_top == 0x00FF00, "fill is full-height at its trailing edge (square cut)");
    ok(past_edge != 0x00FF00,     "nothing painted past fillW");

    // ── 8. bevel: raised vs sunken rings ────────────────────────────────
    printf("\n[8] skeuomorphic bevel\n");
    auto win3 = Window::create("t3", 240, 120);
    reg.loadFromString(R"({
      "raisedBtn": {"backgroundColor":"#c0c0c0","borderRadius":0,"borderWidth":2,"borderColor":"#ffffff #0a0a0a #0a0a0a #ffffff",
                    "borderColorInner":"#dfdfdf #808080 #808080 #dfdfdf"},
      "sunkenBox": {"backgroundColor":"#ffffff","borderRadius":0,"borderWidth":2,"borderColor":"#808080 #ffffff #ffffff #808080",
                    "borderColorInner":"#0a0a0a #dfdfdf #dfdfdf #0a0a0a"}
    })");
    auto rb = ::std::make_shared<Button>(); rb->applyRole("raisedBtn");
    win3->addChild(rb, 10, 10, 100, 40);
    auto sb = ::std::make_shared<TextInput>(); sb->applyRole("sunkenBox");
    win3->addChild(sb, 130, 10, 100, 40);
    win3->renderToBitmap();
    auto px = [&](int64_t x, int64_t y){ return win3->pixelAt(x, y) & 0x00FFFFFF; };

    ok(px(10, 10)  == 0xffffff, "raised: outer top-left is the highlight");
    ok(px(11, 11)  == 0xdfdfdf, "raised: inner top-left is the light tone");
    ok(px(109, 49) == 0x0a0a0a, "raised: outer bottom-right is the dark tone");
    ok(px(108, 48) == 0x808080, "raised: inner bottom-right is the mid tone");
    ok(px(109, 10) == 0x0a0a0a, "raised: dark wins the top-right corner (DrawEdge rule)");

    ok(px(130, 10)  == 0x808080, "sunken: outer top-left is the mid tone");
    ok(px(131, 11)  == 0x0a0a0a, "sunken: inner top-left is the dark tone");
    ok(px(229, 49)  == 0xffffff, "sunken: outer bottom-right is the highlight");
    ok(px(50, 30)   == 0xc0c0c0, "raised face colour intact");

    // Uniform edges must NOT read as a bevel, or every plain-bordered widget
    // would flip to the skeuomorphic render path. An omitted edge (a tab's
    // open bottom) must not either.
    Style legacy;
    legacy.borderColorTop = legacy.borderColorRight =
    legacy.borderColorBottom = legacy.borderColorLeft = "#888888";
    Style openBottom = legacy; openBottom.borderColorBottom = "";
    Style bev = legacy;        bev.borderColorBottom = "#000000";
    ok(!openBottom.isBeveled(), "an OMITTED edge is not a bevel (tabs keep the flat path)");
    ok(bev.isBeveled(),         "opposite edges differing IS a bevel");
    ok(!legacy.isBeveled(), "uniform edges are not a bevel");

    // ── 9. bevel implies square corners at EVERY paint site ─────────────
    // A bevel is drawn as rectangles, so a rounded fill underneath leaves a
    // hole at each corner showing whatever is behind the widget. Every site
    // that draws a bevel must therefore force the radius to 0. This used to
    // hold in drawStyle and the containers but not in the six widgets that
    // paint their own background.
    printf("\n[9] bevel forces square corners\n");
    auto win4 = Window::create("t4", 300, 80);
    reg.loadFromString(R"({"bevRound":{"backgroundColor":"#c0c0c0","borderColor":"","borderWidth":0,
        "borderRadius":12,"borderWidth":2,"borderColor":"#ffffff #0a0a0a #0a0a0a #ffffff",
        "borderColorInner":"#dfdfdf #808080 #808080 #dfdfdf"}})");
    auto g1 = ::std::make_shared<Button>();    g1->applyRole("bevRound");
    auto g2 = ::std::make_shared<TextInput>(); g2->applyRole("bevRound");
    auto g3 = ::std::make_shared<Dropdown>();  g3->applyRole("bevRound");
    win4->addChild(g1,  10, 10, 80, 50);
    win4->addChild(g2, 110, 10, 80, 50);
    win4->addChild(g3, 210, 10, 80, 50);
    win4->renderToBitmap();
    auto q = [&](int64_t x, int64_t y){ return win4->pixelAt(x, y) & 0x00FFFFFF; };
    // Two pixels in from the corner is inside the bevel rings. With a rounded
    // fill it would be backdrop; square, it is the face colour.
    ok(q(12, 12)  == 0xc0c0c0, "Button: corner is face, not a hole");
    ok(q(112, 12) == 0xc0c0c0, "TextInput: corner is face, not a hole");
    ok(q(212, 12) == 0xc0c0c0, "Dropdown: corner is face, not a hole");

    // ── 10. skeuomorphic trackbar ───────────────────────────────────────
    // With a bevel the Slider becomes a Win95 trackbar: a raised rectangular
    // grip in a sunken channel, no filled portion. Without one it stays a
    // circular knob on a filled track.
    printf("\n[10] Win95 trackbar\n");
    auto win5 = Window::create("t5", 200, 40);
    reg.loadFromString(R"({"trk":{"backgroundColor":"#c0c0c0","activeColor":"#808080",
        "borderColor":"","borderWidth":0,"borderRadius":0,"thumbRadius":5,"trackThickness":8,
        "borderWidth":2,"borderColor":"#ffffff #0a0a0a #0a0a0a #ffffff",
        "borderColorInner":"#dfdfdf #808080 #808080 #dfdfdf"}})");
    auto tb = ::std::make_shared<Slider>(); tb->applyRole("trk"); tb->_value = 0.5;
    win5->addChild(tb, 10, 8, 180, 24);
    win5->renderToBitmap();
    auto t = [&](int64_t x, int64_t y){ return win5->pixelAt(x, y) & 0x00FFFFFF; };
    int64_t cy = 8 + 12, gx = 10 + tb->_thumbPos();
    ok(t(40, cy - 4) == 0x0a0a0a, "channel: dark at the top (sunken)");
    ok(t(40, cy + 3) == 0xffffff, "channel: light at the bottom (sunken)");
    ok(t(40, cy)     == 0x808080, "channel interior is the groove colour");
    ok(t(gx - 5, cy) == 0xffffff, "grip: light on the left (raised)");
    ok(t(gx + 4, cy) == 0x0a0a0a, "grip: dark on the right (raised)");
    ok(t(gx, cy)     == 0xc0c0c0, "grip face is the button colour");
    ok(tb->_thumbRadius() == 5,   "grip half-width from thumbRadius");

    // ── 11. Win95 checkbox and toggle ───────────────────────────────────
    // Checkbox: the well is WHITE whether ticked or not — checking adds a dark
    // mark, it does not fill the box. Edge is a sunken bevel (it is an input).
    // Toggle: Win95 had no switch, so it becomes a boxy sunken well with a
    // raised grip whose POSITION carries the state.
    printf("\n[11] Win95 checkbox / toggle\n");
    auto win6 = Window::create("t6", 300, 140);
    reg.loadFromString(R"({
      "cb":{"backgroundColor":"#c0c0c0","hoverColor":"#c0c0c0","activeColor":"#ffffff",
            "textColor":"#000000","borderColor":"","borderWidth":0,"borderRadius":0,"fontSize":15,
            "borderWidth":2,"borderColor":"#808080 #ffffff #ffffff #808080",
            "borderColorInner":"#0a0a0a #dfdfdf #dfdfdf #0a0a0a"},
      "tg":{"backgroundColor":"#c0c0c0","hoverColor":"#c0c0c0","activeColor":"#808080",
            "textColor":"#000000","borderColor":"","borderWidth":0,"borderRadius":0,"fontSize":15,
            "padding":8,"borderWidth":2,"borderColor":"#ffffff #0a0a0a #0a0a0a #ffffff",
            "borderColorInner":"#dfdfdf #808080 #808080 #dfdfdf"}
    })");
    auto cbA = ::std::make_shared<Checkbox>(); cbA->applyRole("cb");
    auto cbB = ::std::make_shared<Checkbox>(); cbB->applyRole("cb"); cbB->setChecked(true);
    auto tgA = ::std::make_shared<Toggle>();   tgA->applyRole("tg");
    auto tgB = ::std::make_shared<Toggle>();   tgB->applyRole("tg"); tgB->setOn(true);
    win6->addChild(cbA, 10,  5, 280, 32);
    win6->addChild(cbB, 10, 40, 280, 32);
    win6->addChild(tgA, 10, 75, 280, 32);
    win6->addChild(tgB, 10,105, 280, 32);
    UIQueue::instance().drain();
    win6->renderToBitmap();
    auto v = [&](int64_t x, int64_t y){ return win6->pixelAt(x, y) & 0x00FFFFFF; };
    int64_t pad = cbA->style.padding, bx = 10 + pad;

    // Unchecked: sunken rings around a white interior.
    ok(v(bx,     11) == 0x808080, "checkbox: outer top-left is the mid tone (sunken)");
    ok(v(bx + 1, 12) == 0x0a0a0a, "checkbox: inner top-left is the dark tone");
    ok(v(bx + 8, 18) == 0xffffff, "checkbox unchecked: well is white");
    // Checked: still white, and a dark mark now sits inside it.
    // Box is fontSize*1.2+2 == 20px, vertically centred in the 32px row that
    // starts at y=40, so it spans y=46..66. Sample inside it, above the tick.
    ok(v(bx + 3, 49) == 0xffffff, "checkbox checked: well is STILL white (not filled)");
    bool markFound = false;
    for (int64_t yy = 46; yy < 62 && !markFound; ++yy)
        for (int64_t xx = bx + 2; xx < bx + 18; ++xx) {
            uint32_t c = v(xx, yy);
            if (((c >> 16) & 0xFF) < 0x60) { markFound = true; break; }   // a dark pixel
        }
    ok(markFound, "checkbox checked: a dark tick is drawn inside the well");

    // Toggle: grip left when off, right when on; well is the groove colour.
    int64_t tmid = 75 + 16, gxOff = 10 + pad + 4, gxOn = 10 + pad + 28;
    ok(v(gxOff, tmid) == 0xc0c0c0, "toggle off: grip face sits at the LEFT");
    ok(v(gxOn,  tmid) == 0x808080, "toggle off: right half is the sunken well");
    tmid = 105 + 16;
    ok(v(gxOff, tmid) == 0x808080, "toggle on: left half is the sunken well");
    ok(v(gxOn,  tmid) == 0xc0c0c0, "toggle on: grip face has moved RIGHT");

    // ── 12. an empty colour is NO stroke, not black ─────────────────────
    // _parse("") falls through to BLRgba32(0xFF000000) — opaque black — so a
    // widget handing an unset borderColor to a stroke primitive painted a black
    // line. On a beveled role (which sets borderColor "") that line landed
    // exactly on the bevel's outer ring and hid it. Guarded in the primitives.
    printf("\n[12] empty colour strokes nothing\n");
    auto win7 = Window::create("t7", 340, 200);
    reg.loadFromString(R"({
      "sunk":{"backgroundColor":"#ffffff","activeColor":"#ffffff","hoverColor":"#ffffff",
              "textColor":"#000000","borderColor":"","borderWidth":0,"borderRadius":0,"padding":8,
              "borderWidth":2,"borderColor":"#808080 #ffffff #ffffff #808080",
              "borderColorInner":"#0a0a0a #dfdfdf #dfdfdf #0a0a0a"},
      "rais":{"backgroundColor":"#c0c0c0","activeColor":"#c0c0c0","hoverColor":"#c0c0c0",
              "textColor":"#000000","borderColor":"","borderWidth":0,"borderRadius":0,"padding":8,
              "borderWidth":2,"borderColor":"#ffffff #0a0a0a #0a0a0a #ffffff",
              "borderColorInner":"#dfdfdf #808080 #808080 #dfdfdf"},
      "tog": {"backgroundColor":"#c0c0c0","activeColor":"#808080","hoverColor":"#c0c0c0",
              "textColor":"#000000","borderColor":"","borderWidth":0,"borderRadius":0,
              "padding":8,"fontSize":15,
              "borderWidth":2,"borderColor":"#ffffff #0a0a0a #0a0a0a #ffffff",
              "borderColorInner":"#dfdfdf #808080 #808080 #dfdfdf"}
    })");
    auto niW = ::std::make_shared<NumberInput>();        niW->applyRole("sunk");
    auto mlW = ::std::make_shared<MultiLineTextInput>(); mlW->applyRole("sunk");
    auto ddW = ::std::make_shared<Dropdown>();           ddW->applyRole("rais");
    auto tgW = ::std::make_shared<Toggle>();             tgW->applyRole("tog");
    win7->addChild(niW,  10,  10, 140, 32);
    win7->addChild(mlW,  10,  50, 140, 50);
    win7->addChild(ddW, 170,  10, 140, 32);
    win7->addChild(tgW, 170,  60, 140, 32);
    UIQueue::instance().drain();
    win7->renderToBitmap();
    auto z = [&](int64_t x, int64_t y){ return win7->pixelAt(x, y) & 0x00FFFFFF; };

    ok(z(10, 10)  == 0x808080 && z(11, 11) == 0x0a0a0a, "NumberInput: sunken bevel is visible");
    ok(z(10, 50)  == 0x808080 && z(11, 51) == 0x0a0a0a, "MultiLineTextInput: sunken bevel is visible");
    ok(z(170, 10) == 0xffffff && z(171, 11) == 0xdfdfdf, "Dropdown: raised bevel is visible");
    ok(z(12, 12)  != 0x000000, "no black line painted from the empty borderColor");

    // ── 13. toggle grip sits inside the well ────────────────────────────
    printf("\n[13] toggle grip is recessed\n");
    int64_t tp2 = tgW->style.padding, px0 = 170 + tp2, ty2 = 60 + 16;
    ok(z(px0,     ty2) == 0x0a0a0a, "well outer edge");
    ok(z(px0 + 1, ty2) == 0x808080, "well inner edge");
    ok(z(px0 + 2, ty2) == 0xffffff, "grip starts 2px in — recessed, not flush");
    ok(z(px0 + 3, ty2) == 0xdfdfdf, "grip inner light tone");
    // and vertically too
    int64_t topY = 60 + (32 - ::std::min<int64_t>(tgW->style.fontSize + 4, 30)) / 2;
    ok(z(px0 + 6, topY)     == 0x0a0a0a, "well outer edge (top)");
    ok(z(px0 + 6, topY + 2) == 0xffffff, "grip is inset vertically as well");

    // ── 14. Win95 radio buttons ─────────────────────────────────────────
    // A circle has no corners, so bevelling one needs no arc splitting at all:
    // a pixel offset (dx,dy) from the centre is on the upper-left side exactly
    // when dx+dy < 0. Sunken, like the checkbox — white well, dark ring on the
    // upper-left, light on the lower-right, dark dot when selected. Rasterised
    // rather than stroked, because Blend2D has no aliased mode and two 1px
    // antialiased rings on a small circle blend into one grey halo.
    printf("\n[14] Win95 radio buttons\n");
    auto win8 = Window::create("t8", 300, 120);
    reg.loadFromString(R"({"rad":{"backgroundColor":"#c0c0c0","hoverColor":"#c0c0c0",
        "activeColor":"#ffffff","textColor":"#000000","borderColor":"","borderWidth":0,
        "borderRadius":0,"padding":6,"fontSize":15,
        "borderWidth":2,"borderColor":"#808080 #ffffff #ffffff #808080",
        "borderColorInner":"#0a0a0a #dfdfdf #dfdfdf #0a0a0a"}})");
    auto rgW = ::std::make_shared<RadioGroup>(); rgW->applyRole("rad");
    rgW->addOption("first"); rgW->addOption("second"); rgW->setSelected(1);
    win8->addChild(rgW, 20, 10, 260, 80);
    UIQueue::instance().drain();
    win8->renderToBitmap();
    auto u = [&](int64_t x, int64_t y){ return win8->pixelAt(x, y) & 0x00FFFFFF; };

    int64_t rowH = rgW->style.fontSize + rgW->style.padding * 2;   // RadioGroup::_rowH
    int64_t rr   = rowH / 2 - 4;                                   // circle radius
    int64_t rcx  = 20 + rgW->style.padding + rr;
    int64_t rcy0 = 10 + rowH / 2;             // unselected row
    int64_t rcy1 = 10 + rowH + rowH / 2;      // selected row

    // Straight up from the centre is the upper-left half (dx=0, dy<0 -> dx+dy<0).
    ok(u(rcx, rcy0 - rr    ) == 0x808080, "radio: outer ring above centre is the mid tone");
    ok(u(rcx, rcy0 - rr + 1) == 0x0a0a0a, "radio: inner ring above centre is the dark tone");
    // Straight down is the lower-right half.
    ok(u(rcx, rcy0 + rr    ) == 0xffffff, "radio: outer ring below centre is the highlight");
    ok(u(rcx, rcy0 + rr - 1) == 0xdfdfdf, "radio: inner ring below centre is the light tone");
    ok(u(rcx, rcy0) == 0xffffff,          "radio unselected: well is white");
    // Selected keeps the white well and adds a dark dot.
    ok(u(rcx, rcy1) == 0x000000,          "radio selected: dark dot at the centre");
    ok(u(rcx, rcy1 - rr + 2) == 0xffffff, "radio selected: well is STILL white around the dot");
    // ...and the ring geometry is identical on both rows.
    ok(u(rcx, rcy1 - rr) == 0x808080,     "radio selected: same sunken ring");

    // ── 15. Win95 tab strip ─────────────────────────────────────────────
    // What makes a tab a tab is not the corner shape, it is the OPEN BOTTOM:
    // the Win95 spec gives tabs a bevel with no bottom edge at all, so the
    // active one runs continuously into the panel below. The 3px top radius
    // is rendered as a 45-degree chamfer — at that size an aliased quarter-arc
    // and a straight cut are within a pixel of each other.
    printf("\n[15] Win95 tab strip\n");
    auto win9 = Window::create("t9", 300, 90);
    reg.loadFromString(R"({"tabs":{"backgroundColor":"#c0c0c0","hoverColor":"#c0c0c0",
        "activeColor":"#c0c0c0","textColor":"#000000","borderColor":"","borderWidth":0,
        "borderRadius":0,"fontSize":13,
        "borderWidth":2,"borderColor":"#dfdfdf #0a0a0a #0a0a0a #dfdfdf",
        "borderColorInner":"#ffffff #808080 #808080 #ffffff"}})");
    auto tvW = ::std::make_shared<TabView>(); tvW->applyRole("tabs");
    tvW->addTab("One", ::std::make_shared<VerticalList>());
    tvW->addTab("Two", ::std::make_shared<VerticalList>());
    tvW->setActive(0);
    win9->addChild(tvW, 0, 0, 300, 90);
    UIQueue::instance().drain();
    win9->renderToBitmap();
    auto t2 = [&](int64_t x, int64_t y){ return win9->pixelAt(x, y) & 0x00FFFFFF; };
    int64_t tabW2 = 300 / 2, th2 = 36;

    // Headers are separate objects with a gap between them, so the first tab
    // starts gap/2 in rather than at x=0.
    // headerGap defaults to 2; each header is inset by gap/2 and loses gap in width.
    int64_t hgap = 2, t0 = hgap / 2, t0w = tabW2 - hgap;
    // Chamfer: the very corner is NOT tab material, the edge steps inward.
    ok(t2(t0, 0) != 0xdfdfdf && t2(t0, 0) != 0xffffff, "tab: top-left corner is cut away");
    ok(t2(t0 + 3, 0) == 0xdfdfdf, "tab: top edge starts after the chamfer");
    ok(t2(t0, 3)     == 0xdfdfdf, "tab: left edge picks up once the chamfer ends");
    ok(t2(t0 + 1, 3) == 0xffffff, "tab: inner left tone (window-border order)");

    // Right edge is dark — and it comes from borderColorRight, not the bottom,
    // which is `none` because that edge is deliberately open.
    ok(t2(t0 + t0w - 1, 8) == 0x0a0a0a, "tab: right edge is the dark tone");
    ok(t2(tabW2 + 8, 0) != 0xdfdfdf, "inactive tab has not started at row 0");
    ok(t2(tabW2 + 8, 2) == 0xdfdfdf, "inactive tab starts 2px lower (the lift)");

    // The body edge crosses the inactive tab but stops at the active one.
    ok(t2(tabW2 + 40, th2 - 2) == 0xdfdfdf, "body edge runs across the inactive tab");
    ok(t2(tabW2 / 2, th2 - 2) == 0xc0c0c0, "body edge STOPS at the active tab (merged)");
    ok(t2(tabW2 / 2, th2 - 1) == 0xc0c0c0, "active tab is open at the bottom");

    // ── 16. Flat tab strip ──────────────────────────────────────────────
    // A flat theme gets no bevel, but it still needs tab SHAPE. Same three
    // structural cues, different materials: rounded top corners only, an
    // elevation ramp instead of light/dark edges, and a baseline that breaks
    // across the active tab so it merges with the panel below.
    printf("\n[16] flat tab strip\n");
    auto winA = Window::create("tA", 300, 60);
    reg.loadFromString(R"({"ftabs":{"backgroundColor":"#111111","disabledColor":"#222222",
        "hoverColor":"#333333","activeColor":"#444444","borderColor":"#888888",
        "borderWidth":2,"textColor":"#aaaaaa","hoverTextColor":"#ffffff",
        "accentColor":"#00ff00","borderRadius":8,"fontSize":13,"borderColor":"#888888"}})");
    auto tvF = ::std::make_shared<TabView>(); tvF->applyRole("ftabs");
    tvF->addTab("One", ::std::make_shared<VerticalList>());
    tvF->addTab("Two", ::std::make_shared<VerticalList>());
    tvF->setActive(0);
    winA->addChild(tvF, 0, 0, 300, 60);
    UIQueue::instance().drain();
    winA->renderToBitmap();
    auto f = [&](int64_t x, int64_t y){ return winA->pixelAt(x, y) & 0x00FFFFFF; };
    int64_t tw3 = 300 / 2, th3 = 36;

    ok(f(75, 20)  == 0x444444, "flat: active tab uses the panel fill");
    ok(f(225, 8)  == 0x222222, "flat: inactive tab has its OWN fill");
    ok(f(225, 8)  != 0x111111, "flat: inactive tab is distinct from the strip behind it");
    ok(f(0, 0)    != 0x444444, "flat: top-left corner is rounded away");
    ok(f(75, 2)   == 0x00ff00, "flat: accent bar sits on TOP of the active tab");
    ok(f(75, th3 - 1)  != 0x888888, "flat: baseline BREAKS across the active tab");
    ok(f(225, th3 - 1) == 0x888888, "flat: baseline runs under the inactive tab");
    // The lift: an inactive tab starts a few px down, the active one at row 0.
    int64_t startRow = -1;
    for (int64_t yy = 0; yy < 8; ++yy)
        if (f(225, yy) == 0x222222) { startRow = yy; break; }
    ok(startRow > 0, "flat: inactive tab sits lower than the active one");

    // The outline: same stroke every other widget gets, on three sides. The
    // bottom stays open so the active tab merges with the panel below — an
    // accent bar alone was the only thing marking a tab's extent before.
    int64_t gp = 2, atx = gp/2, atw = tw3 - gp;
    ok(f(75, 0)           == 0x888888, "flat: tab has a top outline");
    ok(f(atx, 20)         == 0x888888, "flat: tab has a left outline");
    ok(f(atx + atw - 1, 20) == 0x888888, "flat: tab has a right outline");
    ok(f(75, th3 - 1)     != 0x888888, "flat: tab has NO bottom outline (stays open)");
    ok(f(75, 0)  == 0x888888 && f(75, 2) == 0x00ff00,
       "flat: accent sits INSIDE the outline, not replacing it");
    // Radius 0 takes the other wipe path; it must still open the bottom.
    reg.loadFromString(R"({"ftabs0":{"backgroundColor":"#111111","disabledColor":"#222222",
        "hoverColor":"#333333","activeColor":"#444444","borderColor":"#888888",
        "borderWidth":2,"textColor":"#aaaaaa","hoverTextColor":"#ffffff",
        "accentColor":"#00ff00","borderRadius":0,"fontSize":13,"borderColor":"#888888"}})");
    tvF->applyRole("ftabs0");
    winA->renderToBitmap();
    ok(f(75, 0)       == 0x888888, "flat radius 0: top outline present");
    ok(f(75, th3 - 1) != 0x888888, "flat radius 0: bottom still open");

    // ── 17. gradient yields to hover ────────────────────────────────────
    // drawStyle excluded pressed and disabled from the gradient branch but not
    // hovered, so hoverColor was computed and then thrown away — a gradient
    // button had no hover feedback at all. Matters for any theme where every
    // widget carries a gradient.
    printf("\n[17] gradient yields to hover\n");
    auto winB = Window::create("tB", 200, 60);
    reg.loadFromString(R"({"grad":{"backgroundColor":"#808080","hoverColor":"#00ff00",
        "activeColor":"#ff0000","topColor":"#aaaaaa","bottomColor":"#666666",
        "borderColor":"","borderWidth":0,"borderRadius":0,"textColor":"#000000"}})");
    auto gb = ::std::make_shared<Button>(); gb->applyRole("grad");
    winB->addChild(gb, 10, 10, 120, 40);
    UIQueue::instance().drain();
    winB->renderToBitmap();
    uint32_t resting = winB->pixelAt(70, 14) & 0x00FFFFFF;
    ok(resting != 0x808080 && resting != 0x00ff00, "resting state draws the gradient");
    gb->_hovered = true; gb->markDirty();
    winB->renderToBitmap();
    ok((winB->pixelAt(70, 30) & 0x00FFFFFF) == 0x00ff00, "hovered state shows hoverColor");

    // ── 18. Blender-style inversion ─────────────────────────────────────
    // Every other theme puts dark widgets on a darker panel. Blender inverts
    // it: the widget is LIGHTER than the panel behind it and takes black text,
    // while labels on the panel take light text. Text fields are the same light
    // face as a button, not a recessed well.
    printf("\n[18] light-on-dark inversion\n");
    auto winC = Window::create("tC", 400, 160);
    reg.loadFromString(R"({
      "pnl":{"backgroundColor":"#4a4a4a","hoverColor":"#4a4a4a","activeColor":"#4a4a4a",
             "disabledColor":"#4a4a4a","textColor":"#d8d8d8","borderColor":"#2f2f2f",
             "borderWidth":1,"borderRadius":4},
      "wdg":{"backgroundColor":"#949494","hoverColor":"#a5a5a5","activeColor":"#7d7d7d",
             "topColor":"#a3a3a3","bottomColor":"#8a8a8a","textColor":"#000000",
             "hoverTextColor":"#000000","borderColor":"#2f2f2f","borderWidth":1,
             "borderRadius":4},
      "fld":{"backgroundColor":"#949494","hoverColor":"#a5a5a5","activeColor":"#949494",
             "textColor":"#000000","borderColor":"#2f2f2f","borderWidth":1,"borderRadius":4}
    })");
    auto pn = ::std::make_shared<VerticalList>(); pn->applyRole("pnl");
    winC->addChildFlex(pn, 0.0, 0.0, 1.0, 1.0);
    auto wb = ::std::make_shared<Button>();    wb->applyRole("wdg"); wb->setLabel("Apply");
    auto wf = ::std::make_shared<TextInput>(); wf->applyRole("fld");
    winC->addChild(wb, 20, 20, 140, 40);
    winC->addChild(wf, 20, 80, 140, 36);
    UIQueue::instance().drain();
    winC->renderToBitmap();
    auto g = [&](int64_t x, int64_t y){ return winC->pixelAt(x, y) & 0x00FFFFFF; };
    auto lum = [](uint32_t c){ return ((c>>16&0xFF) + (c>>8&0xFF) + (c&0xFF)) / 3; };

    ok(g(350, 140) == 0x4a4a4a,                  "panel keeps its dark face");
    ok(lum(g(90, 40)) > lum(g(350, 140)),        "widget is LIGHTER than its panel");
    ok(lum(g(90, 22)) > lum(g(90, 56)),          "widget carries a top-to-bottom gradient");
    ok(g(20, 40) == 0x2f2f2f,                    "hairline outline, not a 2px border");
    ok(lum(g(90, 96)) > lum(g(350, 140)),        "text field is a light face, not a sunken well");

    // ── 19. the SHIPPED theme file, on a container ──────────────────────
    // Everything above builds synthetic themes inline and tests individual
    // widgets. That missed a real regression twice over: containers and
    // SelectList each kept their own uniform-border stroke, which painted
    // straight over the per-edge rings with the representative colour — so a
    // beveled PANEL rendered flat while every widget-level check passed.
    // This loads the file the app actually ships and beveled the biggest
    // surface on screen.
    printf("\n[19] shipped win95 theme, panel surface\n");
    ::std::string themePath = findTheme("win95_theme.json");
    if (themePath.empty()) { printf("  FAIL  cannot locate win95_theme.json from any known path\n"); ++fails; ++checks; }
    else reg.loadFromFile(themePath);
    {
        auto winD = Window::create("tD", 200, 120);
        auto pnl2 = ::std::make_shared<VerticalList>(); pnl2->applyRole("panel");
        // Guard against a silently-missing file: an unloaded theme leaves the
        // widget on its built-in defaults, which would pass nothing below.
        ok(pnl2->style.borderWidth == 2 && pnl2->style.isBeveled(),
           "win95_theme.json located and loaded");
        winD->addChildFlex(pnl2, 0.0, 0.0, 1.0, 1.0);
        UIQueue::instance().drain();
        winD->renderToBitmap();
        auto d = [&](int64_t x, int64_t y){ return winD->pixelAt(x, y) & 0x00FFFFFF; };
        ok(d(0, 0)     == 0xffffff, "panel: outer top-left ring survives");
        ok(d(1, 1)     == 0xdfdfdf, "panel: inner top-left ring survives");
        ok(d(199, 119) == 0x0a0a0a, "panel: outer bottom-right ring survives");
        ok(d(198, 118) == 0x808080, "panel: inner bottom-right ring survives");
        ok(d(199, 0)   == 0x0a0a0a, "panel: dark wins the top-right corner");
        ok(d(100, 60)  == 0xc0c0c0, "panel: face colour intact between the rings");
    }

    // ── 20. nothing paints over its own edges ───────────────────────────
    // The recurring failure of this whole refactor: a widget calls drawSurface
    // (or drawStyleEdges) and then strokes/fills something on top that covers
    // the rings. It bit drawStyle, then containers and SelectList, then
    // ProgressBar and the toggled Button. Section 19 caught it for panels;
    // this catches it for the widgets that draw content INSIDE their box.
    printf("\n[20] widgets do not overpaint their own edges\n");
    themePath = findTheme("win95_theme.json");
    if (themePath.empty()) { printf("  FAIL  cannot locate win95_theme.json from any known path\n"); ++fails; ++checks; }
    else reg.loadFromFile(themePath);
    {
        auto winE = Window::create("tE", 260, 200);
        auto pnl3 = ::std::make_shared<VerticalList>(); pnl3->applyRole("panel");
        winE->addChildFlex(pnl3, 0.0, 0.0, 1.0, 1.0);
        // A full progress bar is the worst case: the fill spans the whole box.
        auto pbF = ::std::make_shared<ProgressBar>(); pbF->applyRole("ProgressBar");
        pbF->_value = 1.0; pbF->setShowLabel(false);
        auto tgB = ::std::make_shared<Button>(); tgB->applyRole("toolbarButton");
        tgB->setLabel("On"); tgB->setActive(true);
        winE->addChild(pbF, 20,  30, 200, 24);
        winE->addChild(tgB, 20,  90, 200, 32);
        UIQueue::instance().drain();
        winE->renderToBitmap();
        auto e = [&](int64_t x, int64_t y){ return winE->pixelAt(x, y) & 0x00FFFFFF; };

        ok(pbF->style.isBeveled(), "ProgressBar role is beveled in the shipped theme");
        ok(e(120, 30) == 0x808080, "full ProgressBar: outer top ring survives the fill");
        // Sunken, so the top rings are the DARK tones and the bottom the light.
        ok(e(120, 31) == 0x0a0a0a, "full ProgressBar: inner top ring survives the fill");
        ok(e(120, 53) == 0xffffff, "full ProgressBar: outer bottom ring survives");

        ok(tgB->style.isBeveled(), "toolbarButton role is beveled in the shipped theme");
        // Toggled inverts: dark on top, light on the bottom.
        ok(e(120, 90)  == 0x0a0a0a, "toggled Button: inverted outer top ring survives");
        ok(e(120, 91)  == 0x808080, "toggled Button: inverted inner top ring survives");
        ok(e(120, 121) == 0xffffff, "toggled Button: inverted outer bottom ring survives");
    }

    // ── 21. headerGap is a THEME decision, not a platform constant ──────
    // The tab gap used to be a hardcoded 4 (skeuomorphic) and 2 (flat) in
    // TabView::render, so "more gap in this theme" could only be answered by
    // editing the platform — which changed every theme at once. It is now a
    // theme key. This asserts the rendered gap actually tracks the value,
    // rather than merely that the key parses.
    printf("\n[21] headerGap is theme-driven\n");
    for (int64_t g : {0, 2, 6, 10}) {
        char buf[512];
        snprintf(buf, sizeof buf,
          "{\"tg%lld\":{\"backgroundColor\":\"#111111\",\"disabledColor\":\"#222222\","
          "\"activeColor\":\"#444444\",\"borderColor\":\"#888888\",\"borderWidth\":2,"
          "\"textColor\":\"#aaaaaa\",\"borderRadius\":0,\"fontSize\":13,\"headerGap\":%lld}}",
          (long long)g, (long long)g);
        reg.loadFromString(buf);
        char role[16]; snprintf(role, sizeof role, "tg%lld", (long long)g);
        auto winG = Window::create("tG", 300, 60);
        auto tvG = ::std::make_shared<TabView>(); tvG->applyRole(role);
        tvG->addTab("One", ::std::make_shared<VerticalList>());
        tvG->addTab("Two", ::std::make_shared<VerticalList>());
        tvG->setActive(0);
        winG->addChild(tvG, 0, 0, 300, 60);
        UIQueue::instance().drain();
        winG->renderToBitmap();
        int64_t run = 0;
        for (int64_t x = 130; x < 175; ++x)
            if ((winG->pixelAt(x, 20) & 0x00FFFFFF) == 0x111111) ++run;   // strip showing through
        char msg[96];
        snprintf(msg, sizeof msg, "headerGap %lld renders %lld px between headers", (long long)g, (long long)g);
        ok(run == g, msg);
    }

    // ── 22. Win95 scrollbar: sunken trough, raised thumb ────────────────
    // ScrollView drew two flat fills and read 2 of 18 style properties. It now
    // uses the same vocabulary as Slider and Toggle — the role states the
    // RAISED tones (the thumb) and the trough inverts them in the widget.
    printf("\n[22] Win95 scrollbar\n");
    reg.loadFromFile(themePath);
    {
        auto winH = Window::create("tH", 260, 160);
        auto svW = ::std::make_shared<ScrollView>();
        auto innerW = ::std::make_shared<VerticalList>(); innerW->applyRole("panel");
        for (int i = 0; i < 12; ++i) {
            auto l = ::std::make_shared<Label>(); l->setText("row"); innerW->addKid(l);
        }
        svW->setChild(innerW); svW->setContentHeight(400);
        winH->addChild(svW, 10, 10, 240, 140);
        UIQueue::instance().drain();
        winH->renderToBitmap();
        auto v2 = [&](int64_t x, int64_t y){ return winH->pixelAt(x, y) & 0x00FFFFFF; };
        ok(svW->style.isBeveled(), "ScrollView role is beveled in the shipped theme");
        // Derive the bar's position from the widget rather than hardcoding it.
        // These coordinates were literals and broke the moment the theme made
        // the bar wider — the same drift that bit the tab tests twice.
        int64_t bw2 = svW->_sbW();
        int64_t bx  = 10 + (240 - bw2 - 2);          // widget x + sbX
        // Thumb (near the top): raised — light left, dark right.
        ok(v2(bx, 40)         == 0xffffff, "thumb: outer left is the highlight (raised)");
        ok(v2(bx + bw2 - 1, 40) == 0x0a0a0a, "thumb: outer right is the dark tone");
        // Trough (below the thumb): the same edges inverted.
        ok(v2(bx, 130)         == 0x0a0a0a, "trough: outer left is dark (sunken)");
        ok(v2(bx + bw2 - 1, 130) == 0xffffff, "trough: outer right is the highlight");
        ok(v2(bx + bw2/2, 130) == 0x808080, "trough interior matches the Toggle well colour");
    }

    // ── 23. scrollbar thickness is theme-driven ─────────────────────────
    // _sb_w was a magic 6 with a setter but no theme key — the same shape as
    // the tab gap. A scrollbar trough IS a track, so this reuses the existing
    // trackThickness rather than adding a scrollbar-only key; Slider and
    // ScrollView are separate roles, so their values stay independent.
    printf("\n[23] scrollbar thickness\n");
    {
        auto mkSV = []{
            auto sv = ::std::make_shared<ScrollView>();
            auto in = ::std::make_shared<VerticalList>();
            for (int i = 0; i < 12; ++i) {
                auto l = ::std::make_shared<Label>(); l->setText("row"); in->addKid(l);
            }
            sv->setChild(in); sv->setContentHeight(400); return sv;
        };
        reg.loadFromString(R"({"sbFat":{"backgroundColor":"#808080","accentColor":"#c0c0c0",
            "trackThickness":16},"sbNone":{"backgroundColor":"#808080","accentColor":"#c0c0c0"}})");
        auto fat = mkSV();  fat->applyRole("sbFat");
        auto def = mkSV();  def->applyRole("sbNone");
        auto pin = mkSV();  pin->applyRole("sbFat"); pin->setScrollbarWidth(9);
        ok(fat->_sbW() == 16, "trackThickness drives the scrollbar width");
        ok(def->_sbW() == 6,  "a theme that omits it keeps the 6px default");
        ok(pin->_sbW() == 9,  "an explicit setScrollbarWidth outranks the theme");

        // Render and hit-test must agree, or the bar draws one size and
        // responds to clicks at another.
        auto winI = Window::create("tI", 260, 160);
        auto rend = mkSV(); rend->applyRole("sbFat");
        winI->addChild(rend, 10, 10, 240, 140);
        UIQueue::instance().drain();
        winI->renderToBitmap();
        int64_t painted = 0;
        for (int64_t x = 0; x < 240; ++x) {
            uint32_t v = winI->pixelAt(10 + x, 140) & 0x00FFFFFF;
            if (v == 0x808080 || v == 0x0a0a0a || v == 0xffffff || v == 0xdfdfdf) ++painted;
        }
        ok(painted == 16, "rendered bar is as wide as _sbW() reports");
    }

    // ── 24. uiDefaults() is a BASELINE, never an override ────────────────
    // The whole risk of centralising defaults is that they might start
    // competing with themes. Structurally they cannot: _applyComponentStyle
    // resets to the baseline and THEN applies the role. This pins that down.
    printf("\n[24] defaults never override a theme\n");
    {
        // A theme that declares a property must win over the default.
        reg.loadFromString(R"({"ovr":{"backgroundColor":"#123456","textColor":"#abcdef",
                                     "fontSize":22,"padding":3}})");
        auto b1 = ::std::make_shared<Button>(); b1->applyRole("ovr");
        ok(b1->style.backgroundColor == "#123456", "theme beats the default background");
        ok(b1->style.textColor       == "#abcdef", "theme beats the default text colour");
        ok(b1->style.fontSize        == 22,        "theme beats the default font size");
        ok(b1->style.padding         == 3,         "theme beats the default padding");

        // A property the theme does NOT declare falls back to uiDefaults(),
        // not to a stray literal.
        ok(b1->style.hoverColor  == uiDefaults().defaultHover,  "undeclared property uses the default");
        ok(b1->style.accentColor == uiDefaults().defaultAccent, "undeclared accent uses the default");

        // Mutating the defaults must not disturb a themed property.
        ::std::string savedHover = uiDefaults().defaultHover;
        uiDefaults().defaultHover = "#ff00ff";
        auto b2 = ::std::make_shared<Button>(); b2->applyRole("ovr");
        ok(b2->style.backgroundColor == "#123456", "theme still wins after defaults change");
        ok(b2->style.hoverColor      == "#ff00ff", "the new default reaches undeclared props");
        uiDefaults().defaultHover = savedHover;

        // And the presets share the one palette now.
        Style r = Style::raised();
        ok(r.backgroundColor == uiDefaults().raised, "raised() derives from uiDefaults");
        ok(Style::flat().accentColor == uiDefaults().defaultAccent, "flat() derives from uiDefaults");
    }

    // ── 25. a gradient theme must not fill the ProgressBar track ────────
    // drawSurface learned to render topColor/bottomColor, which is right for
    // every widget EXCEPT ProgressBar: there those keys describe the fill, so
    // gradienting the track made every bar look 100% full. Section 7 missed
    // this because its synthetic theme sets no gradient.
    printf("\n[25] gradient theme leaves the ProgressBar track empty\n");
    {
        auto winG = Window::create("t25", 200, 60);
        reg.loadFromString(R"({"ProgressBar":{"backgroundColor":"#000000",
            "topColor":"#00ff00","bottomColor":"#00ff00","accentColor":"#00ff00",
            "borderRadius":0,"borderColor":"","borderWidth":0}})");
        auto pbg = ::std::make_shared<ProgressBar>();
        pbg->applyRole("ProgressBar");
        pbg->setShowLabel(false);
        pbg->_value = 0.25;
        winG->addChild(pbg, 0, 0, 200, 20);
        winG->renderToBitmap();
        uint32_t inside  = winG->pixelAt(20,  10) & 0x00FFFFFF;
        uint32_t outside = winG->pixelAt(180, 10) & 0x00FFFFFF;
        ok(inside  == 0x00FF00, "fill is painted inside the 25% span");
        ok(outside != 0x00FF00, "track past fillW is NOT painted with the fill gradient");
    }
    // ── 26. wellColor shorthand: one colour flat, two a vertical ramp ───
    // A shorthand that is not registered in kExpand parses cleanly and lands
    // nowhere, so assert the EXPANDED fields actually arrive, not just that
    // the theme loaded.
    printf("\n[26] wellColor one-or-two colour shorthand\n");
    {
        reg.loadFromString(R"({"Checkbox":{"wellColor":"#525252 #373737"}})");
        auto cs2 = reg.styleFor("Checkbox");
        ok(cs2.isSet("wellColorTop"),           "two-colour form registers wellColorTop in kExpand");
        ok(cs2.isSet("wellColorBottom"),        "two-colour form registers wellColorBottom");
        ok(cs2.wellColorTop    == "#525252",    "first colour becomes the top stop");
        ok(cs2.wellColorBottom == "#373737",    "second colour becomes the bottom stop");
        ok(cs2.wellColor       == "#525252",    "wellColor keeps the first as representative");

        reg.loadFromString(R"({"Checkbox":{"wellColor":"#444444"}})");
        auto cs1 = reg.styleFor("Checkbox");
        ok(cs1.wellColor       == "#444444",    "one-colour form fills wellColor");
        ok(cs1.wellColorBottom.empty(),         "one-colour form leaves the pair empty (flat)");

        // pixels: the unchecked box must ramp, and must not match the row
        auto winW = Window::create("t26", 300, 40);
        reg.loadFromString(R"({"Checkbox":{"backgroundColor":"#a9a9a9",
            "wellColor":"#ffffff #000000","borderColor":"#272727",
            "borderWidth":1,"borderRadius":3}})");
        auto cbw = ::std::make_shared<Checkbox>();
        cbw->applyRole("Checkbox");
        cbw->_checked = false;
        winW->addChild(cbw, 0, 0, 300, 36);
        winW->renderToBitmap();
        uint32_t wt = winW->pixelAt(14, 13) & 0x00FFFFFF;
        uint32_t wb = winW->pixelAt(14, 23) & 0x00FFFFFF;
        ok(wt != wb,        "unchecked well renders a vertical ramp, not a flat fill");
        ok(wt > wb,         "the ramp runs light at the top, dark at the bottom");
    }
    // ── 27. window chrome is themed, and resets between themes ──────────
    // ContextMenu/Tooltip are not UIElements, so _reapplyRoles cannot reach
    // them; Window applies their roles directly. Two failure modes to
    // guard: the role never arriving (the old 7-literal navy menu), and a
    // theme that OMITS the role inheriting the previous theme's chrome.
    printf("\n[27] window chrome takes its colours from the theme\n");
    {
        ThemeRegistry::clearStyles();
        reg.loadFromString(R"({"ContextMenu":{"backgroundColor":"#112233",
            "textColor":"#ddeeff","hoverColor":"#445566","borderColor":"#0a0a0a"}})");
        auto wc = Window::create("t27a", 200, 100);
        ok(wc->_ctx_menu.style.backgroundColor == "#112233", "ContextMenu role reaches the widget");
        ok(wc->_ctx_menu.style.textColor       == "#ddeeff", "role text colour reaches it");
        ok(wc->_ctx_menu.style.hoverColor      == "#445566", "role hover colour reaches it");
        ok(wc->_ctx_menu.style.backgroundColor != "#1e2535", "the old navy literal is gone");

        // A theme with NO ContextMenu role must fall back to the built-in
        // default, not keep the previous theme's menu.
        ThemeRegistry::clearStyles();
        reg.loadFromString(R"({"Label":{"textColor":"#ffffff"}})");
        auto wd = Window::create("t27b", 200, 100);
        ok(wd->_ctx_menu.style.backgroundColor == ContextMenu::defaultStyle().backgroundColor,
           "a theme without the role resets chrome to its default");
        ok(wd->_ctx_menu.style.backgroundColor != "#112233",
           "chrome does NOT inherit the outgoing theme");
    }



    printf("\n%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
