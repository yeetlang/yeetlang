// test_net_shard.cpp — C1.4 connection sharding.
//
// A listening socket accepts connections on its own lane (lane 0 here), but with
// worker reactor lanes live (YEET_LANES>0) each accepted connection is handed off to a
// worker lane: its onConnection handler runs there, its fd is registered on that lane's
// reactor, and its I/O is serviced there — spreading connections across cores.
//
// This lives in its OWN test binary on purpose: ReactorPool worker lanes are
// process-lifetime (C1.2, R8), so a run that mints them must not share a process with
// the single-lane loopback tests (they would then shard onto a stopped pool).

#include <catch2/catch_all.hpp>
#include "yeet_net_sockets.h"
#include "yeet_foundation_eventloop.h"

#include <thread>
#include <atomic>
#include <mutex>
#include <set>
#include <vector>
#include <string>
#include <chrono>
#include <cstdlib>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Net::Sockets;

static int pick_port() { return 16000 + (int)(::getpid() % 2000); }   // below 32768: not a port the OS hands to outgoing connections

TEST_CASE("C1.4: accepted connections are sharded onto worker lanes, not the listener's") {
    ::setenv("YEET_LANES", "4", 1);
    ReactorPool::instance().start();
    REQUIRE(ReactorPool::instance().count() == 4);

    const int port = pick_port();
    auto srv = Socket::listenOnPort(port);
    REQUIRE(srv);

    std::mutex mu;
    std::set<std::thread::id> conn_threads;   // threads onConnection ran on
    std::atomic<int> accepted{0};
    auto driver_id = std::this_thread::get_id();   // this thread drives the listener loop

    srv->onConnection([&](std::shared_ptr<Socket> c) {
        { std::lock_guard<std::mutex> lk(mu); conn_threads.insert(std::this_thread::get_id()); }
        accepted.fetch_add(1);
        // A handler stored on a socket must not hold that socket strongly: socket -> handler ->
        // socket is a cycle nothing ever frees.
        // Yeet code cannot write that cycle — a stored handler takes its owner weakly — so the
        // C++ here does what the compiler emits: capture weakly and lock.
        std::weak_ptr<Socket> wc = c;
        c->onReadable([wc](Bytes d) { if (auto s = wc.lock()) s->writeBytes(d); });   // echo
    });

    const int N = 6;
    std::atomic<int> round_trips{0};
    std::thread clients([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        std::vector<std::shared_ptr<Socket>> keep;
        for (int i = 0; i < N; i++) {
            auto cli = Socket::connect("127.0.0.1", port);
            if (!cli) continue;
            cli->writeBytes(Bytes("ping", 4));
            Bytes back = cli->readBytes(4);                  // blocking read of the echo
            if (back._buf.size() == 4) round_trips.fetch_add(1);
            keep.push_back(cli);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        for (auto& k : keep) k->close();
    });

    // Drive the listener's (lane 0) loop on this thread so accepts fire; the sharded
    // connections are serviced by the ReactorPool worker threads.
    for (int i = 0; i < 300 && round_trips.load() < N; i++) EventLoop::shared().runOnce(10);
    clients.join();
    for (int i = 0; i < 40; i++) EventLoop::shared().runOnce(10);

    size_t distinct;
    {
        std::lock_guard<std::mutex> lk(mu);
        distinct = conn_threads.size();
        for (auto id : conn_threads) CHECK(id != driver_id);   // handled off the listener thread
    }
    CHECK(accepted.load() == N);
    CHECK(round_trips.load() == N);     // every sharded connection echoed end-to-end
    CHECK(distinct >= 2);               // spread across more than one worker lane

    srv->unwatch();
    srv->close();
    ReactorPool::instance().stop();
    ::unsetenv("YEET_LANES");
}
