// What the window names each key, on several keyboard layouts.
#include "xh.h"
int main(int argc, char** argv) {
    const char* layout = argc > 1 ? argv[1] : "us";
    X x(300, 100);
    std::vector<std::string> got;
    x.win->addKeyHandler([&](UIEvent e) { got.push_back(e.stringValue); });
    auto t = std::make_shared<TextInput>(); x.win->addChild(t, 0, 0, 300, 30); x.pump();
    struct K { int kc; int state; const char* what; };
    const K keys[] = { {24, 0, "the key right of Tab"}, {29, 0, "the sixth letter key of the top row"}, {52, 0, "the key right of left Shift"}, {38, 0, "the first key of the home row"},
                       {47, 0, "the key right of L"}, {10, 0, "the 1 key"}, {10, 1, "Shift + the 1 key"}, {11, 0x80, "AltGr + the 2 key"}, {26, 0x80, "AltGr + the third letter key"},
                       {54, 4, "Ctrl + the C position"}, {113, 1, "Shift + Left"}, {65, 0, "the space bar"}, {36, 0, "Return"}, {23, 1, "Shift + Tab"}, {104, 0, "keypad Enter"}, {24, 0x2000, "second layout + the key right of Tab"}, {54, 0x2004, "second layout + Ctrl + the C position"}, {24, 2, "CapsLock on + the key right of Tab"} };
    #ifdef HAVE_UI_KEYMAP
    printf("== layout \"%s\"%s\n", layout, x.win->_keymap.ok() ? "" : "   (no keymap: the built-in US table)");
#else
    printf("== layout \"%s\"\n", layout);
#endif
    for (auto& k : keys) { got.clear(); x.key(k.kc, k.state); printf("   %-38s -> %s\n", k.what, got.empty() ? "(taken by the window: its copy shortcut)" : ("\"" + got.back() + "\"").c_str()); }
    if (argc > 2) {   // a dead key, then a letter
        t->setText(""); x.pump(); t->setFocus(); x.pump();
        x.key(atoi(argv[2]), 0); std::string mid = t->getText(); x.key(26, 0);
        printf("   %-38s -> the field holds \"%s\" after the dead key, \"%s\" after the letter\n", "a dead accent, then the E position", mid.c_str(), t->getText().c_str());
    }
    t->setText(""); x.pump(); t->setFocus(); x.pump();
    for (int kc : {29, 52, 47}) x.key(kc, 0);
    printf("   %-38s -> the field holds \"%s\"\n", "typing those three keys into a field", t->getText().c_str());
}
