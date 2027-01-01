// test_ui_multiline.cpp — long lines in MultiLineTextInput: sideways scrolling (the default)
// and wrapping ([field setWrap:true]).
//
// Before this the field did neither: a line wider than the field ran out under the right
// edge and the caret went with it, out of sight. Now the text is laid out in ROWS — one a
// line when not wrapping, as many as a line needs when wrapping — and the caret, clicks,
// the selection, Up/Down and both scroll offsets are all worked out from rows. Each case
// runs in the default (monospaced) face and in a proportional one where it is installed.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_headless.h"

#include <cmath>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::UI;
using ::Yeet::Graphics::Theme::ThemeRegistry;

static const std::string SANS = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
static bool have_default_face() {
    BLFont f; return f.create_from_face(RenderContext::_face_for_path(""), 14.0f) == BL_SUCCESS;
}
static std::vector<std::string> faces() {
    std::vector<std::string> v = {""};
    if (::access(SANS.c_str(), R_OK) == 0) v.push_back(SANS);
    return v;
}
struct ThemeFont {
    explicit ThemeFont(const std::string& font) {
        ThemeRegistry::instance().loadFromString(font.empty() ? std::string("{\"window\":{\"fontSize\":14}}")
                                                              : "{\"window\":{\"fontPath\":\"" + font + "\"}}");
    }
    ~ThemeFont() { ThemeRegistry::clearStyles(); }
};
static void drain() { UIQueue::instance().drain(); }
struct Field {
    std::shared_ptr<Window> win; std::shared_ptr<MultiLineTextInput> m;
    Field(int64_t w, int64_t h, const std::string& text, bool wrap) {
        win = Window::create("", w + 20, h + 20);
        m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 10, 10, w, h);
        if (wrap) m->setWrap(true);
        m->setText(text); drain(); win->run(); m->setFocus(); win->run();
    }
    void key(const std::string& k) { win->fireKey(k); win->run(); }
    void keys(const std::string& k, int n) { for (int i = 0; i < n; ++i) win->fireKey(k); win->run(); }
    // where the caret is drawn, in field-local pixels
    int64_t caretX() {
        auto& offs = m->_table(m->_cur_line); auto& st = m->_rowsOf(m->_cur_line);
        int64_t r = m->_caretRow(st);
        int64_t x = m->style.padding + offs[m->_cur_col] - offs[st[r]] - (m->_wrapping() ? 0 : m->_scroll_x);
        return m->_wrapping() ? std::min(x, m->style.padding + m->_viewW() - 1) : x;   // a trailing caret is shown at the edge
    }
    int64_t caretY() {
        auto& st = m->_rowsOf(m->_cur_line);
        int64_t r = m->_caretRow(st);
        return m->style.padding + (m->_rowTop(m->_cur_line) + r) * m->_lineH() - m->_scroll_y;
    }
    bool caretInView() {
        int64_t p = m->style.padding, x = caretX(), y = caretY();
        return x >= p && x <= m->_frame_w - p && y >= p && y + m->_lineH() <= m->_frame_h - p + 1;
    }
    // every invariant the field should hold after a frame
    void check() {
        REQUIRE(m->_cur_line >= 0); REQUIRE(m->_cur_line < (int64_t)m->_lines.size());
        REQUIRE(m->_cur_col >= 0);  REQUIRE(m->_cur_col <= (int64_t)m->_lines[m->_cur_line].size());
        REQUIRE((int64_t)_ui_u8_snap(m->_lines[m->_cur_line], m->_cur_col) == m->_cur_col);
        REQUIRE(m->_scroll_y >= 0); REQUIRE(m->_scroll_y <= std::max<int64_t>(0, m->_contentH() - m->_frame_h));
        REQUIRE(m->_scroll_x >= 0);
        if (m->_wrapping()) {
            REQUIRE(m->_scroll_x == 0);
            REQUIRE(m->_row_top.size() == m->_lines.size() + 1);
            int64_t top = 0;                       // the row bookkeeping is what a fresh count gives
            for (size_t i = 0; i < m->_lines.size(); ++i) {
                REQUIRE(m->_row_top[i] == top);
                top += std::max<int64_t>(1, RenderContext::_wrappedLineCountW(m->_lines[i], m->_viewW(), (double)m->_fontPx(), m->style.fontWeight));
            }
            REQUIRE(m->_row_top.back() == top);
        } else REQUIRE(m->_totalRows() == (int64_t)m->_lines.size());
    }
};
static const std::string LONG = "The quick brown fox jumps over the lazy dog and keeps going well past the right-hand edge of any field this narrow, "
                                "with caf\xc3\xa9s, na\xc3\xafvet\xc3\xa9 and an office of WWWWWW illicit files on the way to the very end.";

