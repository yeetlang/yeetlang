// test_homed.cpp — unit tests for the home word of a native `handle`.
//
// rt::Homed is the one word every `/// @lane handle` type carries; rt::yeet_home_check is the
// load-and-compare a non-`service` member call compiles to; rt::yeet_adopt_handle is the
// bundle-1 re-home on entry to a `background` body. These pin: created-on homing (H1) and the
// unhomed pool case (the H1 amendment), the bundle-1 fault scope (lane-vs-lane faults, the
// pool and an unhomed handle pass), the strict end-state check, the exception's wording (member,
// home, caller), and adoption. Runs on the sanitizer lane too (the check is cross-thread).

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <memory>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>

using Yeet::Core::rt::Lane;
using Yeet::Core::rt::LaneRegistry;
using Yeet::Core::rt::Homed;
using Yeet::Core::rt::LaneException;
using Yeet::Core::rt::yeet_home_check;
using Yeet::Core::rt::yeet_home_check_strict;
using Yeet::Core::rt::yeet_adopt_handle;

namespace {
// A stand-in for a native handle: one word of home, one member to call.
struct Port : public std::enable_shared_from_this<Port>, public Homed {
    int reads = 0;
    void read() { ++reads; }
};

// Run `fn` on a fresh thread bound to `lane` (a reactor), joining before return.
template <class Fn>
void on_lane(Lane& lane, Fn fn) {
    std::thread t([&] { lane.bind_current_thread(); fn(); });
    t.join();
}
// Run `fn` on a fresh UNBOUND thread (the pool's shape), joining before return.
template <class Fn>
void on_pool(Fn fn) {
    std::thread t([&] { fn(); });
    t.join();
}
}  // namespace

TEST_CASE("H1: a handle is homed on the lane bound to its creating thread; unbound creation is unhomed", "[homed]") {
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    auto here = std::make_shared<Port>();
    CHECK(here->_yeet_home_lane == &main);
    CHECK(here->yeet_on_home_lane());

    std::shared_ptr<Port> pooled;
    on_pool([&] { pooled = std::make_shared<Port>(); });
    CHECK(pooled->_yeet_home_lane == nullptr);        // the H1 amendment: created on the pool → unhomed
    CHECK(pooled->yeet_on_home_lane());               // ...and single-owned by whoever holds it
}

TEST_CASE("H11 (bundle-1 scope): a bound lane calling a handle homed on another bound lane faults", "[homed]") {
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    Lane reactor;                                     // a worker lane, bound to its own thread below
    auto sock = std::make_shared<Port>();             // homed on main

    // on home: a passthrough, the call runs
    CHECK_NOTHROW(yeet_home_check(sock, "read", "Port")->read());
    CHECK(sock->reads == 1);

    // off home, from another bound lane: the hard fault, naming member, home and caller
    std::string msg, member, home, caller;
    on_lane(reactor, [&] {
        try { yeet_home_check(sock, "read", "Port")->read(); }
        catch (const LaneException& e) { msg = e.message; member = e.member; home = e.home; caller = e.caller; }
    });
    CHECK(member == "Port read");
    CHECK(home == "main");
    CHECK(caller == "(a lane outside the registry)");   // a bare Lane, not minted by the registry
    CHECK(msg.find("[Port read] was called from") != std::string::npos);
    CHECK(msg.find("lives on main") != std::string::npos);
    CHECK(sock->reads == 1);                          // the member did NOT run
}

TEST_CASE("H11 (bundle-1 scope): the pool does not fault yet; an unhomed handle passes anywhere", "[homed]") {
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    auto sock = std::make_shared<Port>();             // homed on main
    bool threw = false;
    on_pool([&] {
        try { yeet_home_check(sock, "read", "Port")->read(); } catch (const LaneException&) { threw = true; }
    });
    CHECK_FALSE(threw);                               // a legal offload: move looks the same here
    CHECK(sock->reads == 1);

    auto loose = std::make_shared<Port>();
    loose->_yeet_home_lane = nullptr;                 // unhomed
    Lane reactor;
    on_lane(reactor, [&] {
        try { yeet_home_check(loose, "read", "Port")->read(); } catch (const LaneException&) { threw = true; }
    });
    CHECK_FALSE(threw);
    CHECK(loose->reads == 1);

    // a null receiver is passed through untouched (the call fails as it always did)
    std::shared_ptr<Port> none;
    CHECK(yeet_home_check(none, "read", "Port") == nullptr);
}

