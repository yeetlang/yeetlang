// Drive a real (XCB) Window on a private X server with synthetic input events.
#include "yeet_graphics_ui.h"
#include <unistd.h>
using namespace Yeet::Graphics::UI;
struct X {
    std::shared_ptr<Window> win; xcb_connection_t* c; int pause_us = 15000;
    X(int w, int h) { win = Window::create("probe", w, h); c = xcb_connect(nullptr, nullptr); if (getenv("XH_PAUSE_US")) pause_us = atoi(getenv("XH_PAUSE_US")); }
    void pump() { xcb_flush(c); for (int i = 0; i < 3; ++i) { usleep(pause_us); win->_pollAndDispatch(); UIQueue::instance().drain(); } win->_redraw(); }
    void button(int x, int y, int b, bool press) { xcb_button_press_event_t e{}; e.response_type = press ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE; e.detail = b; e.event = win->_win; e.event_x = x; e.event_y = y; e.root_x = x; e.root_y = y; e.same_screen = 1; e.state = press ? 0 : (b == 1 ? 0x100 : 0);
        xcb_send_event(c, 0, win->_win, press ? XCB_EVENT_MASK_BUTTON_PRESS : XCB_EVENT_MASK_BUTTON_RELEASE, (const char*)&e); }
    void move(int x, int y) { xcb_motion_notify_event_t e{}; e.response_type = XCB_MOTION_NOTIFY; e.event = win->_win; e.event_x = x; e.event_y = y; e.same_screen = 1; xcb_send_event(c, 0, win->_win, XCB_EVENT_MASK_POINTER_MOTION, (const char*)&e); }
    void click(int x, int y) { move(x, y); pump(); button(x, y, 1, true); pump(); button(x, y, 1, false); pump(); }
    void wheel(int x, int y, int dir) { move(x, y); pump(); button(x, y, dir < 0 ? 4 : 5, true); pump(); button(x, y, dir < 0 ? 4 : 5, false); pump(); }
    void key(int keycode, int state = 0) { xcb_key_press_event_t e{}; e.response_type = XCB_KEY_PRESS; e.detail = keycode; e.event = win->_win; e.state = state; e.same_screen = 1; xcb_send_event(c, 0, win->_win, XCB_EVENT_MASK_KEY_PRESS, (const char*)&e); pump(); }
};