TEST_CASE("multiline: a long line scrolls sideways to keep the caret in view", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& face : faces()) {
        ThemeFont t(face); INFO("face '" << face << "'");
        Field f(300, 120, "short\n" + LONG + "\nlast", false);
        f.key("Up"); f.key("End");                                   // the end of the long line
        REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == (int64_t)LONG.size());
        REQUIRE(f.m->_table(1).back() > f.m->_viewW());              // it really is wider than the field
        REQUIRE(f.m->_scroll_x > 0);                                 // was: no sideways scroll at all
        REQUIRE(f.caretInView()); f.check();
        REQUIRE(f.caretX() >= f.m->_frame_w - f.m->style.padding - 3);   // the caret sits at the right edge
        // every step back to the start keeps it in view, and the view comes home with it
        for (int i = 0; i < 400 && f.m->_cur_col > 0; ++i) { f.key("Left"); REQUIRE(f.caretInView()); }
        REQUIRE(f.m->_cur_col == 0); REQUIRE(f.m->_scroll_x == 0);
        for (int i = 0; i < 60; ++i) { f.key("Right"); REQUIRE(f.caretInView()); }
        f.key("End"); REQUIRE(f.caretInView());
        f.key("Home"); REQUIRE(f.m->_scroll_x == 0); REQUIRE(f.caretInView());
        // typing at the end of a line that grows past the edge
        f.key("End"); for (int i = 0; i < 30; ++i) { f.key("W"); REQUIRE(f.caretInView()); } f.check();
        // a click lands on the character under it, scrolled or not
        const auto offs = f.m->_table(1);
        const int64_t p = f.m->style.padding, lh = f.m->_lineH();
        int hits = 0;
        for (int64_t k = 0; k <= (int64_t)f.m->_lines[1].size(); ++k) {
            if ((int64_t)_ui_u8_snap(f.m->_lines[1], k) != k) continue;
            int64_t x = p + offs[k] - f.m->_scroll_x;
            if (x < p || x >= f.m->_frame_w - p) continue;           // not on screen now
            if (k > 0 && offs[k] == offs[_ui_u8_prev(f.m->_lines[1], k)]) continue;   // a zero-width mark has no x of its own
            UIEvent e; e.x = x; e.y = p + 1 * lh + lh / 2 - f.m->_scroll_y; f.m->onClick(e);
            REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == k); ++hits;
        }
        REQUIRE(hits > 10);
        // the other lines move with it, and one that is short does not strand the view
        f.win->run();
        f.key("End"); REQUIRE(f.m->_scroll_x > 0);
        f.key("Up");  REQUIRE(f.m->_cur_line == 0); REQUIRE(f.caretInView());   // "short": the view came back for it
        // deleting the long line lets the view come home
        f.key("Down"); f.key("Home"); f.key("Shift+End"); f.key("Backspace");
        REQUIRE(f.m->_lines[1].empty()); REQUIRE(f.m->_scroll_x == 0); f.check();
    }
}

TEST_CASE("multiline: wrapping lays a long line out in rows", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& face : faces()) {
        ThemeFont t(face); INFO("face '" << face << "'");
        Field f(300, 400, "short\n" + LONG + "\nlast", true);
        REQUIRE(f.m->wraps()); f.check();
        const auto st = f.m->_rowsOf(1); const auto offs = f.m->_table(1);
        REQUIRE(st.size() >= 3);
        REQUIRE(f.m->_totalRows() == (int64_t)st.size() + 2);
        REQUIRE(f.m->_contentH() == f.m->_totalRows() * f.m->_lineH() + 2 * f.m->style.padding);
        for (size_t r = 0; r < st.size(); ++r) {                     // no row is wider than the field
            int64_t rs = st[r], re = r + 1 < st.size() ? st[r + 1] : (int64_t)LONG.size();
            std::string row = LONG.substr(rs, re - rs); while (!row.empty() && row.back() == ' ') row.pop_back();
            REQUIRE(RenderContext::_width(row, (double)f.m->_fontPx(), "", f.m->style.fontWeight) <= f.m->_viewW() + 1);
            REQUIRE((int64_t)_ui_u8_snap(LONG, rs) == rs);
        }
        // nothing is drawn past the right edge of the text area, on any row
        const int64_t p = f.m->style.padding, lh = f.m->_lineH();
        for (int64_t y = 10 + p; y < 10 + p + (int64_t)(st.size() + 2) * lh; ++y)
            for (int64_t x = 10 + 300 - p + 1; x < 10 + 300 - 6; ++x) REQUIRE(f.win->pixelAt(x, y) == f.win->pixelAt(10 + 300 - p + 1, 10 + p));
        // ... and there is text on the long line's last row (it used to be one clipped row)
        { bool ink = false; int64_t y0 = 10 + p + (int64_t)st.size() * lh + 2;
          for (int64_t y = y0; y < y0 + lh - 4 && !ink; ++y) for (int64_t x = 10 + p; x < 10 + 300 - p; ++x) if (f.win->pixelAt(x, y) != f.win->pixelAt(10 + 300 - p - 1, 10 + 400 - p - 1)) { ink = true; break; }
          REQUIRE(ink); }
        // Down goes row by row THROUGH the wrapped line, holding its x; Up comes back the same way
        f.m->_cur_line = 1; f.m->_cur_col = _ui_u8_snap(LONG, st[0] + 9); f.m->_goal_x = -1; f.m->_dirty = true; f.win->run();
        const int64_t col0 = f.m->_cur_col, x0 = f.caretX();
        for (size_t r = 1; r < st.size(); ++r) {
            f.key("Down");
            REQUIRE(f.m->_cur_line == 1);
            REQUIRE(f.m->_caretRow(st) == (int64_t)r);
            REQUIRE(std::llabs(f.caretX() - x0) <= f.m->_fontPx());          // the same place across, to within a letter
            REQUIRE(f.caretInView());
        }
        f.key("Down"); REQUIRE(f.m->_cur_line == 2);                         // and on to the next line
        for (size_t r = 0; r < st.size(); ++r) f.key("Up");
        REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == col0);
        f.key("Up"); REQUIRE(f.m->_cur_line == 0);
        // a click on a row lands on that row
        for (size_t r = 0; r < st.size(); ++r) {
            int64_t rs = st[r], re = r + 1 < st.size() ? st[r + 1] : (int64_t)LONG.size();
            for (int64_t k = rs; k < re; k += 7) {
                if ((int64_t)_ui_u8_snap(LONG, k) != k) continue;
                UIEvent e; e.x = p + offs[k] - offs[rs]; e.y = p + (1 + (int64_t)r) * lh + lh / 2; f.m->onClick(e);
                REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == k);
            }
            UIEvent e; e.x = 300 - p - 1; e.y = p + (1 + (int64_t)r) * lh + lh / 2; f.m->onClick(e);   // past the row's end
            REQUIRE(f.m->_caretRow(st) == (int64_t)r);                           // the caret is on the row that was clicked ...
            REQUIRE(f.m->_cur_col == (r + 1 < st.size() ? st[r + 1] : (int64_t)LONG.size()));   // ... at its end
        }
        f.win->run(); f.check();
        // typing makes rows; Return and Backspace move them; the bookkeeping follows each time
        f.m->_cur_line = 0; f.m->_cur_col = 5; f.m->_dirty = true; f.win->run();
        for (int i = 0; i < 80; ++i) f.win->fireKey(i % 9 == 8 ? "Space" : "w");
        f.win->run(); REQUIRE(f.m->_rowsOf(0).size() >= 2); f.check();
        f.key("Home"); f.key("Return"); f.check();
        f.key("Backspace"); f.check();
        f.key("Ctrl+z"); f.check(); f.key("Ctrl+y"); f.check();
        // turning wrapping off gives one row a line again, and sideways scrolling back
        f.m->setWrap(false); drain(); f.win->run(); f.check();
        int64_t longest = 0;
        for (int64_t i = 0; i < (int64_t)f.m->_lines.size(); ++i) if (f.m->_lines[i].size() > f.m->_lines[longest].size()) longest = i;
        REQUIRE(f.m->_rowsOf(longest).size() == 1);
        f.m->_cur_line = longest; f.m->_cur_col = 0; f.key("End");
        REQUIRE(f.m->_scroll_x > 0); REQUIRE(f.caretInView());
        f.m->setWrap(true); drain(); f.win->run(); f.check();
        REQUIRE(f.m->_scroll_x == 0); REQUIRE(f.caretInView());
    }
}

