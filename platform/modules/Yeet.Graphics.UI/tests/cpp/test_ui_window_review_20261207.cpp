// test_ui_window_review_20261207.cpp — regression tests for the review of
// Yeet.Graphics.UI on the WINDOWED (XCB) backend: findings U-4, U-6, U-10 and U-12 in
// the adversarial review.
//
// The window's event handling had no tests: it needs a display. This file gives it
// one of its own — a private virtual X server (Xvfb), so nothing opens on the desktop
// of whoever runs the build — and delivers pointer and key events to the window with
// the core protocol's SendEvent, which the window cannot tell from real input. Where
// Xvfb is not installed the windowed checks are skipped, and say so.
//
// A standalone harness (its own main).

#include "yeet_graphics_ui.h"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::UI;

static int g_fail = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_fail; } } while (0)

// ── a private X server ─────────────────────────────────────────────────────────
static pid_t g_xvfb = -1;
static bool start_xvfb() {
    int fds[2];
    if (::pipe(fds) != 0) return false;
    g_xvfb = ::fork();
    if (g_xvfb == 0) {
        ::close(fds[0]);
        int devnull = ::open("/dev/null", 2);
        if (devnull >= 0) { ::dup2(devnull, 1); ::dup2(devnull, 2); }
        std::string fd = std::to_string(fds[1]);
        // -noreset: without it the server resets when its last client disconnects, and a
        // window opened during the reset is refused. PDEATHSIG: the server goes when the
        // test does, however the test ends.
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        ::execlp("Xvfb", "Xvfb", "-displayfd", fd.c_str(), "-screen", "0", "800x600x24", "-nolisten", "tcp", "-noreset", (char*)nullptr);
        ::_exit(127);
    }
    ::close(fds[1]);
    char buf[32] = {0};
    std::string num;
    for (;;) { ssize_t n = ::read(fds[0], buf, sizeof buf - 1); if (n <= 0) break; num.append(buf, (size_t)n); if (num.find('\n') != std::string::npos) break; }
    ::close(fds[0]);
    if (num.empty()) { int st; ::waitpid(g_xvfb, &st, 0); g_xvfb = -1; return false; }
    num.erase(num.find_last_not_of("\n ") + 1);
    ::setenv("DISPLAY", (":" + num).c_str(), 1);
    return true;
}
static void stop_xvfb() { if (g_xvfb > 0) { ::kill(g_xvfb, SIGKILL); int st; ::waitpid(g_xvfb, &st, 0); g_xvfb = -1; } }

// ── a window, and input for it ─────────────────────────────────────────────────
struct Harness {
    std::shared_ptr<Window> win;
    xcb_connection_t* c = nullptr;
    Harness(int w, int h) { win = Window::create("yeet ui review", w, h); c = xcb_connect(nullptr, nullptr); }
    ~Harness() { if (c) xcb_disconnect(c); }
    // let the server deliver what was sent, and the window handle it
    void pump() { xcb_flush(c); for (int i = 0; i < 4; ++i) { ::usleep(10000); win->_pollAndDispatch(); UIQueue::instance().drain(); } win->_redraw(); }
    void button(int x, int y, int b, bool press) {
        xcb_button_press_event_t e{}; e.response_type = press ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE;
        e.detail = (xcb_button_t)b; e.event = win->_win; e.event_x = (int16_t)x; e.event_y = (int16_t)y; e.same_screen = 1;
        e.state = press ? 0 : 0x100;
        xcb_send_event(c, 0, win->_win, press ? XCB_EVENT_MASK_BUTTON_PRESS : XCB_EVENT_MASK_BUTTON_RELEASE, (const char*)&e);
    }
    void move(int x, int y) {
        xcb_motion_notify_event_t e{}; e.response_type = XCB_MOTION_NOTIFY; e.event = win->_win;
        e.event_x = (int16_t)x; e.event_y = (int16_t)y; e.same_screen = 1;
        xcb_send_event(c, 0, win->_win, XCB_EVENT_MASK_POINTER_MOTION, (const char*)&e);
    }
    void click(int x, int y) { move(x, y); pump(); button(x, y, 1, true); pump(); button(x, y, 1, false); pump(); }
    void key(int keycode, int state = 0) {
        xcb_key_press_event_t e{}; e.response_type = XCB_KEY_PRESS; e.detail = (xcb_keycode_t)keycode; e.event = win->_win;
        e.state = (uint16_t)state; e.same_screen = 1;
        xcb_send_event(c, 0, win->_win, XCB_EVENT_MASK_KEY_PRESS, (const char*)&e); pump();
    }
};
static const int KEY_X = 53, KEY_C = 54, CTRL = 0x4;

