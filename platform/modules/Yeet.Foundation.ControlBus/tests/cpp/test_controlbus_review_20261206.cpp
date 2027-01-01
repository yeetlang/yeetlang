// test_controlbus_review_20261206.cpp — regression tests for the review of
// Yeet.Foundation.ControlBus.
//
//   B-1  BrokerCounter add: wrapped past the ends of Int
//   B-2  BrokerCounter tryTake: with a negative amount added to the counter
//   B-3  a thread the system refuses left the pool as a native exception   (probe only: needs a
//        process limit and a non-root user; repro/audit-/controlbus-review)
//   B-4  an exception leaving a pool job ended the process
//   B-5  recentLog: / setWorkers: range arithmetic
//   B-6  entries of ended subscriptions stayed until a publish on the same topic
//   B-7  a subscription ended by an earlier handler of the same publish still ran once
//   B-8  subscriberCount: left out background subscribers
//   B-10 the event log kept each of its last 500 payloads whole (owner : a limit
//        per entry, 256 bytes unless set, settable at run time)

#include <catch2/catch_all.hpp>
#include "yeet_foundation_controlbus.h"

#include <atomic>
#include <chrono>
#include <climits>
#include <memory>
#include <string>
#include <thread>

using namespace Yeet::Foundation::ControlBus;

namespace {
std::shared_ptr<ClosurePacketHandler> nop() { return std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {}); }
void bind_main() { ::Yeet::Core::rt::LaneRegistry::instance().main().bind_current_thread(); }
}  // namespace

TEST_CASE("B-1: BrokerCounter add: raises instead of wrapping", "[controlbus][review-20261206]") {
    Broker b;
    auto hi = b.counter("hi", INT64_MAX);
    CHECK_THROWS_AS(hi.add(1), ::Yeet::Core::Exception);
    CHECK(hi.get() == INT64_MAX);                 // left as it was
    auto lo = b.counter("lo", INT64_MIN);
    CHECK_THROWS_AS(lo.add(-1), ::Yeet::Core::Exception);
    CHECK(lo.get() == INT64_MIN);
    auto c = b.counter("c", 5);
    CHECK(c.add(-7) == -2);                       // negative to subtract is still the contract
    CHECK(hi.add(-1) == INT64_MAX - 1);
}

TEST_CASE("B-2: BrokerCounter tryTake: refuses a negative amount", "[controlbus][review-20261206]") {
    Broker b;
    auto q = b.counter("quota", 10);
    CHECK_THROWS_AS(q.tryTake(-5), ::Yeet::Core::Exception);
    CHECK(q.get() == 10);
    CHECK(q.tryTake(0));
    CHECK(q.tryTake(10));
    CHECK_FALSE(q.tryTake(1));
    CHECK(q.get() == 0);
}

