// test_ui_thread_safety.cpp — cross-thread widget-structure regression test
// ============================================================================
// Guards the invariant fixed after the themebuilder heap-use-after-free:
// a container's child vector (_kids) must never be structurally mutated on one
// thread while the render thread walks it. VerticalList::minHeight() reads
// _kids; addKid/clearKids mutate it. Before the fix, a ControlBus async handler
// (a worker thread) calling clearChildren/addChild freed Labels mid-render.
//
// The fix routes structural mutators through _ui_post: on the UI thread they run
// synchronously; from any other thread they are marshalled to the UI thread and
// applied during the queue drain, serialized with the render walk. This test
// reproduces the exact scenario — a worker rebuilding the list while the main
// (UI) thread renders — and asserts there is no data race.
//
// This is a ThreadSanitizer test. TSan detects the race deterministically even
// when it does not corrupt on a given run (unlike ASan, which only fires when
// the free and the read happen to overlap). Build and run it as its own CI step:
//
//   g++ -std=c++17 -fsanitize=thread -g \
//       -I"$HOME/.config/yeet/sdk/include/yeet" -I/usr/local/include/blend2d \
//       test_ui_thread_safety.cpp \
//       -Wl,--start-group \
//         "$HOME/.config/yeet/sdk/lib/libyeet_foundation_controlbus.a" \
//         "$HOME/.config/yeet/sdk/lib/libyeet_graphics_theme.a" \
//         "$HOME/.config/yeet/sdk/lib/libyeet_graphics_richtext.a" \
//         "$HOME/.config/yeet/sdk/lib/libyeet_core.a" \
//       -Wl,--end-group -L/usr/local/lib -lblend2d -lpthread -lm \
//       -o test_ui_thread_safety
//   ./test_ui_thread_safety      # exit 0 = pass; TSan aborts (nonzero) on a race
//
// NOTE: link the module .a's above but NOT libyeet_graphics_ui.a — the widget code is
// header-inline and must be compiled into this TU under TSan; linking the
// non-instrumented libyeet_graphics_ui.a could shadow it and hide the race.
//
// Regression behaviour: if a future change makes a structural mutator write
// _kids directly again (bypassing the UI-thread guard), the worker mutates on
// its own thread and TSan reports the read/write (or ctor/dtor-vs-virtual-call)
// race here — turning the bug back into a red build instead of a field crash.

#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_headless.h"   // headless backend: runs under ctest with no display, and links Blend2D
#include <thread>
#include <atomic>
#include <cstdio>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::ControlBus;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Graphics::Theme;
using namespace ::Yeet::Foundation::Timer;
using namespace ::Yeet::Graphics::UI;

int main() {
    // Stamp this thread as the UI thread, exactly as Window::run() does.
    // Structural mutations from this thread run synchronously; those from the
    // worker below are marshalled here and applied during drain().
    UIQueue::instance().mark_ui_thread();

    auto list = std::make_shared<VerticalList>();
    for (int i = 0; i < 8; i++) {
        auto lbl = std::make_shared<Label>();
        list->addKid(lbl);
    }
    UIQueue::instance().drain();

    std::atomic<bool> stop{false};
    std::atomic<long> cycles{0};

    // Worker thread = a ControlBus async handler rebuilding the property list:
    // clearChildren() then addChild() in a loop (the themebuilder crash path).
    std::thread worker([&] {
        const int REBUILDS = 40000;
        for (int k = 0; k < REBUILDS && !stop.load(); k++) {
            list->clearKids();
            for (int i = 0; i < 8; i++) {
                auto r = std::make_shared<Label>();
                list->addKid(r);
            }
            cycles.fetch_add(1, std::memory_order_relaxed);
        }
        stop.store(true);
    });

    // UI thread = render walk (minHeight reads _kids) + drain, like _redraw().
    long reads = 0;
    while (!stop.load()) {
        volatile long h = static_cast<long>(list->minHeight());
        (void)h;
        reads++;
        UIQueue::instance().drain();
    }
    UIQueue::instance().drain();
    worker.join();

    // If we reach here under TSan with no report, the guard held: tens of
    // thousands of concurrent rebuilds vs. render reads with zero races.
    std::printf("PASS  rebuild_cycles=%ld  render_reads=%ld\n",
                cycles.load(), reads);
    return 0;
}
