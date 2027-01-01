#include "yeet_foundation_controlbus.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/wait.h>
#include <climits>
#include <chrono>
using namespace Yeet::Foundation::ControlBus;
namespace rt = Yeet::Core::rt;
// each case runs in a child with a 2 s alarm: "still waiting" is the right answer for a huge duration
static void child(const char* what, std::function<void()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(2); auto t0 = std::chrono::steady_clock::now(); f();
        long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        printf("   %-44s -> returned after %ld ms\n", what, ms); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-44s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "still waiting after 2 s (stopped by the probe)" : "PROCESS KILLED");
}
int main() {
    rt::LaneRegistry::instance().main().bind_current_thread();
    child("pumpMainLaneMs: Int.max", [] { ControlBus::pumpMainLaneMs(INT64_MAX); });
    child("pumpMainLaneMs: 10^13 (317 years)", [] { ControlBus::pumpMainLaneMs(10000000000000LL); });
    child("pumpMainLaneMs: 300", [] { ControlBus::pumpMainLaneMs(300); });
    child("pumpMainLaneMs: -5", [] { ControlBus::pumpMainLaneMs(-5); });
    child("pumpMainLaneMs: Int.min", [] { ControlBus::pumpMainLaneMs(INT64_MIN); });
    child("sleep helper, Int.max ms (on a lane)", [] { rt::yeet_sleep_ms(INT64_MAX); });
    child("sleep helper, 10^13 ms (on a lane)", [] { rt::yeet_sleep_ms(10000000000000LL); });
    child("blocking wait, timeout Int.max (on a lane)", [] { rt::yeet_blocking_wait(-1, 0, INT64_MAX); });
    child("blocking wait, timeout 10^13 (on a lane)", [] { rt::yeet_blocking_wait(-1, 0, 10000000000000LL); });
}