TEST_CASE("B-4: an exception leaving a pool job is reported, the pool keeps working", "[controlbus][review-20261206]") {
    std::atomic<int> ran{0};
    REQUIRE(ControlBus::offload([] { throw ::Yeet::Core::Exception("review-20261206 B-4 (expected in the test log)"); }));
    REQUIRE(ControlBus::offload([] { throw 42; }));
    REQUIRE(ControlBus::offload([&] { ran.store(1); }));
    for (int i = 0; i < 400 && ran.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(ran.load() == 1);
}

TEST_CASE("B-5: recentLog: with counts at the ends of Int", "[controlbus][review-20261206]") {
    bind_main();
    ControlBus::publish("review5.log", "a");
    ControlBus::publish("review5.log", "b");
    CHECK(ControlBus::recentLog(INT64_MIN).empty());
    CHECK(ControlBus::recentLog(-1).empty());
    CHECK(ControlBus::recentLog(0).empty());
    auto last = ControlBus::recentLog(1);
    REQUIRE(last.size() == 1);
    CHECK(last[0].find("|review5.log|b") != std::string::npos);
    CHECK(ControlBus::recentLog(INT64_MAX).size() >= 2);
}

// Counted in registry entries, not in memory: resident size means nothing under a sanitizer.
// Before the fix each of the first three sections ended with one entry per subscription made.
TEST_CASE("B-6: ended subscriptions leave nothing behind without a publish", "[controlbus][review-20261206]") {
    bind_main();
    const int N = 50000;
    const std::size_t kBound = 1024;              // the sweep runs at 256 adds or twice the live count
    auto& bus = ControlBusImpl::instance();
    SECTION("Broker, one topic nobody publishes to") {
        Broker b;
        for (int i = 0; i < N; ++i) { auto s = b.subscribe("t", nop()); s.deactivate(); }
        CHECK(b.registryEntries() < kBound);      // was N + 1
    }
    SECTION("Broker, a fresh topic per subscription") {
        Broker b;
        for (int i = 0; i < N; ++i) { auto s = b.subscribe("reply." + std::to_string(i), nop()); s.deactivate(); }
        CHECK(b.registryEntries() < kBound);      // was 2 N
    }
    SECTION("bus, a fresh topic per subscription") {
        const std::size_t before = bus.registryEntries();
        for (int i = 0; i < N; ++i) {
            auto s = ControlBus::subscribeMain("review6.reply." + std::to_string(i), nop());
            s.deactivate();
        }
        CHECK(bus.registryEntries() < before + kBound);      // was before + N (the topics)
    }
    SECTION("bus, background subscriptions on a fresh topic each") {
        const std::size_t before = bus.registryEntries();
        for (int i = 0; i < N; ++i) {
            auto s = ControlBus::subscribeBackground("review6.bg." + std::to_string(i), [](ControlBusPacket) {});
            s.deactivate();
        }
        CHECK(bus.registryEntries() < before + kBound);
    }
    SECTION("bus subscribe:handler:, the owner drops the handler") {
        struct H : PacketHandler { void handlePacket(ControlBusPacket) override {} };
        const std::size_t before = bus.registryEntries();
        for (int i = 0; i < N; ++i) { auto h = std::make_shared<H>(); ControlBus::subscribe("review6.dropped", h); }
        CHECK(bus.registryEntries() < before + kBound);      // was before + N
        CHECK(ControlBus::subscriberCount("review6.dropped") == 0);
    }
    SECTION("live subscriptions survive a sweep") {
        std::atomic<int> calls{0};
        auto keep = ControlBus::subscribeMain("review6.keep", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { calls.fetch_add(1); }));
        Broker b; int got = 0;
        auto bkeep = b.subscribe("keep", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { ++got; }));
        for (int i = 0; i < 2000; ++i) { auto s = ControlBus::subscribeMain("review6.churn", nop()); auto s2 = b.subscribe("churn", nop()); }
        ControlBus::publish("review6.keep", "");
        b.publish("keep", "");
        ::Yeet::Core::rt::LaneRegistry::instance().main().drain();
        CHECK(calls.load() == 1);
        CHECK(got == 1);
        CHECK(ControlBus::subscriberCount("review6.keep") == 1);
        CHECK(ControlBus::subscriberCount("review6.churn") == 0);
    }
}

TEST_CASE("B-7: a subscription ended by an earlier handler of the same publish does not run", "[controlbus][review-20261206]") {
    bind_main();
    int second = 0;
    Subscription sb;
    auto sa = ControlBus::subscribeMain("review7.t", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { sb.deactivate(); }));
    sb = ControlBus::subscribeMain("review7.t", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { ++second; }));
    ControlBus::publish("review7.t", "");
    CHECK(second == 0);                           // was 1
    CHECK(sa.active());
}

TEST_CASE("B-7: an object handler unsubscribed by an earlier handler of the same publish does not run", "[controlbus][review-20261206]") {
    bind_main();
    struct Count : PacketHandler { int n = 0; void handlePacket(ControlBusPacket) override { ++n; } };
    auto late = std::make_shared<Count>();
    auto first = std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { ControlBus::unsubscribe("review7.obj", late); });
    ControlBus::subscribe("review7.obj", first);
    ControlBus::subscribe("review7.obj", late);
    ControlBus::publish("review7.obj", "");
    CHECK(late->n == 0);                          // was 1
    ControlBus::unsubscribe("review7.obj", first);
}

