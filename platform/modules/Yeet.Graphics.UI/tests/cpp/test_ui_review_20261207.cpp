// test_ui_review_20261207.cpp — regression tests for the review of
// Yeet.Graphics.UI, on the
// headless window. The windowed backend's findings (U-4, U-6, U-10) are in
// test_ui_window_review_20261207.cpp.
//
// The last case is a fuzzer: random hostile operations on a tree holding every widget
// kind. It asserts nothing itself — on the ASan/UBSan lane the sanitizers are the
// assertion (before the review they reported dozens of overflow sites and one
// out-of-bounds copy from it).

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_headless.h"

#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <random>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::UI;

static void drainUI() { UIQueue::instance().drain(); }
static std::string tmpdir() {
    char t[] = "/tmp/yeet_ui_review_XXXXXX"; REQUIRE(::mkdtemp(t) != nullptr); return t;
}
static void write_png(const std::string& path, int w, int h, int64_t rgba) {
    auto b = ::Yeet::Graphics::Bitmap::Bitmap::blank(w, h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) b->setPixel(x, y, rgba);
    auto bytes = b->toBytes("png");
    FILE* f = ::fopen(path.c_str(), "wb"); REQUIRE(f != nullptr);
    ::fwrite(bytes._buf.data(), 1, bytes._buf.size(), f); ::fclose(f);
}

// ── U-1: numbers from outside ────────────────────────────────────────────────────
TEST_CASE("UI U-1: sizes and offsets are bounded where they come in", "[ui][review]") {
    const int64_t BIG = INT64_MAX, SMALL = INT64_MIN;
    auto win = Window::create("", 300, 300);
    auto v = std::make_shared<VerticalList>(); auto g = std::make_shared<GridContainer>();
    auto sv = std::make_shared<ScrollView>(); auto sp = std::make_shared<Splitter>(); auto tv = std::make_shared<TabView>();
    auto ls = std::make_shared<SelectList>(); auto spc = std::make_shared<Spacer>(); auto z = std::make_shared<ZStack>();
    for (int i = 0; i < 5; ++i) ls->addItem("row");
    v->addKid(ls); v->addKid(spc); g->addKid(std::make_shared<Label>()); sv->setChild(v);
    sp->setFirst(g); sp->setSecond(std::make_shared<Label>()); tv->addTab("a", std::make_shared<Label>());
    z->addKid(std::make_shared<Label>(), BIG, SMALL, BIG, BIG); z->addKidFlex(std::make_shared<Label>(), NAN, INFINITY, -INFINITY, 1e308);
    win->addChild(sv, 0, 0, 150, 150); win->addChild(sp, 150, 0, 150, 150); win->addChild(tv, 0, 150, 150, 150); win->addChild(z, 150, 150, 150, 150);
    win->addChild(std::make_shared<Label>(), BIG, BIG, BIG, BIG); win->addChildFlex(std::make_shared<Label>(), NAN, 1e300, -1e300, INFINITY);
    for (int64_t n : {BIG, SMALL, BIG - 1, SMALL + 1}) {
        v->setGap(n); v->setPadding(n); g->setGap(n); g->setPadding(n); g->setColumns(n);
        tv->setTabHeight(n); sp->setDividerWidth(n); sp->setMinFirst(n); sp->setMinSecond(n);
        sv->setScrollbarWidth(n); sv->setContentHeight(n); sv->setContentWidth(n); sv->setStep(n);
        sv->kick(n); sv->scrollTo(n); sv->scroll(n); sv->tick(); spc->setFixed(n); ls->scrollWheel(n);
        win->fireClick(n, n);
        drainUI(); win->run();
    }
    sv->kickBy(NAN); sv->kickBy(INFINITY); sv->kickBy(1e300); sv->tick(); drainUI(); win->run();
    REQUIRE(v->_gap <= _UI_PX_MAX);  REQUIRE(v->_gap >= 0);
    REQUIRE(g->_columns >= 1);       REQUIRE(g->_columns <= 4096);
    REQUIRE(sv->_content_h <= _UI_PX_MAX);
    REQUIRE(std::isfinite(sv->_velocity));
    REQUIRE(_ui_px(BIG) == _UI_PX_MAX);  REQUIRE(_ui_px(SMALL) == -_UI_PX_MAX);  REQUIRE(_ui_px0(SMALL) == 0);
    REQUIRE(_ui_d2px(NAN) == 0);  REQUIRE(_ui_d2px(1e300) == _UI_PX_MAX);  REQUIRE(_ui_d2px(-INFINITY) == -_UI_PX_MAX);
}

TEST_CASE("UI U-1: a value that is not a number is refused, not turned into an extreme", "[ui][review]") {
    auto pb = std::make_shared<ProgressBar>(); pb->setValue(0.25); drainUI();
    pb->setValue(NAN); drainUI();
    REQUIRE(pb->_value == Catch::Approx(0.25));           // NaN used to read as a full bar

    auto s = std::make_shared<Slider>(); s->setMinMax(0, 100); s->setValue(40); drainUI();
    s->setValue(NAN); s->setMin(NAN); s->setMax(INFINITY); s->setMinMax(-INFINITY, NAN); drainUI();
    REQUIRE(s->getValue() == Catch::Approx(40.0));        // NaN used to read as the maximum
    s->setMinMax(5, 5); s->setValue(5); drainUI();
    REQUIRE(std::isfinite(s->getValue()));                // min == max is 0/0

    auto sp = std::make_shared<Splitter>(); sp->setSplitRatio(0.3); drainUI();
    sp->setSplitRatio(NAN); drainUI();
    REQUIRE(sp->_ratio == Catch::Approx(0.3));

    auto n = std::make_shared<NumberInput>(); n->setValue(7); drainUI();
    n->setValue(NAN); n->setMin(NAN); n->setMax(NAN); n->setStep(NAN); n->setStep(INFINITY); drainUI();
    REQUIRE(n->getValue() == Catch::Approx(7.0));
    REQUIRE(n->_step == Catch::Approx(1.0));
}

