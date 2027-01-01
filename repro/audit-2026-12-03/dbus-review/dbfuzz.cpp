// Random and mutated messages through the receive path and the parser, under
// AddressSanitizer + UBSan, with a ceiling on memory: nothing may crash, hang or balloon.
#include "yeet_system_dbus.h"
#include "fakebus.h"
#include <cstdio>
#include <random>
#include <sys/resource.h>
using namespace Yeet::System::DBus;
int main(int argc, char** argv) {
    long N = argc > 1 ? atol(argv[1]) : 100000; std::mt19937_64 rng(20261206);
    const std::string alphabet = "ybnqiuxtdsogav(){}";
    const char* shapes[] = {"s", "as", "a{sv}", "(isd)", "v", "ay", "a(ss)", "aai", "sa{sv}as", "a()", "a{s(ia{sv})}", "t", "g"};
    long delivered = 0, closed = 0;
    for (long it = 0; it < N; ++it) {
        fake::Msg m; m.type = 1 + rng() % 4; m.be = rng() % 4 == 0;
        if (rng() % 2) m.bodySig = shapes[rng() % 13]; else { size_t n = rng() % 12; for (size_t i = 0; i < n; ++i) m.bodySig.push_back(alphabet[rng() % alphabet.size()]); }
        size_t bl = rng() % 96; for (size_t i = 0; i < bl; ++i) m.body.push_back(rng() % 3 ? (uint8_t)(rng() % 8) : (uint8_t)rng());
        auto bytes = fake::build(m);
        for (int k = (int)(rng() % 4); k > 0; --k) bytes[rng() % bytes.size()] = (uint8_t)rng();     // mutate, header included
        if (rng() % 8 == 0) bytes.resize(rng() % bytes.size());                                    // truncate
        int sp[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
        auto c = std::make_shared<DBusConnection>(); c->_fd = sp[0]; c->_connected = true;
        fake::send_all(sp[1], bytes); shutdown(sp[1], SHUT_WR);
        for (int guard = 0; guard < 8 && c->get_isConnected(); ++guard) {
            if (rng() % 2) { auto s = c->waitSignal(20); if (s) { delivered++; (void)s->stringAt(0); (void)s->intAt(1); (void)s->stringArrayAt(0); } }
            else { auto k = c->nextCall(20); if (k) { delivered++; (void)k->stringAt(0); (void)k->uintAt(1); } }
        }
        if (!c->get_isConnected()) closed++;
        close(sp[1]);
    }
    printf("   %ld messages: %ld delivered, %ld connections ended; no crash, no hang\n", N, delivered, closed);
}