TEST_CASE("H11 (end state): the strict check faults the pool too — spike cases C, D, E", "[homed]") {
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    auto sock = std::make_shared<Port>();             // homed on main
    std::string caller;
    on_pool([&] {
        try { yeet_home_check_strict(sock, "readLine", "Socket")->read(); }
        catch (const LaneException& e) { caller = e.caller; }
    });
    CHECK(caller == "(not a lane: the pool)");
    CHECK(sock->reads == 0);
    CHECK_NOTHROW(yeet_home_check_strict(sock, "readLine", "Socket")->read());   // on home: fine
}

TEST_CASE("H9 (bundle 1): yeet_adopt_handle re-homes to the lane that runs the body; the pool makes it unhomed", "[homed]") {
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    auto sock = std::make_shared<Port>();             // homed on main
    Lane reactor;
    on_lane(reactor, [&] {
        yeet_adopt_handle(sock);                      // a subscribeAsync: body under C1.3
        CHECK(sock->_yeet_home_lane == &reactor);
        CHECK_NOTHROW(yeet_home_check(sock, "read", "Port")->read());   // now at home there
    });
    // back on main the handle is off-home: the origin binding is gone (the move)
    CHECK_THROWS_AS(yeet_home_check(sock, "read", "Port")->read(), LaneException);
    on_pool([&] { yeet_adopt_handle(sock); });        // an offload: body
    CHECK(sock->_yeet_home_lane == nullptr);
    CHECK_NOTHROW(yeet_home_check(sock, "read", "Port")->read());      // unhomed passes
    std::shared_ptr<Port> none;
    CHECK_NOTHROW(yeet_adopt_handle(none));           // null-safe
}

TEST_CASE("the lane names in a fault: main, a registry worker lane, the pool", "[homed]") {
    using Yeet::Core::rt::yeet_lane_name;
    auto& reg = LaneRegistry::instance();
    CHECK(yeet_lane_name(&reg.main()) == "main");
    CHECK(yeet_lane_name(nullptr) == "(not a lane: the pool)");
    CHECK(yeet_lane_name(nullptr, true) == "(unhomed)");
    // a minted worker lane is "lane N" by its registry index
    std::size_t before = reg.count();
    Lane& w = reg.add_lane();
    CHECK(yeet_lane_name(&w) == "lane " + std::to_string(before));
}

// ── : the synchronous call on a native `data` type ──
namespace {
struct Tree : public Homed {
    int n = 0;
    std::thread::id last_thread;
    void bump() { ++n; last_thread = std::this_thread::get_id(); }
    void set(int v) { n = v; last_thread = std::this_thread::get_id(); }
};
}

TEST_CASE("bundle 4: a void call on a data native from elsewhere is queued to its lane and WAITED for; inline on it or unhomed", "[homed][data]") {
    using Yeet::Core::rt::yeet_run_on;
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    auto t = std::make_shared<Tree>();                    // homed on main (this thread)
    yeet_run_on(t, "set:", "Tree", [](const std::shared_ptr<Tree>& x) { x->set(1); });   // same lane: inline
    CHECK(t->n == 1);
    // from a reactor lane: 1000 calls, each waits until main has run it; main pumps meanwhile
    Lane reactor; std::atomic<bool> done{false};
    std::thread th([&] {
        reactor.bind_current_thread();
        for (int i = 0; i < 1000; i++) yeet_run_on(t, "set:", "Tree", [i](const std::shared_ptr<Tree>& x) { x->set(i); });
        done.store(true);
    });
    while (!done.load()) { main.drain(); std::this_thread::sleep_for(std::chrono::microseconds(20)); }
    th.join();
    CHECK(t->n == 999);                                   // the last call had RUN before its caller moved on
    CHECK(main.pending() == 0);
    // an unhomed object (created on the pool) is called inline wherever it is
    std::shared_ptr<Tree> loose;
    on_pool([&] { loose = std::make_shared<Tree>(); yeet_run_on(loose, "set:", "Tree", [](const std::shared_ptr<Tree>& x) { x->set(5); }); });
    CHECK(loose->n == 5);
    // a null receiver: a null send on the caller, before anything is posted
    std::shared_ptr<Tree> none;
    CHECK_THROWS_AS(yeet_run_on(none, "set:", "Tree", [](const std::shared_ptr<Tree>& x) { x->set(1); }), Yeet::Core::NullReferenceException);
}