typedef std::function<std::shared_ptr<UIElement>(std::shared_ptr<UIElement>)> Wrap;
static std::vector<std::pair<const char*, Wrap>> containers() {
    return {
        {"a VerticalList", [](std::shared_ptr<UIElement> e) { auto v = std::make_shared<VerticalList>(); v->addKid(e); return std::static_pointer_cast<UIElement>(v); }},
        {"a TabView panel", [](std::shared_ptr<UIElement> e) { auto t = std::make_shared<TabView>(); auto v = std::make_shared<VerticalList>(); v->addKid(e); t->addTab("a", v); return std::static_pointer_cast<UIElement>(t); }},
        {"a ScrollView", [](std::shared_ptr<UIElement> e) { auto s = std::make_shared<ScrollView>(); auto v = std::make_shared<VerticalList>(); v->addKid(e); s->setChild(v); return std::static_pointer_cast<UIElement>(s); }},
        {"a ZStack", [](std::shared_ptr<UIElement> e) { auto z = std::make_shared<ZStack>(); z->addKid(e, 20, 30, 200, 30); return std::static_pointer_cast<UIElement>(z); }},
        {"a Splitter's first pane", [](std::shared_ptr<UIElement> e) { auto s = std::make_shared<Splitter>(); auto v = std::make_shared<VerticalList>(); v->addKid(e); s->setFirst(v); s->setSecond(std::make_shared<Label>()); return std::static_pointer_cast<UIElement>(s); }},
        {"a Splitter's second pane", [](std::shared_ptr<UIElement> e) { auto s = std::make_shared<Splitter>(); auto v = std::make_shared<VerticalList>(); v->addKid(e); s->setFirst(std::make_shared<Label>()); s->setSecond(v); return std::static_pointer_cast<UIElement>(s); }},
        {"an Expander in a TabView", [](std::shared_ptr<UIElement> e) { auto t = std::make_shared<TabView>(); auto x = std::make_shared<Expander>(); x->setExpanded(true); x->addContent(e); auto v = std::make_shared<VerticalList>(); v->addKid(x); t->addTab("a", v); return std::static_pointer_cast<UIElement>(t); }},
    };
}

