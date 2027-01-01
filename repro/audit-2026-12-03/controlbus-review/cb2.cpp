#include "yeet_foundation_controlbus.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/wait.h>
#include <fstream>
#include <climits>
using namespace Yeet::Foundation::ControlBus;
static long rss_kb() { std::ifstream f("/proc/self/statm"); long a, b; f >> a >> b; return b * 4; }
struct H : PacketHandler { std::function<void(ControlBusPacket)> f; H(std::function<void(ControlBusPacket)> g) : f(std::move(g)) {} void handlePacket(ControlBusPacket p) override { f(std::move(p)); } };
static void child(const char* what, std::function<void()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { try { f(); } catch (const Yeet::Core::Exception& e) { printf("   %-52s -> raises: %s\n", what, std::string(e.what()).substr(0, 110).c_str()); fflush(stdout); _exit(0); }
                    fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-52s -> PROCESS KILLED by signal %d\n", what, WTERMSIG(st));
}
int main() {
    printf("== memory held after subscriptions end (200000 subscribe + deactivate each)\n");
    child("", [] { Broker b; long r0 = rss_kb();
        for (int i = 0; i < 200000; ++i) { auto s = b.subscribe("t", std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {})); s.deactivate(); }
        printf("   Broker, one topic never published                    -> +%ld kB\n", rss_kb() - r0); });
    child("", [] { long r0 = rss_kb();
        for (int i = 0; i < 200000; ++i) { auto s = ControlBus::subscribeMain("reply." + std::to_string(i), std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {})); s.deactivate(); }
        printf("   bus, a fresh topic name each time (reply.<n>)        -> +%ld kB\n", rss_kb() - r0); });
    child("", [] { long r0 = rss_kb();
        for (int i = 0; i < 200000; ++i) { auto h = std::make_shared<H>([](ControlBusPacket) {}); ControlBus::subscribe("t", h); }
        printf("   bus subscribe:handler:, owner drops the handler      -> +%ld kB\n", rss_kb() - r0); });
    child("", [] { long r0 = rss_kb(); std::string big(1 << 20, 'x');
        for (int i = 0; i < 600; ++i) ControlBus::publish("nobody.listens", big);
        printf("   600 publishes of 1 MiB with no subscriber            -> +%ld kB resident afterwards\n", rss_kb() - r0); });
#ifdef HAVE_LOG_LIMIT
    // counted in the bytes the log's entries hold (resident size also shows freed memory the allocator keeps)
    child("", [] { auto held = [] { size_t n = 0; for (auto& e : ControlBusImpl::instance().log()) n += e.payload.capacity(); return (long)(n / 1024); };
        std::string big(1 << 20, 'x');
        for (int i = 0; i < 600; ++i) ControlBus::publish("nobody.listens", big);
        printf("   log entries hold, default limit (256)                -> %ld kB\n", held());
        ControlBus::setLogPayloadLimit(INT64_MAX);
        for (int i = 0; i < 600; ++i) ControlBus::publish("nobody.listens", big);
        long whole = held(); ControlBus::setLogPayloadLimit(256);
        printf("   setLogPayloadLimit: Int.max, then lowered to 256     -> %ld kB, then %ld kB\n", whole, held()); });
#endif
    printf("== dispatch\n");
    child("", [] { int calls = 0; Subscription sb;
        auto sa = ControlBus::subscribeMain("t", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { sb.deactivate(); }));
        sb = ControlBus::subscribeMain("t", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { ++calls; }));
        ControlBus::publish("t", "");
        printf("   first handler deactivates the second, same publish   -> second handler ran %d time(s)\n", calls); });
    child("a handler publishes its own topic", [] { long depth = 0;
        auto s = ControlBus::subscribeMain("loop", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { ++depth; ControlBus::publish("loop", ""); }));
        ControlBus::publish("loop", ""); printf("   a handler publishes its own topic                    -> returned, depth %ld\n", depth); });
    child("", [] { auto h = std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {});
        auto s1 = ControlBus::subscribeMain("a", h); auto s2 = ControlBus::subscribeBackground("b", [](ControlBusPacket) {});
        auto s3 = ControlBus::subscribeMain("*", std::make_shared<ClosurePacketHandler>([](ControlBusPacket) {}));
        printf("   subscriberCount: a=%ld (1 main)  b=%ld (1 background)  *=%ld\n", (long)ControlBus::subscriberCount("a"), (long)ControlBus::subscriberCount("b"), (long)ControlBus::subscriberCount("*")); });
    child("", [] { int a = 0, b = 0; auto h = std::make_shared<ClosurePacketHandler>([&](ControlBusPacket p) { if (p.key == "a") ++a; else ++b; });
        auto s1 = ControlBus::subscribeMain("a", h); auto s2 = ControlBus::subscribeMain("b", h);
        s2.deactivate(); ControlBus::publish("a", ""); ControlBus::publish("b", "");
        printf("   one handler on two topics, second deactivated        -> a delivered %d, b delivered %d; s1 active=%d\n", a, b, (int)s1.active()); });
}