TEST_CASE("bundle 7: the adaptive spin changes only timing — results identical on and off, and the call-pending counter balances", "[homed][call][spin]") {
    using Yeet::Core::rt::yeet_run_on;
    auto& main = LaneRegistry::instance().main();
    if (!main.has_thread()) main.bind_current_thread();
    const int64_t saved = Lane::spin_us().load();
    struct Restore { int64_t v; ~Restore() { Lane::spin_us().store(v); } } restore{saved};

    auto t = std::make_shared<Tree>();                        // homed on main
    for (int64_t window : {int64_t(0), int64_t(50)}) {        // off, then forced on
        Lane::spin_us().store(window);
        t->n = -1;
        Lane reactor; std::atomic<bool> done{false}; std::atomic<int> sum{0};
        std::thread th([&] {
            reactor.bind_current_thread();
            for (int i = 0; i < 2000; i++) {
                yeet_run_on(t, "set:", "Tree", [i](const std::shared_ptr<Tree>& x) { x->set(i); });
                sum.fetch_add(yeet_run_on(t, "get", "Tree", [](const std::shared_ptr<Tree>& x) { return x->n; }));
            }
            done.store(true);
        });
        while (!done.load()) { main.drain(); std::this_thread::sleep_for(std::chrono::microseconds(20)); }
        th.join();
        CHECK(t->n == 1999);                                  // every call ran, in order, waited for
        CHECK(sum.load() == 1999 * 2000 / 2);                 // 0+1+…+1999 — each get saw its own set
        CHECK(main.pending() == 0);                           // the call-pending counter returned to 0
    }
}

// ── Bundle 4: the synchronous call from any thread ──
namespace {
struct Counter : public Homed {
    int n = 0;
    std::thread::id last_thread;
    void bump() { ++n; last_thread = std::this_thread::get_id(); }
    int count() { last_thread = std::this_thread::get_id(); return n; }
    int boom() { throw Yeet::Core::Exception("boom on the home lane"); }
};
// Drain `lane` from its own (bound) thread until `stop` is set: the home lane's pump, so a caller
// parked on it gets its answer.
// The constructor returns only once the pump thread has BOUND the lane. It used to return
// at once, and a caller that reached the lane first found it bound to no thread — so its
// call ran inline on the caller, and "every call ran on the home lane's thread" failed.
// A plain build never lost that race; under the gate's ASan/UBSan lane, where a thread
// takes longer to start, it lost it about half the time.
struct Pump {
    Lane& lane; std::atomic<bool> stop{false}; std::atomic<bool> bound{false}; std::thread t;
    explicit Pump(Lane& l) : lane(l), t([this] {
        lane.bind_current_thread();
        bound.store(true);
        while (!stop.load()) { lane.drain(); std::this_thread::sleep_for(std::chrono::microseconds(50)); }
        lane.drain();
    }) {
        while (!bound.load()) std::this_thread::yield();
    }
    ~Pump() { stop.store(true); t.join(); }
};
}  // namespace

