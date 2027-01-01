// test_ui_font_20261216.cpp — text is drawn in the font the theme names, and a
// proportional font is measured from the font.
//
// What was wrong: every widget passed "" for the font, so the built-in list — monospace
// first — drew everything whatever the theme said; and every width (alignment, wrapping,
// the caret) was reckoned at 0.6 em a character, which is not quite any font's advance.
//
// Needs DejaVu Sans and DejaVu Sans Mono (check_deps: fonts-dejavu-core); the cases that
// need a file that is missing are skipped.

#include <catch2/catch_all.hpp>
// The HEADLESS variant's header, not yeet_graphics_ui_widgets.h on its own. The gate links
// a test with exactly the modules whose main or variant header it includes; widgets.h is
// neither, so this file was built with no UI library and no Blend2D on its link line, and
// every bl_* symbol came up undefined. (That was the "Blend2D link failure" reported for
// this file — it was never a second libblend2d.)
#include "yeet_graphics_ui_headless.h"
#include <string>
#include <unistd.h>
#include <vector>

using namespace ::Yeet::Graphics::UI;
using namespace ::Yeet::Graphics::Theme;

namespace {
const char* SANS = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
const char* MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf";
bool have(const char* p) { return ::access(p, R_OK) == 0; }
const std::string LINE = "At the wedding at Cana (John 2:1-11), Jesus turned water into wine.";
// the estimate every width used to be
int64_t estimate(const std::string& s, double size) { return (int64_t)((double)s.size() * size * 0.60 + 0.5); }
// how many pixels of an image are not its background
int64_t inked(BLImage& img) {
    BLImageData d; img.get_data(&d);
    int64_t n = 0;
    for (int y = 0; y < d.size.h; ++y) {
        const uint32_t* row = (const uint32_t*)((const uint8_t*)d.pixel_data + (intptr_t)y * d.stride);
        for (int x = 0; x < d.size.w; ++x) if ((row[x] & 0x00FFFFFF) != 0) ++n;
    }
    return n;
}
// the rightmost inked column
int64_t ink_right(BLImage& img) {
    BLImageData d; img.get_data(&d);
    int64_t right = -1;
    for (int y = 0; y < d.size.h; ++y) {
        const uint32_t* row = (const uint32_t*)((const uint8_t*)d.pixel_data + (intptr_t)y * d.stride);
        for (int x = 0; x < d.size.w; ++x) if ((row[x] & 0x00FFFFFF) != 0 && x > right) right = x;
    }
    return right;
}
struct Canvas {
    BLImage img; BLContext bl; std::shared_ptr<RenderContext> ctx;
    Canvas(int w, int h) : img(w, h, BL_FORMAT_PRGB32), bl(img) { bl.clear_all(); ctx = std::make_shared<RenderContext>(&bl, 0.0, 0.0); }
    BLImage& done() { bl.end(); return img; }
};
struct ResetFont { ~ResetFont() { ThemeRegistry::clearStyles(); } };
}  // namespace

// this case used to be "a fixed-pitch font measures exactly as it always did"
// and required measureText to equal the 0.60 em estimate for DejaVu Sans Mono. That was the
// caret-drift bug kept on purpose: the face advances 1233/2048 = 0.602 em, not 0.60, so a
// caret placed from the estimate falls a pixel behind the glyphs every ~35 characters
// (3 px by the end of LINE at 23 px). A fixed-pitch face is measured from the font like any
// other; test_ui_caret.cpp holds the measure to what Blend2D itself shapes.
TEST_CASE("UI font: a fixed-pitch font is measured from the font too", "[ui][font]") {
    if (!have(MONO)) SKIP("DejaVu Sans Mono is not installed");
    ResetFont r;
    BLFontFace face; REQUIRE(face.create_from_file(MONO) == BL_SUCCESS);
    for (double size : {11.0, 14.0, 16.0, 23.0}) {
        BLFont font; REQUIRE(font.create_from_face(face, (float)size) == BL_SUCCESS);
        BLGlyphBuffer gb; gb.set_utf8_text(LINE.data(), LINE.size()); REQUIRE(font.shape(gb) == BL_SUCCESS);
        BLTextMetrics tm; REQUIRE(font.get_text_metrics(gb, tm) == BL_SUCCESS);
        const int64_t shaped = (int64_t)(tm.advance.x + 0.5);                  // where the glyphs really end
        CHECK(RenderContext::measureText(LINE, size, MONO) == shaped);
        CHECK(RenderContext::measureText(LINE, size, MONO) >= estimate(LINE, size));   // the estimate ran short ...
        CHECK(RenderContext::measureText(LINE, size, MONO) <= estimate(LINE, size) + 4);   // ... by a few pixels a line
        // measuredOr gives the measure whenever there is one; the estimate is for when there is not
        CHECK(RenderContext::measuredOr(LINE, size, 4242, MONO) == shaped);
        CHECK(RenderContext::measuredOr("", size, 4242, MONO) == 4242);
        // it is still fixed-pitch: every character advances the same
        CHECK(RenderContext::measureText("iiii", size, MONO) == RenderContext::measureText("MMMM", size, MONO));
    }
    CHECK(RenderContext::measureText(LINE, 23.0, MONO) > estimate(LINE, 23.0));        // the drift, where it shows
    std::vector<int64_t> off;
    Canvas c(10, 10);
    c.ctx->textOffsets("ab\xC3\xA9", 10.0, off, MONO);            // a, b, é (two bytes)
    REQUIRE(off.size() == 5);
    // a position inside a character is the character's start, as for a proportional font below
    CHECK(off[0] == 0); CHECK(off[1] == 6); CHECK(off[2] == 12); CHECK(off[3] == 12); CHECK(off[4] == 18);
    // 61 characters in 180 px at 10 px: three lines, as the old column wrap gave
    CHECK(RenderContext::wrappedLineCount(std::string(61, 'x'), 180, 10.0, 400, MONO) == 3);
}

