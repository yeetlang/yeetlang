// test_ui_theme_font.cpp — a theme names the font the whole UI draws and measures its text
// in, and with none named the built-in monospaced default is used, as before.
//
// A theme can name it two ways, and they are the same thing underneath (Theme's default-
// font slot): a top-level "defaultFont" entry, or the `fontPath` of its `window` role.
// "defaultFont" wins when a theme has both. A role's own `fontPath` outranks either, for
// the widgets of that role. (test_ui_font_20261216.cpp and Theme's
// test_theme_font_20261216.cpp cover "defaultFont" and per-role fonts; this file covers
// the window role, how the two meet, and everything that is placed from a measure.)
//
// What makes that safe for a face that is not monospaced is that nothing guesses a width
// any more: the caret, centred and right-aligned text, wrapping, the tooltip, the menus and
// the badge are all placed from RenderContext::_measure, and _measure and drawText get
// their face from the same place (RenderContext::_face_for). These tests check each of
// those against what Blend2D shapes and against the pixels drawn, in the default face and
// in a proportional one (DejaVu Sans, skipped where it is not installed).

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_headless.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <unistd.h>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::UI;
using ::Yeet::Graphics::Theme::ThemeRegistry;

static const std::string SANS = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
static bool have_sans() { return ::access(SANS.c_str(), R_OK) == 0; }
static bool have_default_face() {
    BLFont f; return f.create_from_face(RenderContext::_face_for_path(""), 14.0f) == BL_SUCCESS;
}
static double shaped(BLFontFace& face, const std::string& s, double size) {
    if (s.empty()) return 0.0;
    BLFont font; REQUIRE(font.create_from_face(face, (float)size) == BL_SUCCESS);
    BLGlyphBuffer gb; REQUIRE(gb.set_utf8_text(s.data(), s.size()) == BL_SUCCESS);
    REQUIRE(font.shape(gb) == BL_SUCCESS);
    BLTextMetrics tm; REQUIRE(font.get_text_metrics(gb, tm) == BL_SUCCESS);
    return tm.advance.x;
}
// A theme that names `font` ("" for none). Every test ends on the default, so the order
// the cases run in does not matter.
struct ThemeFont {
    explicit ThemeFont(const std::string& font) {
        ThemeRegistry::instance().loadFromString(font.empty() ? std::string("{\"window\":{\"fontSize\":14}}")
                                                              : "{\"window\":{\"fontPath\":\"" + font + "\"}}");
    }
    ~ThemeFont() { ThemeRegistry::clearStyles(); }
};
// The columns [first, last] of row band [y0, y1) that hold anything but the row's own
// left-edge colour: the ink of whatever was drawn there. {-1,-1} when there is none.
static std::pair<int64_t, int64_t> ink(const std::shared_ptr<Window>& win, int64_t x0, int64_t x1, int64_t y0, int64_t y1) {
    int64_t lo = -1, hi = -1;
    for (int64_t y = y0; y < y1; ++y) {
        uint32_t bg = win->pixelAt(x0, y);
        for (int64_t x = x0; x < x1; ++x) if (win->pixelAt(x, y) != bg) { if (lo < 0 || x < lo) lo = x; if (x > hi) hi = x; }
    }
    return {lo, hi};
}