TEST_CASE("bundle 4 (Q2): three calls then a read from the pool sees 3 — one FIFO per object; the caller parks", "[homed][call]") {
    using Yeet::Core::rt::yeet_run_on;
    Lane home;
    auto c = std::make_shared<Counter>();
    c->_yeet_home_lane = &home;
    int seen = -1; std::thread::id ran_on, pump_thread;
    { Pump pump(home);
      pump_thread = pump.t.get_id();
      on_pool([&] {
          for (int i = 0; i < 3; i++) yeet_run_on(c, "bump", "Counter", [](const std::shared_ptr<Counter>& x) { x->bump(); });
          seen = yeet_run_on(c, "count", "Counter", [](const std::shared_ptr<Counter>& x) { return x->count(); });
          ran_on = c->last_thread;
      });
    }
    CHECK(seen == 3);
    CHECK(ran_on == pump_thread);                         // every call ran on the home lane's thread
    CHECK(c->n == 3);
}

TEST_CASE("bundle 4 (Q2): an exception on the home lane is rethrown on the caller; the lane goes on", "[homed][call]") {
    using Yeet::Core::rt::yeet_run_on;
    Lane home;
    auto c = std::make_shared<Counter>();
    c->_yeet_home_lane = &home;
    std::string msg; int after = -1;
    { Pump pump(home);
      on_pool([&] {
          try { yeet_run_on(c, "boom", "Counter", [](const std::shared_ptr<Counter>& x) { return x->boom(); }); }
          catch (const Yeet::Core::Exception& e) { msg = e.message; }
          after = yeet_run_on(c, "count", "Counter", [](const std::shared_ptr<Counter>& x) { return x->count(); });
      });
    }
    CHECK(msg == "boom on the home lane");
    CHECK(after == 0);
}

TEST_CASE("bundle 4 (§2.1): a bound lane that calls another lane keeps serving calls while it waits — A→B→A completes like recursion, never deadlocks", "[homed][call]") {
    using Yeet::Core::rt::yeet_run_on;
    // A (this thread, lane `a`) calls B's object; B's method calls back into A's object; A is parked
    // but serves the call; the answer comes back through both hops.
    Lane a, b;
    a.bind_current_thread();
    auto on_a = std::make_shared<Counter>(); on_a->_yeet_home_lane = &a; on_a->n = 40;
    auto on_b = std::make_shared<Counter>(); on_b->_yeet_home_lane = &b;
    int result = -1;
    { Pump pump_b(b);
      result = yeet_run_on(on_b, "count", "Counter", [on_a](const std::shared_ptr<Counter>& x) {
          // runs on B's thread: call back into A's object (A is parked in pump_until right now)
          int from_a = yeet_run_on(on_a, "count", "Counter", [](const std::shared_ptr<Counter>& y) { return y->count(); });
          return from_a + 2 + x->count();
      });
    }
    CHECK(result == 42);
    CHECK(on_a->last_thread == std::this_thread::get_id());   // A's object ran on A, inside A's park
    // a three-lane ring: A → B → C → A
    Lane c; auto on_c = std::make_shared<Counter>(); on_c->_yeet_home_lane = &c;
    int ring = -1;
    { Pump pump_b(b); Pump pump_c(c);
      ring = yeet_run_on(on_b, "count", "Counter", [on_a, on_c](const std::shared_ptr<Counter>&) {
          return yeet_run_on(on_c, "count", "Counter", [on_a](const std::shared_ptr<Counter>&) {
              return yeet_run_on(on_a, "count", "Counter", [](const std::shared_ptr<Counter>& y) { return y->count() + 1; });
          });
      });
    }
    CHECK(ring == 41);
}

TEST_CASE("bundle 4 (§2.1): a parked lane serves CALLS but not MESSAGES — a handler sees no other handler run in its gap, and a backlog does not nest", "[homed][call]") {
    using Yeet::Core::rt::yeet_run_on;
    Lane a, b;
    a.bind_current_thread();
    auto on_b = std::make_shared<Counter>(); on_b->_yeet_home_lane = &b;
    std::atomic<int> messages_run{0};
    for (int i = 0; i < 1000; i++) a.post([&] { messages_run.fetch_add(1); });   // a backlog of messages on A
    { Pump pump_b(b);
      int v = yeet_run_on(on_b, "count", "Counter", [](const std::shared_ptr<Counter>& x) { x->bump(); return x->count(); });
      CHECK(v == 1);
    }
    CHECK(messages_run.load() == 0);                      // none of the 1000 ran during A's park
    CHECK(a.pending() == 1000);
    CHECK(a.drain() == 1000);                             // they run when A drains, as before
    CHECK(messages_run.load() == 1000);
}

