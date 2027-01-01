// Review of Yeet.System.Sandbox (S-1, S-2). The calls are one-way, so each case
// yeet-gate: no-asan — each case hardens a forked child (no-new-privs / Landlock / capability drop), and a sanitizer runtime does not survive that
// runs in a forked child that reports through its exit code. A worker thread is started
// BEFORE the hardening call — as the ControlBus pool and the reactor lanes are in a real
// program — and the check is made ON THAT THREAD. Each test failed before the fix.
#include <catch2/catch_all.hpp>
#include "yeet_system_sandbox.h"
#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>

using namespace ::Yeet::System::Sandbox;

namespace {
std::string threadField(const char* name) {   // one field of the calling thread's status
    std::ifstream f("/proc/thread-self/status"); std::string line;
    while (std::getline(f, line))
        if (line.rfind(name, 0) == 0 && line.size() > std::strlen(name) && line[std::strlen(name)] == ':') {
            auto p = line.find_first_not_of(" \t", std::strlen(name) + 1);
            return p == std::string::npos ? "" : line.substr(p);
        }
    return "?";
}
// Exit codes: 0 = the worker thread saw the hardening; 1 = it did not; 2 = the call raised;
// 3 = precondition not met (skip).
int inChild(const std::function<bool()>& precondition, const std::function<void()>& harden, const std::function<bool()>& hardenedHere) {
    pid_t pid = ::fork();
    if (pid == 0) {
        std::atomic<int> stage{0};
        std::atomic<bool> seen{false};
        std::thread worker([&] {
            bool pre = precondition();
            stage = pre ? 1 : -1;
            if (!pre) return;
            while (stage != 2) ::usleep(500);
            seen = hardenedHere();
            stage = 3;
        });
        while (stage == 0) ::usleep(500);
        if (stage == -1) { worker.join(); ::_exit(3); }
        try { harden(); } catch (const std::exception&) { stage = 2; worker.join(); ::_exit(2); }
        stage = 2;
        while (stage != 3) ::usleep(500);
        worker.join();
        ::_exit(seen ? 0 : 1);
    }
    int st = 0; ::waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}
}  // namespace

TEST_CASE("S-1: noNewPrivs reaches a thread that already exists", "[sandbox][review]") {
    int rc = inChild([] { return threadField("NoNewPrivs") == "0"; },
                     [] { Sandbox::noNewPrivs(); },
                     [] { return threadField("NoNewPrivs") == "1"; });
    if (rc == 3) SKIP("this process already runs with no-new-privs");
    REQUIRE(rc == 0);                       // was 1: only the calling thread was changed
}

TEST_CASE("S-1: restrictFilesystem confines a thread that already exists", "[sandbox][review]") {
    int rc = inChild([] { int fd = ::open("/etc/hostname", O_RDONLY); if (fd >= 0) ::close(fd); return fd >= 0; },
                     [] { Sandbox::restrictFilesystem("/tmp:rw"); },
                     [] { int fd = ::open("/etc/hostname", O_RDONLY); if (fd >= 0) ::close(fd); return fd < 0; });
    if (rc == 3) SKIP("/etc/hostname is not readable here");
    if (rc == 2) SKIP("Landlock is not available on this kernel");
    REQUIRE(rc == 0);                       // was 1: the worker could still open /etc/hostname
}

TEST_CASE("S-1: dropAllCapabilities empties every thread's capability sets", "[sandbox][review]") {
    int rc = inChild([] { return true; },
                     [] { Sandbox::dropAllCapabilities(); },
                     [] { return threadField("CapEff") == "0000000000000000" && threadField("CapPrm") == "0000000000000000"; });
    REQUIRE(rc == 0);                       // as root this was 1: the worker kept every capability
}

TEST_CASE("S-2: dropAllCapabilities empties the bounding set when it is allowed to", "[sandbox][review]") {
    // Only a thread holding CAP_SETPCAP (bit 8) can shrink its bounding set.
    int rc = inChild([] { std::string eff = threadField("CapEff"); return eff.size() == 16 && (std::stoull(eff, nullptr, 16) & (1ull << 8)) != 0; },
                     [] { Sandbox::dropAllCapabilities(); },
                     [] { return threadField("CapBnd") == "0000000000000000"; });
    if (rc == 3) SKIP("not running with CAP_SETPCAP");
    REQUIRE(rc == 0);                       // was 1: capset ran first and took away the right to drop the bounding set
}

TEST_CASE("S-1: the hardening calls still work with many threads, and twice", "[sandbox][review]") {
    pid_t pid = ::fork();
    if (pid == 0) {
        std::atomic<bool> stop{false};
        std::vector<std::thread> pool;
        for (int i = 0; i < 16; ++i) pool.emplace_back([&] { while (!stop) ::usleep(200); });
        int code = 0;
        try { Sandbox::noNewPrivs(); Sandbox::noNewPrivs(); Sandbox::dropAllCapabilities(); } catch (const std::exception&) { code = 2; }
        stop = true; for (auto& t : pool) t.join();
        ::_exit(code);
    }
    int st = 0; ::waitpid(pid, &st, 0);
    REQUIRE(WIFEXITED(st));
    REQUIRE(WEXITSTATUS(st) == 0);
}