// ── U-2: NumberInput's decimals ──────────────────────────────────────────────────
TEST_CASE("UI U-2: setDecimals: cannot ask the formatter for billions of digits", "[ui][review]") {
    auto win = Window::create("", 200, 60);
    auto n = std::make_shared<NumberInput>(); win->addChild(n, 0, 0, 200, 30);
    for (int64_t d : {INT64_MAX, (int64_t)1 << 31, (int64_t)1 << 32, INT64_MIN, (int64_t)-1, (int64_t)1000000}) {
        n->setDecimals(d); n->setValue(3.5); drainUI(); win->run();
        REQUIRE(n->_decimals >= 0);  REQUIRE(n->_decimals <= 15);
        REQUIRE(n->_formatted().size() < 64);
    }
    n->setDecimals(2); n->setValue(3.14159); drainUI();
    REQUIRE(n->_formatted() == "3.14");
    // a whole-number field whose value does not fit an Int is still printed
    n->setDecimals(0); n->setMin(-1e300); n->setMax(1e300); n->setValue(1e300); drainUI(); win->run();
    REQUIRE(n->_formatted().size() > 100);
    REQUIRE(n->_formatted().find_first_not_of("0123456789") == std::string::npos);
    n->scrollWheel(INT64_MIN); n->scrollWheel(INT64_MAX);
}

// ── U-3: text positions are characters ───────────────────────────────────────────
TEST_CASE("UI U-3: the character helpers", "[ui][review]") {
    const std::string s = "a\xc3\xa9\xe6\x97\xa5\xf0\x9f\x98\x80z";      // a é 日 😀 z
    REQUIRE(_ui_u8_next(s, 0) == 1);  REQUIRE(_ui_u8_next(s, 1) == 3);  REQUIRE(_ui_u8_next(s, 3) == 6);
    REQUIRE(_ui_u8_next(s, 6) == 10); REQUIRE(_ui_u8_next(s, 10) == 11); REQUIRE(_ui_u8_next(s, 11) == 11);
    REQUIRE(_ui_u8_prev(s, 11) == 10); REQUIRE(_ui_u8_prev(s, 10) == 6); REQUIRE(_ui_u8_prev(s, 6) == 3);
    REQUIRE(_ui_u8_prev(s, 3) == 1);  REQUIRE(_ui_u8_prev(s, 1) == 0);  REQUIRE(_ui_u8_prev(s, 0) == 0);
    REQUIRE(_ui_u8_snap(s, 2) == 1);  REQUIRE(_ui_u8_snap(s, 8) == 6);  REQUIRE(_ui_u8_snap(s, 99) == 11);
    // text that is not UTF-8 is stepped over without reading outside it
    const std::string bad(40, '\x80');
    REQUIRE(_ui_u8_next(bad, 0) == 4);  REQUIRE(_ui_u8_prev(bad, 40) == 36);  REQUIRE(_ui_u8_snap(bad, 20) == 17);
    REQUIRE(_ui_u8_prev(bad, 999) == 36);  REQUIRE(_ui_u8_next(bad, -5) == 4);
    REQUIRE(_ui_u8_one_printable("a"));  REQUIRE(_ui_u8_one_printable("\xc3\xa9"));  REQUIRE(_ui_u8_one_printable("\xf0\x9f\x98\x80"));
    REQUIRE_FALSE(_ui_u8_one_printable(""));    REQUIRE_FALSE(_ui_u8_one_printable("ab"));
    REQUIRE_FALSE(_ui_u8_one_printable("\x7f")); REQUIRE_FALSE(_ui_u8_one_printable("\x1b"));
    REQUIRE_FALSE(_ui_u8_one_printable("\xff")); REQUIRE_FALSE(_ui_u8_one_printable("\xc3"));
    REQUIRE_FALSE(_ui_u8_one_printable("\xc3\x28")); REQUIRE_FALSE(_ui_u8_one_printable("\xc2\x85"));
}

TEST_CASE("UI U-3: TextInput moves and deletes by whole characters", "[ui][review]") {
    auto win = Window::create("", 300, 60);
    auto t = std::make_shared<TextInput>(); win->addChild(t, 0, 0, 300, 30);
    t->setText("caf\xc3\xa9"); win->run(); t->setFocus(); win->run();
    win->fireKey("Backspace");
    REQUIRE(t->getText() == "caf");                       // was "caf\xc3": half a character
    t->setText("\xe6\x97\xa5\xe6\x9c\xac"); win->run(); t->setFocus(); win->run();     // 日本
    win->fireKey("Left");            REQUIRE(t->_cursor == 3);
    win->fireKey("Left");            REQUIRE(t->_cursor == 0);
    win->fireKey("Right");           REQUIRE(t->_cursor == 3);
    win->fireKey("Delete");          REQUIRE(t->getText() == "\xe6\x97\xa5");
    win->fireKey("Shift+Left");      REQUIRE(t->_cursor == 0);
    win->fireKey("Backspace");       REQUIRE(t->getText().empty());
    // a key that is one character outside ASCII is typed; a broken one is not
    win->fireKey("\xc3\xa9");        REQUIRE(t->getText() == "\xc3\xa9");
    REQUIRE(t->_cursor == 2);
    win->fireKey("\xff");            REQUIRE(t->getText() == "\xc3\xa9");
    win->fireKey("\xf0\x9f\x98\x80"); REQUIRE(t->getText() == "\xc3\xa9\xf0\x9f\x98\x80");
    // the length limit is in bytes and a character is never cut to fit it
    t->setMaxLen(7); drainUI();
    win->fireKey("\xc3\xa9");        REQUIRE(t->getText().size() == 6);
    win->fireKey("a");               REQUIRE(t->getText().size() == 7);
    win->fireKey("b");               REQUIRE(t->getText().size() == 7);
    // a click lands on a boundary
    t->setText("\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"); win->run(); t->setFocus(); win->run();
    for (int x = 0; x < 120; x += 3) { UIEvent e; e.x = x; t->onClick(e); REQUIRE(t->_cursor % 3 == 0); }
}

