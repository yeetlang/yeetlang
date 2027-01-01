// alice_native_tally.h — Alice.Native.Tally, the native module of the test wad
// (transpiler/tests/native_wad). A third-party module that follows the native
// wad contract: every name comes from its path (R1: namespace
// ::Alice::Native::Tally, C prefix alice_native_tally_, files and library
// alice_native_tally), behind a flat C ABI (R2).
//
// Tally is a value type with class methods. Counter is a handle (R5) that needs
// no hardware: a counter on the heap, so the tests can watch it being released
// (Counter.live counts the counters opened and not yet released).
#pragma once

#include "yeet_core.h"   // NativeHandle, HandleClosedException
#include <cstdint>
#include <string>

extern "C" {
    int64_t alice_native_tally_add(int64_t a, int64_t b);

    // A counter starting at 0, or nullptr when it can't be allocated.
    void*   alice_native_tally_counter_open(void);
    // Add n; returns the new total.
    int64_t alice_native_tally_counter_add(void* counter, int64_t n);
    int64_t alice_native_tally_counter_total(void* counter);
    // Counter's release function (R5): accepts nullptr, never throws.
    void    alice_native_tally_counter_close(void* counter);
    // How many counters are open (opened and not yet released).
    int64_t alice_native_tally_counter_live(void);
}

namespace Alice {
namespace Native {
namespace Tally {

class Tally {
public:
    static int64_t add(int64_t a, int64_t b) { return alice_native_tally_add(a, b); }
    static ::std::string label() { return "tally"; }
};

// Counter — a handle (R5): copies share the counter, which is released with its
// last reference or at close(), whichever comes first.
class Counter : public ::Yeet::Core::NativeHandle {
public:
    using ::Yeet::Core::NativeHandle::NativeHandle;

    static Counter open() {
        return Counter(alice_native_tally_counter_open(), &alice_native_tally_counter_close);
    }
    static int64_t live() { return alice_native_tally_counter_live(); }

    int64_t add(int64_t n) { return alice_native_tally_counter_add(raw("Counter"), n); }
    int64_t total() { return alice_native_tally_counter_total(raw("Counter")); }
};

}  // namespace Tally
}  // namespace Native
}  // namespace Alice
