// test_ui_driver.cpp — Catch2 coexistence test for the FrameDriver
// (yeet_graphics_ui_driver.h). Display-free: a fake WindowBackend (no Blend2D /
// XCB) is driven over the REAL Yeet.Foundation.EventLoop, proving the Phase-2
// (T5) merge — window input fd + UI-wake eventfd + a loopback socket + a timerfd
// are all serviced in one runOnce() loop, on the one driving thread. This is the
// coexistence the old select()-only UI loop could not provide.
//
// Step 3b gate. Step 3c then rewires the real XCB run() onto this driver (that is
// [windowed], build-platform only). The fake backend here mirrors the X11/headless
// shape: beginWait → ReadyToBlock, endWait no-op-ish (records readability),
// drainEvents consumes its input fd, shouldClose returns a flag.

#include <catch2/catch_all.hpp>

#include "yeet_graphics_ui_driver.h"

#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <cstdint>
#include <thread>
#include <vector>

using namespace ::Yeet::Graphics::UI;
using ::Yeet::Foundation::EventLoop::EventLoop;
using ::Yeet::Foundation::EventLoop::IoInterest;

namespace {

// A fake windowing backend whose "display socket" is a real eventfd, so the
// EventLoop can actually watch it. drainEvents() consumes the fd (as xcb's poll
// drains the X socket) and records the driving thread.
struct FakeBackend : backend::WindowBackend {
    int  fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    int  drain_count = 0;
    int  saw_readable = 0;
    bool closing = false;
    std::thread::id drain_tid{};

    std::vector<int> inputFds() override { return { fd }; }
    backend::WaitPlan beginWait() override { return backend::WaitPlan::ReadyToBlock; }
    void endWait(bool inputReadable) override { if (inputReadable) ++saw_readable; }
    bool drainEvents() override {
        uint64_t v; ssize_t n = ::read(fd, &v, sizeof(v)); (void)n;  // consume input
        ++drain_count;
        drain_tid = std::this_thread::get_id();
        return true;
    }
    bool shouldClose() override { return closing; }
    void present(const backend::FrameBuffer&) override {}

    ~FakeBackend() override { if (fd >= 0) ::close(fd); }
};

}  // namespace

TEST_CASE("FrameDriver — window, UI-wake, socket and timer share one runOnce loop") {
    EventLoop& loop = EventLoop::shared();
    FakeBackend be;
    int wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    driver::FrameDriver drv(be, loop, wake);
    drv.registerFds();

    // A loopback socket and a one-shot timerfd, registered directly on the SAME
    // loop — standing in for async net I/O and a timer deadline.
    int sv[2];
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    bool socket_got = false, timer_fired = false;
    const std::thread::id main_tid = std::this_thread::get_id();
    std::thread::id sock_tid{}, tmr_tid{};

    loop.addFd(sv[0], (uint32_t)IoInterest::Read, [&](uint32_t) {
        char b[8]; ssize_t n = ::read(sv[0], b, sizeof(b)); (void)n;
        socket_got = true; sock_tid = std::this_thread::get_id();
    }, /*ref=*/false);

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    REQUIRE(tfd >= 0);
    struct itimerspec its{};
    its.it_value.tv_nsec = 5 * 1000 * 1000;  // 5ms one-shot
    timerfd_settime(tfd, 0, &its, nullptr);
    loop.addFd(tfd, (uint32_t)IoInterest::Read, [&](uint32_t) {
        uint64_t v; ssize_t n = ::read(tfd, &v, sizeof(v)); (void)n;
        timer_fired = true; tmr_tid = std::this_thread::get_id();
    }, /*ref=*/false);

    // Ring the window's input and the async UI-wake, and send socket data.
    const uint64_t one = 1;
    ssize_t w1 = ::write(be.fd, &one, sizeof(one)); (void)w1;
    ssize_t w2 = ::write(wake,  &one, sizeof(one)); (void)w2;
    ssize_t w3 = ::write(sv[1], "hi", 2);           (void)w3;

    // Drive the merged loop; the timer needs ~5ms, so allow several turns.
    for (int i = 0; i < 50 && !(socket_got && timer_fired && be.saw_readable > 0); ++i)
        drv.pumpOnce(10);

    CHECK(be.drain_count > 0);        // backend drained each turn
    CHECK(be.saw_readable > 0);       // display fd readability reached endWait()
    CHECK(drv.dirty());               // UI-wake set the dirty flag
    CHECK(socket_got);                // socket serviced by the same loop
    CHECK(timer_fired);               // timerfd serviced by the same loop
    CHECK(be.drain_tid == main_tid);  // all handlers ran on the one driving thread
    CHECK(sock_tid == main_tid);
    CHECK(tmr_tid == main_tid);

    // shouldClose() stops the loop.
    be.closing = true;
    CHECK(drv.pumpOnce(10) == false);

    drv.unregisterFds();
    loop.removeFd(sv[0]);
    loop.removeFd(tfd);
    ::close(sv[0]); ::close(sv[1]); ::close(tfd); ::close(wake);
}
