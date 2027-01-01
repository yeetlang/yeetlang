// test_ui_caret.cpp — the caret, the selection and click-to-position are placed from the
// FONT's own advances (RenderContext::_measure), not from an estimate of 0.60 em a character.
//
// The estimate was wrong three ways, each of which put the caret off the glyphs:
//   - no face advances exactly 0.60 em (DejaVu Sans Mono: 1233/2048 = 0.602), so the caret
//     fell behind by a pixel every ~35 characters — 3.5px at 120 characters of 14px text;
//   - CJK and emoji were counted as two cells, but the default faces have no such glyphs
//     and draw a one-cell box, so the caret sat a cell RIGHT for each one;
//   - the file dialog's name field used 7px a cell for a 13px face that advances 7.8.
// Every check here compares against what Blend2D itself shapes, so it holds for whichever
// face the machine resolves, monospaced or not. With no font files at all the UI falls
// back to the estimate and there are no glyphs to agree with: those checks are skipped.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_headless.h"

#include <cmath>
#include <string>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::UI;

// The advance Blend2D gives `s` in `face` at `size`: where the next glyph would be drawn.
static double shaped(BLFontFace& face, const std::string& s, double size) {
    if (s.empty()) return 0.0;
    BLFont font; REQUIRE(font.create_from_face(face, (float)size) == BL_SUCCESS);
    BLGlyphBuffer gb; REQUIRE(gb.set_utf8_text(s.data(), s.size()) == BL_SUCCESS);
    REQUIRE(font.shape(gb) == BL_SUCCESS);
    BLTextMetrics tm; REQUIRE(font.get_text_metrics(gb, tm) == BL_SUCCESS);
    return tm.advance.x;
}
static bool have_default_face() {
    BLFont f; return f.create_from_face(RenderContext::_face_for_path(""), 14.0f) == BL_SUCCESS;
}
static const std::vector<std::string>& samples() {
    static const std::vector<std::string> v = {
        "Hello", std::string(120, 'x'), "The quick brown fox jumps over the lazy dog 0123456789",
        "caf\xc3\xa9 na\xc3\xafve", "a\tb",
        "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe4\xb8\xad",          // CJK
        "\xf0\x9f\x98\x80\xf0\x9f\x98\x80",                          // emoji
        "e\xcc\x81" "e\xcc\x81",                                     // combining acute
        "\xef\xbc\xa1\xef\xbc\xa2",                                  // fullwidth AB
    };
    return v;
}

TEST_CASE("UI caret: text is measured from the face it is drawn in", "[ui][caret]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    BLFontFace& reg  = RenderContext::_face_for_path("");
    BLFontFace& bold = RenderContext::_face_for_path("", true);
    // In a monospaced face a prefix shapes exactly as it does inside the whole string. In a
    // proportional one the pair at the boundary may be kerned, so allow that much.
    const double tol = shaped(reg, "iiii", 14) == shaped(reg, "WWWW", 14) ? 0.5 : 2.0;
    for (double size : {11.0, 13.0, 14.0, 18.0, 24.0}) {
        for (const std::string& s : samples()) {
            INFO("size " << size << " text '" << s << "'");
            std::vector<int64_t> offs;
            double w = RenderContext::_measure(s, size, "", 400, &offs);
            REQUIRE(std::fabs(w - shaped(reg, s, size)) < 0.01);
            REQUIRE(offs.size() == s.size() + 1);
            REQUIRE(offs[0] == 0);
            // every character boundary is within half a pixel of where the glyphs put it
            for (size_t i = 1; i <= s.size(); ++i) {
                REQUIRE(offs[i] >= offs[i - 1]);
                if ((size_t)_ui_u8_snap(s, (int64_t)i) != i) continue;
                REQUIRE(std::fabs((double)offs[i] - shaped(reg, s.substr(0, i), size)) <= tol);
            }
            REQUIRE(std::fabs((double)offs[s.size()] - shaped(reg, s, size)) <= 0.5);
            REQUIRE(RenderContext::_width(s, size, "", 400) == offs[s.size()]);
            // a bold weight is measured from the bold face
            REQUIRE(std::fabs(RenderContext::_measure(s, size, "", 700, nullptr) - shaped(bold, s, size)) < 0.01);
        }
    }
}

