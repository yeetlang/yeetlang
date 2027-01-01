// test_expander.cpp — does Expander actually collapse, and does the header
// actually get found?
//
// WHY THIS EXISTS
//
// Expander is a UIContainerBase whose header is _kids[0], a real UIControl.
// That arrangement is what buys hover/click/focus routing with no new
// dispatch branches in ui.h, and every one of its load-bearing properties
// fails SILENTLY into plausible-looking output if it breaks:
//
//   * a collapsed child that is merely zero-height still renders, still
//     hit-tests, and still takes Tab focus -- and looks fine in a screenshot
//     because it has no height;
//   * minHeight() that forgets the collapsed case makes the parent
//     VerticalList reserve the old space, so the section "collapses" into a
//     blank gap rather than closing up;
//   * addContent/clearContent that walk over _kids[0] delete the header, and
//     the section becomes permanently unopenable;
//   * a triangle drawn with the wrong winding is still a triangle.
//
// Own ok() harness, matching test_rounded_clip / test_theme_cascade — Catch2
// is not present and blocks cmake configure for the whole test dir.
#include <blend2d/blend2d.h>
#include <cstdio>
#include <string>
#include <vector>
#include <cstdlib>
#include <algorithm>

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

// A minimal leaf that reports a fixed height and paints itself solid, so
// "did the content render" is a single pixel read.
class Probe : public UIElement {
public:
    int64_t _h;
    std::string _color;
    explicit Probe(int64_t h, std::string c) : _h(h), _color(std::move(c)) {}
    int64_t minHeight() override { return _h; }
    void render(const std::shared_ptr<RenderContext>& ctx) override {
        ctx->fillRect(0, 0, _frame_w, _frame_h, _color);
    }
};

