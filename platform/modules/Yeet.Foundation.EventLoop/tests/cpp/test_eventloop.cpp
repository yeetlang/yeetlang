// test_eventloop.cpp — Catch2 tests for the EventLoop engine (ASYNC-1)

#include <catch2/catch_all.hpp>
#include "yeet_foundation_eventloop.h"

#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <cstring>
#include <cstdint>
#include <thread>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;

TEST_CASE("runUntilEmpty returns immediately when no handles are registered") {
    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);
    loop.runUntilEmpty();   // must not block
    SUCCEED();
}

TEST_CASE("readable handler fires with exact bytes, including embedded NUL") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    auto& loop = EventLoop::shared();
    ::std::string got;
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t ready) {
        REQUIRE((ready & static_cast<uint32_t>(IoInterest::Read)) != 0);
        char buf[128];
        ssize_t r = ::read(sv[0], buf, sizeof(buf));
        if (r > 0) got.assign(buf, buf + r);
        loop.removeFd(sv[0]);   // last handle → loop drains and returns
    });

    const char msg[6] = { 'h', 'e', '\0', 'l', 'l', 'o' };
    REQUIRE(::write(sv[1], msg, 6) == 6);

    loop.runUntilEmpty();

    REQUIRE(got.size() == 6);
    REQUIRE(::std::memcmp(got.data(), msg, 6) == 0);
    REQUIRE(loop.liveHandleCount() == 0);
    ::close(sv[0]);
    ::close(sv[1]);
}

TEST_CASE("timerfd handle fires through the loop") {
    int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    REQUIRE(tfd >= 0);
    struct itimerspec its{};
    its.it_value.tv_nsec = 20 * 1000 * 1000;   // 20 ms one-shot
    REQUIRE(::timerfd_settime(tfd, 0, &its, nullptr) == 0);

    auto& loop = EventLoop::shared();
    bool fired = false;
    loop.addFd(tfd, static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        uint64_t exp;
        ssize_t r = ::read(tfd, &exp, sizeof(exp));
        (void)r;
        fired = true;
        loop.removeFd(tfd);
    });

    loop.runUntilEmpty();

    REQUIRE(fired);
    REQUIRE(loop.liveHandleCount() == 0);
    ::close(tfd);
}

TEST_CASE("unref'd handle does not keep the loop alive") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    auto& loop = EventLoop::shared();
    REQUIRE(loop.liveHandleCount() == 0);
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read),
               [](uint32_t) {}, /*ref=*/false);
    REQUIRE(loop.liveHandleCount() == 0);   // unref'd → not counted

    loop.runUntilEmpty();                   // returns despite the registered fd

    loop.removeFd(sv[0]);
    ::close(sv[0]);
    ::close(sv[1]);
    SUCCEED();
}

TEST_CASE("two ready fds in one pass both dispatch") {
    int a[2], b[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, a) == 0);
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, b) == 0);

    auto& loop = EventLoop::shared();
    int hits = 0;
    auto mk = [&](int rfd) {
        return [&, rfd](uint32_t) {
            char c; ::read(rfd, &c, 1);
            hits++;
            loop.removeFd(rfd);
        };
    };
    loop.addFd(a[0], static_cast<uint32_t>(IoInterest::Read), mk(a[0]));
    loop.addFd(b[0], static_cast<uint32_t>(IoInterest::Read), mk(b[0]));
    REQUIRE(::write(a[1], "x", 1) == 1);
    REQUIRE(::write(b[1], "y", 1) == 1);

    loop.runUntilEmpty();

    REQUIRE(hits == 2);
    REQUIRE(loop.liveHandleCount() == 0);
    ::close(a[0]); ::close(a[1]); ::close(b[0]); ::close(b[1]);
}