TEST_CASE("UI caret: edge cases of the measurement", "[ui][caret]") {
    std::vector<int64_t> offs;
    REQUIRE(RenderContext::_measure("", 14, "", 400, &offs) == 0.0);           REQUIRE(offs == std::vector<int64_t>{0});
    REQUIRE(RenderContext::_measure("abc", 0, "", 400, &offs) == 0.0);         REQUIRE(offs.size() == 4);
    REQUIRE(RenderContext::_measure("abc", NAN, "", 400, &offs) == 0.0);       REQUIRE(offs.size() == 4);
    // drawText stops at a NUL, so the bytes after one measure as the end
    std::string nul("ab\0cd", 5);
    double w = RenderContext::_measure(nul, 14, "", 400, &offs);
    REQUIRE(offs.size() == 6);
    REQUIRE(std::fabs(w - RenderContext::_measure("ab", 14, "", 400, nullptr)) < 0.01);
    REQUIRE(offs[2] == offs[5]);
    // bytes that are not UTF-8, and a character cut short: a table, in order, no throw
    for (const std::string& s : {std::string("\x80\xff\xc3"), std::string("a\xe6\x97"), std::string(2000, '\xc3'), std::string("\xf0\x9f")}) {
        RenderContext::_measure(s, 13, "", 400, &offs);
        REQUIRE(offs.size() == s.size() + 1);
        for (size_t i = 1; i < offs.size(); ++i) REQUIRE(offs[i] >= offs[i - 1]);
    }
    // a font path that does not exist is measured, and drawn, in the default face
    REQUIRE(RenderContext::_width("Hello", 14, "/no/such/font.ttf", 400) == RenderContext::_width("Hello", 14, "", 400));
}

TEST_CASE("UI caret: a ligature's advance is shared between its characters", "[ui][caret]") {
    const std::string sans = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
    BLFontFace face;
    if (face.create_from_file(sans.c_str()) != BL_SUCCESS) SKIP("DejaVu Sans is not installed");
    // a proportional face: narrow and wide letters measure differently, and match the glyphs
    REQUIRE(RenderContext::_width("iiii", 14, sans, 400) < RenderContext::_width("WWWW", 14, sans, 400));
    for (const std::string& s : {std::string("illegal little lilt"), std::string("WAVE To AV"), std::string("office")}) {
        std::vector<int64_t> offs;
        double w = RenderContext::_measure(s, 14, sans, 400, &offs);
        REQUIRE(std::fabs(w - shaped(face, s, 14)) < 0.01);
        for (size_t i = 1; i <= s.size(); ++i) REQUIRE(offs[i] > offs[i - 1]);   // "ffi" is one glyph: each letter still has a place
    }
}