TEST_CASE("bundle 4: the receiver's home is read from a public word, a home_lane() (Serialized), or defaults to main (the widgets)", "[homed][call]") {
    using Yeet::Core::rt::yeet_home_lane_of;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();                            // earlier cases bound stack lanes on this thread
    Counter c; CHECK(yeet_home_lane_of(&c) == &main);
    struct Plain { int x = 0; };                          // no home anywhere: a UI widget's shape
    Plain p; CHECK(yeet_home_lane_of(&p) == &main);
    struct Ser : public Yeet::Core::rt::Serialized<Ser> { int n = 0; };   // rt::Serialized: a protected word, a public home_lane()
    auto ser = std::make_shared<Ser>();
    CHECK(yeet_home_lane_of(ser.get()) == &ser->home_lane());
    auto ms = std::make_shared<Yeet::Core::MutableString>("x");   // a `data` native : rt::Homed's public word
    CHECK(yeet_home_lane_of(ms.get()) == ms->_yeet_home_lane);
    CHECK(ms->_yeet_home_lane == &main);                          // created on a bound lane: homed there
    CHECK(Yeet::Core::rt::yeet_run_on(ms, "length", "MutableString", [](const std::shared_ptr<Yeet::Core::MutableString>& s) { return (int)s->_buf.size(); }) == 1);
}

// On rt::Serialized a MutableString created on a thread with no
// lane — the worker pool — was homed on MAIN, so a worker building text in its own buffer paid a
// waited round trip to the main lane on every append. It follows the Homed rule now.
TEST_CASE("MutableString: homed on the creating lane, UNHOMED when created on the pool and used there in place, adopted by the lane that receives it", "[homed][call]") {
    using Yeet::Core::MutableString;
    using Yeet::Core::rt::yeet_adopt_data;
    using Yeet::Core::rt::yeet_home_lane_of;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    std::shared_ptr<MutableString> loose;
    on_pool([&] {
        loose = std::make_shared<MutableString>();
        loose->append(std::string("ab"));                 // unhomed: in place on the pool thread, nothing queued
        loose->append((int64_t)7);
        loose->appendLine(std::string("c"));
    });
    REQUIRE(loose->_yeet_home_lane == nullptr);           // not main: nobody else can hold it yet
    CHECK(yeet_home_lane_of(loose.get()) == nullptr);
    CHECK(loose->toString() == "ab7c\n");                 // the appends ran before the pool thread returned
    CHECK(main.pending() == 0);                           // and none of them went through main's mailbox
    yeet_adopt_data(loose);                               // received on main → homed on main, like a DataTree
    CHECK(loose->_yeet_home_lane == &main);
    loose->append(std::string("d"));                      // on its home lane: inline
    CHECK(loose->toString() == "ab7c\nd");
    std::shared_ptr<MutableString> still;                 // adopted on the pool: stays unhomed
    on_pool([&] { still = std::make_shared<MutableString>("x"); yeet_adopt_data(still); still->clear(); });
    CHECK(still->_yeet_home_lane == nullptr);
    CHECK(still->get_isEmpty());
}

