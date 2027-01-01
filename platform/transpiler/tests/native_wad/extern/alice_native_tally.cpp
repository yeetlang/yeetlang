// alice_native_tally.cpp — the C ABI of Alice.Native.Tally.
#include "alice_native_tally.h"

#include <atomic>
#include <new>

namespace Alice {
namespace Native {
namespace Tally {
namespace {

struct Box {
    int64_t total;
};

::std::atomic<int64_t> live_counters{0};

}  // namespace
}  // namespace Tally
}  // namespace Native
}  // namespace Alice

using ::Alice::Native::Tally::Box;
using ::Alice::Native::Tally::live_counters;

extern "C" {

int64_t alice_native_tally_add(int64_t a, int64_t b) { return a + b; }

void* alice_native_tally_counter_open(void) {
    Box* box = new (::std::nothrow) Box{0};
    if (box) ++live_counters;
    return box;
}

int64_t alice_native_tally_counter_add(void* counter, int64_t n) {
    if (!counter) return 0;
    Box* box = static_cast<Box*>(counter);
    box->total += n;
    return box->total;
}

int64_t alice_native_tally_counter_total(void* counter) {
    return counter ? static_cast<Box*>(counter)->total : 0;
}

void alice_native_tally_counter_close(void* counter) {
    if (!counter) return;
    --live_counters;
    delete static_cast<Box*>(counter);
}

int64_t alice_native_tally_counter_live(void) { return live_counters.load(); }

}  // extern "C"