TEST_CASE("UI U-3: MultiLineTextInput moves and deletes by whole characters", "[ui][review]") {
    auto win = Window::create("", 300, 120);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 0, 300, 120);
    m->setText("caf\xc3\xa9\nab"); win->run(); m->setFocus(); win->run();
    win->fireKey("Up");                                   // column 2 of "café"
    win->fireKey("End"); win->fireKey("Backspace");
    REQUIRE(m->getText() == "caf\nab");
    m->setText("\xe6\x97\xa5\xe6\x9c\xac\nx"); win->run(); m->setFocus(); win->run();
    // Up lands on a character boundary. Which one is now decided by where the caret IS
    // across (test_ui_multiline.cpp), not by its byte index — byte 1 is inside 日, and was
    // snapped back to 0 — so it is either side of 日, by the face's widths.
    win->fireKey("Up");               REQUIRE((m->_cur_col == 0 || m->_cur_col == 3));
    REQUIRE(m->_cur_line == 0);
    win->fireKey("Home");             REQUIRE(m->_cur_col == 0);
    win->fireKey("Right");            REQUIRE(m->_cur_col == 3);
    win->fireKey("Shift+Right");      REQUIRE(m->_cur_col == 6);
    win->fireKey("Left");             REQUIRE(m->_cur_col == 3);
    win->fireKey("Delete");           REQUIRE(m->getText() == "\xe6\x97\xa5\nx");
    win->fireKey("\xc3\xa9");         REQUIRE(m->getText() == "\xe6\x97\xa5\xc3\xa9\nx");
    win->fireKey("\x80");             REQUIRE(m->getText() == "\xe6\x97\xa5\xc3\xa9\nx");
}

// ── U-5, U-7: undo ───────────────────────────────────────────────────────────────
// A pause between keys is what ends a burst; the tests make one by clearing the time of
// the last edit rather than sleeping.
TEST_CASE("UI U-7: TextInput undo steps back one edit and redo returns", "[ui][review]") {
    auto win = Window::create("", 300, 60);
    auto t = std::make_shared<TextInput>(); win->addChild(t, 0, 0, 300, 30);
    t->setText("hello"); win->run(); t->setFocus(); win->run();
    win->fireKey("a");
    win->fireKey("Ctrl+z");  REQUIRE(t->getText() == "hello");
    win->fireKey("Ctrl+y");  REQUIRE(t->getText() == "helloa");      // was "hello": the last state had no entry
    win->fireKey("Ctrl+y");  REQUIRE(t->getText() == "helloa");
    t->setText("hello"); win->run(); t->setFocus(); win->run();
    win->fireKey("a"); t->_last_edit_ms = 0; win->fireKey("b"); t->_last_edit_ms = 0; win->fireKey("c");
    win->fireKey("Ctrl+z");  REQUIRE(t->getText() == "helloab");     // was "helloa": two steps at once
    win->fireKey("Ctrl+z");  REQUIRE(t->getText() == "helloa");
    win->fireKey("Ctrl+y");  REQUIRE(t->getText() == "helloab");
    win->fireKey("Ctrl+y");  REQUIRE(t->getText() == "helloabc");
    win->fireKey("Ctrl+z");  win->fireKey("Ctrl+z");  win->fireKey("Ctrl+z");  win->fireKey("Ctrl+z");
    REQUIRE(t->getText() == "hello");                                 // never past the first state
    // keys typed without a pause are one step
    win->fireKey("x"); win->fireKey("y"); win->fireKey("z");
    win->fireKey("Ctrl+z");  REQUIRE(t->getText() == "hello");
    win->fireKey("Ctrl+y");  REQUIRE(t->getText() == "helloxyz");
    // an edit after an undo discards what could have been redone
    win->fireKey("Ctrl+z"); t->_last_edit_ms = 0; win->fireKey("q");
    win->fireKey("Ctrl+y");  REQUIRE(t->getText() == "helloq");
    // a deletion is undone too
    t->_last_edit_ms = 0; win->fireKey("Backspace");  REQUIRE(t->getText() == "hello");
    win->fireKey("Ctrl+z");  REQUIRE(t->getText() == "helloq");
}

TEST_CASE("UI U-7: MultiLineTextInput undo steps back one edit and redo returns", "[ui][review]") {
    auto win = Window::create("", 300, 120);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 0, 300, 120);
    m->setText("hello"); win->run(); m->setFocus(); win->run();
    win->fireKey("a"); m->_last_edit_ms = 0; win->fireKey("Return"); m->_last_edit_ms = 0; win->fireKey("b");
    REQUIRE(m->getText() == "helloa\nb");
    win->fireKey("Ctrl+z");  REQUIRE(m->getText() == "helloa\n");
    win->fireKey("Ctrl+z");  REQUIRE(m->getText() == "helloa");
    win->fireKey("Ctrl+z");  REQUIRE(m->getText() == "hello");
    win->fireKey("Ctrl+z");  REQUIRE(m->getText() == "hello");
    win->fireKey("Ctrl+y");  win->fireKey("Ctrl+y");  win->fireKey("Ctrl+y");  win->fireKey("Ctrl+y");
    REQUIRE(m->getText() == "helloa\nb");
    REQUIRE(m->_cur_line == 1);
}

TEST_CASE("UI U-5: the undo history is bounded", "[ui][review]") {
    auto win = Window::create("", 300, 160);
    auto t = std::make_shared<TextInput>(); win->addChild(t, 0, 0, 300, 30); t->setMaxLen(1 << 20);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 40, 300, 120);
    t->setText(""); win->run(); t->setFocus(); win->run();
    for (int i = 0; i < 1000; ++i) { t->_last_edit_ms = 0; win->fireKey("a"); }
    REQUIRE(t->_undo_stack.size() <= _UI_UNDO_MAX_STEPS);
    win->fireKey("Ctrl+z");  REQUIRE(t->getText().size() == 999);
    // a large document: the steps together stay under the byte budget
    m->setText(std::string(2 << 20, 'x')); win->run(); m->setFocus(); win->run();
    for (int i = 0; i < 30; ++i) { m->_last_edit_ms = 0; win->fireKey("a"); }
    size_t held = 0; for (auto& u : m->_undo_stack) for (auto& l : u.lines) held += l.size();
    REQUIRE(held <= _UI_UNDO_MAX_BYTES + (3u << 20));
    REQUIRE(m->_undo_stack.size() >= 1);
    win->fireKey("Ctrl+z");  REQUIRE(m->getText().size() == (2u << 20) + 29);
}

