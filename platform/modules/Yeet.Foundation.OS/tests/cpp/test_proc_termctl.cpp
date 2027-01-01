// test_proc_termctl.cpp — terminal/signal behaviour of the subprocess API.
//
// Two pre-existing bugs found while building the kavik terminal app (terminal handoff
// ), fixed in yeet_foundation_os.cpp:
//
//   PROC-5  An interactive child started with INHERITED stdio on a terminal was put in
//           its own process group (ADV-§5 group-kill) and so became a background job:
//           the kernel stopped it with SIGTTIN the moment it read the terminal, and the
//           parent's wait() hung for ever. The fix hands the terminal's foreground to the
//           child (what a shell does), keeping the group so terminate() still reaps the
//           whole subtree, and reclaims the terminal when the child is reaped.
//
//   PROC-6  The runtime forces SIGPIPE to SIG_IGN (Core prelude, Sockets static init). An
//           ignored disposition survives exec, so a child's `… | head` pipeline printed
//           "Broken pipe" instead of stopping quietly. The fix resets SIGPIPE to SIG_DFL
//           and clears the signal mask in the child right before exec.
//
// PROC-5 needs a controlling terminal, so it runs inside a forkpty() child (glibc ≥ 2.34
// provides forkpty in libc, no -lutil). The pty child drives the real Process API; the
// harness only checks that it finished promptly and with the right status, so a regression
// shows up as a bounded timeout rather than a hung test binary.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <pty.h>          // forkpty
#include <unistd.h>
#include <sys/wait.h>
#include <csignal>
#include <cstring>
#include <ctime>
#include <string>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

// Wait up to ms milliseconds for pid to terminate. Returns true and fills status on exit;
// false on timeout (caller kills) or on a waitpid error.
static bool wait_bounded(pid_t pid, int ms, int& status) {
    const int step = 20;
    for (int waited = 0; waited <= ms; waited += step) {
        pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid) return true;
        if (r < 0)    return false;
        struct timespec ts{0, static_cast<long>(step) * 1000000L};
        ::nanosleep(&ts, nullptr);
    }
    return false;
}

TEST_CASE("PROC-5: an interactive inherited-terminal child completes; wait() does not hang",
          "[proc][term][PROC-5]") {
    int   master = -1;
    pid_t kid    = ::forkpty(&master, nullptr, nullptr, nullptr);
    REQUIRE(kid >= 0);

    if (kid == 0) {
        // Child of forkpty: a session leader whose controlling terminal is the pty, with
        // fds 0/1/2 on the slave. Run a program that READS the terminal through inherited
        // stdio (the default for Process::command). Pre-fix: stopped by SIGTTIN as a
        // background job, hanging execute() for ever. Post-fix: handed the foreground, so
        // it reads the line and exits 0.
        auto p = Process::command({"sh", "-c", "read x; printf 'got:%s\\n' \"$x\""});
        int code = 3;
        try { code = static_cast<int>(p->execute().exitCode()); }
        catch (...) { ::_exit(4); }
        ::_exit(code == 0 ? 0 : 2);
    }

    // Parent: feed the line the inner `read` is waiting for. The pty buffers it until read runs.
    const char* line = "hello\n";
    ssize_t w = ::write(master, line, ::std::strlen(line)); (void)w;

    int  status = 0;
    bool done   = wait_bounded(kid, 5000, status);   // generous; the real path finishes in ms
    if (!done) { ::kill(kid, SIGKILL); ::waitpid(kid, &status, 0); }

    // Drain whatever the pty echoed/printed so close() doesn't drop it mid-write (best-effort).
    char buf[256];
    for (int i = 0; i < 8; ++i) { ssize_t n = ::read(master, buf, sizeof(buf)); if (n <= 0) break; }
    ::close(master);

    REQUIRE(done);                       // PROC-5: it ran to completion instead of hanging
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 0);   // the inner child exited 0 (it printed got:hello)
}

TEST_CASE("PROC-6: a child's SIGPIPE is the default, so `yes | head` does not print Broken pipe",
          "[proc][signal][PROC-6]") {
    // The Yeet runtime ignores SIGPIPE in its prelude (yeet_core.h), and Sockets' static
    // initialiser does too; an ignored disposition survives exec. A Catch2 binary doesn't run
    // the prelude, so to reproduce the real runtime state we ignore SIGPIPE here first. The fix
    // must reset it to the default in the child before exec (and clear the signal mask).
    struct sigaction ign{}, saved{};
    ign.sa_handler = SIG_IGN;
    ::sigaction(SIGPIPE, &ign, &saved);

    // head reads one line and exits, closing the pipe; yes then writes to a pipe with no reader.
    // With SIGPIPE at its default (the fix) yes is terminated quietly; with SIGPIPE inherited as
    // SIG_IGN yes's write fails with EPIPE and GNU yes prints "standard output: Broken pipe".
    auto r = Process::run({"sh", "-c", "yes | head -1"});

    ::sigaction(SIGPIPE, &saved, nullptr);

    REQUIRE(r.stdoutText() == "y\n");
    REQUIRE(r.stderrText().find("Broken pipe") == std::string::npos);
}
