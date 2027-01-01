#include "yeet_graphics_ui_headless.h"
#include <unistd.h>
using namespace Yeet::Graphics::UI;
int main() {
    auto w = Window::create("", 300, 100); auto t = std::make_shared<TextInput>(); w->addChild(t, 0, 0, 300, 30); t->setText("hello"); w->run(); t->setFocus(); w->run();
    auto show = [&](const char* what) { printf("   %-44s text is \"%s\"\n", what, t->getText().c_str()); };
    printf("== TextInput: start with \"hello\"\n");
    w->fireKey("a"); show("type a");
    w->fireKey("Ctrl+z"); show("undo");
    w->fireKey("Ctrl+y"); show("redo                  (want \"helloa\")");
    t->setText("hello"); w->run(); t->setFocus(); w->run();
    w->fireKey("a"); usleep(600000); w->fireKey("b"); usleep(600000); w->fireKey("c"); show("type a, pause, b, pause, c");
    w->fireKey("Ctrl+z"); show("undo once             (want \"helloab\")");
    w->fireKey("Ctrl+z"); show("undo twice            (want \"helloa\")");
    w->fireKey("Ctrl+y"); show("redo                  (want \"helloab\")");
    w->fireKey("Ctrl+y"); show("redo                  (want \"helloabc\")");
    auto m = std::make_shared<MultiLineTextInput>(); w->addChild(m, 0, 40, 300, 60); m->setText("hello"); w->run(); m->setFocus(); w->run();
    auto showm = [&](const char* what) { printf("   %-44s text is \"%s\"\n", what, m->getText().c_str()); };
    printf("== MultiLineTextInput: start with \"hello\"\n");
    w->fireKey("a"); usleep(600000); w->fireKey("b"); showm("type a, pause, b");
    w->fireKey("Ctrl+z"); showm("undo once             (want \"helloa\")");
    w->fireKey("Ctrl+y"); showm("redo                  (want \"helloab\")");
}