int main() {
    printf("Expander — structure\n");

    auto ex = std::make_shared<Expander>();
    ex->setTitle("Transform");

    ok(ex->_header != nullptr,            "constructor installs a header");
    ok(ex->_kids.size() == 1,             "header occupies _kids[0] and nothing else");
    ok(ex->_kids[0].elem == ex->_header,  "_kids[0] IS the header");
    ok(ex->_header->_owner == ex.get(),   "header back-pointer wired to its owner");
    ok(ex->title() == "Transform",        "setTitle reaches the header");
    ok(ex->isExpanded(),                  "starts expanded");

    // The header must be reachable as a UIControl: this is the whole reason
    // it is a child rather than something Expander paints. If this cast ever
    // fails, hover silently stops working and nothing else breaks.
    ok(dynamic_cast<UIControl*>(ex->_kids[0].elem.get())    != nullptr, "header is a UIControl (hover routing)");
    ok(dynamic_cast<UIClickable*>(ex->_kids[0].elem.get())  != nullptr, "header is a UIClickable (click routing)");
    // And Expander must remain a plain container, or the ui.h walks that
    // dispatch on UIContainerBase stop covering it.
    ok(dynamic_cast<UIContainerBase*>(ex.get()) != nullptr, "Expander is a UIContainerBase");

    printf("\nExpander — content is protected from the header\n");
    auto a = std::make_shared<Probe>(20, "#ff0000");
    auto b = std::make_shared<Probe>(30, "#00ff00");
    ex->addContent(a);
    ex->addContent(b);
    ok(ex->_kids.size() == 3,            "content appends after the header");
    ok(ex->_kids[0].elem == ex->_header, "header still at index 0 after adds");
    ex->clearContent();
    ok(ex->_kids.size() == 1,            "clearContent drops content");
    ok(ex->_kids[0].elem == ex->_header, "clearContent does NOT drop the header");

    printf("\nExpander — collapse arithmetic\n");
    ex->addContent(a);
    ex->addContent(b);
    int64_t hh = ex->_header->minHeight();
    int64_t openH = ex->minHeight();
    ok(openH == hh + 20 + 30, "expanded minHeight = header + both children");
    ex->setExpanded(false);
    ok(ex->minHeight() == hh, "collapsed minHeight = header alone");
    ok(!ex->isExpanded(),     "isExpanded reflects the collapse");

    // The three systems that gate on _visible. Zero height alone would leave
    // a collapsed TextInput reachable by Tab and by the mouse.
    ok(!a->_visible && !b->_visible, "collapse hides children (paint/hit-test/tab all gate on _visible)");
    ex->setExpanded(true);
    ok(a->_visible && b->_visible,   "expand restores them");
    ok(ex->minHeight() == openH,     "minHeight returns to the expanded value");

    // Content added while collapsed must not pop into view.
    ex->setExpanded(false);
    auto c = std::make_shared<Probe>(10, "#0000ff");
    ex->addContent(c);
    ok(!c->_visible, "content added while collapsed stays hidden");
    ex->setExpanded(true);
    ok(c->_visible,  "...and appears on expand");

    printf("\nExpander — toggle\n");
    bool before = ex->isExpanded();
    UIEvent ev; ev.type = UIEventType::Click;
    ex->_header->onClick(ev);
    ok(ex->isExpanded() == !before, "clicking the header toggles");
    ex->_header->onClick(ev);
    ok(ex->isExpanded() == before,  "clicking again toggles back");

    printf("\nExpander — layout geometry\n");
    ex->clearContent();
    ex->addContent(a);   // 20px
    ex->addContent(b);   // 30px
    ex->setExpanded(true);
    ex->_frame_w = 200; ex->_frame_h = ex->minHeight();
    ex->layout();
    ok(ex->_kids[0].y == 0 && ex->_kids[0].h == hh, "header laid out at the top, at its own height");
    ok(ex->_kids[0].w == 200,                       "header spans the full width");
    ok(ex->_kids[1].y == hh && ex->_kids[1].h == 20, "first child sits directly under the header");
    ok(ex->_kids[2].y == hh + 20 && ex->_kids[2].h == 30, "second child stacks under the first");

    ex->setExpanded(false);
    ex->_frame_h = ex->minHeight();
    ex->layout();
    ok(ex->_kids[1].h == 0 && ex->_kids[2].h == 0, "collapsed children get zero height too");

    printf("\nExpander — pixels\n");
    // Render expanded, then collapsed, into the same size canvas and compare
    // what actually reaches the framebuffer below the header.
    const int W = 200, H = 160;
    auto renderTo = [&](BLImage& img, bool expanded) {
        BLContext bl(img);
        bl.clear_all();
        ex->setExpanded(expanded);
        ex->_frame_w = W;
        ex->_frame_h = ex->minHeight();
        auto rc = std::make_shared<RenderContext>(&bl, 0, 0, 0, 0, W, H);
        ex->render(rc);
        bl.end();
    };

    BLImage openImg(W, H, BL_FORMAT_PRGB32);
    renderTo(openImg, true);
    // Child A is red, and sits in the band [hh, hh+20).
    int probeY = (int)hh + 10;
    ok(alpha(px(openImg, 100, probeY)) == 255,                 "expanded: content band is painted");
    ok((px(openImg, 100, probeY) & 0x00FFFFFF) == 0x00FF0000,  "expanded: it is the child's own colour");
    // Child B is green, in [hh+20, hh+50).
    ok((px(openImg, 100, (int)hh + 35) & 0x00FFFFFF) == 0x0000FF00, "expanded: second child painted below the first");
    // The header band itself must have painted something.
    ok(alpha(px(openImg, 100, (int)hh / 2)) == 255, "expanded: header band is painted");

    BLImage shutImg(W, H, BL_FORMAT_PRGB32);
    renderTo(shutImg, false);
    ok(alpha(px(shutImg, 100, probeY)) == 0,        "collapsed: content band is EMPTY");
    ok(alpha(px(shutImg, 100, (int)hh + 35)) == 0,  "collapsed: second child gone too");
    ok(alpha(px(shutImg, 100, (int)hh / 2)) == 255, "collapsed: header still painted");

    // ── The triangle actually changes direction ──────────────────────────
    // Inspect SHAPE, not hex values, and measure the triangle by COLOUR
    // rather than by alpha: the header fill is opaque everywhere, so an
    // alpha test matches the whole header and reports the same span for both
    // states. The first version of this check did exactly that, and combined
    // it with a `>=` comparison that equality satisfied -- so it passed
    // against a deliberately mutated renderer that always drew the triangle
    // pointing down. It measured nothing at all. Two lessons kept here:
    // ink is "far from the fill colour", and the comparisons are strict.
    //
    // The real discriminator is vertical SYMMETRY, not extent:
    //
    //     down-pointing            right-pointing
    //     #######   <- widest      ##
    //      #####                   ####
    //       ###                    #######  <- widest
    //        #                     ####
    //                              ##
    //
    // A down triangle narrows monotonically from its top row. A right
    // triangle is symmetric about mid-height and bulges there. Asserting the
    // bulge is what catches a stuck winding; asserting extent alone does not.
    const int64_t tsz = std::max(int64_t(6), (int64_t)(ex->_header->style.fontSize * 0.55));
    const int triTop = (int)(hh / 2 - tsz / 2);
    const int triMid = (int)(hh / 2);
    const int triBot = (int)(hh / 2 + tsz / 2 - 1);

    // Reference fill: sampled from the far right of the header, past the
    // triangle and past the end of the title text.
    auto inkRun = [&](BLImage& img, int y) {
        uint32_t ref = px(img, W - 10, (int)hh / 2);
        int first = -1, last = -1, count = 0;
        for (int x = 0; x < 24; ++x) {           // left gutter only; title starts after
            uint32_t p = px(img, x, y);
            int dr = std::abs((int)((p >> 16) & 0xFF) - (int)((ref >> 16) & 0xFF));
            int dg = std::abs((int)((p >>  8) & 0xFF) - (int)((ref >>  8) & 0xFF));
            int db = std::abs((int)( p        & 0xFF) - (int)( ref        & 0xFF));
            if (dr + dg + db > 60) { if (first < 0) first = x; last = x; ++count; }
        }
        (void)first; (void)last;
        return count;
    };
    auto widthAt = [&](BLImage& img, int y) { return inkRun(img, y); };

    // Dump the shape as a character map on failure -- a per-row pixel count
    // says "6 vs 4" and a character map says which way the thing points.
    auto dumpShape = [&](BLImage& img, const char* label) {
        printf("        %s:\n", label);
        uint32_t ref = px(img, W - 10, (int)hh / 2);
        for (int y = triTop; y <= triBot; ++y) {
            printf("          ");
            for (int x = 0; x < 20; ++x) {
                uint32_t p = px(img, x, y);
                int d = std::abs((int)((p >> 16) & 0xFF) - (int)((ref >> 16) & 0xFF))
                      + std::abs((int)((p >>  8) & 0xFF) - (int)((ref >>  8) & 0xFF))
                      + std::abs((int)( p        & 0xFF) - (int)( ref        & 0xFF));
                putchar(d > 150 ? '#' : (d > 60 ? '+' : '.'));
            }
            putchar('\n');
        }
    };

    int oTop = widthAt(openImg, triTop), oMid = widthAt(openImg, triMid), oBot = widthAt(openImg, triBot);
    int sTop = widthAt(shutImg, triTop), sMid = widthAt(shutImg, triMid), sBot = widthAt(shutImg, triBot);

    ok(oTop > 0 && sTop > 0, "triangle is drawn in both states");

    // Expanded: down-pointing. Widest at the top, narrowing all the way down.
    bool downOK = (oTop > oMid) && (oMid > oBot);
    ok(downOK, "expanded triangle narrows top-to-bottom (points DOWN)");
    if (!downOK) dumpShape(openImg, "expanded, expected widest-at-top");

    // Collapsed: right-pointing. Bulges at mid-height and is symmetric about
    // it. This is the assertion an always-down renderer fails: a down
    // triangle has sTop > sBot, never sMid > sTop.
    bool rightOK = (sMid > sTop) && (sMid > sBot) && (std::abs(sTop - sBot) <= 1);
    ok(rightOK, "collapsed triangle bulges at mid-height and is vertically symmetric (points RIGHT)");
    if (!rightOK) dumpShape(shutImg, "collapsed, expected widest-at-middle");

    // Cross-check on extent, now strict: at mid-height the right-pointing
    // apex reaches further right than the down-pointing body does.
    ok(sMid > oMid, "collapsed triangle is wider at mid-height than the expanded one");

    printf("\npassed=%d failed=%d\n", passed, failed);
    printf("##YEETTEST passed=%d failed=%d skipped=0 title=\"Expander collapse + header routing\"\n",
           passed, failed);
    return failed ? 1 : 0;
}
