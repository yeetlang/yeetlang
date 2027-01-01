// Random pointer, wheel and key events on a real (XCB) Window holding every widget kind,
// with event handlers that change the tree while an event is being delivered.
#include "xh.h"
#include <random>
#include <sys/wait.h>
static std::mt19937_64 R;
static std::string T() { static const std::string v[] = {"", "a", "hello world", "é", "日本語", "a\nb\nc", "😀😀", std::string(600,'x'), "#zzz", "e\xcc\x81", "\xff\xfe"}; return v[R()%(sizeof v/sizeof *v)]; }
static void one(uint64_t seed) {
    R.seed(seed);
    int W = 420, H = 380; X x(W, H); auto& win = x.win;
    auto v = std::make_shared<VerticalList>(); auto h = std::make_shared<HorizontalList>(); auto g = std::make_shared<GridContainer>();
    auto ex = std::make_shared<Expander>(); auto tv = std::make_shared<TabView>(); auto dd = std::make_shared<Dropdown>(); auto dd2 = std::make_shared<Dropdown>();
    auto sp = std::make_shared<Splitter>(); auto z = std::make_shared<ZStack>(); auto sv = std::make_shared<ScrollView>();
    auto rg = std::make_shared<RadioGroup>(); auto lb = std::make_shared<Label>(); auto bt = std::make_shared<Button>(); auto bt2 = std::make_shared<Button>();
    auto sl = std::make_shared<Slider>(); auto cb = std::make_shared<Checkbox>(); auto tg = std::make_shared<Toggle>(); auto ni = std::make_shared<NumberInput>();
    auto ls = std::make_shared<SelectList>(); auto ti = std::make_shared<TextInput>(); auto ti2 = std::make_shared<TextInput>(); auto ml = std::make_shared<MultiLineTextInput>();
    for (int i = 0; i < 12; ++i) { dd->addItem(T()); dd2->addItem("i" + std::to_string(i)); ls->addItem(T()); if (i < 4) rg->addOption(T()); }
    ti->setText(T()); ml->setText(T() + "\n" + T()); bt->setLabel("go"); bt2->setLabel(T());
    std::vector<std::shared_ptr<UIElement>> leaves = {dd,dd2,rg,lb,bt,bt2,sl,cb,tg,ni,ls,ti,ti2,ml};
    std::shuffle(leaves.begin(), leaves.end(), R); size_t li = 0; auto next = [&]() -> std::shared_ptr<UIElement> { return li < leaves.size() ? leaves[li++] : nullptr; };
    for (int i = 0; i < 4; ++i) if (auto e = next()) v->addKid(e);
    for (int i = 0; i < 2; ++i) if (auto e = next()) h->addKid(e);
    for (int i = 0; i < 2; ++i) if (auto e = next()) g->addKid(e);
    if (auto e = next()) ex->addContent(e);
    tv->addTab("one", h); if (auto e = next()) tv->addTab("two", e);
    sp->setFirst(g); sp->setSecond(ex);
    if (auto e = next()) z->addKid(e, 0, 0, 150, 40); if (auto e = next()) z->addKidFlex(e, 0.0, 0.5, 1.0, 0.5);
    sv->setChild(v);
    win->addChild(sv, 0, 0, W/2, H/2); win->addChild(tv, W/2, 0, W/2, H/2); win->addChild(sp, 0, H/2, W/2, H/2); win->addChild(z, W/2, H/2, W/2, H/2);
    while (auto e = next()) v->addKid(e);
    MenuBar bar; { Menu m("File"); m.addItem("Open", "open"); m.addItem(T(), "x"); m.addSeparator(); m.addItem("Quit", "quit"); bar.addMenu(m); Menu e2("Edit"); e2.addItem("Copy", "copy"); bar.addMenu(e2); }
    if (R()%2) win->setMenuBar(bar);
    ContextMenu cm; cm.addItem("one", "1"); cm.addItem(T(), "2"); cm.addSeparator(); cm.addItem("three", "3");
    win->onRightClick([&] { if (R()%2) win->showContextMenu(cm); });
    auto toast = std::make_shared<ToastOverlay>(); win->attachOverlay(toast);
    std::shared_ptr<ModalOverlay> modal; std::shared_ptr<FileDialogOverlay> fdlg;
    // handlers that change the tree from inside an event
    std::vector<std::function<void()>> mischief = {
        [&]{ v->clearKids(); }, [&]{ h->clearKids(); }, [&]{ g->clearKids(); }, [&]{ ex->clearContent(); }, [&]{ z->clearKids(); },
        [&]{ dd->clearItems(); }, [&]{ ls->clearItems(); }, [&]{ dd->addItem(T()); }, [&]{ ls->addItem(T()); },
        [&]{ ti->setText(T()); }, [&]{ ml->setText(T()); }, [&]{ ti2->setFocus(); }, [&]{ ml->setFocus(); }, [&]{ ti->blur(); },
        [&]{ sv->setChild(std::make_shared<Label>()); }, [&]{ sp->setFirst(std::make_shared<Button>()); }, [&]{ sp->setSecond(nullptr); },
        [&]{ tv->addTab(T(), std::make_shared<TextInput>()); }, [&]{ tv->setActive(R()%4); }, [&]{ v->addKid(std::make_shared<Dropdown>()); },
        [&]{ win->addChild(std::make_shared<Button>(), R()%W, R()%H, 60, 24); }, [&]{ toast->show(T(), T(), "", 50 + R()%200, "topLeft"); },
        [&]{ if (!modal) { modal = std::make_shared<ModalOverlay>(); auto p = std::make_shared<VerticalList>(); p->addKid(std::make_shared<Button>()); p->addKid(std::make_shared<TextInput>()); modal->setPanel(p); win->attachOverlay(modal); } },
        [&]{ if (modal) { win->detachOverlay(modal); modal.reset(); } },
        [&]{ if (!fdlg) { fdlg = FileDialogOverlay::makeOpen(std::make_shared<EventHandler>([](UIEvent){}), "", "/tmp"); win->attachOverlay(fdlg); } },
        [&]{ if (fdlg) { win->detachOverlay(fdlg); fdlg.reset(); } },
        [&]{ dd->_enabled = R()%2; }, [&]{ tv->_visible = R()%3 != 0; }, [&]{ rg->setSelected(R()%6); }, [&]{ sl->setValue((double)(R()%100)); },
    };
    static long fires = 0, did = 0;
    auto handler = std::make_shared<EventHandler>([&](UIEvent) { ++fires; if (R()%3 == 0) { ++did; mischief[R()%mischief.size()](); } });
    for (auto& e : std::vector<std::shared_ptr<UIElement>>{dd,dd2,rg,bt,bt2,sl,cb,tg,ni,ls,ti,ti2,ml,tv,ex}) if (auto* c = dynamic_cast<UIControl*>(e.get())) c->setEventHandler(handler); else if (auto* xp = dynamic_cast<Expander*>(e.get())) xp->setEventHandler(handler);
    x.pump();
    static const int keys[] = {9,22,23,36,65,110,111,113,114,115,116,119, 24,25,26,38,39,40,52,53,54,55, 10,11,19,20,61, 67,76, 105,112,117};   // Esc BS Tab Ret Space Home Up Left Right End Down Del letters digits F1 F10 PgUp PgDn
    static const int mods[] = {0,0,0,1,4,5,8,2};
    int n = 120 + R()%160; bool down = false;
    for (int i = 0; i < n; ++i) {
        int px = R()%W, py = R()%H;
        switch (R()%12) {
            case 0: case 1: case 2: x.click(px, py); break;
            case 3: x.move(px, py); x.pump(); break;
            case 4: x.button(px, py, 1, true); x.pump(); down = true; for (int k = 0; k < 3; ++k) { x.move(R()%W, R()%H); x.pump(); } x.button(R()%W, R()%H, 1, false); x.pump(); down = false; break;
            case 5: x.wheel(px, py, R()%2 ? -1 : 1); break;
            case 6: x.button(px, py, 3, true); x.pump(); x.button(px, py, 3, false); x.pump(); break;
            case 7: case 8: case 9: x.key(keys[R()%(sizeof keys/sizeof *keys)], mods[R()%8]); break;
            case 10: mischief[R()%mischief.size()](); x.pump(); break;
            case 11: x.button(px, py, 1, R()%2); x.pump(); break;      // an unpaired press or release
        }
        if (win->shouldClose()) break;
    }
    x.pump();
    if (getenv("XF_STATS")) fprintf(stderr, "seed %llu: %ld handler events, %ld tree changes from inside them\n", (unsigned long long)seed, fires, did);
}
int main(int argc, char** argv) {
    uint64_t from = argc > 1 ? atoll(argv[1]) : 1, to = argc > 2 ? atoll(argv[2]) : 20; int secs = argc > 3 ? atoi(argv[3]) : 120; int bad = 0;
    for (uint64_t s = from; s <= to; ++s) {
        fflush(stdout); pid_t pid = fork();
        if (pid == 0) { alarm(secs); try { one(s); } catch (const Yeet::Core::Exception& e) { fprintf(stderr, "seed %llu: yeet exception: %s\n", (unsigned long long)s, e.what()); _exit(4); }
            catch (const std::exception& e) { fprintf(stderr, "seed %llu: NATIVE exception: %s\n", (unsigned long long)s, e.what()); _exit(3); } _exit(0); }
        int st; waitpid(pid, &st, 0);
        if (WIFSIGNALED(st)) { printf("seed %llu: %s\n", (unsigned long long)s, WTERMSIG(st) == SIGALRM ? "HANG" : strsignal(WTERMSIG(st))); ++bad; }
        else if (WEXITSTATUS(st) != 0) { printf("seed %llu: exit %d\n", (unsigned long long)s, WEXITSTATUS(st)); ++bad; }
    }
    printf("%d bad of %llu\n", bad, (unsigned long long)(to - from + 1));
}
