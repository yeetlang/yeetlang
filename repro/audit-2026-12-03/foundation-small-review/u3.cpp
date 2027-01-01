#include "yeet_foundation_timer.h"
#include <thread>
#include <vector>
#include <cstdio>
using namespace Yeet::Foundation::Timer;
struct Count : TimerHandler { void onTick() override {} };
int main() { std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t) ts.emplace_back([] { for (int i = 0; i < 2000; ++i) { auto h = std::make_shared<Count>(); BackgroundTimer::register_withInterval(h, 10); BackgroundTimer::stop(h); BackgroundTimer::cancel(h); } });
    for (auto& t : ts) t.join(); printf("   finished\n"); }
