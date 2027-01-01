// Random hostile operations on every widget kind in a headless window.
#include "yeet_graphics_ui_headless.h"
#include <random>
#include <sys/wait.h>
#include <unistd.h>
#include <cmath>
using namespace Yeet::Graphics::UI;
static std::mt19937_64 R;
static int64_t I() { static const int64_t v[] = {-1,0,1,2,3,5,7,40,100,1000,100000,INT64_MIN,INT64_MAX,INT64_MIN+1,INT64_MAX-1,1LL<<31,(1LL<<31)-1,1LL<<32,-(1LL<<31),-(1LL<<32),1LL<<62,-2,-100}; return v[R()%(sizeof v/sizeof *v)]; }
static int64_t S() { return (int64_t)(R()%9) - 2; }                // small index
static double D() { static const double v[] = {NAN,INFINITY,-INFINITY,1e308,-1e308,0,-0.0,-1,0.5,1,2,100,1e-300,1e18,-1e18,9.3e18}; return v[R()%(sizeof v/sizeof *v)]; }
static std::string T() { static const std::string v[] = {"", "a", "hello world", "é", "日本語テキスト", "\xff\xfe\xfd", "a\nb\nc", std::string("a\0b",3), "😀😀", "\xe2\x82", "\xf0\x9f", std::string(5000,'x'), std::string(300,'\n'), "#zzz", "#12", "#11223344", "\t\r", "e\xcc\x81", "a b  c   d", std::string(2000,'\xc3')}; return v[R()%(sizeof v/sizeof *v)]; }
static std::string K() { static const std::string v[] = {"Return","Backspace","Delete","Left","Right","Up","Down","Home","End","Tab","Escape","Ctrl+a","Ctrl+c","Ctrl+v","Ctrl+x","Ctrl+z","Ctrl+y","Shift+Left","Shift+Right","Shift+Up","Shift+Down","Shift+Home","Shift+End","Ctrl+Left","Ctrl+Right","Ctrl+Shift+Left","Ctrl+Shift+Right","Ctrl+Home","Ctrl+End","Page_Up","Page_Down","Prior","Next","space"," ","a","Z","1","-",".","é","日","😀","\xff","","Ctrl+Backspace","Ctrl+Delete","Shift+Tab","F1","e","+","Shift+Page_Down","Ctrl+Shift+End","Ctrl+Shift+Home","Space","Ctrl+Z","Ctrl+Y","Ctrl+Shift+z","Ctrl+A","Ctrl+z","Ctrl+z","Ctrl+y"}; return v[R()%(sizeof v/sizeof *v)]; }
static int64_t C() { int64_t v = I(), L = 1LL << 30; return (R()%3) ? (int64_t)(R()%400)-50 : (v < -L ? -L : v > L ? L : v); }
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
int main(int argc, char** argv) {
    uint64_t from = argc > 1 ? atoll(argv[1]) : 1, to = argc > 2 ? atoll(argv[2]) : 200; int secs = argc > 3 ? atoi(argv[3]) : 20;
    int bad = 0;
    for (uint64_t s = from; s <= to; ++s) {
        fflush(stdout); pid_t pid = fork();
        if (pid == 0) { alarm(secs); try { one(s, s % 3 == 0 ? 1 : 0); } catch (const Yeet::Core::Exception& e) { fprintf(stderr, "seed %llu: yeet exception: %s\n", (unsigned long long)s, e.what()); _exit(0); }
            catch (const std::exception& e) { fprintf(stderr, "seed %llu: NATIVE exception: %s\n", (unsigned long long)s, e.what()); _exit(3); } _exit(0); }
        int st; waitpid(pid, &st, 0);
        if (WIFSIGNALED(st)) { printf("seed %llu: %s\n", (unsigned long long)s, WTERMSIG(st) == SIGALRM ? "HANG" : strsignal(WTERMSIG(st))); ++bad; }
        else if (WEXITSTATUS(st) != 0) { printf("seed %llu: exit %d\n", (unsigned long long)s, WEXITSTATUS(st)); ++bad; }
    }
    printf("%d bad of %llu\n", bad, (unsigned long long)(to - from + 1));
}