TEST_CASE("UI caret: TextInput draws the caret where the glyphs end, and a click finds it", "[ui][caret]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    auto win = Window::create("", 1400, 60);
    auto t = std::make_shared<TextInput>(); win->addChild(t, 0, 0, 1400, 30);
    const std::string text = std::string(100, 'm') + "\xe6\x97\xa5" + std::string(19, 'i');
    t->setText(text); win->run(); t->setFocus(); win->run();
    REQUIRE(t->_cursor == (int64_t)text.size());
    BLFontFace& face = RenderContext::_face_for_path("", ::Yeet::Graphics::Theme::fontWeightIsBold(t->style.fontWeight));
    REQUIRE(t->_x_offsets.size() == text.size() + 1);
    REQUIRE(std::fabs((double)t->_x_offsets[t->_cursor] - shaped(face, text, (double)t->style.fontSize)) <= 0.5);
    // a click on a boundary's own x puts the caret on that boundary
    int64_t pad = t->style.padding > 0 ? t->style.padding : 8;
    for (int64_t k : {int64_t(0), int64_t(1), int64_t(37), int64_t(99), int64_t(100), int64_t(103), int64_t(110), (int64_t)text.size()}) {
        UIEvent e; e.x = pad + t->_x_offsets[k] - t->_scroll_x; t->onClick(e);
        REQUIRE(t->_cursor == k);
    }
    // the table follows the text, and is not re-measured while nothing changed
    t->setText("abc"); win->run(); win->run();
    REQUIRE(t->_x_offsets.size() == 4);
    REQUIRE(t->_x_src == "abc");
    int64_t before = t->_x_offsets[3];
    t->style.fontSize = 28; t->_dirty = true; win->run();
    REQUIRE(t->_x_offsets[3] > before);

    // the multi-line field keeps one table a line
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 30, 1400, 30);
    m->setText(std::string(80, 'w') + "\nsecond"); win->run(); m->setFocus(); win->run();
    REQUIRE(m->_line_x_offsets.size() == 2);
    BLFontFace& mface = RenderContext::_face_for_path("", ::Yeet::Graphics::Theme::fontWeightIsBold(m->style.fontWeight));
    double mfs = (double)(m->style.fontSize > 0 ? m->style.fontSize : 13);
    REQUIRE(std::fabs((double)m->_line_x_offsets[0][80] - shaped(mface, std::string(80, 'w'), mfs)) <= 0.5);
    REQUIRE(std::fabs((double)m->_line_x_offsets[1][6]  - shaped(mface, "second", mfs)) <= 0.5);
}

TEST_CASE("UI caret: the multi-line field measures the lines it draws, not the document", "[ui][caret]") {
    auto win = Window::create("", 600, 200);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 0, 600, 200);
    std::string doc; const int LINES = 5000;
    for (int i = 0; i < LINES; ++i) doc += "line " + std::to_string(i * 7919) + " of some text\n";
    m->setText(doc); win->run(); m->setFocus(); win->run();
    m->_cur_line = 0; m->_cur_col = 0; m->_scroll_y = 0; m->_dirty = true; win->run();
    auto fresh = [&] { int64_t n = 0; for (int64_t i = 0; i < (int64_t)m->_lines.size(); ++i) n += m->_lineTableFresh(i) ? 1 : 0; return n; };
    const int64_t on_screen = 200 / m->_lineH() + 2;
    REQUIRE(fresh() >= 3);
    REQUIRE(fresh() <= 2 * on_screen);                   // the end (where focus put the caret) and the top: was every line, every frame
    // Return on the first line moves every other line down a slot. The lines on screen are
    // measured again; the rest are left, and their old tables are not mistaken for theirs.
    win->fireKey("Return"); win->run();
    REQUIRE(m->_lines.size() == (size_t)LINES + 2);
    REQUIRE(fresh() <= 3 * on_screen);
    for (int64_t i = 0; i < 3; ++i) REQUIRE(m->_lineTableFresh(i));
    REQUIRE_FALSE(m->_lineTableFresh(LINES / 2));
    // a click on a drawn line lands on the boundary under it
    const int64_t p = m->style.padding, lh = m->_lineH();
    for (int64_t k : {int64_t(0), int64_t(4), int64_t(9)}) {
        UIEvent e; e.x = p + m->_line_x_offsets[2][k]; e.y = p + 2 * lh + lh / 2; m->onClick(e);
        REQUIRE(m->_cur_line == 2); REQUIRE(m->_cur_col == k);
    }
    // a position on a line that is not drawn is measured when it is asked for
    int64_t line = -1, col = -1;
    m->_cursorAtPos(p + 40, p + (LINES / 2) * lh + 1, line, col);
    REQUIRE(line == LINES / 2);
    REQUIRE(col > 0); REQUIRE(col < (int64_t)m->_lines[line].size());
    REQUIRE(m->_lineTableFresh(line));
    REQUIRE(std::llabs(m->_line_x_offsets[line][col] - 40) <= m->style.fontSize);
}