TEST_CASE("multiline: a tall wrapped document scrolls to the caret, and re-wraps at a new width", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    std::string doc; for (int i = 0; i < 40; ++i) doc += "Paragraph " + std::to_string(i) + ": " + LONG + "\n";
    for (int64_t w : {int64_t(260), int64_t(520)}) {
        Field f(w, 150, doc, true);
        f.check();
        REQUIRE(f.m->_contentH() > f.m->_frame_h);
        REQUIRE(f.caretInView());                                    // focus put the caret at the end: the view went there
        REQUIRE(f.m->_scroll_y > 0);
        f.m->_cur_line = 0; f.m->_cur_col = 0; f.m->_dirty = true; f.win->run();
        REQUIRE(f.m->_scroll_y == 0);
        for (int i = 0; i < 60; ++i) { f.key("Down"); REQUIRE(f.caretInView()); }
        f.check();
    }
    Field narrow(260, 150, doc, true), wide(520, 150, doc, true);
    REQUIRE(narrow.m->_totalRows() > wide.m->_totalRows());          // a wider field needs fewer rows
}

TEST_CASE("multiline: Up and Down keep the caret's place across, not its byte", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& face : faces()) {
        ThemeFont t(face); INFO("face '" << face << "'");
        std::string acc; for (int i = 0; i < 20; ++i) acc += "\xc3\xa9";       // 20 x é: 40 bytes
        Field f(600, 120, acc + "\n" + std::string(40, 'e') + "\nab\n" + std::string(40, 'e'), false);
        f.m->_cur_line = 0; f.m->_cur_col = 20; f.m->_dirty = true; f.win->run();    // after the 10th é
        const int64_t x = f.caretX();
        f.key("Down");
        REQUIRE(f.m->_cur_line == 1);
        REQUIRE(std::llabs(f.caretX() - x) <= f.m->_fontPx() / 2 + 1);          // was: byte 20 — twice as far across
        if (face.empty() && RenderContext::_width("iiii", 14, "", 400) == RenderContext::_width("WWWW", 14, "", 400))
            REQUIRE(f.m->_cur_col == 10);
        // through a short line and out again: the x it started from is remembered
        const int64_t col1 = f.m->_cur_col;
        f.key("Down"); REQUIRE(f.m->_cur_line == 2); REQUIRE(f.m->_cur_col == 2);
        f.key("Down"); REQUIRE(f.m->_cur_line == 3); REQUIRE(f.m->_cur_col == col1);
        f.key("Down"); REQUIRE(f.m->_cur_line == 3);                             // the last row: stays
        // any other key ends the run
        f.key("Up"); REQUIRE(f.m->_cur_col == 2); f.key("Left"); f.key("Up");
        REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == 1);
        // Shift+Down selects to the same place
        f.key("Shift+Down"); REQUIRE(f.m->_hasSelection()); REQUIRE(f.m->_cur_line == 2); REQUIRE(f.m->_cur_col == 1);
        f.check();
    }
}