// ── U-8: the file dialog ─────────────────────────────────────────────────────────
TEST_CASE("UI U-8: the file dialog opens on a directory that exists", "[ui][review]") {
    std::string d = tmpdir();
    { FILE* f = ::fopen((d + "/a.txt").c_str(), "w"); ::fclose(f); }
    auto is_dir = [](const std::string& p) { struct stat st{}; return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); };
    FileDialog fd;
    fd.show(FileDialog::OPEN, d + "/a.txt", "");                      REQUIRE(fd._current_path == d);
    fd.show(FileDialog::OPEN, d + "/no/such/place", "");             REQUIRE(fd._current_path == d);
    fd.show(FileDialog::OPEN, "/no_such_root_dir_yeet/x", "");        REQUIRE(fd._current_path == "/");
    fd.show(FileDialog::OPEN, std::string("/tmp\0/x", 7), "");        REQUIRE(is_dir(fd._current_path));
    REQUIRE(fd._current_path.find('\0') == std::string::npos);
    fd.show(FileDialog::OPEN, std::string(9000, 'x'), "");            REQUIRE(is_dir(fd._current_path));
    fd.show(FileDialog::OPEN, "some/relative/dir", "");               REQUIRE(fd._current_path[0] == '/');
    REQUIRE(is_dir(fd._current_path));
    fd.show(FileDialog::OPEN, d, "");                                 REQUIRE(fd._current_path == d);
    REQUIRE(fd._entries.size() == 2);                                 // ".." and a.txt
    ::unlink((d + "/a.txt").c_str()); ::rmdir(d.c_str());
}

TEST_CASE("UI U-8: the file dialog's name field edits whole characters and has a length", "[ui][review]") {
    FileDialog fd;
    fd.show(FileDialog::SAVE, "/tmp", "", "caf\xc3\xa9");
    fd.handleKey("Backspace");        REQUIRE(fd._filename_buf == "caf");
    fd.handleKey("\xc3\xa9");         REQUIRE(fd._filename_buf == "caf\xc3\xa9");
    fd.handleKey("Left");             REQUIRE(fd._fname_cursor == 3);
    fd.handleKey("Delete");           REQUIRE(fd._filename_buf == "caf");
    // the name can be replaced under the cursor: it is brought back inside first
    fd._filename_buf = "x"; fd._fname_cursor = 40;
    fd.handleKey("y");                REQUIRE(fd._filename_buf == "xy");
    fd._filename_buf = "\xe6\x97\xa5"; fd._fname_cursor = 2;
    fd.handleKey("z");                REQUIRE(fd._filename_buf == "z\xe6\x97\xa5");
    for (int i = 0; i < 2000; ++i) fd.handleKey("a");
    REQUIRE(fd._filename_buf.size() == 255);
}

