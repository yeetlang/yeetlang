// The cost of one frame of a text field holding one long line.
#include "yeet_graphics_ui_headless.h"
#include <chrono>
using namespace Yeet::Graphics::UI;
static long ms(std::chrono::steady_clock::time_point t0) { return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
int main() {
    printf("== one frame of a field holding one long line\n");
    for (int n : {25000, 100000, 400000}) {
        auto w = Window::create("", 400, 300); auto ml = std::make_shared<MultiLineTextInput>(); w->addChild(ml, 0, 0, 400, 300);
        ml->setText(std::string(n, 'x')); w->run();
        auto t0 = std::chrono::steady_clock::now(); ml->_dirty = true; w->_bg_dirty = true; w->run();
        printf("   MultiLineTextInput, a line of %7d characters           -> %ld ms\n", n, ms(t0)); fflush(stdout);
    }
    for (int n : {25000, 100000, 400000}) {
        auto w = Window::create("", 400, 300); auto ti = std::make_shared<TextInput>(); ti->setMaxLen(1 << 30); w->addChild(ti, 0, 0, 400, 30);
        ti->setText(std::string(n, 'x')); w->run();
        auto t0 = std::chrono::steady_clock::now(); ti->_dirty = true; w->_bg_dirty = true; w->run();
        printf("   TextInput, %7d characters                              -> %ld ms\n", n, ms(t0)); fflush(stdout);
    }
    printf("== where the caret is drawn: the width measured for the text before it\n");
    { auto w = Window::create("", 400, 60); 
      for (auto s : {std::string("abcd"), std::string("\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"), std::string("\xe6\x97\xa5\xe6\x9c\xac")}) {
        auto ti = std::make_shared<TextInput>(); w->addChild(ti, 0, 0, 400, 30); ti->setText(s); w->run(); ti->setFocus(); w->run();
        printf("   \"%s\" at size %d: caret %ld px from the start of the text\n", s.c_str(), (int)ti->style.fontSize, (long)ti->_x_offsets.back()); } }
}