TEST_CASE("multiline: the wheel scrolls the field, and the caret is followed only when it moves", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    std::string doc; for (int i = 0; i < 100; ++i) doc += "line " + std::to_string(i) + "\n";
    for (bool wrap : {false, true}) {
        Field f(300, 120, doc, wrap);
        f.m->_cur_line = 0; f.m->_cur_col = 0; f.m->_dirty = true; f.win->run();
        REQUIRE(f.m->_scroll_y == 0);
        REQUIRE(f.win->fireScroll(100, 60, 1)); f.win->run();        // was: the wheel did nothing over the field
        REQUIRE(f.m->_scroll_y == 3 * f.m->_lineH());
        REQUIRE(f.m->_cur_line == 0);                                // the caret stays where it was ...
        f.win->run(); f.win->run();
        REQUIRE(f.m->_scroll_y == 3 * f.m->_lineH());                // ... and the view is not pulled back to it
        f.key("x");                                                  // until it moves
        REQUIRE(f.m->_scroll_y == 0); REQUIRE(f.caretInView());
        REQUIRE(f.win->fireScroll(100, 60, -1) == false);            // at the top: not consumed, so a parent can take it
        for (int i = 0; i < 200; ++i) f.win->fireScroll(100, 60, 1);
        f.win->run();
        REQUIRE(f.m->_scroll_y == f.m->_contentH() - f.m->_frame_h);
        REQUIRE(f.win->fireScroll(100, 60, 1) == false);             // at the bottom likewise
        // smooth (trackpad) scrolling takes the same path
        REQUIRE(_ui_scroll_smooth(f.win->_elements, 100, 60, -40.0, false)); f.win->run();
        REQUIRE(f.m->_scroll_y == f.m->_contentH() - f.m->_frame_h - 40);
        REQUIRE_FALSE(_ui_scroll_smooth(f.win->_elements, 100, 60, NAN, false));
        // text that got shorter does not leave the view below its end
        f.m->setText("one\ntwo"); drain(); f.win->run();
        REQUIRE(f.m->_scroll_y == 0); f.check();
    }
}

TEST_CASE("multiline: a drag carried past an edge scrolls the text under it", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    Field f(300, 120, "short\n" + LONG + "\nlast", false);
    f.m->_cur_line = 1; f.m->_cur_col = 0; f.m->_dirty = true; f.win->run();
    const int64_t p = f.m->style.padding, lh = f.m->_lineH();
    UIEvent e; e.x = p + 20; e.y = p + lh + lh / 2; e.wx = e.x + 10; e.wy = e.y + 10; f.m->onDragStart(e);
    int64_t last = f.m->_cur_col;
    for (int i = 0; i < 40; ++i) {                                   // held at the right edge: each move reaches further
        UIEvent mv; mv.x = 10 + 300 + 30; mv.y = 10 + p + lh + lh / 2; f.m->onDragMove(mv); f.win->run();
        REQUIRE(f.m->_cur_col >= last); last = f.m->_cur_col;
    }
    REQUIRE(f.m->_scroll_x > 0);
    REQUIRE(f.m->_cur_col == (int64_t)LONG.size());
    REQUIRE(f.m->_hasSelection());
    f.check();
}

TEST_CASE("multiline: random editing in both modes holds every invariant", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    static const std::vector<std::string> K = {"Left","Right","Up","Down","Home","End","Shift+Left","Shift+Right","Shift+Up","Shift+Down",
        "Shift+Home","Shift+End","PageUp","PageDown","Shift+PageUp","Shift+PageDown","Ctrl+Home","Ctrl+End","Ctrl+Shift+Home","Ctrl+Shift+End","End","Home","Return","Backspace","Delete","Ctrl+a","Ctrl+z","Ctrl+y","Space","a","W","i","\xc3\xa9","\xe6\x97\xa5","\xf0\x9f\x98\x80","e\xcc\x81","-","Space","Space"};
    for (const std::string& face : faces()) {
        ThemeFont t(face);
        for (uint64_t seed = 1; seed <= 6; ++seed) {
            INFO("face '" << face << "' seed " << seed);
            std::mt19937_64 R(seed);
            Field f(120 + (int64_t)(R() % 300), 60 + (int64_t)(R() % 200), "start\n" + LONG + "\n\n" + std::string(90, 'W') + "\nend", seed % 2 == 0);
            for (int step = 0; step < 700; ++step) {
                switch (R() % 12) {
                    case 0: { UIEvent e; e.x = (int64_t)(R() % 500) - 40; e.y = (int64_t)(R() % 400) - 40; f.m->onClick(e); break; }
                    case 4: {   // a press, some moves, a release — anywhere, the scrollbars included
                        UIEvent e; e.x = (R() % 3) ? f.m->_frame_w - 1 - (int64_t)(R() % 12) : (int64_t)(R() % 500) - 40;
                        e.y = (R() % 3) ? (int64_t)(R() % 300) - 20 : f.m->_frame_h - 1 - (int64_t)(R() % 12);
                        e.wx = e.x + 10; e.wy = e.y + 10; f.m->onDragStart(e);
                        for (int k = (int)(R() % 4); k > 0; --k) { UIEvent mv; mv.x = (int64_t)(R() % 700) - 100; mv.y = (int64_t)(R() % 700) - 100; f.m->onDragMove(mv); f.win->run(); f.check(); }
                        UIEvent up; f.m->onDragEnd(up); REQUIRE(f.m->_sb_drag == 0); break; }
                    case 1: f.m->setWrap(R() % 2 == 0); drain(); break;
                    case 2: f.win->fireScroll(30, 30, (R() % 2) ? 1 : -1); break;
                    case 3: if (R() % 40 == 0) { f.m->setText(R() % 2 ? LONG + "\n" + LONG : std::string()); drain(); } break;
                    default: f.win->fireKey(K[R() % K.size()]);
                }
                f.win->run();
                f.check();
                if (step % 7 == 0) { f.win->fireKey("Right"); f.win->fireKey("Left"); f.win->run(); REQUIRE(f.caretInView()); }
            }
        }
    }
}