TEST_CASE("D19: Lane::adopt / yeet_adopt_data home an UNHOMED object on the receiving lane, with its Homed children; a homed one is left alone", "[homed][call]") {
    using Yeet::Core::rt::yeet_adopt_data;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    std::shared_ptr<Counter> loose;
    on_pool([&] { loose = std::make_shared<Counter>(); });
    REQUIRE(loose->_yeet_home_lane == nullptr);
    yeet_adopt_data(loose);                               // received on main → homed on main
    CHECK(loose->_yeet_home_lane == &main);
    Lane other;
    yeet_adopt_data(loose);                               // already homed: unchanged
    Lane::adopt(loose, &other);
    CHECK(loose->_yeet_home_lane == &main);
    std::shared_ptr<Counter> still;                       // adopted on the pool: stays unhomed
    on_pool([&] { still = std::make_shared<Counter>(); yeet_adopt_data(still); });
    CHECK(still->_yeet_home_lane == nullptr);
    std::shared_ptr<Counter> none;
    CHECK_NOTHROW(yeet_adopt_data(none));
    // a graph: a node type that declares yeet_adopt_children takes its unhomed children along
    struct Node : public Homed {
        std::vector<std::shared_ptr<Node>> kids;
        void yeet_adopt_children(Lane* home) noexcept {
            for (auto& k : kids) if (k && k->_yeet_home_lane == nullptr) { k->_yeet_home_lane = home; k->yeet_adopt_children(home); }
        }
    };
    std::shared_ptr<Node> root;
    on_pool([&] {
        root = std::make_shared<Node>();
        root->kids.push_back(std::make_shared<Node>());
        root->kids[0]->kids.push_back(std::make_shared<Node>());
    });
    REQUIRE(root->kids[0]->kids[0]->_yeet_home_lane == nullptr);
    yeet_adopt_data(root);
    CHECK(root->_yeet_home_lane == &main);
    CHECK(root->kids[0]->_yeet_home_lane == &main);
    CHECK(root->kids[0]->kids[0]->_yeet_home_lane == &main);
}

// ── : joining a lane thread pumps the joiner's lane first ────────────
TEST_CASE("bundle 4b: yeet_join_lane_thread serves the joiner's lane while the thread is parked on a call INTO it (a bare join would deadlock)", "[homed][call][join]") {
    using Yeet::Core::rt::yeet_join_lane_thread;
    using Yeet::Core::rt::yeet_run_on;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    auto c = std::make_shared<Counter>();                 // homed on main
    c->_yeet_home_lane = &main;
    std::atomic<bool> left{false};
    std::atomic<int> got{-1};
    std::thread t([&] {
        Lane mine; mine.bind_current_thread();            // a reactor-shaped thread
        got.store(yeet_run_on(c, "count", "Counter", [](const std::shared_ptr<Counter>& x) { x->bump(); return x->count(); }));
        left.store(true, std::memory_order_release);      // "I have left my loop"
    });
    // main does NOT drain here: the thread's call can only be served by the helper's pump
    yeet_join_lane_thread(t, [&] { return left.load(std::memory_order_acquire); });
    CHECK(!t.joinable());
    CHECK(got.load() == 1);                               // the parked call ran, on main, before the join
    CHECK(c->count() == 1);
}

