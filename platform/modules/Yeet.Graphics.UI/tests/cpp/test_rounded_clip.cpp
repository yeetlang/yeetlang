// test_rounded_clip.cpp — does RenderContext::RoundedClip actually crop?
//
// The scope composites through an offscreen buffer because Blend2D has no
// path clipping (clip_to_rect is the whole API). That is enough machinery to
// be wrong in ways a compile cannot catch: wrong origin, wrong comp op,
// buffer never blitted back. This reads pixels.
//
// Own ok() harness, matching test_theme_cascade — Catch2 is not present and
// blocks cmake configure for the whole test dir.
#include <blend2d/blend2d.h>
#include <cstdio>
#include <string>

#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_headless.h"   // headless backend: runs under ctest with no display, and links Blend2D

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::ControlBus;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Graphics::Theme;
using namespace ::Yeet::Foundation::Timer;
using namespace ::Yeet::Graphics::UI;

static int passed = 0, failed = 0;
static void ok(bool cond, const std::string& what) {
    if (cond) { passed++; printf("  ok    %s\n", what.c_str()); }
    else      { failed++; printf("  FAIL  %s\n", what.c_str()); }
}

static uint32_t px(BLImage& img, int x, int y) {
    BLImageData d;
    img.get_data(&d);
    return ((uint32_t*)((uint8_t*)d.pixel_data + (intptr_t)y * d.stride))[x];
}
static uint32_t alpha(uint32_t p) { return (p >> 24) & 0xFF; }