TEST_CASE("multiline: Home and End go to the ends of the row the caret is on", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& face : faces()) {
        ThemeFont t(face); INFO("face '" << face << "'");
        // not wrapping: the row is the line
        {
            Field f(300, 120, "short\n" + LONG + "\nlast", false);
            f.m->_cur_line = 1; f.m->_cur_col = 40; f.m->_dirty = true; f.win->run();
            f.key("End");  REQUIRE(f.m->_cur_col == (int64_t)LONG.size()); REQUIRE(f.caretInView());
            f.key("Home"); REQUIRE(f.m->_cur_col == 0); REQUIRE(f.m->_scroll_x == 0); REQUIRE(f.caretInView());
            f.key("Home"); REQUIRE(f.m->_cur_col == 0);
            f.m->_cur_col = 40; f.key("Shift+End");
            REQUIRE(f.m->_hasSelection()); REQUIRE(f.m->_selLoCol() == 40); REQUIRE(f.m->_selHiCol() == (int64_t)LONG.size());
            f.key("Left"); f.m->_cur_col = 40; f.key("Shift+Home");
            REQUIRE(f.m->_selLoCol() == 0); REQUIRE(f.m->_selHiCol() == 40);
            f.check();
        }
        // wrapping: the row is a piece of the line
        Field f(300, 400, "short\n" + LONG + "\nlast", true);
        const auto st = f.m->_rowsOf(1);
        REQUIRE(st.size() >= 3);
        const int64_t p = f.m->style.padding;
        for (size_t r = 0; r < st.size(); ++r) {
            INFO("row " << r);
            const bool lastRow = r + 1 == st.size();
            const int64_t rs = st[r], re = lastRow ? (int64_t)LONG.size() : st[r + 1];
            const int64_t mid = _ui_u8_snap(LONG, (rs + re) / 2);
            f.m->_cur_line = 1; f.m->_cur_col = mid; f.m->_setTrail(false); f.m->_dirty = true; f.win->run();
            const int64_t y = f.caretY();
            f.key("End");                                            // was: the end of the whole line, rows away
            REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == re);
            REQUIRE(f.m->_caretRow(st) == (int64_t)r);               // shown at the END of this row, not the start of the next
            REQUIRE(f.caretY() == y); REQUIRE(f.caretInView());
            if (!lastRow) REQUIRE(f.caretX() > p + f.m->_viewW() / 2);   // a full row ends over on the right, not at the left margin
            f.key("End");                                            // again: on to the end of the line
            REQUIRE(f.m->_cur_col == (int64_t)LONG.size());
            f.m->_cur_col = mid; f.m->_setTrail(false); f.m->_dirty = true; f.win->run();
            f.key("Home");
            REQUIRE(f.m->_cur_col == rs); REQUIRE(f.m->_caretRow(st) == (int64_t)r); REQUIRE(f.caretY() == y);
            REQUIRE(f.caretX() == p);
            f.key("Home");                                           // again: on to the start of the line
            REQUIRE(f.m->_cur_col == 0);
            // Shift+End / Shift+Home select to the ends of the row
            f.m->_cur_col = mid; f.m->_setTrail(false); f.key("Shift+End");
            REQUIRE(f.m->_selLoCol() == mid); REQUIRE(f.m->_selHiCol() == re); REQUIRE(f.m->_selLoLine() == 1); REQUIRE(f.m->_selHiLine() == 1);
            f.key("Left"); f.m->_cur_col = mid; f.m->_setTrail(false); f.key("Shift+Home");
            REQUIRE(f.m->_selLoCol() == rs); REQUIRE(f.m->_selHiCol() == mid);
            f.key("Left");
            // End then Home is the row's two ends; Down from the end of a row goes to the row
            // below at that x (or its end, if it is shorter), and Up comes back to the end
            f.m->_cur_col = mid; f.m->_setTrail(false); f.key("End"); f.key("Home");
            REQUIRE(f.m->_cur_col == rs);
            if (r + 2 < st.size()) {
                f.key("End"); const int64_t xe = f.caretX(); f.key("Down");
                REQUIRE(f.m->_caretRow(st) == (int64_t)r + 1);
                REQUIRE((std::llabs(f.caretX() - xe) <= f.m->_fontPx() || f.m->_cur_col == st[r + 2]));
                f.key("Up");
                REQUIRE(f.m->_caretRow(st) == (int64_t)r); REQUIRE(f.m->_cur_col == re);
            }
            // a key that is not a row movement shows the same position where it normally is
            if (!lastRow) {
                f.m->_cur_col = mid; f.m->_setTrail(false); f.key("End"); f.key("Right"); f.key("Left");
                REQUIRE(f.m->_cur_col == re); REQUIRE(f.m->_caretRow(st) == (int64_t)r + 1);
            }
            f.check();
        }
        // typing at the end of a row goes in at that position
        f.m->_cur_line = 1; f.m->_cur_col = st[0] + 3; f.m->_setTrail(false); f.key("End"); f.key("X");
        REQUIRE(f.m->_lines[1].substr(st[1], 1) == "X"); f.check();
    }
}