// U-6: an open Dropdown closes when the click goes somewhere else, whatever holds it.
static void test_dropdown_closes() {
    for (auto& [name, wrap] : containers()) {
        Harness h(500, 400);
        auto d = std::make_shared<Dropdown>(); d->addItem("one"); d->addItem("two"); d->addItem("three");
        h.win->addChild(wrap(d), 0, 0, 500, 400); h.pump(); h.pump();
        // find the widget: the first point, scanning down three columns, where a click opens it
        int ox = -1, oy = -1;
        for (int xx : {60, 300, 450}) { for (int yy = 1; yy < 399 && ox < 0; yy += 2) { h.click(xx, yy); if (d->_open) { ox = xx; oy = yy; } } if (ox >= 0) break; }
        if (ox < 0) { fprintf(stderr, "FAIL  the Dropdown in %s could not be opened\n", name); ++g_fail; continue; }
        // the second row of its popup still selects
        int rh = (int)d->_rowH();
        h.click(ox, oy - 1 + (int)d->_frame_h + 2 + rh + rh / 2);
        if (d->selectedIndex() != 1) { fprintf(stderr, "FAIL  in %s a click on the second popup row selected %ld\n", name, (long)d->selectedIndex()); ++g_fail; }
        // open it again and click far away
        if (!d->_open) h.click(ox, oy);
        CHECK(d->_open);
        h.click(490, 395);
        if (d->_open) { fprintf(stderr, "FAIL  U-6: the Dropdown in %s stays open after a click elsewhere\n", name); ++g_fail; }
        // a click on its own header still toggles it
        h.click(ox, oy); CHECK(d->_open);
        h.click(ox, oy); CHECK(!d->_open);
    }
    // two dropdowns: opening the second closes the first
    {
        Harness h(500, 400);
        auto a = std::make_shared<Dropdown>(); a->addItem("x"); auto b = std::make_shared<Dropdown>(); b->addItem("y");
        auto tv = std::make_shared<TabView>(); auto v = std::make_shared<VerticalList>(); v->addKid(a); tv->addTab("t", v);
        auto z = std::make_shared<ZStack>(); z->addKid(b, 0, 0, 200, 30);
        h.win->addChild(tv, 0, 0, 250, 400); h.win->addChild(z, 250, 0, 250, 400); h.pump(); h.pump();
        int ay = -1; for (int yy = 1; yy < 200 && ay < 0; yy += 2) { h.click(60, yy); if (a->_open) ay = yy; }
        CHECK(ay >= 0); CHECK(a->_open);
        h.click(300, 10);
        CHECK(b->_open);
        CHECK(!a->_open);
    }
}

// U-4: cut and copy reach the focused field wherever it is; a cut is an edit.
static void test_clipboard() {
    for (auto& [name, wrap] : containers()) {
        Harness h(500, 400);
        auto t = std::make_shared<TextInput>();
        int changes = 0; std::string last;
        t->setEventHandler(std::make_shared<EventHandler>([&](UIEvent e) { if (e.type == UIEventType::TextChanged) { ++changes; last = e.stringValue; } }));
        h.win->addChild(wrap(t), 0, 0, 500, 400); t->setText("hello"); h.pump(); h.pump();
        t->setFocus(); h.pump(); t->handleKey("Ctrl+a"); changes = 0;
        h.key(KEY_C, CTRL);
        if (h.win->_clipboard_text != "hello") { fprintf(stderr, "FAIL  U-4: Ctrl+C in a TextInput in %s copied \"%s\"\n", name, h.win->_clipboard_text.c_str()); ++g_fail; }
        CHECK(t->getText() == "hello");
        h.win->_clipboard_text.clear();
        h.key(KEY_X, CTRL);
        if (t->getText() != "" || h.win->_clipboard_text != "hello") { fprintf(stderr, "FAIL  U-4: Ctrl+X in a TextInput in %s left \"%s\" and copied \"%s\"\n", name, t->getText().c_str(), h.win->_clipboard_text.c_str()); ++g_fail; }
        CHECK(changes == 1);  CHECK(last == "");                       // the program hears of it
        t->handleKey("Ctrl+z");
        CHECK(t->getText() == "hello");                                // and it can be undone
        // paste (the text arrives from the selection owner; hand it in as the window does)
        t->handleKey("End"); changes = 0;
        h.win->_pasteText(" w\xc3\xb6rld\nagain");
        CHECK(t->getText() == "hello w\xc3\xb6rldagain");
        CHECK(changes == 1);
        t->handleKey("Ctrl+z");
        CHECK(t->getText() == "hello");
        // a paste that does not fit is cut between characters, never inside one
        t->setMaxLen(8); UIQueue::instance().drain(); t->handleKey("End");
        h.win->_pasteText("a\xc3\xb6\xc3\xb6");                         // 5 bytes into 3 free
        CHECK(t->getText() == "helloa\xc3\xb6");
    }
    // the multi-line field
    {
        Harness h(500, 400);
        auto m = std::make_shared<MultiLineTextInput>(); int changes = 0;
        m->setEventHandler(std::make_shared<EventHandler>([&](UIEvent e) { if (e.type == UIEventType::TextChanged) ++changes; }));
        auto tv = std::make_shared<TabView>(); tv->addTab("t", m);
        h.win->addChild(tv, 0, 0, 500, 400); m->setText("one\ntwo"); h.pump(); h.pump();
        m->setFocus(); h.pump(); m->handleKey("Ctrl+a"); changes = 0;
        h.key(KEY_X, CTRL);
        CHECK(m->getText() == "");  CHECK(h.win->_clipboard_text == "one\ntwo");  CHECK(changes == 1);
        m->handleKey("Ctrl+z");
        CHECK(m->getText() == "one\ntwo");
        h.win->_pasteText("\nthree"); 
        CHECK(m->getText() == "one\ntwo\nthree");  CHECK(changes >= 2);
    }
}