TEST_CASE("bundle 4b: yeet_join_lane_thread from a thread that is NOT a lane just waits for `left`, then joins; joining oneself detaches", "[homed][join]") {
    using Yeet::Core::rt::yeet_join_lane_thread;
    std::atomic<bool> left{false};
    std::thread t([&] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); left.store(true); });
    std::thread joiner([&] { yeet_join_lane_thread(t, [&] { return left.load(); }); });   // unbound: no lane to pump
    joiner.join();
    CHECK(!t.joinable());
    std::thread self_joiner;
    std::atomic<bool> ready{false}, done{false};
    self_joiner = std::thread([&] {
        while (!ready.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        yeet_join_lane_thread(self_joiner, [] { return true; });   // a thread cannot join itself: detached, no throw
        done.store(true, std::memory_order_release);
    });
    ready.store(true, std::memory_order_release);        // the thread object is fully assigned before the thread reads it
    while (!done.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(!self_joiner.joinable());
}

// ── : the re-entry detector (YEET_LANE_REENTRY=1) ───────────────────
TEST_CASE("bundle 4c: the re-entry detector defaults from the build mode and the environment overrides it", "[homed][call][reentry]") {
    // Adversarial : on by default in a debug build (-DYEET_DEBUG_BUILD=1),
    // off in release; YEET_LANE_REENTRY=0/1 wins when set. The state is read once, so each
    // probe below resets it to "unread" first; the last line restores whatever it was.
    using Yeet::Core::rt::LaneReentry;
    int saved = LaneReentry::_state().load();
    const char* prev = ::getenv("YEET_LANE_REENTRY");
    std::string prev_s = prev ? prev : "";

    ::setenv("YEET_LANE_REENTRY", "1", 1); LaneReentry::_state().store(-1);
    REQUIRE(LaneReentry::enabled());
    ::setenv("YEET_LANE_REENTRY", "0", 1); LaneReentry::_state().store(-1);
    REQUIRE_FALSE(LaneReentry::enabled());
    ::setenv("YEET_LANE_REENTRY", "", 1);  LaneReentry::_state().store(-1);   // empty == unset
    REQUIRE(LaneReentry::enabled() == LaneReentry::default_on());
    ::unsetenv("YEET_LANE_REENTRY");       LaneReentry::_state().store(-1);
    REQUIRE(LaneReentry::enabled() == LaneReentry::default_on());
#if defined(YEET_DEBUG_BUILD) && YEET_DEBUG_BUILD
    REQUIRE(LaneReentry::default_on());
#else
    REQUIRE_FALSE(LaneReentry::default_on());
#endif

    if (prev) ::setenv("YEET_LANE_REENTRY", prev_s.c_str(), 1); else ::unsetenv("YEET_LANE_REENTRY");
    LaneReentry::_state().store(saved);
}

TEST_CASE("bundle 4c: a served call that lands on an object whose method is parked on this lane is reported once per pair; an unrelated object is not", "[homed][call][reentry]") {
    using Yeet::Core::rt::LaneReentry;
    using Yeet::Core::rt::yeet_run_on_home;
    using Yeet::Core::_YeetFrameGuard;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    Counter hub, other;                                   // two main-homed objects
    LaneReentry::set_enabled(true);
    long before = LaneReentry::hits().load();
    {
        // main is "inside Hub::update" on `hub` (the frame names its receiver, as generated code does)
        _YeetFrameGuard frame("Hub::update", "t.yeet", 1, static_cast<const void*>(&hub));
        std::atomic<bool> done{false};
        std::thread reactor([&] {
            Lane mine; mine.bind_current_thread();
            // ...and, while main is parked, another lane calls hub.count (the pair to report)...
            yeet_run_on_home(&main, "count", "Hub", static_cast<const void*>(&hub), [&] { hub.bump(); });
            yeet_run_on_home(&main, "count", "Hub", static_cast<const void*>(&hub), [&] { hub.bump(); });   // same pair: once
            // ...and other.count, whose object has no live frame here: not re-entry
            yeet_run_on_home(&main, "count", "Other", static_cast<const void*>(&other), [&] { other.bump(); });
            done.store(true);
        });
        while (!done.load()) { main.drain(); std::this_thread::sleep_for(std::chrono::microseconds(50)); }   // the park, serving
        reactor.join();
    }
    CHECK(hub.count() == 2);
    CHECK(other.count() == 1);
    CHECK(LaneReentry::hits().load() == before + 1);      // one distinct (parked method, served call) pair
    LaneReentry::set_enabled(false);
}

// ── : the multiplexed blocking wait and the stall note ──────────────
TEST_CASE("bundle 4c: a sleep on a lane serves the calls that reach it — answered at once, and the sleep still lasts its time", "[homed][call][blockingwait]") {
    using Yeet::Core::rt::yeet_sleep_ms;
    using Yeet::Core::rt::yeet_run_on;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    auto c = std::make_shared<Counter>(); c->_yeet_home_lane = &main;
    std::atomic<long> call_ms{-1};
    std::thread reactor([&] {
        Lane mine; mine.bind_current_thread();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));       // main is asleep by now
        auto t0 = std::chrono::steady_clock::now();
        yeet_run_on(c, "bump", "Counter", [](const std::shared_ptr<Counter>& x) { x->bump(); });
        call_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    });
    auto t0 = std::chrono::steady_clock::now();
    yeet_sleep_ms(400);                                                    // [OS sleepMs:400] on main
    auto slept = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    reactor.join();
    CHECK(c->count() == 1);                                                // ran on main, during the sleep
    CHECK(call_ms.load() >= 0);
    CHECK(call_ms.load() < 200);                                           // answered during the sleep, not after it
    CHECK(slept >= 395);                                                   // the sleep kept its length
}