// ── Phase-2 loop-unification gate (T5, Step 0) ───────────────────────────────
// The windowed UI loop (select over the X fd + a wake eventfd) and the net loop
// (this epoll EventLoop) are separate today; Phase 2 folds the UI onto this loop.
// The core mechanism it relies on: ONE EventLoop can carry, in a single run,
// the three source kinds the merge brings together —
//   • a UI-wake eventfd   (background thread -> UI; today Window::_wake_fd)
//   • a frame/pacing timerfd (today the select() timeout driving momentum/tooltip)
//   • an async socket     (net/HTTP readiness)
// — all delivered serially on the one driving thread. This promotes the
// standalone loopmerge spike probe into a gate against the real EventLoop, so
// later migration steps (select() -> runOnce()) can't silently regress it.
TEST_CASE("one loop services a UI-wake eventfd, a frame timerfd and a socket in a single run") {
    int uifd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);               // UI wake
    REQUIRE(uifd >= 0);
    int tfd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);  // frame tick
    REQUIRE(tfd >= 0);
    struct itimerspec its{};
    its.it_value.tv_nsec = 10 * 1000 * 1000;   // 10 ms one-shot
    REQUIRE(::timerfd_settime(tfd, 0, &its, nullptr) == 0);
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);           // net readiness

    auto& loop = EventLoop::shared();
    const auto driver_thread = ::std::this_thread::get_id();
    bool ui = false, frame = false, net = false;

    loop.addFd(uifd, static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        REQUIRE(::std::this_thread::get_id() == driver_thread);   // one thread, serialized
        uint64_t v; ssize_t r = ::read(uifd, &v, sizeof(v)); (void)r;
        ui = true;
        loop.removeFd(uifd);
    });
    loop.addFd(tfd, static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        REQUIRE(::std::this_thread::get_id() == driver_thread);
        uint64_t exp; ssize_t r = ::read(tfd, &exp, sizeof(exp)); (void)r;
        frame = true;
        loop.removeFd(tfd);
    });
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        REQUIRE(::std::this_thread::get_id() == driver_thread);
        char buf[8]; ssize_t r = ::read(sv[0], buf, sizeof(buf)); (void)r;
        net = true;
        loop.removeFd(sv[0]);
    });

    // UI wake + net data are ready immediately; the timer arms itself after 10 ms.
    uint64_t one = 1;
    REQUIRE(::write(uifd, &one, sizeof(one)) == (ssize_t)sizeof(one));
    REQUIRE(::write(sv[1], "x", 1) == 1);

    loop.runUntilEmpty();   // services all three, draining as each removes itself

    REQUIRE(ui);
    REQUIRE(frame);
    REQUIRE(net);
    REQUIRE(loop.liveHandleCount() == 0);
    ::close(uifd); ::close(tfd); ::close(sv[0]); ::close(sv[1]);
}

TEST_CASE("runOnce() refuses reentrant pumping (the UI-thread HTTP footgun)") {
    // A handler that tries to pump the loop again — the shape of calling
    // AsyncHTTP::runUntilDone()/poll() from inside an event handler. The guard
    // must turn that into a thrown EventLoopException, not silent nesting.
    auto& loop = EventLoop::shared();
    int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    REQUIRE(efd >= 0);

    bool handler_ran = false, threw = false;
    loop.addFd(efd, static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        uint64_t v; ssize_t n = ::read(efd, &v, sizeof(v)); (void)n;   // drain
        handler_ran = true;
        try { loop.runOnce(0); }                      // reentrant pump — must throw
        catch (const EventLoopException&) { threw = true; }
    }, /*ref=*/false);

    uint64_t one = 1; ssize_t w = ::write(efd, &one, sizeof(one)); (void)w;
    loop.runOnce(50);                                 // outer pump dispatches the handler

    REQUIRE(handler_ran);
    REQUIRE(threw);                                   // the reentrant runOnce was refused

    // And the loop is usable again afterward (guard reset cleanly on unwind).
    loop.runOnce(0);                                  // must not throw
    loop.removeFd(efd);
    ::close(efd);
    SUCCEED();
}