// ── U-13: saving over a file that exists ──────────
TEST_CASE("UI U-13: the Save dialog asks before it returns a file that exists", "[ui][review]") {
    std::string d = tmpdir();
    { FILE* f = ::fopen((d + "/exists.txt").c_str(), "w"); ::fclose(f); }
    REQUIRE(::mkdir((d + "/sub").c_str(), 0755) == 0);
    REQUIRE(::symlink("/nonexistent/target", (d + "/dangling").c_str()) == 0);
    std::vector<std::string> results;
    auto h = std::make_shared<EventHandler>([&](UIEvent e) { results.push_back(e.stringValue); });
    FileDialog fd; fd._on_result = h;
    auto reopen = [&](const std::string& name) { results.clear(); fd.show(FileDialog::SAVE, d, "", name); };

    // a new name is returned at once
    reopen("new.txt"); fd.handleKey("Return");
    REQUIRE(results == std::vector<std::string>{d + "/new.txt"});  REQUIRE_FALSE(fd._open);

    // an existing one: the first Return asks, the second answers yes
    reopen("exists.txt"); fd.handleKey("Return");
    REQUIRE(results.empty());  REQUIRE(fd._open);  REQUIRE(fd.awaitingReplace());
    fd.handleKey("Return");
    REQUIRE(results == std::vector<std::string>{d + "/exists.txt"});  REQUIRE_FALSE(fd._open);  REQUIRE_FALSE(fd.awaitingReplace());

    // Escape withdraws the question and leaves the dialog open; a second Escape cancels
    reopen("exists.txt"); fd.handleKey("Return"); REQUIRE(fd.awaitingReplace());
    fd.handleKey("Escape");
    REQUIRE(fd._open);  REQUIRE_FALSE(fd.awaitingReplace());  REQUIRE(results.empty());
    fd.handleKey("Escape");
    REQUIRE_FALSE(fd._open);  REQUIRE(results == std::vector<std::string>{""});

    // editing the name withdraws it: the question is about the name it was asked for
    reopen("exists.txt"); fd.handleKey("Return"); REQUIRE(fd.awaitingReplace());
    fd.handleKey("2");
    REQUIRE_FALSE(fd.awaitingReplace());
    fd.handleKey("Return");
    REQUIRE(results == std::vector<std::string>{d + "/exists.txt2"});
    reopen("exists.txt"); fd.handleKey("Return"); fd.handleKey("Backspace"); fd.handleKey("t"); 
    REQUIRE_FALSE(fd.awaitingReplace());
    fd.handleKey("Return");                                            // the same name again: asked again
    REQUIRE(results.empty());  REQUIRE(fd.awaitingReplace());

    // the buttons: the left one withdraws ("Keep"), the right one confirms ("Replace")
    const int64_t W = 900, H = 700;
    int64_t dx = fd._dlg_x(W), dy = fd._dlg_y(H);
    int64_t by = dy + FileDialog::DLG_H - FileDialog::BTN_H / 2;
    reopen("exists.txt");
    fd.onClick(dx + FileDialog::DLG_W * 3 / 4, by, W, H);              // Save
    REQUIRE(fd.awaitingReplace());  REQUIRE(results.empty());
    fd.onClick(dx + FileDialog::DLG_W / 4, by, W, H);                  // Keep
    REQUIRE(fd._open);  REQUIRE_FALSE(fd.awaitingReplace());  REQUIRE(results.empty());
    fd.onClick(dx + FileDialog::DLG_W * 3 / 4, by, W, H);              // Save
    fd.onClick(dx + FileDialog::DLG_W * 3 / 4, by, W, H);              // Replace
    REQUIRE(results == std::vector<std::string>{d + "/exists.txt"});
    reopen("exists.txt");
    fd.onClick(dx + FileDialog::DLG_W * 3 / 4, by, W, H);
    fd.onClick(dx + FileDialog::DLG_W / 2, dy + 60, W, H);             // a click elsewhere in the dialog withdraws it
    REQUIRE_FALSE(fd.awaitingReplace());  REQUIRE(fd._open);
    fd.onClick(dx + FileDialog::DLG_W / 4, by, W, H);                  // and now the left button is Cancel
    REQUIRE_FALSE(fd._open);  REQUIRE(results == std::vector<std::string>{""});

    // a name that is a folder opens the folder; a dangling link counts as existing
    reopen("sub"); fd.handleKey("Return");
    REQUIRE(fd._open);  REQUIRE(results.empty());  REQUIRE(fd._current_path == d + "/sub");  REQUIRE(fd._filename_buf.empty());
    reopen("dangling"); fd.handleKey("Return");
    REQUIRE(fd.awaitingReplace());

    // the question is drawn, and Open mode never asks
    {
        auto win = Window::create("", W, H);
        auto ov = FileDialogOverlay::makeSave(h, "exists.txt", d); win->attachOverlay(ov); win->run();
        win->fireKey("Return"); win->run();
        REQUIRE(ov->_dlg.awaitingReplace());
        results.clear(); win->fireKey("Return"); win->run();
        REQUIRE(results == std::vector<std::string>{d + "/exists.txt"});
    }
    results.clear(); fd.show(FileDialog::OPEN, d, "");
    for (size_t k = 0; k < fd._entries.size(); ++k) if (fd._entries[k].name == "exists.txt") fd._selected = (int64_t)k;
    fd.handleKey("Return");
    REQUIRE(results == std::vector<std::string>{d + "/exists.txt"});

    for (const char* n : {"exists.txt", "dangling"}) ::unlink((d + "/" + n).c_str());
    ::rmdir((d + "/sub").c_str()); ::rmdir(d.c_str());
}

// ── U-9: pictures on disk ────────────────────────────────────────────────────────
TEST_CASE("UI U-9: the picture cache opens regular files only, notices changes, and has a budget", "[ui][review]") {
    std::string d = tmpdir();
    auto& cache = _UIImageCache::get();
    // not a regular file: never opened (a FIFO would block here for ever)
    REQUIRE(::mkfifo((d + "/fifo").c_str(), 0644) == 0);
    REQUIRE(cache.find(d + "/fifo") == nullptr);
    REQUIRE(cache.find(d) == nullptr);
    REQUIRE(cache.find("/dev/zero") == nullptr);
    REQUIRE(cache.find("") == nullptr);
    REQUIRE(cache.find(std::string("/tmp\0x", 6)) == nullptr);
    REQUIRE(cache.find(d + "/missing.png") == nullptr);
    // not a picture
    { FILE* f = ::fopen((d + "/text.png").c_str(), "w"); ::fputs("this is not a PNG", f); ::fclose(f); }
    REQUIRE(cache.find(d + "/text.png") == nullptr);
    // a picture; then the file changes
    write_png(d + "/p.png", 8, 8, 0xFF0000FF);
    const BLImage* a = cache.find(d + "/p.png");
    REQUIRE(a != nullptr);  REQUIRE(a->width() == 8);
    write_png(d + "/p.png", 16, 4, 0x00FF00FF);
    REQUIRE(cache.find(d + "/p.png")->width() == 8);                  // looked at again at most once a second
    cache._map[d + "/p.png"].checked_ms = 0;
    const BLImage* b = cache.find(d + "/p.png");
    REQUIRE(b != nullptr);  REQUIRE(b->width() == 16);                // was the first picture, for ever
    // a file that appears later is found (the failure is not remembered for ever either)
    cache._map[d + "/missing.png"].checked_ms = 0;
    write_png(d + "/missing.png", 4, 4, 0x0000FFFF);
    REQUIRE(cache.find(d + "/missing.png") != nullptr);
    // a picture whose header promises more than the pixel limit is not decoded — and
    // U-14: this file, a header and nothing after it, was a SIGSEGV inside Blend2D's PNG
    // reader. Pictures are decoded by Bitmap now; the shorter variants below crashed too.
    for (int extra : {0, 7, 24, 67}) {
        static const unsigned char h8[] = {0x89,'P','N','G',0x0d,0x0a,0x1a,0x0a, 0,0,0,13,'I','H','D','R', 0,0,0,8, 0,0,0,8, 8,6,0,0,0, 0,0,0,0};
        FILE* f = ::fopen((d + "/cut.png").c_str(), "wb"); ::fwrite(h8, 1, sizeof h8, f); for (int i = 0; i < extra; ++i) ::fputc(0, f); ::fclose(f);
        cache._map.erase(d + "/cut.png");
        REQUIRE(cache.find(d + "/cut.png") == nullptr);
    }
    ::unlink((d + "/cut.png").c_str());
    {   // a PNG signature and an IHDR claiming 20000 x 20000
        static const unsigned char hdr[] = {0x89,'P','N','G',0x0d,0x0a,0x1a,0x0a, 0,0,0,13,'I','H','D','R', 0,0,0x4e,0x20, 0,0,0x4e,0x20, 8,6,0,0,0, 0,0,0,0};
        FILE* f = ::fopen((d + "/huge.png").c_str(), "wb"); ::fwrite(hdr, 1, sizeof hdr, f); ::fclose(f);
        REQUIRE(cache.find(d + "/huge.png") == nullptr);
    }
    // the budget: 100 pictures of 4 MiB each do not all stay
    write_png(d + "/big.png", 1024, 1024, 0x112233FF);
    for (int i = 0; i < 100; ++i) {
        std::string p = d + "/big" + std::to_string(i) + ".png";
        REQUIRE(::link((d + "/big.png").c_str(), p.c_str()) == 0);
        REQUIRE(cache.find(p) != nullptr);
        REQUIRE(cache._total <= _UIImageCache::BUDGET_BYTES);
        ::unlink(p.c_str());
    }
    size_t sum = 0; for (auto& e : cache._map) sum += e.second.bytes;
    REQUIRE(sum == cache._total);
    // and the widget draws through it
    auto win = Window::create("", 64, 64);
    auto img = std::make_shared<Image>(); img->setFile(d + "/fifo"); win->addChild(img, 0, 0, 64, 64);
    win->run();                                                       // returns: the FIFO is not opened
    img->setFile(d + "/p.png"); img->setScaleMode("stretch"); drainUI(); win->run();
    REQUIRE((win->pixelAt(32, 32) & 0xFFFFFF) == 0x00FF00);
    for (const char* n : {"fifo", "text.png", "p.png", "missing.png", "huge.png", "big.png"}) ::unlink((d + "/" + n).c_str());
    ::rmdir(d.c_str());
}

