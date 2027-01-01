// test_ui_backend.cpp — Catch2 conformance scaffold for the WindowBackend seam
// (yeet_graphics_ui_backend.h). Header-only, display-free, no Blend2D/XCB.
//
// Phase-2 (T5) Step 2a: proves the interface is implementable and pins the
// driver-side wait contract (prepare_to_wait + the Wayland-general
// beginWait/endWait/DispatchAndRetry bracket) before any real backend (2b/2c)
// is built against it.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_backend.h"

#include <vector>
#include <cstdint>

using namespace ::Yeet::Graphics::UI::backend;

namespace {

// A fake backend that records calls and can be scripted to return
// DispatchAndRetry a fixed number of times before ReadyToBlock (the Wayland
// prepare_read loop shape). X11/headless behaviour == retries_before_ready 0.
struct FakeBackend : WindowBackend {
    int  retries_before_ready = 0;   // how many DispatchAndRetry before ReadyToBlock
    int  begin_calls = 0;
    int  drain_calls = 0;
    int  end_calls = 0;
    bool last_end_readable = false;
    int  present_calls = 0;
    FrameBuffer last_frame{nullptr, 0, 0, 0};
    std::vector<int> fds;
    bool want_close = false;          // scripted close state for shouldClose()

    std::vector<int> inputFds() override { return fds; }

    WaitPlan beginWait() override {
        ++begin_calls;
        if (begin_calls <= retries_before_ready) return WaitPlan::DispatchAndRetry;
        return WaitPlan::ReadyToBlock;
    }
    void endWait(bool inputReadable) override { ++end_calls; last_end_readable = inputReadable; }
    bool drainEvents() override { ++drain_calls; return false; }
    bool shouldClose() override { return want_close; }
    void present(const FrameBuffer& frame) override { ++present_calls; last_frame = frame; }
};

}  // namespace

TEST_CASE("WindowBackend — the interface is implementable and callable") {
    FakeBackend be;
    be.fds = {7};
    REQUIRE(be.inputFds() == std::vector<int>{7});
    REQUIRE(be.drainEvents() == false);
    be.endWait(true);
    REQUIRE(be.end_calls == 1);
    REQUIRE(be.last_end_readable == true);
}

TEST_CASE("prepare_to_wait — X11/headless shape: one beginWait, no retry") {
    FakeBackend be;                 // retries_before_ready == 0
    int retries = prepare_to_wait(be);
    REQUIRE(retries == 0);
    REQUIRE(be.begin_calls == 1);
    REQUIRE(be.drain_calls == 0);   // never had queued events
}

TEST_CASE("prepare_to_wait — Wayland shape: drains and retries until ReadyToBlock") {
    FakeBackend be;
    be.retries_before_ready = 2;    // two queued-event passes, then clear
    int retries = prepare_to_wait(be);
    REQUIRE(retries == 2);
    REQUIRE(be.drain_calls == 2);   // one drain per DispatchAndRetry
    REQUIRE(be.begin_calls == 3);   // 2 retries + the final ReadyToBlock
}

TEST_CASE("WindowBackend — present carries the frame buffer through unchanged") {
    FakeBackend be;
    const uint32_t pixels[4] = {0, 1, 2, 3};
    FrameBuffer fb{pixels, 2, 2, 8};
    be.present(fb);
    REQUIRE(be.present_calls == 1);
    REQUIRE(be.last_frame.pixels == pixels);
    REQUIRE(be.last_frame.width == 2);
    REQUIRE(be.last_frame.height == 2);
    REQUIRE(be.last_frame.stride == 8);
}

TEST_CASE("WaitPlan — the two plans are distinct") {
    REQUIRE(WaitPlan::ReadyToBlock != WaitPlan::DispatchAndRetry);
}

TEST_CASE("WindowBackend — shouldClose reports the backend's close state") {
    FakeBackend be;
    REQUIRE(be.shouldClose() == false);   // a fresh window is not closing
    be.want_close = true;                 // native quit / close() would set this
    REQUIRE(be.shouldClose() == true);    // the driver queries it after drainEvents()
}