// U-10: a window with no display takes the size hints without touching X.
static void test_headless_hints() {
    auto w = Window::create("", 300, 200);
    w->setMinSize(200, 100); w->setFixedSize(200, 100);
    w->setMinSize(INT64_MIN, INT64_MAX); w->setFixedSize(INT64_MAX, INT64_MIN);
    CHECK(w->pixelAt(1, 1) != 0);
}
static void test_window_hints() {
    Harness h(300, 200);
    h.win->setMinSize(INT64_MIN, INT64_MAX); h.win->setFixedSize(INT64_MAX, INT64_MIN); h.win->setMinSize(100, 80);
    h.pump();
    CHECK(!h.win->shouldClose());
}

// U-12: keys are named from the user's layout, not from a US table.
// `setxkbmap` changes the private server's layout (it comes with Xvfb's own
// dependencies); where it is missing these checks are skipped.
static bool set_layout(const char* args) {
    std::string cmd = std::string("setxkbmap ") + args + " >/dev/null 2>&1";
    return ::system(cmd.c_str()) == 0;
}
static std::vector<std::string> names_for(std::initializer_list<std::pair<int, int>> keys) {
    Harness h(300, 100);
    std::vector<std::string> got;
    h.win->addKeyHandler([&](UIEvent e) { got.push_back(e.stringValue); });
    h.pump();
    for (auto& k : keys) { size_t before = got.size(); h.key(k.first, k.second); if (got.size() == before) got.push_back("(none)"); }
    return got;
}
static void test_keyboard_layouts() {
    typedef std::vector<std::string> V;
    const int SHIFT = 1, ALTGR = 0x80, GROUP2 = 0x2000;
    if (!set_layout("us")) { printf("SKIP  the keyboard-layout checks: setxkbmap is not installed\n"); return; }
    {   Harness probe(100, 100);
        if (!probe.win->_keymap.ok()) { printf("SKIP  the keyboard-layout checks: libxkbcommon is not installed (the US table is in use)\n"); return; } }
    // keycodes: 24 = right of Tab, 29 = sixth letter of the top row, 52 = right of left Shift,
    //           47 = right of L, 10 = the 1 key, 26 = third letter of the top row, 48 = right of that
    CHECK(names_for({{24,0},{29,0},{52,0},{47,0},{10,0},{10,SHIFT},{24,SHIFT},{24,2}}) == V{"q","y","z",";","1","!","Q","Q"});
    CHECK(names_for({{113,SHIFT},{65,0},{36,0},{104,0},{23,SHIFT},{9,0},{119,0},{67,0},{96,0},{112,0}})
          == V{"Shift+Left","Space","Return","Return","Shift+Tab","Escape","Delete","F1","F12","PageUp"});
    if (set_layout("de")) {
        CHECK(names_for({{29,0},{52,0},{47,0},{47,SHIFT},{26,ALTGR}}) == V{"z","y","\xc3\xb6","\xc3\x96","\xe2\x82\xac"});   // z y ö Ö €
        // and what reaches a text field
        Harness h(300, 100);
        auto t = std::make_shared<TextInput>(); h.win->addChild(t, 0, 0, 300, 30); h.pump(); t->setFocus(); h.pump();
        for (int kc : {29, 52, 47}) h.key(kc, 0);
        CHECK(t->getText() == "zy\xc3\xb6");                             // the table typed "yz;"
        h.key(22, 0);                                                     // Backspace: one character
        CHECK(t->getText() == "zy");
    }
    if (set_layout("fr")) CHECK(names_for({{24,0},{38,0},{52,0},{10,0},{10,SHIFT}}) == V{"a","q","w","&","1"});
    if (set_layout("us -variant intl")) {                                 // dead keys
        Harness h(300, 100);
        auto t = std::make_shared<TextInput>(); h.win->addChild(t, 0, 0, 300, 30); h.pump(); t->setFocus(); h.pump();
        h.key(48, 0);                                                     // dead acute: nothing yet
        CHECK(t->getText() == "");
        h.key(26, 0);                                                     // + e
        CHECK(t->getText() == "\xc3\xa9");
        h.key(48, 0); h.key(65, 0);                                       // dead acute + space: the accent itself
        CHECK(t->getText() == "\xc3\xa9'");
        h.key(38, 0);                                                     // an ordinary letter afterwards
        CHECK(t->getText() == "\xc3\xa9'a");
    }
    if (set_layout("us,ru")) {
        CHECK(names_for({{24,0},{24,GROUP2},{24,GROUP2|SHIFT}}) == V{"q","\xd0\xb9","\xd0\x99"});      // q й Й
        // a shortcut pressed while the Russian layout is active is still the Latin one
        Harness h(300, 100);
        auto t = std::make_shared<TextInput>(); h.win->addChild(t, 0, 0, 300, 30); t->setText("hello"); h.pump(); t->setFocus(); h.pump();
        t->handleKey("Ctrl+a"); h.key(KEY_C, CTRL | GROUP2);
        CHECK(h.win->_clipboard_text == "hello");
    }
    if (set_layout("ru")) {                                               // no Latin layout at all
        Harness h(300, 100);
        auto t = std::make_shared<TextInput>(); h.win->addChild(t, 0, 0, 300, 30); t->setText("hello"); h.pump(); t->setFocus(); h.pump();
        t->handleKey("Ctrl+a"); h.key(KEY_C, CTRL);
        CHECK(h.win->_clipboard_text == "hello");
    }
    set_layout("us");
    // without libxkbcommon the window names keys from the US table, as it always did
    ::setenv("YEET_UI_NO_XKB", "1", 1);
    {   Harness probe(100, 100); CHECK(!probe.win->_keymap.ok()); }
    CHECK(names_for({{24,0},{29,0},{10,SHIFT},{113,SHIFT},{65,0},{24,2}}) == V{"q","y","!","Shift+Left","Space","Q"});
    ::unsetenv("YEET_UI_NO_XKB");
}

int main() {
    test_headless_hints();
    if (start_xvfb()) {
        try {
            test_window_hints();
            test_dropdown_closes();
            test_clipboard();
            test_keyboard_layouts();
        } catch (const std::exception& e) { fprintf(stderr, "FAIL  an exception escaped: %s\n", e.what()); ++g_fail; }
        stop_xvfb();
    } else {
        printf("SKIP  the windowed checks: Xvfb is not installed (they need a display, and do not use yours)\n");
    }
    if (g_fail) { printf("test_ui_window_review_20261207: %d FAILED\n", g_fail); return 1; }
    printf("test_ui_window_review_20261207: all passed\n");
    return 0;
}