TEST_CASE("bundle 4c: blocking_wait on an fd returns when the fd is ready, serving calls in the meantime; off a lane it is a plain poll", "[homed][blockingwait]") {
    using Yeet::Core::rt::yeet_blocking_wait;
    using Yeet::Core::rt::yeet_run_on;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    int fds[2]; REQUIRE(::pipe(fds) == 0);
    auto c = std::make_shared<Counter>(); c->_yeet_home_lane = &main;
    std::thread other([&] {
        Lane mine; mine.bind_current_thread();
        yeet_run_on(c, "bump", "Counter", [](const std::shared_ptr<Counter>& x) { x->bump(); });   // served inside the wait
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        char b = 'x'; (void)!::write(fds[1], &b, 1);
    });
    int r = yeet_blocking_wait(fds[0], POLLIN, 5000);                     // main: a "console read" on a pipe
    other.join();
    CHECK(r == 1);
    CHECK(c->count() == 1);
    CHECK(yeet_blocking_wait(fds[0], POLLIN, 10) == 1);                   // the byte is still there
    char b; (void)!::read(fds[0], &b, 1);
    CHECK(yeet_blocking_wait(fds[0], POLLIN, 10) == 0);                   // timeout
    int off_lane = -9;
    std::thread plain([&] { off_lane = yeet_blocking_wait(fds[0], POLLIN, 10); });   // not a lane: a plain poll
    plain.join();
    CHECK(off_lane == 0);
    ::close(fds[0]); ::close(fds[1]);
}

TEST_CASE("bundle 6″: a short sleep lasts its time — sleepMs:1 is one millisecond, not zero (the truncation found by the Store's poll loop)", "[homed][blockingwait][sleep]") {
    using Yeet::Core::rt::yeet_sleep_ms;
    using Yeet::Core::rt::yeet_blocking_wait;
    auto ms_of = [](auto f) {
        auto t0 = std::chrono::steady_clock::now(); f();
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    };
    // off a lane (a plain poll) …
    long off = -1;
    std::thread plain([&] { off = ms_of([] { for (int i = 0; i < 50; ++i) yeet_sleep_ms(1); }); });
    plain.join();
    CHECK(off >= 50);                                                      // 4c: 0 ms — every sleepMs:1 returned at once
    // … and on one (the multiplexed wait)
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    CHECK(ms_of([] { for (int i = 0; i < 50; ++i) yeet_sleep_ms(1); }) >= 50);
    CHECK(ms_of([] { yeet_sleep_ms(20); }) >= 20);                         // 4c: 19 ms — one millisecond short
    CHECK(ms_of([] { CHECK(yeet_blocking_wait(-1, 0, 10) == 0); }) >= 10);  // the timed wait itself, too
    CHECK(ms_of([] { yeet_sleep_ms(0); }) < 5);                            // zero is still zero
}

TEST_CASE("bundle 4c: a caller waiting on a lane that serves nothing says so once (the stall note), then goes on waiting", "[homed][call][stall]") {
    using Yeet::Core::rt::LaneCallSlot;
    using Yeet::Core::rt::LaneVoid;
    using Yeet::Core::rt::yeet_run_on;
    auto& main = LaneRegistry::instance().main();
    main.bind_current_thread();
    Lane::stall_ms().store(200);                                           // 5 s in a program; 200 ms here
    auto c = std::make_shared<Counter>(); c->_yeet_home_lane = &main;
    long before = LaneCallSlot<LaneVoid>::stalls().load();
    std::atomic<bool> done{false};
    std::thread pool([&] {                                                 // not a lane: the slot's cv path
        yeet_run_on(c, "bump", "Counter", [](const std::shared_ptr<Counter>& x) { x->bump(); });
        done.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(650));           // main "asleep without pumping"
    CHECK(LaneCallSlot<LaneVoid>::stalls().load() == before + 1);          // one note, not three
    CHECK(!done.load());                                                   // still waiting, not failed
    while (!done.load()) { main.drain(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    pool.join();
    CHECK(c->count() == 1);
    Lane::stall_ms().store(5000);
}