TEST_CASE("B-7: one handler on two topics: ending one subscription leaves the other delivering", "[controlbus][review-20261206]") {
    bind_main();
    int a = 0, b = 0;
    auto h = std::make_shared<ClosurePacketHandler>([&](ControlBusPacket p) { if (p.key == "review7.a") ++a; else ++b; });
    auto s1 = ControlBus::subscribeMain("review7.a", h);
    auto s2 = ControlBus::subscribeMain("review7.b", h);
    s2.deactivate();
    ControlBus::publish("review7.a", "");
    ControlBus::publish("review7.b", "");
    CHECK(a == 1);
    CHECK(b == 0);
}

TEST_CASE("B-8: subscriberCount: counts background subscribers", "[controlbus][review-20261206]") {
    bind_main();
    CHECK(ControlBus::subscriberCount("review8.t") == 0);
    auto m = ControlBus::subscribeMain("review8.t", nop());
    auto b1 = ControlBus::subscribeBackground("review8.t", [](ControlBusPacket) {});
    auto b2 = ControlBus::subscribeBackground("review8.t", [](ControlBusPacket) {});
    CHECK(ControlBus::subscriberCount("review8.t") == 3);    // was 1
    b1.deactivate();
    CHECK(ControlBus::subscriberCount("review8.t") == 2);
    m.deactivate(); b2.deactivate();
    CHECK(ControlBus::subscriberCount("review8.t") == 0);
}

// B-9: a duration past ~292 years overflowed the deadline into the past, so [OS sleepMs:],
// [ControlBus pumpMainLaneMs:] and timed waits given a "forever" number returned at once.
#include <poll.h>
#include <unistd.h>
TEST_CASE("B-9: deadlines from huge millisecond counts lie in the future", "[controlbus][lane][review-20261206]") {
    namespace rt = ::Yeet::Core::rt;
    const auto now = std::chrono::steady_clock::now();
    const auto year = std::chrono::hours(24 * 365);
    CHECK(rt::yeet_deadline_after_ms(INT64_MAX) > now + 50 * year);
    CHECK(rt::yeet_deadline_after_ms(10000000000000LL) > now + 50 * year);
    CHECK(rt::yeet_deadline_after_ms(1000) > now);
    CHECK(rt::yeet_deadline_after_ms(1000) < now + std::chrono::seconds(5));
    CHECK(rt::yeet_deadline_after_ms(-1) < now + std::chrono::seconds(1));
    CHECK(rt::yeet_deadline_after_ms(INT64_MIN) < now + std::chrono::seconds(1));
}

TEST_CASE("B-9: a lane's timed wait with a huge timeout waits for its event", "[controlbus][lane][review-20261206]") {
    namespace rt = ::Yeet::Core::rt;
    bind_main();
    int p[2]; REQUIRE(::pipe(p) == 0);
    std::thread writer([&] { std::this_thread::sleep_for(std::chrono::milliseconds(150)); char c = 'x'; (void)!::write(p[1], &c, 1); });
    const auto t0 = std::chrono::steady_clock::now();
    int r = rt::yeet_blocking_wait(p[0], POLLIN, INT64_MAX);
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    writer.join();
    CHECK(r == 1);                                // was 0 (timed out) at once
    CHECK(waited >= 100);
    ::close(p[0]); ::close(p[1]);
}

TEST_CASE("B-9: pumpMainLaneMs: with a negative count returns at once", "[controlbus][lane][review-20261206]") {
    bind_main();
    const auto t0 = std::chrono::steady_clock::now();
    ControlBus::pumpMainLaneMs(-5);
    ControlBus::pumpMainLaneMs(INT64_MIN);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1));
}

// B-10. The limit is process-wide: each case puts it back.
namespace {
struct LimitGuard { int64_t was = ControlBus::logPayloadLimit(); ~LimitGuard() { ControlBus::setLogPayloadLimit(was); } };
std::size_t log_bytes_held() { std::size_t n = 0; for (auto& e : ControlBusImpl::instance().log()) n += e.payload.capacity(); return n; }
}  // namespace