TEST_CASE("theme font: the window role's fontPath is the theme's font", "[ui][font]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"window\":{\"fontPath\":\"/fonts/Some.ttf\"},\"Label\":{\"fontPath\":\"/fonts/Other.ttf\"}}");
    REQUIRE(reg._fontPath == "/fonts/Some.ttf");                    // the window's, not another role's
    reg.loadFromString("{\"$tokens\":{\"face\":\"/fonts/Tok.ttf\"},\"window\":{\"fontPath\":\"$face\"}}");
    REQUIRE(reg._fontPath == "/fonts/Tok.ttf");                     // a token works as it does anywhere
    reg.loadFromString("{\"base\":{\"fontPath\":\"/fonts/Base.ttf\"},\"window\":{\"extends\":\"base\"}}");
    REQUIRE(reg._fontPath == "/fonts/Base.ttf");                    // and so does extends
    reg.loadFromString("{\"window\":{\"fontSize\":14}}");
    REQUIRE(reg._fontPath.empty());                                 // the next theme names none: none is left over
    reg.loadFromString("{\"window\":{\"fontPath\":\"/fonts/Some.ttf\"}}"); reg.clearOwnStyles();
    REQUIRE(reg._fontPath.empty());
    // strict loading knows the key
    REQUIRE(ThemeRegistry::problemsIn("{\"window\":{\"fontPath\":\"/fonts/Some.ttf\"}}").empty());
    // a font named without a folder is beside the theme file
    char dir[] = "/tmp/yeet_theme_font_XXXXXX"; REQUIRE(::mkdtemp(dir) != nullptr);
    std::string path = std::string(dir) + "/t.json";
    { FILE* f = ::fopen(path.c_str(), "w"); REQUIRE(f); ::fputs("{\"window\":{\"fontPath\":\"fonts/Mine.ttf\"}}", f); ::fclose(f); }
    reg.loadFromFile(path);
    REQUIRE(reg._fontPath == std::string(dir) + "/fonts/Mine.ttf");
    { FILE* f = ::fopen(path.c_str(), "w"); REQUIRE(f); ::fputs("{\"window\":{\"fontPath\":\"/abs/Mine.ttf\"}}", f); ::fclose(f); }
    reg.loadFromFile(path);
    REQUIRE(reg._fontPath == "/abs/Mine.ttf");
    ::unlink(path.c_str()); ::rmdir(dir);
    // the active registry's font is what the UI reads
    { ThemeFont t("/fonts/Some.ttf"); REQUIRE(ThemeRegistry::themeFontPath() == "/fonts/Some.ttf"); }
    REQUIRE(ThemeRegistry::themeFontPath().empty());
}

TEST_CASE("theme font: text is measured in the theme's font, and in the default without one", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    if (!have_sans()) SKIP("DejaVu Sans is not installed");
    BLFontFace sans; REQUIRE(sans.create_from_file(SANS.c_str()) == BL_SUCCESS);
    const int64_t def_i = RenderContext::_width("iiiiiiii", 14, "", 400), def_w = RenderContext::_width("WWWWWWWW", 14, "", 400);
    {
        ThemeFont t(SANS);
        for (const std::string& s : {std::string("iiiiiiii"), std::string("WWWWWWWW"), std::string("The quick brown fox"), std::string("caf\xc3\xa9 office")})
            REQUIRE(std::fabs(RenderContext::_measure(s, 14, "", 400, nullptr) - shaped(sans, s, 14)) < 0.01);
        REQUIRE(RenderContext::_width("iiiiiiii", 14, "", 400) < RenderContext::_width("WWWWWWWW", 14, "", 400));
        // a path given to the call still outranks the theme
        REQUIRE(RenderContext::_width("WWWWWWWW", 14, SANS, 400) == RenderContext::_width("WWWWWWWW", 14, "", 400));
    }
    // back on the default: the same numbers as before the theme was loaded
    REQUIRE(RenderContext::_width("iiiiiiii", 14, "", 400) == def_i);
    REQUIRE(RenderContext::_width("WWWWWWWW", 14, "", 400) == def_w);
}

TEST_CASE("theme font: a font that cannot be loaded falls back to the default, and text is still drawn", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    const int64_t def_w = RenderContext::_width("Hello there", 14, "", 400);
    ThemeFont t("/no/such/dir/NoSuchFont.ttf");
    REQUIRE(RenderContext::_width("Hello there", 14, "", 400) == def_w);
    REQUIRE(RenderContext::_width("Hello there", 14, "/also/not/a/font.ttf", 400) == def_w);
    auto win = Window::create("", 300, 40);
    auto l = std::make_shared<Label>(); l->setText("Hello there"); win->addChild(l, 0, 0, 300, 40);
    UIQueue::instance().drain(); win->run();
    auto in = ink(win, 0, 300, 0, 40);
    REQUIRE(in.first >= 0);                                         // was: nothing drawn at all
}