int main() {
    printf("RoundedClip\n");

    const int W = 200, H = 120, R = 20;
    BLImage canvas(W, H, BL_FORMAT_PRGB32);
    BLContext bl(canvas);
    bl.clear_all();

    {
        RenderContext rc(&bl, 0, 0);
        // A child that fills the WHOLE region, square, in ignorance of R.
        RenderContext::RoundedClip clip(rc, 0, 0, W, H, R);
        ok(clip.active(), "scope activates for radius > 0");
        rc.fillRect(0, 0, W, H, std::string("#ff0000"));
    }
    bl.end();

    // Corners must be cropped away; centre and edge midpoints must survive.
    ok(alpha(px(canvas, 0, 0))       == 0,   "top-left corner cropped");
    ok(alpha(px(canvas, W - 1, 0))   == 0,   "top-right corner cropped");
    ok(alpha(px(canvas, 0, H - 1))   == 0,   "bottom-left corner cropped");
    ok(alpha(px(canvas, W - 1, H-1)) == 0,   "bottom-right corner cropped");
    ok(alpha(px(canvas, W / 2, H/2)) == 255, "centre survives");
    ok(alpha(px(canvas, W / 2, 0))   == 255, "top edge midpoint survives");
    ok(alpha(px(canvas, 0, H / 2))   == 255, "left edge midpoint survives");
    // Colour must come through unchanged, not darkened by the composite.
    ok((px(canvas, W/2, H/2) & 0x00FFFFFF) == 0x00FF0000, "fill colour preserved");

    // Radius 0 must be a pass-through that allocates nothing and crops nothing.
    BLImage c2(W, H, BL_FORMAT_PRGB32);
    BLContext bl2(c2);
    bl2.clear_all();
    {
        RenderContext rc2(&bl2, 0, 0);
        RenderContext::RoundedClip clip0(rc2, 0, 0, W, H, 0);
        ok(!clip0.active(), "radius 0 is inactive (no buffer allocated)");
        rc2.fillRect(0, 0, W, H, std::string("#00ff00"));
    }
    bl2.end();
    ok(alpha(px(c2, 0, 0)) == 255, "radius 0 leaves corners intact");

    // Offset origin: the buffer must land where the element is, not at 0,0.
    BLImage c3(W, H, BL_FORMAT_PRGB32);
    BLContext bl3(c3);
    bl3.clear_all();
    {
        RenderContext rc3(&bl3, 0, 0);
        RenderContext::RoundedClip clip3(rc3, 40, 30, 100, 60, 15);
        rc3.fillRect(40, 30, 100, 60, std::string("#0000ff"));
    }
    bl3.end();
    ok(alpha(px(c3, 90, 60)) == 255, "offset region composited in place");
    ok(alpha(px(c3, 40, 30)) == 0,   "offset region corner cropped");
    ok(alpha(px(c3, 5, 5))   == 0,   "nothing painted outside the region");

    // ── Shorthand expansion contract ─────────────────────────────────────
    // kExpand records the CANONICAL fields a shorthand touches, never the
    // shorthand itself. Reading code that asks isSet("borderRadius") gets a
    // permanent false and silently falls back -- which is exactly how the
    // dialog stayed square while its theme said 6. Pin the contract here so
    // the next widget to read a shorthand does not rediscover it.
    printf("\nShorthand expansion\n");
    ThemeRegistry::instance().loadFromString(
        "{\"probe\": {\"borderRadius\": 6, \"padding\": 9, \"wellColor\": \"#123456\"}}");
    ComponentStyle p = ThemeRegistry::instance().styleFor("probe");

    ok(!p.isSet("borderRadius"),   "isSet(borderRadius) is FALSE - shorthand is not recorded");
    ok(p.isSet("borderRadiusTL"),  "isSet(borderRadiusTL) is true - canonical field is");
    ok(p.borderRadiusTL == 6,      "borderRadius shorthand reached all corners");
    ok(p.borderRadiusBR == 6,      "  ...including bottom-right");
    ok(!p.isSet("padding"),        "isSet(padding) is FALSE - same rule");
    ok(p.isSet("paddingTop"),      "isSet(paddingTop) is true");
    // wellColor lists ITSELF in kExpand, so unlike the others it stays askable
    // under its own name. The rule is per-entry, not global.
    ok(p.isSet("wellColor"),       "wellColor lists itself, so it IS askable by name");

    // ── Canvas-absolute coordinates survive the redirect ─────────────────
    // Inside the scope the RenderContext is buffer-space. Anything that must
    // stay canvas-absolute -- _abs_x/_abs_y, which the modal scrim and nested
    // hit-testing read -- has to come from saved_ox()/saved_oy(). If it comes
    // from the live _ox/_oy instead, a modal draws in the wrong place and its
    // buttons stop lining up with their hit rects, silently.
    printf("\nCoordinate contract\n");
    BLImage c4(W, H, BL_FORMAT_PRGB32);
    BLContext bl4(c4);
    {
        RenderContext rc4(&bl4, 70, 50, 0, 0, 400, 400);
        double before_ox = rc4._ox, before_cx1 = rc4._cx1;
        {
            RenderContext::RoundedClip clip4(rc4, 10, 10, 80, 40, 8);
            ok(clip4.saved_ox() == 70,  "saved_ox reports the pre-scope origin");
            ok(clip4.saved_oy() == 50,  "saved_oy reports the pre-scope origin");
            ok(rc4._ox == -10,          "live _ox is buffer-space inside the scope");
            // Canvas clip bounds must shift with the origin, or children get
            // tested against a rectangle from the other coordinate system.
            ok(rc4._cx1 == 400 - (10 + 70), "clip bounds translated into buffer space");
        }
        ok(rc4._ox  == before_ox,  "origin restored on scope exit");
        ok(rc4._cx1 == before_cx1, "clip bounds restored on scope exit");
    }
    bl4.end();

    // ── Missing roles return DEFAULTS, not blanks ────────────────────────
    // styleFor() on a role a theme does not define returns a default-
    // constructed ComponentStyle, and most colour fields have NON-EMPTY
    // defaults. So `role.backgroundColor.empty() ? fallback : role.value`
    // never takes the fallback, and every theme lacking the optional role
    // silently gets the hardcoded default instead of its own colour. That is
    // how eight of nine themes ended up with a slate-grey file dialog body.
    // isSet() is the only reliable question.
    printf("\nMissing-role defaults\n");
    ThemeRegistry::instance().loadFromString("{\"panel\": {\"backgroundColor\": \"#0d1425\"}}");
    ComponentStyle absent = ThemeRegistry::instance().styleFor("noSuchRole");

    ok(!absent.backgroundColor.empty(), "absent role's backgroundColor is NON-empty (a default)");
    ok(!absent.accentColor.empty(),     "absent role's accentColor is NON-empty (a default)");
    ok(!absent.textColor.empty(),       "absent role's textColor is NON-empty (a default)");
    ok(!absent.isSet("backgroundColor"), "...but isSet says it was never set");
    ok(!absent.isSet("accentColor"),     "...same for accentColor");
    // borderColor's default IS empty, so emptiness happens to work there --
    // which is precisely why the bug is easy to miss when spot-checking.
    ok(absent.borderColor.empty(),      "borderColor defaults empty (so emptiness works by luck)");
    ComponentStyle present = ThemeRegistry::instance().styleFor("panel");
    ok(present.isSet("backgroundColor"), "a role that DOES define it reports isSet");

    // ── Themes REPLACE, they do not merge ────────────────────────────────
    // loadFromString cleared _tokens but not _styles, so a role the incoming
    // theme did not define kept the outgoing theme's values. Switching
    // blendy -> warm left the file dialog with blendy's grey body. Invisible
    // for as long as every theme defined the same role set, and fatal to the
    // whole optional-role design: "absent role -> use the fallback" is wrong
    // if an absent role still holds the last theme's values.
    //
    // The cascade suite covers chrome reset (_applyThemeToChrome explicitly
    // restores defaultStyle()), but roles read live via styleFor() bypass that
    // entirely, which is why this needs its own check.
    printf("\nTheme replacement\n");
    ThemeRegistry::instance().loadFromString(
        "{\"panel\":{\"backgroundColor\":\"#111111\"},"
        " \"onlyInA\":{\"backgroundColor\":\"#aaaaaa\"}}");
    ok(ThemeRegistry::instance().styleFor("onlyInA").isSet("backgroundColor"),
       "role present while its theme is loaded");
    ThemeRegistry::instance().loadFromString("{\"panel\":{\"backgroundColor\":\"#222222\"}}");
    ok(!ThemeRegistry::instance().styleFor("onlyInA").isSet("backgroundColor"),
       "role GONE after switching to a theme that omits it");
    ok(ThemeRegistry::instance().styleFor("panel").backgroundColor == "#222222",
       "role the new theme DOES define is updated");

    printf("\n  passed=%d failed=%d\n", passed, failed);
    printf("##YEETTEST passed=%d failed=%d skipped=0 title=\"RoundedClip + theme key semantics\"\n",
           passed, failed);
    return failed ? 1 : 0;
}