TEST_CASE("B-10: the event log keeps at most the limit of each payload", "[controlbus][review-20261206]") {
    bind_main();
    LimitGuard guard;
    CHECK(ControlBusImpl::kDefaultLogPayloadLimit == 256);
    ControlBus::setLogPayloadLimit(256);
    const std::string big(1 << 20, 'x');
    for (int i = 0; i < 600; ++i) ControlBus::publish("review10.big", big);
    CHECK(log_bytes_held() <= 500 * 512);         // was 500 MiB
    auto last = ControlBus::recentLog(1);
    REQUIRE(last.size() == 1);
    const std::string want = "|review10.big|" + std::string(256, 'x') + "\xE2\x80\xA6(+" + std::to_string((1 << 20) - 256) + " more bytes)";
    CHECK(last[0].size() < 400);
    CHECK(last[0].substr(last[0].find('|')) == want);
    auto ev = ControlBusImpl::instance().log().back();
    CHECK(ev.payload.size() == 256);
    CHECK(ev.payloadBytes == (1 << 20));
}

TEST_CASE("B-10: a payload within the limit is logged whole, with no marker", "[controlbus][review-20261206]") {
    bind_main();
    LimitGuard guard;
    ControlBus::setLogPayloadLimit(5);
    ControlBus::publish("review10.small", "12345");
    CHECK(ControlBus::recentLog(1)[0].substr(ControlBus::recentLog(1)[0].find('|')) == "|review10.small|12345");
    ControlBus::publish("review10.small", "123456");
    CHECK(ControlBus::recentLog(1)[0].substr(ControlBus::recentLog(1)[0].find('|')) == "|review10.small|12345\xE2\x80\xA6(+1 more bytes)");
    ControlBus::publish("review10.small", "");
    CHECK(ControlBus::recentLog(1)[0].substr(ControlBus::recentLog(1)[0].find('|')) == "|review10.small|");
}

TEST_CASE("B-10: the limit is settable at run time, both ways", "[controlbus][review-20261206]") {
    bind_main();
    LimitGuard guard;
    const std::string body(10000, 'y');
    ControlBus::setLogPayloadLimit(100000);
    CHECK(ControlBus::logPayloadLimit() == 100000);
    ControlBus::publish("review10.rt", body);
    CHECK(ControlBusImpl::instance().log().back().payload == body);          // raised: kept whole

    ControlBus::setLogPayloadLimit(10);                                      // lowered: what is held is trimmed
    auto ev = ControlBusImpl::instance().log().back();
    CHECK(ev.payload == std::string(10, 'y'));
    CHECK(ev.payloadBytes == 10000);
    CHECK(log_bytes_held() <= 500 * 64);

    ControlBus::setLogPayloadLimit(100000);                                  // raised again: bytes do not come back
    CHECK(ControlBusImpl::instance().log().back().payload.size() == 10);
    ControlBus::publish("review10.rt", body);
    CHECK(ControlBusImpl::instance().log().back().payload.size() == 10000);

    ControlBus::setLogPayloadLimit(0);                                       // zero: sizes only
    ControlBus::publish("review10.rt", "abc");
    CHECK(ControlBus::recentLog(1)[0].substr(ControlBus::recentLog(1)[0].find('|')) == "|review10.rt|\xE2\x80\xA6(+3 more bytes)");

    ControlBus::setLogPayloadLimit(INT64_MAX);                               // "no limit" needs no special value
    ControlBus::publish("review10.rt", body);
    CHECK(ControlBusImpl::instance().log().back().payload.size() == 10000);

    CHECK_THROWS_AS(ControlBus::setLogPayloadLimit(-1), ::Yeet::Core::Exception);
    CHECK(ControlBus::logPayloadLimit() == INT64_MAX);                       // a refused value changes nothing
}

TEST_CASE("B-10: the cut does not split a UTF-8 character", "[controlbus][review-20261206]") {
    bind_main();
    LimitGuard guard;
    const std::string euro = "\xE2\x82\xAC";                               // 3 bytes
    for (int limit = 3; limit <= 6; ++limit) {
        ControlBus::setLogPayloadLimit(limit);
        ControlBus::publish("review10.utf8", euro + euro + euro);
        const std::string kept = ControlBusImpl::instance().log().back().payload;
        CHECK(kept.size() % 3 == 0);
        CHECK(kept.size() <= static_cast<std::size_t>(limit));
        CHECK(kept.size() + 3 > static_cast<std::size_t>(limit));
    }
    ControlBus::setLogPayloadLimit(2);                                        // not text: cut where asked
    ControlBus::publish("review10.utf8", std::string("\x80\x80\x80\x80\x80\x80", 6));
    CHECK(ControlBusImpl::instance().log().back().payload.size() <= 2);
}