TEST_CASE("theme font: centred and right-aligned text is placed by its real width", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& font : {std::string(), SANS}) {
        if (!font.empty() && !have_sans()) continue;
        ThemeFont t(font);
        for (const std::string& s : {std::string("iiiiiiiiiiiiiiii"), std::string("WWWWWWWWWW"),
                                     std::string("\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"),   // 12 x é: 24 bytes
                                     std::string("Save changes")}) {
            INFO("font '" << font << "' text '" << s << "'");
            auto win = Window::create("", 600, 40);
            auto c = std::make_shared<Label>(); c->setText(s); c->setAlign(1); win->addChild(c, 0, 0, 600, 40);
            UIQueue::instance().drain(); win->run();
            auto in = ink(win, 0, 600, 0, 40);
            REQUIRE(in.first >= 0);
            // the ink is centred on the label (glyph side bearings are a pixel or two)
            REQUIRE(std::fabs((double)(in.first + in.second) / 2.0 - 300.0) <= 2.5);
            // and it is as wide as the text measures
            const int64_t w = RenderContext::_width(s, (double)c->style.fontSize, "", c->style.fontWeight);
            REQUIRE(std::llabs((in.second - in.first + 1) - w) <= 4);

            auto win2 = Window::create("", 600, 40);
            auto r = std::make_shared<Label>(); r->setText(s); r->setAlign(2); win2->addChild(r, 0, 0, 600, 40);
            UIQueue::instance().drain(); win2->run();
            auto in2 = ink(win2, 0, 600, 0, 40);
            REQUIRE(in2.first >= 0);
            const int64_t edge = 600 - r->style.padding;              // where the text is asked to end
            REQUIRE(in2.second <= edge);                              // never past it (was: clipped or far short)
            REQUIRE(edge - in2.second <= 4);
        }
    }
}

TEST_CASE("theme font: the caret follows a proportional font, and a change of theme re-measures", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    if (!have_sans()) SKIP("DejaVu Sans is not installed");
    BLFontFace sans; REQUIRE(sans.create_from_file(SANS.c_str()) == BL_SUCCESS);
    auto win = Window::create("", 900, 80);
    auto t = std::make_shared<TextInput>(); win->addChild(t, 0, 0, 900, 30);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 30, 900, 50);
    const std::string text = "Will it fit? An office of illicit WAVE files, 100% proportional.";
    t->setText(text); m->setText(text); UIQueue::instance().drain(); win->run(); t->setFocus(); win->run();
    const std::vector<int64_t> mono = t->_x_offsets;
    const std::vector<int64_t> mmono = m->_line_x_offsets[0];
    {
        ThemeFont th(SANS);
        t->_dirty = true; m->_dirty = true; win->run();
        REQUIRE(t->_x_offsets != mono);                               // the table was not left over from the old face
        REQUIRE(m->_line_x_offsets[0] != mmono);
        const double fs = (double)t->style.fontSize;
        REQUIRE(std::fabs((double)t->_x_offsets[text.size()] - shaped(sans, text, fs)) <= 0.5);
        // every boundary, against the glyphs (a kerned pair or a ligature moves one by a pixel or two)
        for (size_t i = 1; i <= text.size(); ++i) {
            REQUIRE(t->_x_offsets[i] > t->_x_offsets[i - 1]);
            REQUIRE(std::fabs((double)t->_x_offsets[i] - shaped(sans, text.substr(0, i), fs)) <= 3.0);
        }
        // a click on a boundary's x lands on that boundary
        int64_t pad = t->style.padding > 0 ? t->style.padding : 8;
        for (int64_t k : {int64_t(0), int64_t(5), int64_t(17), int64_t(33), (int64_t)text.size()}) {
            UIEvent e; e.x = pad + t->_x_offsets[k] - t->_scroll_x; t->onClick(e);
            REQUIRE(t->_cursor == k);
        }
        // the caret is drawn where the text's ink ends (cursor at the end of the text)
        t->_cursor = (int64_t)text.size(); t->_dirty = true; win->run();
        auto in = ink(win, 4, 900 - t->style.padding - 2, 6, 24);      // from inside the border, left of the text
        REQUIRE(in.second >= 0);
        REQUIRE(std::llabs(in.second - (t->style.padding + t->_x_offsets[text.size()])) <= 2);
    }
    t->_dirty = true; m->_dirty = true; win->run();
    REQUIRE(t->_x_offsets == mono);                                   // and back again
    REQUIRE(m->_line_x_offsets[0] == mmono);
}