// ── : Hangup ─────────────────────────────────────────────────────────
// from_epoll dropped EPOLLERR/EPOLLHUP, so a handler registered for Write only was
// redispatched with ready == 0 on every pass once its peer went away (a 100 % CPU
// spin, see Yeet.Net.Sockets/tests/cpp/test_b6_hangup_drain.cpp). The loop now
// reports IoInterest::Hangup for ERR/HUP always, and for a peer's plain close
// (EPOLLRDHUP) when the registration asked for Hangup.

TEST_CASE("B6: a registration that asks for Hangup is told when its peer closes", "[b6]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    auto& loop = EventLoop::shared();
    uint32_t seen = 0; int calls = 0;
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Hangup), [&](uint32_t ready) {
        seen |= ready; calls++;
        loop.removeFd(sv[0]);                 // act on it, as Socket does
    });
    ::close(sv[1]);                           // the peer goes away
    loop.runOnce(200);
    CHECK((seen & static_cast<uint32_t>(IoInterest::Hangup)) != 0);
    CHECK((seen & static_cast<uint32_t>(IoInterest::Write)) == 0);   // Write was not asked for
    CHECK(calls == 1);
    ::close(sv[0]);
}

TEST_CASE("B6: Hangup rides along with Read, and the data is still delivered first", "[b6]") {
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    auto& loop = EventLoop::shared();
    ::std::string got; bool hangup = false; int calls = 0;
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read) | static_cast<uint32_t>(IoInterest::Hangup), [&](uint32_t ready) {
        calls++;
        if (ready & static_cast<uint32_t>(IoInterest::Hangup)) hangup = true;
        char buf[16]; ssize_t n = ::read(sv[0], buf, sizeof buf);
        if (n > 0) got.append(buf, (size_t)n);
        if (n <= 0) loop.removeFd(sv[0]);     // EOF: unregister, or level-triggered epoll repeats forever
    });
    REQUIRE(::write(sv[1], "bye", 3) == 3);
    ::close(sv[1]);
    for (int i = 0; i < 10 && calls < 2; i++) loop.runOnce(50);
    CHECK(got == "bye");
    CHECK(hangup);
    CHECK(calls <= 3);                        // data pass, EOF pass — not thousands
    ::close(sv[0]);
}

TEST_CASE("B6: without asking for Hangup, a Read registration still sees EOF the ordinary way", "[b6]") {
    // Unchanged behaviour, pinned: handlers that never look at the new bit are unaffected.
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    auto& loop = EventLoop::shared();
    int eofs = 0;
    loop.addFd(sv[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        char buf[8]; ssize_t n = ::read(sv[0], buf, sizeof buf);
        if (n == 0) { eofs++; loop.removeFd(sv[0]); }
    });
    ::close(sv[1]);
    loop.runOnce(200);
    CHECK(eofs == 1);
    ::close(sv[0]);
}

// Review, E-1: a descriptor closed without removeFd: left its entry in the
// loop's table; when the kernel handed the number out again, addFd: took it for a known
// descriptor, asked epoll to MODIFY it, and threw ENOENT.
TEST_CASE("addFd registers a descriptor whose number an unremoved, closed one used to have") {
    auto& loop = EventLoop::shared();
    int p[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0);
    loop.addFd(p[0], static_cast<uint32_t>(IoInterest::Read), [](uint32_t) {}, true);
    size_t live = loop.liveHandleCount();
    int old = p[0];
    ::close(p[0]);                                   // closed; never removed from the loop
    int q[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, q) == 0);
    int reused = (q[0] == old) ? q[0] : (q[1] == old ? q[1] : -1);
    if (reused < 0) { loop.removeFd(old); ::close(p[1]); ::close(q[0]); ::close(q[1]); SUCCEED("the number was not reused here"); return; }
    int other = (reused == q[0]) ? q[1] : q[0];

    int fired = 0;
    REQUIRE_NOTHROW(loop.addFd(reused, static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) { ++fired; char b[8]; (void)!::read(reused, b, sizeof b); }, false));
    REQUIRE(loop.liveHandleCount() == live - 1);     // the dead descriptor's ref went with it; the new one is unref'd
    REQUIRE(::write(other, "x", 1) == 1);
    loop.runOnce(500);
    REQUIRE(fired == 1);                             // and the new registration really is live
    loop.removeFd(reused);
    ::close(p[1]); ::close(q[0]); ::close(q[1]);
}

