#include "yeet_foundation_controlbus.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <climits>
using namespace Yeet::Foundation::ControlBus;
static void t(const char* what, std::function<std::string()> f) {
    try { printf("   %-58s -> %s\n", what, f().c_str()); }
    catch (const Yeet::Core::Exception& e) { printf("   %-58s -> raises: %s\n", what, std::string(e.what()).substr(0, 90).c_str()); }
    catch (const std::exception& e) { printf("   %-58s -> NATIVE: %s\n", what, std::string(e.what()).substr(0, 90).c_str()); }
}
static void child(const char* what, std::function<void()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { try { f(); } catch (const Yeet::Core::Exception& e) { printf("   %-58s -> raises: %s\n", what, std::string(e.what()).substr(0, 100).c_str()); fflush(stdout); _exit(0); }
                    catch (const std::exception& e) { printf("   %-58s -> NATIVE: %s\n", what, std::string(e.what()).substr(0, 100).c_str()); fflush(stdout); _exit(0); }
                    printf("   %-58s -> returned normally\n", what); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-58s -> PROCESS KILLED by signal %d\n", what, WTERMSIG(st));
}
int main() {
    printf("== cells\n");
    { Broker b; auto c = b.counter("n", INT64_MAX);
      t("counter at INT64_MAX, add:1", [&] { return std::to_string(c.add(1)); });
      auto q = b.counter("quota", 10);
      t("quota 10, tryTake:-5", [&] { bool ok = q.tryTake(-5); return std::string(ok ? "true" : "false") + ", quota now " + std::to_string(q.get()); });
      auto lo = b.counter("lo", INT64_MIN + 1);
      t("counter at INT64_MIN+1, tryTake: INT64_MAX", [&] { bool ok = lo.tryTake(INT64_MAX); return std::string(ok ? "true" : "false"); });
      t("counter:\"n\" asked again with another initial value", [&] { return std::to_string(b.counter("n", 5).get()) + "  (the second initial value is ignored)"; }); }
    printf("== log\n");
    t("recentLog: INT64_MIN", [] { return std::to_string(ControlBus::recentLog(INT64_MIN).size()) + " entries"; });
    t("recentLog: -1", [] { return std::to_string(ControlBus::recentLog(-1).size()) + " entries"; });
    printf("== worker pool\n");
    child("a job handed to the pool throws", [] { ControlBus::offload([] { throw Yeet::Core::Exception("boom"); }); usleep(200000); });
    child("setWorkers: 4294967297 (2^32 + 1), then workerCount", [] { ControlBus::setWorkers(4294967297LL); printf("      workerCount = %ld\n", (long)ControlBus::workerCount()); });
    child("thread limit reached while the pool starts (RLIMIT_NPROC)", [] {
        struct rlimit rl = {1, 1}; if (setrlimit(RLIMIT_NPROC, &rl) != 0 || geteuid() == 0) { printf("      (needs a non-root user)\n"); return; }
        ControlBus::setWorkers(8); bool ok = ControlBus::offload([] {}); printf("      offload returned %s\n", ok ? "true" : "false"); });
}
