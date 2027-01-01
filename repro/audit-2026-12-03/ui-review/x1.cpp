#include "xh.h"
int main() {
    {   printf("== a Dropdown in each kind of container: open it, click its second row\n");
        auto mk = [] { auto d = std::make_shared<Dropdown>(); d->addItem("one"); d->addItem("two"); d->addItem("three"); return d; };
        struct Case { const char* name; std::function<std::shared_ptr<UIElement>(std::shared_ptr<Dropdown>)> wrap; int dx, dy; };
        std::vector<Case> cases = {
            {"in a ZStack at (0,0)", [](auto d) { auto z = std::make_shared<ZStack>(); z->addKid(d, 0, 0, 200, 30); return z; }, 0, 0},
            {"in a VerticalList", [](auto d) { auto v = std::make_shared<VerticalList>(); v->addKid(d); return v; }, 0, 0},
            {"in a TabView panel", [](auto d) { auto t = std::make_shared<TabView>(); auto v = std::make_shared<VerticalList>(); v->addKid(d); t->addTab("a", v); return t; }, 0, -1},
            {"in a ScrollView", [](auto d) { auto s = std::make_shared<ScrollView>(); auto v = std::make_shared<VerticalList>(); v->addKid(d); s->setChild(v); return s; }, 0, 0},
            {"in a ZStack", [](auto d) { auto z = std::make_shared<ZStack>(); z->addKid(d, 20, 30, 200, 30); return z; }, 20, 30},
            {"in a Splitter's first pane", [](auto d) { auto s = std::make_shared<Splitter>(); auto v = std::make_shared<VerticalList>(); v->addKid(d); s->setFirst(v); s->setSecond(std::make_shared<Label>()); return s; }, 0, 0},
            {"in a Splitter's second pane", [](auto d) { auto s = std::make_shared<Splitter>(); auto v = std::make_shared<VerticalList>(); v->addKid(d); s->setFirst(std::make_shared<Label>()); s->setSecond(v); return s; }, -2, 0},
        };
        for (auto& cs : cases) {
            X x(500, 400); auto d = mk(); auto root = cs.wrap(d); x.win->addChild(root, 0, 0, 500, 400); x.pump(); x.pump();
            int ax = (int)d->_abs_x, ay = (int)d->_abs_y;
            // where the widget really is: the first row of pixels, scanning down, on which a click opens it
            int ox = -1, oy = -1;
            for (int xx : {60, 300, 450}) { for (int yy = 1; yy < 399; yy += 2) { x.click(xx, yy); if (d->_open) { ox = xx; oy = yy; break; } } if (ox >= 0) break; }
            if (ox < 0) { printf("   %-30s -> could not be opened by clicking anywhere\n", cs.name); continue; }
            // its popup is drawn straight below it; the second row is one and a half rows into the popup
            int rh = (int)d->_rowH(); int target = oy - 1 + (int)d->_frame_h + 2 + rh + rh / 2;
            x.click(ox, target); bool picked = d->selectedIndex() == 1;
            bool open_after = d->_open;
            // click far away: does an open dropdown close?
            if (!d->_open) x.click(ox, oy); bool was_open = d->_open; x.click(480, 390); bool closes = was_open && !d->_open;
            printf("   %-30s -> opens; a click on row \"two\" %s; clicking elsewhere %s\n", cs.name, picked ? "picks it" : (std::string("DOES NOT pick it (selected: ") + std::to_string(d->selectedIndex()) + ")").c_str(), closes ? "closes it" : "LEAVES IT OPEN");
        }
    }
    {   printf("== copy / cut in a TextInput (Ctrl+C is keycode 54 with Control, Ctrl+X 53)\n");
        struct Case { const char* name; std::function<std::shared_ptr<UIElement>(std::shared_ptr<TextInput>)> wrap; };
        std::vector<Case> cases = {
            {"directly in the window", [](auto t) { return t; }},
            {"in a VerticalList", [](auto t) { auto v = std::make_shared<VerticalList>(); v->addKid(t); return v; }},
            {"in a TabView panel", [](auto t) { auto tv = std::make_shared<TabView>(); auto v = std::make_shared<VerticalList>(); v->addKid(t); tv->addTab("a", v); return tv; }},
        };
        for (auto& cs : cases) {
            X x(500, 400); auto t = std::make_shared<TextInput>(); int changes = 0; t->setEventHandler(std::make_shared<EventHandler>([&](UIEvent e) { if (e.type == UIEventType::TextChanged) ++changes; }));
            auto root = cs.wrap(t); x.win->addChild(root, 0, 0, 500, 400); t->setText("hello"); x.pump(); x.pump();
            t->setFocus(); x.pump(); t->handleKey("Ctrl+a"); changes = 0;
            x.key(53, 0x4);   // Ctrl+X
            printf("   %-30s -> after Ctrl+X the text is \"%s\"; clipboard \"%s\"; TextChanged fired %d time(s); Ctrl+Z gives \"", cs.name, t->getText().c_str(), x.win->_clipboard_text.c_str(), changes);
            t->handleKey("Ctrl+z"); printf("%s\"\n", t->getText().c_str());
        }
    }
}