TEST_CASE("UI font: a proportional font is measured from the font", "[ui][font]") {
    if (!have(SANS)) SKIP("DejaVu Sans is not installed");
    ResetFont r;
    const double size = 16.0;
    int64_t w = RenderContext::measureText(LINE, size, SANS);
    CHECK(w > 0);
    CHECK(w < estimate(LINE, size));                               // narrower than a monospace line
    CHECK(RenderContext::measureText("iiii", size, SANS) < RenderContext::measureText("MMMM", size, SANS));
    CHECK(RenderContext::measureText(LINE, 32.0, SANS) >= 2 * w - 2);          // scales with the size
    CHECK(RenderContext::measureText(LINE, 32.0, SANS) <= 2 * w + 2);
    CHECK(RenderContext::measureText("", size, SANS) == 0);
    // the measure is where the ink ends: right-aligned text ends at its x, left-aligned
    // text ends at x + width (within a side bearing)
    Canvas a(800, 40); a.ctx->drawText(LINE, 10, 28, size, "#ffffff", SANS);
    int64_t right = ink_right(a.done());
    CHECK(right <= 10 + w + 1);
    CHECK(right >= 10 + w - 4);
    Canvas b(800, 40); b.ctx->drawText(LINE, 700, 28, size, "#ffffff", SANS, 2);
    right = ink_right(b.done());
    CHECK(right <= 700 + 1);
    CHECK(right >= 700 - 4);
}

TEST_CASE("UI font: caret offsets follow the glyphs of a proportional font", "[ui][font]") {
    if (!have(SANS)) SKIP("DejaVu Sans is not installed");
    ResetFont r;
    Canvas c(10, 10);
    const std::string s = "Wavy \xC3\xA9t\xC3\xA9: i l M W To AV";
    std::vector<int64_t> off;
    c.ctx->textOffsets(s, 18.0, off, SANS);
    REQUIRE(off.size() == s.size() + 1);
    CHECK(off[0] == 0);
    for (size_t i = 0; i < s.size(); ++i) CHECK(off[i + 1] >= off[i]);          // never backwards
    CHECK(off[s.size()] == c.ctx->textWidth(s, 18.0, SANS));                    // the end is the width
    // a position inside a character is the character's start: é is bytes 5 and 6
    CHECK(off[6] == off[5]);
    CHECK(off[7] > off[5]);
    // 'i' is narrower than 'M': not one cell each
    size_t i_at = s.find(" i ") + 1, m_at = s.find(" M ") + 1;
    CHECK(off[i_at + 1] - off[i_at] < off[m_at + 1] - off[m_at]);
    // empty text: one offset, 0
    c.ctx->textOffsets("", 18.0, off, SANS);
    REQUIRE(off.size() == 1); CHECK(off[0] == 0);
}

