#include "yeet_foundation_coordinator.h"
#include <cstdio>
#include <functional>
#include <thread>
#include <chrono>
#include <climits>
#include <unistd.h>
#include <sys/wait.h>
#include <dirent.h>
using namespace Yeet::Foundation::Coordinator;
using Yeet::Core::Invocation; using Yeet::Core::InvocationResultSet;
using Yeet::Foundation::ControlBus::Broker;
namespace rt = Yeet::Core::rt;
struct Unit : Invocation { std::function<std::string()> body; Unit(std::string l, std::function<std::string()> b) : body(std::move(b)) { setLabel(l); } std::string run() override { return body(); } };
static std::shared_ptr<Unit> unit(std::string l, std::function<std::string()> b) { return std::make_shared<Unit>(l, b); }
static int open_fds() { int n = 0; DIR* d = opendir("/proc/self/fd"); while (readdir(d)) ++n; closedir(d); return n - 3; }
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(20); std::string r; rt::LaneRegistry::instance().main().bind_current_thread();
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        printf("   %-50s -> %s\n", what, r.substr(0, 130).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-50s -> PROCESS KILLED by signal %d\n", what, WTERMSIG(st));
}
static std::string timeout_case(int64_t ms) {
    auto b = std::make_shared<Broker>(); auto c = Coordinator::on(b);
    c->registerUnit(unit("slow", [] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); return std::string("done"); }));
    c->executeWithTimeout(ms);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    bool early = c->isDone();                      // the poll path checks the deadline
    auto r0 = c->resultSet();
    for (int i = 0; i < 100 && !c->isDone(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto r = c->resultSet();
    return std::string(r.get_timedOut() ? "TIMED OUT" : "not timed out") + (early ? " (reported done after 20 ms)" : "") + ", unit: " + (r.get_cancelled() ? "cancelled" : "ran to the end");
}
int main() {
    printf("== executeWithTimeout: with a unit that takes 300 ms\n");
    child("executeWithTimeout: 5000", [] { return timeout_case(5000); });
    child("executeWithTimeout: Int.max", [] { return timeout_case(INT64_MAX); });
    child("executeWithTimeout: 10^13 (317 years)", [] { return timeout_case(10000000000000LL); });
    child("executeWithTimeout: 10^16", [] { return timeout_case(10000000000000000LL); });
    printf("== a unit registered with a Coordinator that is dropped without execute\n");
    child("register it with a second Coordinator", [] {
        auto b = std::make_shared<Broker>(); auto u = unit("u", [] { return std::string("x"); });
        { auto a = Coordinator::on(b); a->registerUnit(u); }           // a is gone
        auto c = Coordinator::on(b); c->registerUnit(u); return std::string("accepted"); });
    child("same, first Coordinator cancelled then dropped", [] {
        auto b = std::make_shared<Broker>(); auto u = unit("u", [] { return std::string("x"); });
        { auto a = Coordinator::on(b); a->registerUnit(u); a->cancel(); }
        auto c = Coordinator::on(b); c->registerUnit(u); return std::string("accepted"); });
    printf("== a failed register: leaves the unit as it was?\n");
    child("register:named: a duplicate label", [] {
        auto b = std::make_shared<Broker>(); auto c = Coordinator::on(b);
        c->registerNamed(unit("first", [] { return std::string(); }), "same");
        auto u = unit("mine", [] { return std::string(); });
        try { c->registerNamed(u, "same"); } catch (const Yeet::Core::Exception&) {}
        return "the refused unit's label is now \"" + u->label() + "\" (was \"mine\")"; });
    printf("== descriptors\n");
    child("1000 Coordinators executed and joined", [] {
        auto b = std::make_shared<Broker>(); int before = open_fds();
        for (int i = 0; i < 1000; ++i) { auto c = Coordinator::on(b); c->registerUnit(unit("u", [] { return std::string("x"); })); c->executeWithTimeout(60000);
            while (!c->isDone()) std::this_thread::yield(); rt::LaneRegistry::instance().main().drain(); }
        return std::to_string(open_fds() - before) + " descriptors still open"; });
}