TEST_CASE("theme font: wrapping is by measured width", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    const std::string para = "The quick brown fox jumps over the lazy dog, and then it does it again and again until the line is long.";
    const std::string accented = "\xc3\xa9t\xc3\xa9 \xc3\xa0 la plage, d\xc3\xa9j\xc3\xa0 vu, cr\xc3\xa8me br\xc3\xbbl\xc3\xa9""e, na\xc3\xafvet\xc3\xa9, \xc3\xa9l\xc3\xa8ve, for\xc3\xaat, ao\xc3\xbbt, No\xc3\xabl, \xc3\xa7""a va";
    for (const std::string& font : {std::string(), SANS}) {
        if (!font.empty() && !have_sans()) continue;
        ThemeFont t(font);
        for (const std::string& s : {para, accented, para + "\n\n" + accented + "\n", std::string(300, 'W'), std::string("a"), std::string("\n\n")}) {
            for (int64_t maxw : {int64_t(60), int64_t(200), int64_t(333), int64_t(5000)}) {
                INFO("font '" << font << "' width " << maxw << " text '" << s.substr(0, 30) << "'");
                std::vector<std::pair<size_t, size_t>> lines;
                int64_t n = RenderContext::_wrap(s, maxw, 14, 400, &lines);
                REQUIRE(n == (int64_t)lines.size());
                REQUIRE(n == RenderContext::wrappedLineCount(s, maxw, 14));           // layout and drawing agree
                size_t at = 0;
                for (auto& ln : lines) {
                    REQUIRE(ln.first == at); REQUIRE(ln.second >= ln.first); at = ln.second;   // every byte, once, in order
                    std::string line = s.substr(ln.first, ln.second - ln.first);
                    REQUIRE((size_t)_ui_u8_snap(s, (int64_t)ln.first) == ln.first);   // never inside a character
                    while (!line.empty() && (line.back() == '\n' || line.back() == ' ')) line.pop_back();
                    // no line is wider than asked, unless it is a single word that had to be
                    // cut and the cut is one character (the at-least-one rule)
                    if (line.find(' ') != std::string::npos || line.size() > 4)
                        REQUIRE(RenderContext::_width(line, 14, "", 400) <= maxw + 1);
                }
                REQUIRE(at == s.size());
            }
        }
        // a line of accented text wraps where the same number of plain letters does (in a
        // monospaced face): it was counted in bytes, and wrapped at half the width
        if (font.empty() && RenderContext::_width("iiii", 14, "", 400) == RenderContext::_width("WWWW", 14, "", 400)) {
            std::string plain(60, 'e'), acc; for (int i = 0; i < 60; ++i) acc += "\xc3\xa9";
            REQUIRE(RenderContext::wrappedLineCount(acc, 300, 14) == RenderContext::wrappedLineCount(plain, 300, 14));
        }
    }
    // it draws what it counts
    auto win = Window::create("", 10, 10);
    BLImage img(400, 300, BL_FORMAT_PRGB32); BLContext bl(img);
    RenderContext ctx(&bl, 0, 0, 400, 300, 400, 300);
    REQUIRE(ctx.drawTextWrapped(para, 0, 20, 200, 18, 14, "#ffffff") == RenderContext::wrappedLineCount(para, 200, 14));
    REQUIRE(ctx.drawTextWrapped("", 0, 20, 200, 18, 14, "#ffffff") == 0);
    bl.end();
}

TEST_CASE("theme font: badge, menu bar and menus are sized from measured text", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& font : {std::string(), SANS}) {
        if (!font.empty() && !have_sans()) continue;
        ThemeFont t(font);
        auto b = std::make_shared<Badge>(); b->setText("\xc3\xa9t\xc3\xa9 99+"); UIQueue::instance().drain();
        int64_t fs = b->style.fontSize > 0 ? b->style.fontSize : 11;
        REQUIRE(b->minWidth() == RenderContext::_width("\xc3\xa9t\xc3\xa9 99+", (double)fs, "", b->style.fontWeight) + 12);

        MenuBar bar;
        for (const char* title : {"File", "Edit", "Wide Window Menu", "\xc3\x89""dition"}) { Menu m; m._title = title; bar.addMenu(m); }
        bar._layout(2000);
        int64_t x = 0;
        for (auto& m : bar._menus) {
            REQUIRE(m._bar_x == x);
            REQUIRE(m._bar_w == RenderContext::_width(m._title, (double)bar._fs, "", 400) + bar._hpad * 2);   // the title fits its cell exactly
            x += m._bar_w;
        }
    }
}