TEST_CASE("UI font: wrapping a proportional font fills the width and never passes it", "[ui][font]") {
    if (!have(SANS) || !have(MONO)) SKIP("the DejaVu fonts are not installed");
    ResetFont r;
    const std::string text = LINE + " When the hosts ran out, Mary told him of it, and he had the servants fill six stone jars with water.\nA second paragraph.";
    const int64_t maxW = 300; const double size = 14.0;
    Canvas c(400, 400);
    int64_t drawn = c.ctx->drawTextWrapped(text, 0, 20, maxW, 18, size, "#ffffff", 400, SANS);
    CHECK(drawn == RenderContext::wrappedLineCount(text, maxW, size, 400, SANS));     // the two agree
    CHECK(drawn < RenderContext::wrappedLineCount(text, maxW, size, 400, MONO));      // fewer lines than monospace
    int64_t right = ink_right(c.done());
    CHECK(right < maxW);                                           // nothing past the width
    CHECK(right > maxW - 80);                                      // and the width is used
    // a word longer than the line is broken, not lost; a newline always breaks
    CHECK(RenderContext::wrappedLineCount(std::string(400, 'W'), 100, size, 400, SANS) > 4);
    CHECK(RenderContext::wrappedLineCount("a\nb\nc", 1000, size, 400, SANS) == 3);
    CHECK(RenderContext::wrappedLineCount("", 100, size, 400, SANS) == 0);
    CHECK(RenderContext::wrappedLineCount("x", 0, size, 400, SANS) == 1);             // no width: one line, no loop
    CHECK(RenderContext::wrappedLineCount(std::string(50, ' '), 20, size, 400, SANS) >= 1);
}

TEST_CASE("UI font: the theme's default font is what text with no font of its own uses", "[ui][font]") {
    if (!have(SANS)) SKIP("DejaVu Sans is not installed");
    ResetFont r;
    const double size = 16.0;
    const int64_t builtin = RenderContext::measureText(LINE, size);
    ThemeRegistry::instance().loadFromString(std::string("{ \"defaultFont\": \"") + SANS + "\", \"label\": { \"fontSize\": 16 } }");
    const int64_t themed = RenderContext::measureText(LINE, size);
    CHECK(themed == RenderContext::measureText(LINE, size, SANS));
    CHECK(themed != builtin);
    // bold comes from the sibling file, and is wider
    CHECK(RenderContext::measureText(LINE, size, "", 700) > themed);
    // a widget draws with it: the same Label is narrower than under the built-in font
    auto draw = [&]() {
        Canvas c(800, 40);
        auto lab = std::make_shared<Label>(); lab->_text = LINE; lab->_frame_w = 800; lab->_frame_h = 40; lab->applyRole("label");
        lab->style.backgroundColor = "#000000"; lab->style.textColor = "#ffffff";
        lab->render(c.ctx);
        return ink_right(c.done());
    };
    const int64_t with_theme_font = draw();
    ThemeRegistry::instance().loadFromString(R"({ "label": { "fontSize": 16 } })");
    CHECK(RenderContext::measureText(LINE, size) == builtin);      // a theme without it: back to the built-in
    const int64_t with_builtin = draw();
    CHECK(with_theme_font > 0);
    CHECK(with_theme_font < with_builtin - 40);
}

TEST_CASE("UI font: a role's fontPath reaches the widget", "[ui][font]") {
    if (!have(SANS)) SKIP("DejaVu Sans is not installed");
    ResetFont r;
    ThemeRegistry::instance().loadFromString(std::string("{ \"plain\": { \"fontSize\": 16 }, \"fancy\": { \"fontSize\": 16, \"fontPath\": \"") + SANS + "\" } }");
    auto right_of = [&](const char* role) {
        Canvas c(800, 40);
        auto lab = std::make_shared<Label>(); lab->_text = LINE; lab->_frame_w = 800; lab->_frame_h = 40; lab->applyRole(role);
        lab->style.backgroundColor = "#000000"; lab->style.textColor = "#ffffff";
        lab->render(c.ctx);
        return ink_right(c.done());
    };
    CHECK(right_of("fancy") < right_of("plain") - 40);             // was equal: fontPath was parsed and dropped
}

TEST_CASE("UI font: a font file that will not load falls back; the text is still drawn", "[ui][font]") {
    ResetFont r;
    Canvas c(400, 40);
    c.ctx->drawText("still here", 10, 28, 16.0, "#ffffff", "/no/such/font/Nope.ttf");
    CHECK(inked(c.done()) > 0);                                    // was 0: nothing was drawn
    CHECK(RenderContext::measureText("still here", 16.0, "/no/such/font/Nope.ttf") > 0);
    ThemeRegistry::setDefaultFont("/no/such/font/Nope.ttf");
    Canvas d(400, 40);
    d.ctx->drawText("still here", 10, 28, 16.0, "#ffffff");
    CHECK(inked(d.done()) > 0);
}