TEST_CASE("a failed addFd leaves nothing behind") {
    auto& loop = EventLoop::shared();
    size_t live = loop.liveHandleCount();
    REQUIRE_THROWS_AS(loop.addFd(987654, static_cast<uint32_t>(IoInterest::Read), [](uint32_t) {}, true), EventLoopException);   // not a descriptor
    REQUIRE(loop.liveHandleCount() == live);
    // the same number, once it is a real descriptor, registers as new
    REQUIRE_THROWS_AS(loop.addFd(987654, static_cast<uint32_t>(IoInterest::Read), [](uint32_t) {}, true), EventLoopException);
    REQUIRE(loop.liveHandleCount() == live);
}

// Review, E-2: a pass collects its events before dispatching any. When an
// earlier handler closed a descriptor and its number went to a new one, the event already
// collected for the old one was delivered to the new one's handler.
TEST_CASE("an event for a closed descriptor is not delivered to a new one that got its number") {
    auto& loop = EventLoop::shared();
    int a[2], b[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, a) == 0);
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, b) == 0);
    const uint32_t RH = static_cast<uint32_t>(IoInterest::Read) | static_cast<uint32_t>(IoInterest::Hangup);
    int oldB = b[0], fresh = -1, keep[2] = {-1, -1};
    int bRan = 0, newcomerRan = 0;
    loop.addFd(b[0], RH, [&](uint32_t) { ++bRan; }, false);
    loop.addFd(a[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) {
        char x[8]; (void)!::read(a[0], x, sizeof x);
        loop.removeFd(b[0]); ::close(b[0]);                        // B is closed, properly…
        REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, keep) == 0); // …and a healthy new pair takes its number
        fresh = keep[0];
        loop.addFd(fresh, RH, [&](uint32_t) { ++newcomerRan; }, false);
    }, false);
    REQUIRE(::write(a[1], "x", 1) == 1);                           // A is ready first
    REQUIRE(::write(b[1], "y", 1) == 1); ::close(b[1]);            // then B: data and a hangup
    loop.runOnce(500);
    REQUIRE(bRan == 0);                                            // B was removed before its turn
    if (fresh == oldB) REQUIRE(newcomerRan == 0);                  // nothing has happened on the new one
    // The new registration is live: its own events arrive.
    REQUIRE(::write(keep[1], "z", 1) == 1);
    loop.runOnce(500);
    REQUIRE(newcomerRan == 1);
    loop.removeFd(a[0]); loop.removeFd(fresh);
    ::close(a[0]); ::close(a[1]); ::close(keep[0]); ::close(keep[1]);
}

TEST_CASE("changing a registration's interest or handler keeps its events coming") {
    // The generation tag must survive a re-add of the SAME descriptor and a modifyFd.
    auto& loop = EventLoop::shared();
    int p[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0);
    int first = 0, second = 0;
    loop.addFd(p[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) { ++first; }, false);
    loop.addFd(p[0], static_cast<uint32_t>(IoInterest::Read), [&](uint32_t) { ++second; char b[8]; (void)!::read(p[0], b, sizeof b); }, false);
    loop.modifyFd(p[0], static_cast<uint32_t>(IoInterest::Read) | static_cast<uint32_t>(IoInterest::Hangup));
    REQUIRE(::write(p[1], "x", 1) == 1);
    loop.runOnce(500);
    REQUIRE(first == 0);
    REQUIRE(second == 1);
    loop.removeFd(p[0]); ::close(p[0]); ::close(p[1]);
}