TEST_CASE("multiline: PageUp and PageDown move a screenful of rows, and the view with them", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& face : faces()) for (bool wrap : {false, true}) {
        ThemeFont t(face); INFO("face '" << face << "' wrap " << wrap);
        std::string doc; for (int i = 0; i < 60; ++i) doc += "Row " + std::to_string(i) + (i % 5 == 0 ? ": " + LONG : std::string(": a line of ordinary length")) + "\n";
        Field f(320, 200, doc + "the end", wrap);
        const int64_t lh = f.m->_lineH(), p = f.m->style.padding;
        const int64_t page = std::max<int64_t>(1, (200 - 2 * p) / lh - 1);
        auto row = [&] { auto& st = f.m->_rowsOf(f.m->_cur_line); return f.m->_rowTop(f.m->_cur_line) + f.m->_caretRow(st); };
        f.m->_cur_line = 1; f.m->_cur_col = 9; f.m->_scroll_y = 0; f.m->_dirty = true; f.win->run();
        const int64_t r0 = row(), x0 = f.caretX(), y0 = f.caretY();
        f.key("PageDown");                                           // was: nothing at all
        REQUIRE(row() == r0 + page);
        REQUIRE(f.m->_scroll_y == page * lh);                        // the view went with it ...
        REQUIRE(f.caretY() == y0);                                   // ... so the caret is where it was on screen
        REQUIRE(f.caretInView());
        f.key("PageDown"); REQUIRE(row() == r0 + 2 * page); REQUIRE(f.caretInView());
        f.key("PageUp"); f.key("PageUp");
        REQUIRE(row() == r0); REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == 9);   // and back to the very place
        REQUIRE(f.m->_scroll_y == 0);
        if (!wrap) REQUIRE(f.caretX() == x0);
        // to the bottom: the last press that cannot move a page goes to the last row, the next to the end of the text
        for (int i = 0; i < 200; ++i) { f.key("PageDown"); REQUIRE(f.caretInView()); }
        REQUIRE(f.m->_cur_line == (int64_t)f.m->_lines.size() - 1);
        REQUIRE(f.m->_cur_col == (int64_t)f.m->_lines.back().size());
        REQUIRE(f.m->_scroll_y == f.m->_contentH() - f.m->_frame_h);
        for (int i = 0; i < 200; ++i) { f.key("PageUp"); REQUIRE(f.caretInView()); }
        REQUIRE(f.m->_cur_line == 0); REQUIRE(f.m->_cur_col == 0); REQUIRE(f.m->_scroll_y == 0);
        // Shift+PageDown selects the page
        f.key("Shift+PageDown");
        REQUIRE(f.m->_hasSelection()); REQUIRE(f.m->_selLoLine() == 0); REQUIRE(f.m->_selLoCol() == 0);
        REQUIRE(row() == page);
        f.key("Shift+PageUp"); REQUIRE(row() == 0);
        f.key("Left");
        // Ctrl+Home / Ctrl+End: the ends of the whole text
        f.key("Ctrl+End");
        REQUIRE(f.m->_cur_line == (int64_t)f.m->_lines.size() - 1); REQUIRE(f.m->_cur_col == (int64_t)f.m->_lines.back().size());
        REQUIRE_FALSE(f.m->_hasSelection()); REQUIRE(f.caretInView());
        f.key("Ctrl+Home");
        REQUIRE(f.m->_cur_line == 0); REQUIRE(f.m->_cur_col == 0); REQUIRE(f.m->_scroll_y == 0);
        f.key("Right"); f.key("Right"); f.key("Ctrl+Shift+End");
        REQUIRE(f.m->_hasSelection()); REQUIRE(f.m->_selLoLine() == 0); REQUIRE(f.m->_selLoCol() == 2);
        REQUIRE(f.m->_selHiLine() == (int64_t)f.m->_lines.size() - 1);
        f.key("Ctrl+Shift+Home");
        REQUIRE(f.m->_cur_line == 0); REQUIRE(f.m->_cur_col == 0);
        f.check();
    }
}

// ── scrollbars ───────────────────────────────────────────────────────────────────
// A press / move / release the way a window delivers them: the press in field-local
// coordinates (with the window's alongside), the moves in window coordinates.
static void press(Field& f, int64_t lx, int64_t ly) { UIEvent e; e.x = lx; e.y = ly; e.wx = lx + 10; e.wy = ly + 10; f.m->onDragStart(e); f.win->run(); }
static void moveTo(Field& f, int64_t lx, int64_t ly) { UIEvent e; e.x = lx + 10; e.y = ly + 10; f.m->onDragMove(e); f.win->run(); }
static void release(Field& f) { UIEvent e; f.m->onDragEnd(e); f.win->run(); }

