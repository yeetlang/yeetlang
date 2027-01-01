// Do the per-thread hardening calls reach threads that already exist?
// Each case runs in a forked child (the calls are one-way). A worker thread is started
// FIRST, as the ControlBus pool and reactor lanes are in a real Yeet program; the main
// thread then hardens; the worker reports what still applies to it.
#include "yeet_system_sandbox.h"
#include <thread>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <unistd.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/syscall.h>
using namespace Yeet::System::Sandbox;
static std::string field(const char* name) {   // from /proc/thread-self/status
    std::ifstream f("/proc/thread-self/status"); std::string line;
    while (std::getline(f, line)) if (line.rfind(name, 0) == 0) { auto p = line.find_first_not_of(" \t", strlen(name) + 1); return line.substr(p); }
    return "?";
}
template <class Harden, class Report> static void run(const char* title, Harden harden, Report report) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        std::atomic<int> stage{0};
        std::string workerSays;
        std::thread worker([&] { stage = 1; while (stage != 2) usleep(1000); workerSays = report(); stage = 3; });
        while (stage != 1) usleep(1000);
        std::string err;
        try { harden(); } catch (const std::exception& e) { err = e.what(); }
        std::string mainSays = err.empty() ? report() : ("(call raised: " + err.substr(0, 90) + ")");
        stage = 2; while (stage != 3) usleep(1000); worker.join();
        printf("== %s\n   the thread that made the call : %s\n   a thread that already existed  : %s\n", title, mainSays.c_str(), workerSays.c_str());
        fflush(stdout); _exit(0);
    }
    int st; waitpid(pid, &st, 0);
    if (!WIFEXITED(st)) printf("== %s\n   (child ended by signal %d)\n", title, WTERMSIG(st));
}
int main() {
    run("Sandbox noNewPrivs", [] { Sandbox::noNewPrivs(); }, [] { return "NoNewPrivs = " + field("NoNewPrivs"); });
    run("Sandbox dropAllCapabilities", [] { Sandbox::dropAllCapabilities(); }, [] { return "CapEff = " + field("CapEff") + ", CapBnd = " + field("CapBnd"); });
    run("Sandbox restrictFilesystem:\"/tmp:rw\"", [] { Sandbox::restrictFilesystem("/tmp:rw"); }, [] {
        int fd = ::open("/etc/hostname", O_RDONLY); std::string r = fd >= 0 ? "can still open /etc/hostname" : std::string("/etc/hostname refused (") + strerror(errno) + ")";
        if (fd >= 0) ::close(fd); return r + "; NoNewPrivs = " + field("NoNewPrivs"); });
    run("Sandbox denySyscalls:\"mkdir\" (already whole-process)", [] { Sandbox::denySyscalls("mkdir"); }, [] {
        int r = ::mkdir("/tmp/sb1_probe_dir", 0700); std::string s = r == 0 ? "mkdir still works" : std::string("mkdir refused (") + strerror(errno) + ")"; if (r == 0) ::rmdir("/tmp/sb1_probe_dir"); return s; });
}
