// The DBus client against a real bus (run under dbus-run-session): what happens to a
// message the bus will not accept, and to a call that arrives while its target is busy.
#include "yeet_system_dbus.h"
#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>
#include <unistd.h>
#include <sys/wait.h>
using namespace Yeet::System::DBus;
static const char* BUS = "org.freedesktop.DBus"; static const char* BUSP = "/org/freedesktop/DBus";
static std::string alive(DBusConnectionPtr c) {
    auto r = c->call(BUS, BUSP, BUS, "GetId")->send();
    return r->get_isError() ? "the NEXT call on the connection fails (" + r->get_errorName() + "), isConnected=" + (c->get_isConnected() ? "true" : "false")
                            : std::string("accepted; the connection still works");
}
static void child(const char* what, std::function<std::string(DBusConnectionPtr)> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(20); std::string r;
        try { auto c = DBusConnection::sessionBus(); r = f(c); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        printf("   %-50s -> %s\n", what, r.substr(0, 170).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-50s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS" : "PROCESS KILLED");
}
int main() {
    signal(SIGPIPE, SIG_IGN);                     // as a Yeet program runs
    printf("== arguments the bus does not accept\n");
    child("addString: text with a NUL byte in it", [](DBusConnectionPtr c) { auto k = c->call(BUS, BUSP, BUS, "NameHasOwner"); k->addString(std::string("a\0b", 3)); auto r = k->send(); return "reply: " + (r->get_isError() ? r->get_errorName() : "ok") + "; then " + alive(c); });
    child("addString: bytes that are not UTF-8", [](DBusConnectionPtr c) { auto k = c->call(BUS, BUSP, BUS, "NameHasOwner"); k->addString("caf\xE9"); auto r = k->send(); return "reply: " + (r->get_isError() ? r->get_errorName() : "ok") + "; then " + alive(c); });
    child("addObjectPath: \"not a path\"", [](DBusConnectionPtr c) { auto k = c->call(BUS, BUSP, BUS, "NameHasOwner"); k->addObjectPath("not a path"); auto r = k->send(); return "reply: " + (r->get_isError() ? r->get_errorName() : "ok") + "; then " + alive(c); });
    child("call … member \"Bad Member!\"", [](DBusConnectionPtr c) { auto r = c->call(BUS, BUSP, BUS, "Bad Member!")->send(); return "reply: " + (r->get_isError() ? r->get_errorName() : "ok") + "; then " + alive(c); });
    child("emitSignal on interface \"nodots\"", [](DBusConnectionPtr c) { c->emitSignal("/p", "nodots", "S")->send(); usleep(100000); return "sent; then " + alive(c); });
    child("addByte:300, addInt32:5000000000", [](DBusConnectionPtr c) { auto k = c->call(BUS, BUSP, BUS, "GetId"); k->addByte(300); k->addInt32(5000000000LL); return std::string("accepted (they go out as 44 and 705032704)"); });
    child("addMatch: \"this is not a rule\"", [](DBusConnectionPtr c) { c->addMatch("this is not a rule"); return std::string("returned normally"); });
    printf("== a call that arrives while its target is waiting for something else\n");
    child("B calls A while A is in waitSignal:, then A nextCall:", [](DBusConnectionPtr a) {
        a->requestName("org.yeet.ReviewTarget"); std::string result;
        std::thread b([&] { auto c = DBusConnection::sessionBus(); auto t0 = std::chrono::steady_clock::now(); auto r = c->call("org.yeet.ReviewTarget", "/x", "org.yeet.Review", "Hello")->send();
            result = "B's call " + (r->get_isError() ? "FAILS with " + r->get_errorName() : std::string("is answered")) + " after " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()) + " ms"; });
        auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);      // (the first signal is the bus's NameAcquired)
        while (std::chrono::steady_clock::now() < until) a->waitSignal(100);
        auto call = a->nextCall(700); if (call) call->reply()->send();
        b.join(); return std::string(call ? "A gets the call; " : "A never sees the call; ") + result; });
}