// ── U-11: measuring text ─────────────────────────────────────────────────────────
TEST_CASE("UI U-11: text is measured by characters, and a line's offsets in one pass", "[ui][review]") {
    BLImage img(8, 8, BL_FORMAT_PRGB32); BLContext bl(img);
    RenderContext ctx(&bl, 0, 0, 8, 8, 8, 8);
    REQUIRE(ctx.textWidth("abcd", 14) == ctx.textWidth("\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", 14));      // éééé: was twice as wide
    // 日 measures as whatever the face draws for it (test_ui_caret.cpp). It was asserted to be two
    // cells here, but the default faces have no CJK and draw a one-cell box: the caret sat a cell right.
    REQUIRE(ctx.textWidth("\xe6\x97\xa5", 14) < ctx.textWidth("abc", 14));                             // not three, as it was per byte
    REQUIRE(ctx.textWidth("Hello", 14) == 42);                                                          // ASCII is unchanged
    REQUIRE(ctx.textWidth("", 14) == 0);
    for (const std::string& s : {std::string("plain text"), std::string("caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac \xf0\x9f\x98\x80!"), std::string("\x80\xff\xc3"), std::string()}) {
        std::vector<int64_t> offs; ctx.textOffsets(s, 13, offs);
        REQUIRE(offs.size() == s.size() + 1);
        for (size_t i = 0; i <= s.size(); ++i)             // at every character boundary the table is textWidth
            if ((size_t)_ui_u8_snap(s, (int64_t)i) == i) REQUIRE(offs[i] == ctx.textWidth(s.substr(0, i), 13));
        for (size_t i = 1; i <= s.size(); ++i) REQUIRE(offs[i] >= offs[i - 1]);
    }
    // a very long line is a frame, not a minute (the table was quadratic)
    auto win = Window::create("", 300, 120);
    auto m = std::make_shared<MultiLineTextInput>(); win->addChild(m, 0, 0, 300, 80);
    auto t = std::make_shared<TextInput>(); t->setMaxLen(1 << 30); win->addChild(t, 0, 80, 300, 30);
    m->setText(std::string(1 << 20, 'x')); t->setText(std::string(1 << 20, 'y')); win->run();
    m->setFocus(); win->run(); win->fireKey("a"); win->fireKey("Home"); win->fireKey("End");
    REQUIRE(m->_line_x_offsets[0].size() == (1u << 20) + 2);
    REQUIRE(t->_x_offsets.size() == (1u << 20) + 1);
}