TEST_CASE("multiline: the vertical scrollbar can be dragged, and pressed on its track", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    std::string doc; for (int i = 0; i < 200; ++i) doc += "line " + std::to_string(i) + "\n";
    for (bool wrap : {false, true}) for (bool focused : {true, false}) {
        INFO("wrap " << wrap << " focused " << focused);
        Field f(300, 160, doc, wrap);
        f.m->_cur_line = 3; f.m->_cur_col = 2; f.m->_scroll_y = 0; f.m->_dirty = true; f.win->run();
        if (!focused) { f.m->blur(); drain(); f.win->run(); f.m->_scroll_y = 0; f.m->_dirty = true; f.win->run(); }
        REQUIRE(f.m->_focused == focused);
        const int64_t w = 300, h = 160;
        auto b = f.m->_vBar();
        REQUIRE(b.on); REQUIRE(b.thumbPos == b.track0); REQUIRE(b.thumbLen >= 20); REQUIRE(b.maxOff == f.m->_contentH() - h);
        REQUIRE(f.m->_barAt(w - 3, 40) == 1); REQUIRE(f.m->_barAt(w - 11, 40) == 0); REQUIRE(f.m->_barAt(40, 40) == 0);
        const int64_t span = b.trackLen - b.thumbLen;
        // catch the thumb and drag it: the view follows the pointer in proportion (was: an indicator only)
        press(f, w - 3, b.thumbPos + 6);
        REQUIRE(f.m->_sb_drag == 1); REQUIRE(f.m->_scroll_y == 0);                 // caught where it was pressed: no jump
        for (int64_t d : {int64_t(10), int64_t(37), span / 2, span - 1, span}) {
            moveTo(f, w - 3, b.thumbPos + 6 + d);
            REQUIRE(std::llabs(f.m->_scroll_y - (int64_t)std::llround((double)d / span * b.maxOff)) <= 1);
            REQUIRE(std::llabs(f.m->_vBar().thumbPos - (b.track0 + d)) <= 1);      // the thumb is under the pointer
        }
        REQUIRE(f.m->_scroll_y == b.maxOff);
        moveTo(f, w + 80, h + 500); REQUIRE(f.m->_scroll_y == b.maxOff);           // past the end, and off the bar sideways: held
        moveTo(f, -50, -500);       REQUIRE(f.m->_scroll_y == 0);
        moveTo(f, w - 3, b.thumbPos + 6 + 40);
        const int64_t at = f.m->_scroll_y; REQUIRE(at > 0);
        // while it is held it is drawn where the hit-test says it is, thicker and in the accent colour
        { auto hb = f.m->_vBar();
          REQUIRE(f.win->pixelAt(10 + w - 3, 10 + hb.thumbPos + hb.thumbLen / 2) != f.win->pixelAt(10 + w - 3, 10 + hb.thumbPos + hb.thumbLen + 8));
          REQUIRE(f.win->pixelAt(10 + w - 6, 10 + hb.thumbPos + hb.thumbLen / 2) == f.win->pixelAt(10 + w - 3, 10 + hb.thumbPos + hb.thumbLen / 2)); }
        release(f);
        REQUIRE(f.m->_sb_drag == 0); REQUIRE(f.m->_scroll_y == at);
        f.win->run(); f.win->run(); REQUIRE(f.m->_scroll_y == at);                  // and it stays there
        // none of it touched the caret, the selection or the focus
        REQUIRE(f.m->_cur_line == 3); REQUIRE(f.m->_cur_col == 2); REQUIRE_FALSE(f.m->_hasSelection());
        REQUIRE(f.m->_focused == focused);
        // a press on the track brings the thumb's middle to the pointer, and it can be dragged on from there
        const int64_t py = b.track0 + b.trackLen - b.thumbLen;                      // well below the thumb
        press(f, w - 2, py);
        { auto nb = f.m->_vBar(); REQUIRE(std::llabs(nb.thumbPos + nb.thumbLen / 2 - py) <= 1); REQUIRE(f.m->_sb_drag == 1); }
        const int64_t jumped = f.m->_scroll_y; REQUIRE(jumped > at);
        moveTo(f, w - 2, py - 20); REQUIRE(f.m->_scroll_y < jumped);
        release(f);
        // a click (press and release in place) on the bar does the same, through the window
        f.m->_scroll_y = 0; f.m->_dirty = true; f.win->run();
        f.win->fireClick(10 + w - 3, 10 + h - 20); f.win->run();
        REQUIRE(f.m->_scroll_y > 0); REQUIRE(f.m->_sb_drag == 0);
        REQUIRE(f.m->_cur_line == 3); REQUIRE(f.m->_cur_col == 2); REQUIRE(f.m->_focused == focused);
        // a click on the text still places the caret
        f.win->fireClick(10 + 40, 10 + 40); f.win->run();
        REQUIRE(f.m->_focused); REQUIRE(f.m->_cur_line != 3);
        // and typing brings the view back to the caret
        f.m->_cur_line = 0; f.m->_cur_col = 0; f.m->_dirty = true; f.win->run();
        press(f, w - 3, h - 10); release(f); REQUIRE(f.m->_scroll_y > 0);
        f.key("x"); REQUIRE(f.caretInView());
        f.check();
    }
}

