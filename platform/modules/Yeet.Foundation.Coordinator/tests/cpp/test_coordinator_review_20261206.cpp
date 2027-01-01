// Review of Yeet.Foundation.Coordinator (C-1 … C-3). One test per finding; each
// failed before its fix. See the  adversarial review, "Store and Coordinator".
//
//   C-1  executeWithTimeout: with a huge timeout timed the group out at once
//   C-2  a Coordinator dropped before its join kept its units claimed for good
//   C-3  a refused register:named: left the caller's unit renamed
#include <catch2/catch_all.hpp>
#include "yeet_foundation_coordinator.h"

#include <atomic>
#include <chrono>
#include <climits>
#include <functional>
#include <memory>
#include <string>
#include <thread>

using namespace ::Yeet::Foundation::Coordinator;
using ::Yeet::Core::Invocation;
using ::Yeet::Core::InvocationResultSet;
using ::Yeet::Foundation::ControlBus::Broker;
namespace rt = ::Yeet::Core::rt;

namespace {
struct Unit : Invocation {
    std::function<std::string()> body;
    Unit(std::string label, std::function<std::string()> b) : body(std::move(b)) { setLabel(label); }
    std::string run() override { return body(); }
};
std::shared_ptr<Unit> unit(std::string label, std::function<std::string()> b = [] { return std::string("ok"); }) {
    return std::make_shared<Unit>(std::move(label), std::move(b));
}
void bind_main() { rt::LaneRegistry::instance().main().bind_current_thread(); }
void wait_done(Coordinator& c) {
    for (int i = 0; i < 2000 && !c.isDone(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    rt::LaneRegistry::instance().main().drain();
}
}  // namespace

TEST_CASE("C-1: executeWithTimeout: with a huge timeout does not time out", "[coordinator][review-20261206]") {
    bind_main();
    auto broker = std::make_shared<Broker>();
    for (int64_t ms : { (int64_t)INT64_MAX, (int64_t)10000000000000LL, (int64_t)10000000000000000LL }) {
        auto c = Coordinator::on(broker);
        c->registerUnit(unit("slow", [] { std::this_thread::sleep_for(std::chrono::milliseconds(120)); return std::string("done"); }));
        c->executeWithTimeout(ms);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        CHECK_FALSE(c->isDone());                 // was true: the deadline had overflowed into the past
        CHECK_FALSE(c->resultSet().get_timedOut());
        wait_done(*c);
        REQUIRE(c->isDone());
        auto r = c->resultSet();
        CHECK_FALSE(r.get_timedOut());
        CHECK_FALSE(r.get_cancelled());
    }
}

TEST_CASE("C-1: an ordinary timeout still fires", "[coordinator][review-20261206]") {
    bind_main();
    auto broker = std::make_shared<Broker>();
    std::atomic<bool> release{false};
    auto c = Coordinator::on(broker);
    c->registerUnit(unit("stuck", [&] { while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return std::string("late"); }));
    c->executeWithTimeout(30);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    (void)c->isDone();                            // the poll path fires the deadline
    CHECK(c->resultSet().get_timedOut());
    release.store(true);
    wait_done(*c);
    CHECK(c->isDone());
}

TEST_CASE("C-2: a Coordinator dropped before its join frees its units", "[coordinator][review-20261206]") {
    bind_main();
    auto broker = std::make_shared<Broker>();
    auto u = unit("u");
    SECTION("dropped without execute") {
        { auto a = Coordinator::on(broker); a->registerUnit(u); }
    }
    SECTION("cancelled, then dropped") {
        { auto a = Coordinator::on(broker); a->registerUnit(u); a->cancel(); }
    }
    SECTION("cancelled, registered into, then dropped") {
        { auto a = Coordinator::on(broker); a->cancel(); a->registerUnit(u); }
    }
    auto c = Coordinator::on(broker);
    REQUIRE_NOTHROW(c->registerUnit(u));          // was: "already registered with a Coordinator that has not reached its join"
    c->execute();
    wait_done(*c);
    CHECK(c->resultSet().get_complete());
}

TEST_CASE("C-2: a unit held by a live group is still refused", "[coordinator][review-20261206]") {
    bind_main();
    auto broker = std::make_shared<Broker>();
    auto u = unit("u");
    auto a = Coordinator::on(broker);
    a->registerUnit(u);
    auto c = Coordinator::on(broker);
    CHECK_THROWS_AS(c->registerUnit(u), ::Yeet::Core::Exception);
}

TEST_CASE("C-3: a refused register leaves the unit's label alone", "[coordinator][review-20261206]") {
    bind_main();
    auto broker = std::make_shared<Broker>();
    auto c = Coordinator::on(broker);
    c->registerNamed(unit("first"), "same");
    SECTION("duplicate label") {
        auto u = unit("mine");
        CHECK_THROWS_AS(c->registerNamed(u, "same"), ::Yeet::Core::Exception);
        CHECK(u->label() == "mine");              // was "same"
        CHECK_THROWS_AS(c->registerInline("same", u), ::Yeet::Core::Exception);
        CHECK(u->label() == "mine");
        c->registerNamed(u, "other");             // and it was not left claimed either
        CHECK(u->label() == "other");
    }
    SECTION("held by another group") {
        auto u = unit("mine");
        auto other = Coordinator::on(broker);
        other->registerUnit(u);
        CHECK_THROWS_AS(c->registerNamed(u, "renamed"), ::Yeet::Core::Exception);
        CHECK(u->label() == "mine");              // was "renamed", on a unit the other group owns
    }
    SECTION("after execute") {
        c->execute();
        auto u = unit("mine");
        CHECK_THROWS_AS(c->registerNamed(u, "late"), ::Yeet::Core::Exception);
        CHECK(u->label() == "mine");
        auto fresh = Coordinator::on(broker);
        REQUIRE_NOTHROW(fresh->registerUnit(u));  // not claimed by the refusal
        wait_done(*c);
    }
    SECTION("accepted registers still label the unit") {
        auto unnamed = unit("");
        c->registerUnit(unnamed);
        CHECK(unnamed->label() == "1");           // an unlabelled unit is named by its index
        auto named = unit("old");
        c->registerNamed(named, "new");
        CHECK(named->label() == "new");
    }
}
