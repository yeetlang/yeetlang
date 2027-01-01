// test_ui_http_coexist.cpp — Catch2: the Phase-2 (T5 Step 4) HTTP convergence gate.
//
// Proves an async HTTP request completes while a window loop is live, both on the
// ONE shared EventLoop — the coexistence the old select()-only UI loop could not
// provide. The window is a fake WindowBackend driven by the real FrameDriver (no
// Blend2D / XCB), and the request uses the REAL AsyncEngine (curl) against a
// loopback HTTP server. Crucially the request is driven ONLY by the window's
// FrameDriver::pumpOnce — never AsyncHTTP::runUntilDone — so this is the merge:
// the window's runOnce turns service curl's sockets too.
//
// Display-free but NOT dependency-free: links the HTTP + EventLoop + Core impls
// and libcurl (like test_http / test_net_async). Runs in CI headless.

#include <catch2/catch_all.hpp>

#include "yeet_graphics_ui_driver.h"
#include "yeet_net_http.h"

#include <sys/eventfd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <thread>
#include <string>
#include <vector>

using namespace ::Yeet::Graphics::UI;
using ::Yeet::Foundation::EventLoop::EventLoop;

namespace {

struct FakeBackend : backend::WindowBackend {
    int  fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    int  drain_count = 0;
    bool closing = false;
    std::vector<int> inputFds() override { return { fd }; }
    backend::WaitPlan beginWait() override { return backend::WaitPlan::ReadyToBlock; }
    void endWait(bool) override {}
    bool drainEvents() override { uint64_t v; ssize_t n = ::read(fd, &v, sizeof(v)); (void)n; ++drain_count; return true; }
    bool shouldClose() override { return closing; }
    void present(const backend::FrameBuffer&) override {}
    ~FakeBackend() override { if (fd >= 0) ::close(fd); }
};

// Minimal one-shot loopback HTTP/1.1 server on an ephemeral port; returns the
// listening socket and sets `port`.
int start_server(int& port) {
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1; ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = 0;
    ::bind(s, (sockaddr*)&a, sizeof(a));
    ::listen(s, 1);
    socklen_t al = sizeof(a); ::getsockname(s, (sockaddr*)&a, &al); port = ntohs(a.sin_port);
    return s;
}

}  // namespace

TEST_CASE("async HTTP completes while a window loop is live — one shared EventLoop") {
    int port = 0;
    int srv = start_server(port);
    std::thread server([srv] {
        int c = ::accept(srv, nullptr, nullptr);
        if (c < 0) return;
        char buf[2048];
        ssize_t n = ::read(c, buf, sizeof(buf)); (void)n;   // consume the request head
        const char* resp =
            "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello";
        ssize_t w = ::write(c, resp, ::strlen(resp)); (void)w;
        ::close(c);
        ::close(srv);
    });

    EventLoop& loop = EventLoop::shared();
    FakeBackend be;
    int wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    driver::FrameDriver drv(be, loop, wake);
    drv.registerFds();

    std::string url = "http://127.0.0.1:" + std::to_string(port) + "/";
    auto req = ::Yeet::Net::HTTP::AsyncHTTP::get(url);

    // Drive ONLY the window loop — never AsyncHTTP::runUntilDone. If the merge
    // holds, the window's runOnce turns service curl's sockets too.
    for (int i = 0; i < 600 && !req->get_done(); ++i) drv.pumpOnce(10);

    CHECK(req->get_done());               // async HTTP completed via the window loop
    CHECK(req->get_status() == 200);
    CHECK(req->get_body() == "hello");    // body round-tripped
    CHECK(be.drain_count > 0);            // the window backend was serviced on the same loop

    be.closing = true;
    drv.pumpOnce(10);
    drv.unregisterFds();
    ::close(wake);
    server.join();
}