TEST_CASE("multiline: the horizontal scrollbar can be dragged, and there is none when wrapping", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    for (const std::string& face : faces()) {
        ThemeFont t(face); INFO("face '" << face << "'");
        Field f(300, 120, "short\n" + LONG + "\nlast", false);
        f.m->_cur_line = 0; f.m->_cur_col = 2; f.m->_dirty = true; f.win->run(); f.win->run();
        const int64_t w = 300, h = 120;
        auto b = f.m->_hBar();
        REQUIRE(b.on); REQUIRE(f.m->_scroll_x == 0); REQUIRE(b.thumbPos == b.track0);
        REQUIRE(b.maxOff == f.m->_table(1).back() + 2 - f.m->_viewW());            // the long line's width, and the caret
        REQUIRE_FALSE(f.m->_vBar().on);
        REQUIRE(f.m->_barAt(40, h - 3) == 2); REQUIRE(f.m->_barAt(40, h - 11) == 0);
        const int64_t span = b.trackLen - b.thumbLen;
        press(f, b.thumbPos + 5, h - 3);
        REQUIRE(f.m->_sb_drag == 2); REQUIRE(f.m->_scroll_x == 0);
        moveTo(f, b.thumbPos + 5 + span / 2, h - 3);
        REQUIRE(std::llabs(f.m->_scroll_x - b.maxOff / 2) <= b.maxOff / std::max<int64_t>(1, span) + 2);   // half way, to a pixel of the track
        moveTo(f, b.thumbPos + 5 + span + 300, -200);
        REQUIRE(f.m->_scroll_x == b.maxOff);                                       // the end of the long line is in view
        { int64_t p = f.m->style.padding;                                          // ... and its last character is drawn inside the field
          REQUIRE(p + f.m->_table(1).back() - f.m->_scroll_x <= w - p); }
        release(f);
        REQUIRE(f.m->_sb_drag == 0); REQUIRE(f.m->_scroll_x == b.maxOff);
        f.win->run(); REQUIRE(f.m->_scroll_x == b.maxOff);
        REQUIRE(f.m->_cur_line == 0); REQUIRE(f.m->_cur_col == 2); REQUIRE_FALSE(f.m->_hasSelection());
        // a press on its track
        press(f, b.track0 + 3, h - 2); REQUIRE(f.m->_scroll_x == 0); release(f);
        // a click on the text while scrolled lands on the character under it
        press(f, b.thumbPos + 5, h - 3); moveTo(f, b.thumbPos + 5 + span / 3, h - 3); release(f);
        REQUIRE(f.m->_scroll_x > 0);
        { const auto offs = f.m->_table(1); const int64_t p = f.m->style.padding, lh = f.m->_lineH();
          int64_t k = 0; while (k < (int64_t)offs.size() - 1 && offs[k] - f.m->_scroll_x < 60) ++k;
          k = _ui_u8_snap(f.m->_lines[1], k);
          UIEvent e; e.x = p + offs[k] - f.m->_scroll_x; e.y = p + lh + lh / 2; f.m->onClick(e);
          REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == k); }
        // wrapping: nothing to scroll sideways, so no bar — the bottom edge is text again
        f.m->setWrap(true); drain(); f.win->run(); f.win->run();
        REQUIRE_FALSE(f.m->_hBar().on); REQUIRE(f.m->_barAt(40, h - 3) == 0);
        f.check();
    }
    // both bars at once: each answers in its own strip, and the corner is the vertical one's
    std::string doc; for (int i = 0; i < 80; ++i) doc += (i % 3 == 0 ? LONG : std::string("row")) + "\n";
    Field f(300, 160, doc, false);
    f.m->_cur_line = 0; f.m->_cur_col = 0; f.m->_scroll_y = 0; f.m->_dirty = true; f.win->run(); f.win->run();
    REQUIRE(f.m->_vBar().on); REQUIRE(f.m->_hBar().on);
    REQUIRE(f.m->_barAt(297, 80) == 1); REQUIRE(f.m->_barAt(150, 157) == 2); REQUIRE(f.m->_barAt(297, 157) == 1);
    press(f, 297, 100); moveTo(f, 297, 130); release(f); REQUIRE(f.m->_scroll_y > 0); REQUIRE(f.m->_scroll_x == 0);
    const int64_t sy = f.m->_scroll_y;
    press(f, 150, 157); moveTo(f, 220, 157); release(f); REQUIRE(f.m->_scroll_x > 0); REQUIRE(f.m->_scroll_y == sy);
    f.check();
}

TEST_CASE("multiline: with nothing to scroll there is no bar, and the edges are text", "[ui][multiline]") {
    if (!have_default_face()) SKIP("no default font file on this machine");
    Field f(300, 160, "one\ntwo\nthree", false);
    REQUIRE_FALSE(f.m->_vBar().on); REQUIRE_FALSE(f.m->_hBar().on);
    REQUIRE(f.m->_barAt(297, 40) == 0); REQUIRE(f.m->_barAt(40, 157) == 0);
    const int64_t p = f.m->style.padding, lh = f.m->_lineH();
    press(f, 297, p + lh + 2); REQUIRE(f.m->_sb_drag == 0);
    REQUIRE(f.m->_cur_line == 1); REQUIRE(f.m->_cur_col == 3);                      // a press at the right edge is the end of that line
    release(f);
    // a field too small to hold a bar has none, and does not misbehave
    Field tiny(60, 24, "a\nb\nc\nd\ne\nf", false);
    REQUIRE_FALSE(tiny.m->_vBar().on);
    press(tiny, 58, 10); moveTo(tiny, 58, 400); release(tiny); tiny.check();
}
