// test_eventloop_lane.cpp — A.3: postToLoop (the main-lane mailbox's wake) and the
// single-pump guard (reentrant AND cross-thread), L0.6 / L1.2.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_eventloop.h"

#include <atomic>
#include <thread>
#include <vector>
#include <array>
#include <chrono>
#include <cstdlib>
#include <sys/socket.h>
#include <unistd.h>

using namespace Yeet::Foundation::EventLoop;

TEST_CASE("postToLoop runs the closure on the driving thread, in FIFO order") {
    auto& loop = EventLoop::shared();
    std::vector<int> order;
    std::atomic<std::thread::id> ran_on{};
    std::atomic<int> remaining{3};

    // Post from another thread; the closures must run on THIS (driving) thread.
    std::thread poster([&] {
        for (int i = 0; i < 3; ++i)
            loop.postToLoop([&, i] {
                order.push_back(i);
                ran_on.store(std::this_thread::get_id());
                remaining.fetch_sub(1);
            });
    });
    poster.join();

    auto me = std::this_thread::get_id();
    while (remaining.load() > 0) loop.runOnce(50);   // drive until all posted closures ran

    REQUIRE(order.size() == 3);
    CHECK(order[0] == 0);
    CHECK(order[1] == 1);
    CHECK(order[2] == 2);
    CHECK(ran_on.load() == me);
}

TEST_CASE("single-pump guard: runOnce from inside a handler throws (reentrant)") {
    auto& loop = EventLoop::shared();
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    bool threw = false;
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        try { loop.runOnce(0); }
        catch (const EventLoopException&) { threw = true; }
        char c; ssize_t n = ::read(sv[0], &c, 1); (void)n;
        loop.removeFd(sv[0]);
    });
    REQUIRE(::write(sv[1], "x", 1) == 1);
    loop.runUntilEmpty();
    CHECK(threw);
    ::close(sv[0]); ::close(sv[1]);
}

TEST_CASE("single-pump guard: a second thread pumping concurrently throws") {
    auto& loop = EventLoop::shared();
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    std::atomic<bool> inside{false}, release{false}, threw{false};

    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        inside.store(true);
        while (!release.load()) std::this_thread::yield();   // hold the pump open
        char c; ssize_t n = ::read(sv[0], &c, 1); (void)n;
        loop.removeFd(sv[0]);
    });
    REQUIRE(::write(sv[1], "x", 1) == 1);

    std::thread driver([&] { loop.runUntilEmpty(); });
    while (!inside.load()) std::this_thread::yield();         // driver is now dispatching

    try { loop.runOnce(0); }
    catch (const EventLoopException&) { threw.store(true); }

    release.store(true);
    driver.join();
    CHECK(threw.load());
    ::close(sv[0]); ::close(sv[1]);
}

TEST_CASE("EventLoop::current() is thread-local: unbound -> shared(), bound -> that loop (C1.2)") {
    // An unbound thread (the main/test thread never binds) resolves to lane 0's loop.
    CHECK(&EventLoop::current() == &EventLoop::shared());

    std::atomic<bool> unbound_shared{false}, bound_returns_loop{false}, unbind_restores{false};
    std::thread w([&]{
        unbound_shared.store(&EventLoop::current() == &EventLoop::shared());  // slot null -> shared
        EventLoop& L = EventLoop::shared();   // the only reachable instance until the host opens the ctor
        L.bind_current_thread();
        bound_returns_loop.store(&EventLoop::current() == &L);
        EventLoop::unbind_current_thread();
        unbind_restores.store(&EventLoop::current() == &EventLoop::shared());
    });
    w.join();

    CHECK(unbound_shared.load());
    CHECK(bound_returns_loop.load());
    CHECK(unbind_restores.load());
    // The worker's binding never leaked into this thread.
    CHECK(&EventLoop::current() == &EventLoop::shared());
}

TEST_CASE("ReactorPool default stays dark; YEET_LANES=auto opts in to the core count (bundle 7a, R4 holds)") {
    const auto hc = ReactorPool::reactor_auto_count();
    CHECK(hc >= 1);                                        // core count, or a sensible 2 when unknown
    // The DEFAULT is dark (R4): unset / empty / junk / "0" / negative -> 0.
    ::unsetenv("YEET_LANES");
    CHECK(ReactorPool::configured_worker_count() == 0);
    ::setenv("YEET_LANES", "", 1);
    CHECK(ReactorPool::configured_worker_count() == 0);
    ::setenv("YEET_LANES", "notanumber", 1);
    CHECK(ReactorPool::configured_worker_count() == 0);
    ::setenv("YEET_LANES", "3x", 1);                       // trailing junk -> dark (strict)
    CHECK(ReactorPool::configured_worker_count() == 0);
    ::setenv("YEET_LANES", "0", 1);
    CHECK(ReactorPool::configured_worker_count() == 0);
    ::setenv("YEET_LANES", "-2", 1);
    CHECK(ReactorPool::configured_worker_count() == 0);
    // "auto" (any case) opts in to the core count; a positive integer is taken exactly.
    ::setenv("YEET_LANES", "auto", 1);
    CHECK(ReactorPool::configured_worker_count() == hc);
    ::setenv("YEET_LANES", "AUTO", 1);
    CHECK(ReactorPool::configured_worker_count() == hc);
    ::setenv("YEET_LANES", "5", 1);
    CHECK(ReactorPool::configured_worker_count() == 5);

    ::unsetenv("YEET_LANES");
    auto& pool = ReactorPool::instance();
    pool.start();                 // dark: spawns nothing, lane 0 driven as before
    CHECK(pool.count() == 0);
    pool.stop();                  // idempotent no-op
    CHECK(pool.count() == 0);
}

TEST_CASE("ReactorPool starts N worker reactor lanes from YEET_LANES and stops them cleanly (C1.2)") {
    ::setenv("YEET_LANES", "3", 1);
    REQUIRE(ReactorPool::configured_worker_count() == 3);

    auto& pool = ReactorPool::instance();
    pool.start();
    CHECK(pool.count() == 3);

    // Post a task to each worker lane; it runs on that lane's own thread — distinct from
    // this (main) thread and from every sibling. This exercises the full wiring: a
    // cross-lane post() wakes the lane's loop, whose turn drains the mailbox on its thread.
    std::array<std::atomic<std::thread::id>, 3> tid;
    std::atomic<int> ran{0};
    for (int i = 0; i < 3; ++i) {
        ::Yeet::Core::rt::Lane& L = pool.worker_lane(i);
        L.post([&, i] { tid[i].store(std::this_thread::get_id()); ran.fetch_add(1); });
    }
    for (int s = 0; s < 500 && ran.load() < 3; ++s)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));

    CHECK(ran.load() == 3);
    auto me = std::this_thread::get_id();
    CHECK(tid[0].load() != me);
    CHECK(tid[1].load() != me);
    CHECK(tid[2].load() != me);
    CHECK(tid[0].load() != tid[1].load());
    CHECK(tid[1].load() != tid[2].load());
    CHECK(tid[0].load() != tid[2].load());

    pool.stop();
    CHECK(pool.count() == 0);

    // Restart reuses the lanes/loops already minted — the registry does not grow again.
    std::size_t lanes = ::Yeet::Core::rt::LaneRegistry::instance().count();
    pool.start();
    pool.stop();
    CHECK(::Yeet::Core::rt::LaneRegistry::instance().count() == lanes);

    ::unsetenv("YEET_LANES");
}
