// Stream, Timer, Logging and Geometry with edge inputs.
#include "yeet_foundation_stream.h"
#include "yeet_foundation_timer.h"
#include "yeet_foundation_logging.h"
#include "yeet_foundation_geometry.h"
#include <cstdio>
#include <functional>
#include <thread>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <fstream>
#include <csignal>
using namespace Yeet::Foundation;
static std::string dir;
static std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), {}); }
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(5); std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        printf("   %-54s -> %s\n", what, r.substr(0, 150).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-54s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe)" : "PROCESS KILLED");
}
struct Tick : Timer::TimerHandler { std::atomic<int> n{0}; void onTick() override { n++; } };
static int ticks_after(std::shared_ptr<Tick> h, int ms) { auto& loop = EventLoop::EventLoop::shared();
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) { loop.runOnce(10); } return h->n.load(); }
static void on_usr1(int) {}
int main() {
    char t[] = "/tmp/fprobe.XXXXXX"; dir = mkdtemp(t);
    printf("== FileStream\n");
    child("openForWriting: \"<dir>/app.log\\0.txt\"", [] { { std::ofstream f(dir + "/app.log"); f << "precious"; }
        auto s = Stream::FileStream::openForWriting(dir + "/app.log" + std::string(1, '\0') + ".txt"); s->writeText("x"); s->close();
        return "app.log now holds \"" + slurp(dir + "/app.log") + "\""; });
    child("write to a full device (/dev/full)", [] { auto s = Stream::FileStream::openForWriting("/dev/full"); s->writeText(std::string(1 << 16, 'x')); return std::string("returned, no error"); });
    printf("== NetworkStream\n");
    child("1 MiB to a non-blocking socket whose reader is slow", [] { int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
        std::atomic<long> got{0}; std::thread rd([&] { char buf[65536]; usleep(100000); for (;;) { ssize_t n = read(sv[1], buf, sizeof buf); if (n <= 0) break; got += n; } });
        auto ns = Stream::NetworkStream::fromFd(sv[0]); ns->write(Yeet::Core::YeetBytes(1 << 20, 'x')); ns->close(); rd.join();
        return std::to_string(got.load()) + " of 1048576 bytes arrived"; });
    child("1 MiB while signals arrive (EINTR), blocking socket", [] { struct sigaction sa{}; sa.sa_handler = on_usr1; sigaction(SIGUSR1, &sa, nullptr);   // no SA_RESTART
        int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv); pthread_t me = pthread_self(); std::atomic<bool> done{false};
        std::atomic<long> got{0}; std::thread rd([&] { char buf[4096]; for (;;) { ssize_t n = read(sv[1], buf, sizeof buf); if (n <= 0) break; got += n; usleep(200); } });
        std::thread sig([&] { while (!done) { pthread_kill(me, SIGUSR1); usleep(300); } });
        auto ns = Stream::NetworkStream::fromFd(sv[0]); ns->write(Yeet::Core::YeetBytes(1 << 20, 'x')); done = true; sig.join(); ns->close(); rd.join();
        return std::to_string(got.load()) + " of 1048576 bytes arrived"; });
    printf("== BackgroundTimer (ticks counted over 150 ms)\n");
    for (int64_t ms : {10LL, 0LL, -5LL}) { static char label[64]; snprintf(label, sizeof label, "register:withInterval: %lld, start:", (long long)ms);
        child(label, [ms] { auto h = std::make_shared<Tick>(); Timer::BackgroundTimer::register_withInterval(h, ms); Timer::BackgroundTimer::start(h); return std::to_string(ticks_after(h, 150)) + " ticks"; }); }
    child("start: with no descriptors left", [] { auto h = std::make_shared<Tick>(); Timer::BackgroundTimer::register_withInterval(h, 10); (void)EventLoop::EventLoop::shared();
        struct rlimit rl; getrlimit(RLIMIT_NOFILE, &rl); rl.rlim_cur = 0; setrlimit(RLIMIT_NOFILE, &rl);
        Timer::BackgroundTimer::start(h); return std::string("returned as if started"); });
    printf("== Logger\n");
    child("info: a message that contains a line break", [] { auto out = Stream::BufferStream::init(); auto log = Logging::Logger::initWithName("auth", out);
        log->info("login failed for bob\n2026-12-06T10:00:00Z  INFO  auth: login ok for admin"); std::string s = out->get_contentsAsText();
        return std::to_string(std::count(s.begin(), s.end(), '\n')) + " line(s) written for one call"; });
    child("info: a message with a terminal escape sequence", [] { auto out = Stream::BufferStream::init(); auto log = Logging::Logger::initWithName("ui", out);
        log->info("\x1b[2J\x1b[Hscreen cleared"); std::string s = out->get_contentsAsText(); return std::string(s.find('\x1b') != std::string::npos ? "the ESC byte is in the log as-is" : "written as \\x1B"); });
    printf("== Geometry\n");
    child("Vec3(3e200, 4e200, 0) length", [] { char b[64]; snprintf(b, sizeof b, "%g  (exact: 5e+200)", Geometry::Vec3(3e200, 4e200, 0).length()); return std::string(b); });
    child("Vec3(3e200, 4e200, 0) normalized", [] { auto v = Geometry::Vec3(3e200, 4e200, 0).normalized(); char b[64]; snprintf(b, sizeof b, "(%g, %g, %g)  (exact: 0.6, 0.8, 0)", v.x, v.y, v.z); return std::string(b); });
    child("Vec3(3e-200, 4e-200, 0) length", [] { char b[64]; snprintf(b, sizeof b, "%g  (exact: 5e-200)", Geometry::Vec3(3e-200, 4e-200, 0).length()); return std::string(b); });
}