// ── the fuzzer ───────────────────────────────────────────────────────────────────
static std::mt19937_64 R;
static int64_t I() { static const int64_t v[] = {-1,0,1,2,3,5,7,40,100,1000,100000,INT64_MIN,INT64_MAX,INT64_MIN+1,INT64_MAX-1,1LL<<31,(1LL<<31)-1,1LL<<32,-(1LL<<31),-(1LL<<32),1LL<<62,-2,-100}; return v[R()%(sizeof v/sizeof *v)]; }
static int64_t S() { return (int64_t)(R()%9) - 2; }                // small index
static double D() { static const double v[] = {NAN,INFINITY,-INFINITY,1e308,-1e308,0,-0.0,-1,0.5,1,2,100,1e-300,1e18,-1e18,9.3e18}; return v[R()%(sizeof v/sizeof *v)]; }
static std::string T() { static const std::string v[] = {"", "a", "hello world", "é", "日本語テキスト", "\xff\xfe\xfd", "a\nb\nc", std::string("a\0b",3), "😀😀", "\xe2\x82", "\xf0\x9f", std::string(5000,'x'), std::string(300,'\n'), "#zzz", "#12", "#11223344", "\t\r", "e\xcc\x81", "a b  c   d", std::string(2000,'\xc3')}; return v[R()%(sizeof v/sizeof *v)]; }
static std::string K() { static const std::string v[] = {"Return","Backspace","Delete","Left","Right","Up","Down","Home","End","Tab","Escape","Ctrl+a","Ctrl+c","Ctrl+v","Ctrl+x","Ctrl+z","Ctrl+y","Shift+Left","Shift+Right","Shift+Up","Shift+Down","Shift+Home","Shift+End","Ctrl+Left","Ctrl+Right","Ctrl+Shift+Left","Ctrl+Shift+Right","Ctrl+Home","Ctrl+End","Page_Up","Page_Down","Prior","Next","space"," ","a","Z","1","-",".","é","日","😀","\xff","","Ctrl+Backspace","Ctrl+Delete","Shift+Tab","F1","e","+","Shift+Page_Down","Ctrl+Shift+End","Ctrl+Shift+Home","Space","Ctrl+Z","Ctrl+Y","Ctrl+Shift+z","Ctrl+A","Ctrl+z","Ctrl+z","Ctrl+y"}; return v[R()%(sizeof v/sizeof *v)]; }
static int64_t C() { return (R()%3) ? (int64_t)(R()%400)-50 : _ui_px(I()); }
static UIEvent E() { UIEvent e; e.x = C(); e.y = C(); e.wx = C(); e.wy = C(); return e; }   // a window delivers pixel coordinates
static void drain() { UIQueue::instance().drain(); }
static void one(uint64_t seed, int mode) {
    R.seed(seed);
    int W = 300 + R()%200, H = 300 + R()%200; if (R()%10 == 0) { W = 1 + R()%5; H = 1 + R()%5; }
    auto win = Window::create("", W, H);
    auto v = std::make_shared<VerticalList>(); auto h = std::make_shared<HorizontalList>(); auto g = std::make_shared<GridContainer>();
    auto ex = std::make_shared<Expander>(); auto tv = std::make_shared<TabView>(); auto dd = std::make_shared<Dropdown>();
    auto sp = std::make_shared<Splitter>(); auto z = std::make_shared<ZStack>(); auto sv = std::make_shared<ScrollView>();
    auto img = std::make_shared<Image>(); auto rg = std::make_shared<RadioGroup>(); auto bd = std::make_shared<Badge>();
    auto spc = std::make_shared<Spacer>(); auto dv = std::make_shared<Divider>(); auto lb = std::make_shared<Label>();
    auto bt = std::make_shared<Button>(); auto pb = std::make_shared<ProgressBar>(); auto sl = std::make_shared<Slider>();
    auto cb = std::make_shared<Checkbox>(); auto tg = std::make_shared<Toggle>(); auto ni = std::make_shared<NumberInput>();
    auto ls = std::make_shared<SelectList>(); auto ti = std::make_shared<TextInput>(); auto ml = std::make_shared<MultiLineTextInput>();
    auto sb = std::make_shared<StatusBar>();
    std::vector<std::shared_ptr<UIElement>> all = {v,h,g,ex,tv,dd,sp,z,sv,img,rg,bd,spc,dv,lb,bt,pb,sl,cb,tg,ni,ls,ti,ml,sb};
    // a random tree: every widget lands in some container or directly in the window
    std::vector<std::shared_ptr<UIElement>> leaves = {dd,img,rg,bd,spc,dv,lb,bt,pb,sl,cb,tg,ni,ls,ti,ml,sb};
    std::shuffle(leaves.begin(), leaves.end(), R);
    size_t li = 0; auto next = [&]() -> std::shared_ptr<UIElement> { return li < leaves.size() ? leaves[li++] : nullptr; };
    if (mode == 0) {
        for (int i = 0; i < 3; ++i) if (auto e = next()) v->addKid(e);
        for (int i = 0; i < 3; ++i) if (auto e = next()) h->addKid(e);
        for (int i = 0; i < 3; ++i) if (auto e = next()) g->addKid(e);
        if (auto e = next()) ex->addContent(e);
        tv->addTab(T(), h); if (auto e = next()) tv->addTab(T(), e);
        sp->setFirst(g); sp->setSecond(ex);
        if (auto e = next()) z->addKid(e, 0, 0, 100, 40); if (auto e = next()) z->addKidFlex(e, 0.1, 0.1, 0.5, 0.5);
        sv->setChild(v);
        win->addChild(sv, 0, 0, W/2, H/2); win->addChild(tv, W/2, 0, W/2, H/2); win->addChild(sp, 0, H/2, W/2, H/2); win->addChild(z, W/2, H/2, W/4, H/2);
        int yy = 0; while (auto e = next()) { win->addChild(e, 3*W/4, H/2 + yy, W/4, 30); yy += 30; }
    } else {
        int yy = 0; for (auto& e : leaves) { win->addChild(e, 0, yy, W, 28); yy += 28; }
    }
    win->run();
    std::vector<std::function<void()>> ops = {
        [&]{ win->fireClick((R()%2) ? (int64_t)(R()%W) : I(), (R()%2) ? (int64_t)(R()%H) : I()); },
        [&]{ win->fireClick(R()%W, R()%H); }, [&]{ win->fireClick(R()%W, R()%H); },
        [&]{ win->fireKey(K()); }, [&]{ win->fireKey(K()); }, [&]{ win->fireKey(K()); }, [&]{ win->fireKey(T()); },
        [&]{ win->run(); }, [&]{ drain(); },
        [&]{ v->setGap(I()); }, [&]{ h->setGap(I()); }, [&]{ v->setPadding(I()); }, [&]{ h->setPadding(I()); }, [&]{ g->setGap(I()); }, [&]{ g->setPadding(I()); },
        [&]{ g->setColumns(I()); }, [&]{ g->setColumns(S()); }, [&]{ v->setClipsChildren(R()%2); },
        [&]{ ex->setTitle(T()); }, [&]{ ex->setExpanded(R()%2); }, [&]{ ex->toggle(); }, [&]{ if (R()%20==0) ex->clearContent(); },
        [&]{ tv->setTabHeight(I()); }, [&]{ tv->setActive(I()); }, [&]{ tv->setActive(S()); }, [&]{ tv->handleClick(E().x, E().y); }, [&]{ tv->handleHover(E().x, E().y, R()%2); },
        [&]{ if (R()%4==0) tv->addTab(T(), std::make_shared<Label>()); },
        [&]{ dd->addItem(T()); }, [&]{ if (R()%10==0) dd->clearItems(); }, [&]{ dd->setSelected(I()); }, [&]{ dd->setSelected(S()); }, [&]{ dd->setPlaceholder(T()); }, [&]{ dd->setMaxRows(I()); }, [&]{ dd->setMaxRows(S()); },
        [&]{ dd->onClick(E()); }, [&]{ dd->onHover(E()); }, [&]{ (void)dd->selectedItem(); (void)dd->selectedIndex(); },
        [&]{ sp->setSplitRatio(D()); }, [&]{ sp->setDividerWidth(I()); }, [&]{ sp->setMinFirst(I()); }, [&]{ sp->setMinSecond(I()); },
        [&]{ sv->setScrollbarWidth(I()); }, [&]{ sv->setContentHeight(I()); }, [&]{ sv->setContentWidth(I()); }, [&]{ sv->setOrientation(R()%2 ? "horizontal" : (R()%2 ? "vertical" : T())); },
        [&]{ sv->setStep(I()); }, [&]{ sv->kick(I()); }, [&]{ sv->kick(S()); }, [&]{ sv->kickBy(D()); }, [&]{ sv->scrollTo(I()); }, [&]{ sv->tick(); }, [&]{ sv->scroll(I()); }, [&]{ sv->scroll(S()*10); }, [&]{ sv->setPassthrough(R()%2); },
        [&]{ img->setFile(R()%2 ? T() : (R()%2 ? "/dev/zero" : "/tmp")); }, [&]{ img->setScaleMode(T()); },
        [&]{ rg->addOption(T()); }, [&]{ rg->setSelected(I()); }, [&]{ rg->setSelected(S()); }, [&]{ rg->onClick(E()); }, [&]{ rg->onHover(E()); }, [&]{ (void)rg->selectedItem(); },
        [&]{ bd->setText(T()); }, [&]{ bd->setColor(T()); }, [&]{ spc->setFixed(I()); }, [&]{ dv->setOrientation(T()); },
        [&]{ lb->setText(T()); }, [&]{ lb->setAlign(I()); }, [&]{ lb->setAlign(S()); }, [&]{ bt->setLabel(T()); }, [&]{ bt->onClick(E()); }, [&]{ bt->onHover(E()); }, [&]{ bt->setActive(R()%2); },
        [&]{ pb->setValue(D()); }, [&]{ pb->setShowLabel(R()%2); },
        [&]{ sl->setMin(D()); }, [&]{ sl->setMax(D()); }, [&]{ sl->setMinMax(D(), D()); }, [&]{ sl->setValue(D()); }, [&]{ sl->setOrientation(R()%2 ? "vertical" : T()); },
        [&]{ sl->onDragStart(E()); }, [&]{ sl->onDragMove(E()); }, [&]{ sl->onDragEnd(E()); }, [&]{ sl->onHover(E()); },
        [&]{ cb->setLabel(T()); }, [&]{ cb->onClick(E()); }, [&]{ tg->setLabel(T()); }, [&]{ tg->onClick(E()); }, [&]{ tg->setOn(R()%2); },
        [&]{ ni->setMin(D()); }, [&]{ ni->setMax(D()); }, [&]{ ni->setStep(D()); }, [&]{ ni->setDecimals(I()); }, [&]{ ni->setDecimals(S()); }, [&]{ ni->setValue(D()); }, [&]{ ni->onClick(E()); }, [&]{ ni->scrollWheel(I()); }, [&]{ ni->scrollWheel(S()); },
        [&]{ ni->setFocus(); }, [&]{ ni->handleKey(K()); }, [&]{ ni->handleKey(K()); }, [&]{ ni->handleKey(T()); }, [&]{ ni->blur(); },
        [&]{ ls->addItem(T()); }, [&]{ if (R()%10==0) ls->clearItems(); }, [&]{ ls->setSelected(I()); }, [&]{ ls->setSelected(S()); }, [&]{ ls->onClick(E()); }, [&]{ ls->handleKey(K()); }, [&]{ ls->onHover(E()); }, [&]{ ls->scrollWheel(I()); }, [&]{ ls->scrollWheel(S()); }, [&]{ (void)ls->selectedItem(); },
        [&]{ ti->setPlaceholder(T()); }, [&]{ ti->setMaxLen(I()); }, [&]{ ti->setMaxLen(S()); }, [&]{ ti->setText(T()); }, [&]{ ti->setFocus(); }, [&]{ ti->onClick(E()); }, [&]{ ti->onDragStart(E()); }, [&]{ ti->onDragMove(E()); }, [&]{ ti->onDragEnd(E()); },
        [&]{ ti->handleKey(K()); }, [&]{ ti->handleKey(K()); }, [&]{ ti->handleKey(K()); }, [&]{ ti->handleKey(T()); },
        [&]{ ml->setPlaceholder(T()); }, [&]{ ml->setText(T()); }, [&]{ ml->setFocus(); }, [&]{ ml->onClick(E()); }, [&]{ ml->onDragStart(E()); }, [&]{ ml->onDragMove(E()); }, [&]{ ml->onDragEnd(E()); },
        [&]{ ml->handleKey(K()); }, [&]{ ml->handleKey(K()); }, [&]{ ml->handleKey(K()); }, [&]{ ml->handleKey(T()); },
        [&]{ sb->setText(T()); }, [&]{ sb->addSection(T()); }, [&]{ sb->setSectionAt(I(), T()); }, [&]{ sb->setSectionAt(S(), T()); },
        [&]{ auto& e = all[R()%all.size()]; e->_enabled = R()%2; }, [&]{ auto& e = all[R()%all.size()]; e->_visible = R()%4 != 0; },
    };
    int n = 150 + R()%250;
    for (int i = 0; i < n; ++i) { ops[R()%ops.size()](); if (R()%4 == 0) { drain(); } if (R()%6 == 0) win->run(); }
    drain(); win->run();
}

TEST_CASE("UI: random hostile operations on every widget kind (the sanitizers are the assertion)", "[ui][review][fuzz]") {
    for (uint64_t seed = 1; seed <= 60; ++seed) one(seed, seed % 3 == 0 ? 1 : 0);
    SUCCEED();
}