TEST_CASE("theme font: a top-level value that is not a role does not swallow the role after it", "[ui][font]") {
    // A theme file with notes in it — "_comment": "..." above a role — used to lose that
    // role: tolerant loading read the note's text as a property name and ran on into the
    // next role. This is how a replica's theme came to have no `window` role at all, and
    // so no theme font, without a word said.
    ThemeRegistry reg;
    reg.loadFromString("{\n  \"_comment\": \"a note, with a comma, and a } brace\",\n  \"window\": { \"backgroundColor\": \"#383838\", \"fontPath\": \"/fonts/Some.ttf\" },\n"
                       "  \"__SECTION__\": \"another note\",\n  \"label\": { \"textColor\": \"#dcdcdc\", \"fontSize\": 14 },\n  \"_n\": 12,\n  \"_t\": true,\n  \"panel\": { \"borderRadius\": 4 }\n}");
    REQUIRE(reg.hasRole("window")); REQUIRE(reg.hasRole("label")); REQUIRE(reg.hasRole("panel"));
    REQUIRE_FALSE(reg.hasRole("_comment")); REQUIRE_FALSE(reg.hasRole("__SECTION__")); REQUIRE_FALSE(reg.hasRole("_n"));
    REQUIRE(reg._styles.size() == 3);
    REQUIRE(reg._fontPath == "/fonts/Some.ttf");
    REQUIRE(reg.styleFor("window").backgroundColor == "#383838");
    REQUIRE(reg.styleFor("label").fontSize == 14); REQUIRE(reg.styleFor("label").textColor == "#dcdcdc");
    REQUIRE(reg.styleFor("panel").borderRadiusTL == 4);
    // strict loading still says what is wrong with such a file
    REQUIRE_FALSE(ThemeRegistry::problemsIn("{\"_comment\": \"a note\", \"window\": {\"fontSize\": 14}}").empty());
    // and broken text after a stray value still does not throw
    for (const char* bad : {"{\"a\": ", "{\"a\": \"unterminated", "{\"a\": 1 \"window\": {\"fontSize\": 14}}", "{\"a\": [1,2,{\"x\":1}], \"window\": {\"fontSize\": 14}}", "{\"a\":"})
        REQUIRE_NOTHROW(reg.loadFromString(bad));
}

TEST_CASE("theme font: \"defaultFont\" and the window role's fontPath are one default, and \"defaultFont\" wins", "[ui][font]") {
    using ::Yeet::Graphics::Theme::defaultFontPath;
    struct Reset { ~Reset() { ThemeRegistry::clearStyles(); } } reset;
    // the window role alone names the default
    ThemeRegistry::instance().loadFromString("{\"window\":{\"fontPath\":\"/fonts/Win.ttf\"}}");
    REQUIRE(ThemeRegistry::defaultFont() == "/fonts/Win.ttf");
    REQUIRE(ThemeRegistry::themeFontPath() == "/fonts/Win.ttf");
    // "defaultFont" alone
    ThemeRegistry::instance().loadFromString("{\"defaultFont\":\"/fonts/Def.ttf\",\"window\":{\"fontSize\":14}}");
    REQUIRE(ThemeRegistry::defaultFont() == "/fonts/Def.ttf");
    REQUIRE(ThemeRegistry::themeFontPath().empty());
    // both: "defaultFont" is the default; the window role keeps its own for itself
    ThemeRegistry::instance().loadFromString("{\"defaultFont\":\"/fonts/Def.ttf\",\"window\":{\"fontPath\":\"/fonts/Win.ttf\"}}");
    REQUIRE(ThemeRegistry::defaultFont() == "/fonts/Def.ttf");
    REQUIRE(ThemeRegistry::themeFontPath() == "/fonts/Win.ttf");
    // neither: the next theme clears what the last one set
    ThemeRegistry::instance().loadFromString("{\"label\":{\"fontSize\":14}}");
    REQUIRE(ThemeRegistry::defaultFont().empty()); REQUIRE(ThemeRegistry::themeFontPath().empty());
    // a theme opened for editing, or a scratch registry, changes neither
    ThemeRegistry::setDefaultFont("/fonts/Live.ttf");
    ThemeRegistry::editing().loadFromString("{\"window\":{\"fontPath\":\"/fonts/Draft.ttf\"}}");
    ThemeRegistry scratch; scratch.loadFromString("{\"window\":{\"fontPath\":\"/fonts/Scratch.ttf\"}}");
    REQUIRE(ThemeRegistry::defaultFont() == "/fonts/Live.ttf");
    REQUIRE(scratch._fontPath == "/fonts/Scratch.ttf");
    ThemeRegistry::editing().clearOwnStyles();
    // asking what is wrong with a theme loads nothing
    REQUIRE(ThemeRegistry::problemsIn("{\"window\":{\"fontPath\":\"/fonts/Asked.ttf\"}}").empty());
    REQUIRE(ThemeRegistry::defaultFont() == "/fonts/Live.ttf");
    // a font named without a folder is beside the theme file — by either name
    char dir[] = "/tmp/yeet_theme_font2_XXXXXX"; REQUIRE(::mkdtemp(dir) != nullptr);
    const std::string path = std::string(dir) + "/t.json";
    { FILE* f = ::fopen(path.c_str(), "w"); REQUIRE(f); ::fputs("{\"window\":{\"fontPath\":\"fonts/Mine.ttf\"}}", f); ::fclose(f); }
    ThemeRegistry::instance().loadFromFile(path);
    REQUIRE(ThemeRegistry::defaultFont() == std::string(dir) + "/fonts/Mine.ttf");
    { FILE* f = ::fopen(path.c_str(), "w"); REQUIRE(f); ::fputs("{\"defaultFont\":\"Other.ttf\",\"label\":{\"fontSize\":14}}", f); ::fclose(f); }
    ThemeRegistry::instance().loadFromFile(path);
    REQUIRE(ThemeRegistry::defaultFont() == std::string(dir) + "/Other.ttf");
    { FILE* f = ::fopen(path.c_str(), "w"); REQUIRE(f); ::fputs("{\"defaultFont\":\"/abs/Other.ttf\"}", f); ::fclose(f); }
    ThemeRegistry::instance().loadFromFile(path);
    REQUIRE(ThemeRegistry::defaultFont() == "/abs/Other.ttf");
    ::unlink(path.c_str()); ::rmdir(dir);
}

