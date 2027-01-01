// test_os_after.cpp — A.4 / L0.4: OS after:do: is a one-shot timerfd on the shared
// EventLoop (runs on the loop thread, captures copied), not a detached raw thread
// with by-reference captures. Runs on the TSan lane too (the old impl was UB).

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"
#include "yeet_foundation_eventloop.h"

#include <atomic>
#include <thread>

using namespace Yeet::Foundation::OS;
namespace EL = Yeet::Foundation::EventLoop;

TEST_CASE("after:do: runs the closure on the loop thread after the delay; one-shot cleans up", "[os][after]") {
    std::atomic<bool> ran{false};
    std::atomic<std::thread::id> ran_on{};
    OS::after_do(20, [&] { ran_on.store(std::this_thread::get_id()); ran.store(true); });

    CHECK_FALSE(ran.load());                 // returns immediately; hasn't fired yet
    auto me = std::this_thread::get_id();
    EL::EventLoop::shared().runUntilEmpty(); // the timerfd is ref'd, so this waits for it

    CHECK(ran.load());
    CHECK(ran_on.load() == me);                            // fired on the driving thread
    CHECK(EL::EventLoop::shared().liveHandleCount() == 0); // one-shot: fd removed after firing
}

TEST_CASE("after:do: survives the scheduling frame returning (copied captures, no UB)", "[os][after]") {
    std::atomic<int> result{0};
    // A function whose locals go out of scope before the timer fires. The closure
    // captures by value (copy), so running it later is safe — the crux of L0.4.
    auto schedule = [&] {
        int snapshot = 42;
        OS::after_do(10, [&result, snapshot] { result.store(snapshot); });
    };
    schedule();                               // frame returns; snapshot's storage is gone
    EL::EventLoop::shared().runUntilEmpty();
    CHECK(result.load() == 42);
}

TEST_CASE("after:do: a closure may schedule another after:do:", "[os][after]") {
    std::atomic<int> count{0};
    OS::after_do(5, [&] {
        count.fetch_add(1);
        OS::after_do(5, [&] { count.fetch_add(1); });   // re-schedule from inside the fire
    });
    EL::EventLoop::shared().runUntilEmpty();
    CHECK(count.load() == 2);
}
