// test_native_handle.cpp — Core's NativeHandle and HandleClosedException
// (native wad contract R5; imports step 3-4).
//
// NativeHandle is the one reference-counted wrapper behind every native handle
// type: a module's handle type derives from it and adds its operations. These
// tests use a stand-in (Thing) over a heap int, whose release function counts
// how often it runs.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <atomic>
#include <thread>

using namespace ::Yeet::Core;

namespace {

::std::atomic<int> g_released{0};

void release_thing(void* p) {
    if (!p) return;                 // R5: a release function accepts nullptr
    ++g_released;
    delete static_cast<int*>(p);
}

class Thing : public NativeHandle {
public:
    using NativeHandle::NativeHandle;
    static Thing open(int v) { return Thing(new int(v), &release_thing); }
    int value() const { return *static_cast<int*>(raw("Thing")); }
};

}  // namespace

TEST_CASE("NativeHandle — copies share the resource; it is released with the last one", "[native_handle]") {
    g_released = 0;
    {
        Thing a = Thing::open(7);
        {
            Thing b = a;
            REQUIRE(b.value() == 7);
        }
        REQUIRE(g_released == 0);
        REQUIRE(a.isOpen());
        REQUIRE(a.value() == 7);
    }
    REQUIRE(g_released == 1);
}

TEST_CASE("NativeHandle — close releases now, for every copy; closing again is harmless", "[native_handle]") {
    g_released = 0;
    {
        Thing a = Thing::open(1);
        Thing b = a;
        a.close();
        REQUIRE(g_released == 1);
        REQUIRE_FALSE(a.isOpen());
        REQUIRE_FALSE(b.isOpen());
        a.close();
        b.close();
        REQUIRE(g_released == 1);
    }
    REQUIRE(g_released == 1);   // the copies going away don't release it again
}

TEST_CASE("NativeHandle — using a closed handle throws HandleClosedException", "[native_handle]") {
    Thing a = Thing::open(3);
    a.close();
    REQUIRE_THROWS_AS(a.value(), HandleClosedException);
    try {
        a.value();
    } catch (const HandleClosedException& e) {
        REQUIRE(e.type == "Thing");
        REQUIRE(::std::string(e.what()) == "Thing: the handle is closed");
    }
    REQUIRE_THROWS_AS(a.value(), Exception);     // a Yeet Exception, catchable as one
}

TEST_CASE("NativeHandle — a handle that never opened is closed", "[native_handle]") {
    g_released = 0;
    Thing n(nullptr);
    Thing d;
    Thing f(nullptr, &release_thing);            // an open that failed
    for (Thing* t : {&n, &d, &f}) {
        REQUIRE_FALSE(t->isOpen());
        REQUIRE_FALSE(static_cast<bool>(*t));
        REQUIRE(*t == nullptr);
        REQUIRE(nullptr == *t);
        REQUIRE_THROWS_AS(t->value(), HandleClosedException);
        t->close();
    }
    REQUIRE(g_released == 0);
    Thing o = Thing::open(2);
    REQUIRE(o != nullptr);
    REQUIRE(static_cast<bool>(o));
}

TEST_CASE("NativeHandle — the last copy may go away on another thread", "[native_handle]") {
    g_released = 0;
    Thing a = Thing::open(5);
    int seen = 0;
    ::std::thread t([b = a, &seen]() mutable { seen = b.value(); });
    a = Thing();
    t.join();
    REQUIRE(seen == 5);
    REQUIRE(g_released == 1);
}

TEST_CASE("NativeHandle — copies closed from several threads release once", "[native_handle]") {
    g_released = 0;
    Thing a = Thing::open(9);
    ::std::vector<::std::thread> ts;
    for (int i = 0; i < 8; i++)
        ts.emplace_back([c = a]() mutable { c.close(); });
    for (auto& t : ts) t.join();
    REQUIRE(g_released == 1);
    REQUIRE_FALSE(a.isOpen());
}