TEST_CASE("theme font: a text field measures in its role's own font, and follows a change of it", "[ui][font]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    if (!have_sans()) SKIP("DejaVu Sans is not installed");
    struct Reset { ~Reset() { ThemeRegistry::clearStyles(); } } reset;
    BLFontFace sans; REQUIRE(sans.create_from_file(SANS.c_str()) == BL_SUCCESS);
    ThemeRegistry::instance().loadFromString("{\"plain\":{\"fontSize\":16},\"fancy\":{\"fontSize\":16,\"fontPath\":\"" + SANS + "\"}}");
    auto win = Window::create("", 900, 80);
    auto t = std::make_shared<TextInput>(); win->addChild(t, 0, 0, 900, 30);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 30, 900, 50);
    const std::string text = "Will it fit? An office of illicit WAVE files.";
    t->setText(text); m->setText(text); t->applyRole("plain"); m->applyRole("plain");
    UIQueue::instance().drain(); win->run(); t->setFocus(); win->run();
    const std::vector<int64_t> plain = t->_x_offsets, mplain = m->_table(0);
    // the role's font: the caret table is the shaped text of THAT font (was: the role's
    // fontPath reached drawText but the caret was still measured in the default face)
    t->applyRole("fancy"); m->applyRole("fancy"); UIQueue::instance().drain(); win->run(); win->run();
    REQUIRE(t->style.fontPath == SANS);
    REQUIRE(t->_x_offsets != plain); REQUIRE(m->_table(0) != mplain);
    REQUIRE(std::fabs((double)t->_x_offsets[text.size()] - shaped(sans, text, (double)t->style.fontSize)) <= 0.5);
    REQUIRE(std::fabs((double)m->_table(0)[text.size()] - shaped(sans, text, (double)m->_fontPx())) <= 0.5);
    // the caret is drawn where that font's ink ends
    t->_cursor = (int64_t)text.size(); t->_dirty = true; win->run();
    auto in = ink(win, 4, 900 - t->style.padding - 2, 6, 24);
    REQUIRE(std::llabs(in.second - (t->style.padding + t->_x_offsets[text.size()])) <= 2);
    // and back
    t->applyRole("plain"); m->applyRole("plain"); UIQueue::instance().drain(); win->run(); win->run();
    REQUIRE(t->_x_offsets == plain); REQUIRE(m->_table(0) == mplain);
    // a badge sizes itself in its role's font too
    auto b = std::make_shared<Badge>(); b->setText("WWWW iiii 99+"); b->applyRole("fancy"); UIQueue::instance().drain();
    REQUIRE(b->minWidth() == RenderContext::_width("WWWW iiii 99+", (double)(b->style.fontSize > 0 ? b->style.fontSize : 11), SANS, b->style.fontWeight) + 12);
}
