// test_term67_resize_suspend.cpp — TERM-6 (SIGWINCH -> one RESIZE token from readKey /
// readKeyTimeout:) and TERM-7 (SIGCONT resume re-applies raw mode + alternate screen; the
// [cin suspend] convenience). Driven on a real pty: a child enters raw mode and loops on
// readKeyTimeout:, echoing every token back to the parent over an out-of-band pipe (fd 3).
//
// Note on job control: the child does setsid(), so its process group is orphaned and the kernel
// DISCARDS an actual SIGTSTP stop (POSIX). That is a CI-environment property, not the feature —
// so this test never asserts the child entered a stopped state. It does assert the parts that are
// environment-independent: the SIGWINCH->RESIZE path, that a SIGCONT resume re-applies raw mode
// (the keypress after it is delivered immediately, in raw mode), and that Console::suspend()
// returns with raw mode intact and one RESIZE owed. On a normal interactive session the stop
// itself works; here the handler still runs and restores/re-arms the terminal, which is what we
// verify.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <string>
#include <cstring>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <csignal>

using namespace ::Yeet::Core;

namespace {

// The child: controlling pty on fd 0/1/2, results on fd 3. Never returns (always _exit).
[[noreturn]] void term_child(int slave) {
    ::setsid();
    ::ioctl(slave, TIOCSCTTY, 0);
    ::dup2(slave, 0); ::dup2(slave, 1); ::dup2(slave, 2);
    if (slave > 3) ::close(slave);
    auto say = [](const std::string& s) { ssize_t n = ::write(3, s.data(), s.size()); (void)n; };
    auto raw_on = []() { struct termios t; return (::tcgetattr(0, &t) == 0 && !(t.c_lflag & ICANON)) ? 1 : 0; };

    if (!Console::enableRawMode()) { say("ERR:noraw\n"); _exit(2); }
    say("READY\n");
    for (;;) {
        std::string t = Console::readKeyTimeout(5000);
        say("TOK:" + t + "\n");
        if (t == "s") {                              // exercise [cin suspend] in-process
            bool r = Console::suspend();
            say(std::string("SUSPEND:") + (r ? "1" : "0") + "\n");
            say("RAW_AFTER_SUSPEND:" + std::to_string(raw_on()) + "\n");
            continue;
        }
        if (t == "q" || t == "EOF" || t == "NONE") {
            say("RAWFINAL:" + std::to_string(raw_on()) + "\n");
            _exit(0);
        }
    }
}

// Read one '\n'-terminated line from fd with a timeout; "" on timeout/EOF.
std::string read_line(int fd, int timeout_ms) {
    std::string s;
    for (;;) {
        struct pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, timeout_ms) <= 0) return s;
        char c; ssize_t n = ::read(fd, &c, 1);
        if (n <= 0) return s;
        if (c == '\n') return s;
        s += c;
    }
}

} // namespace

TEST_CASE("TERM-6/7: resize, resume and suspend over a pty", "[terminal][term6][term7]") {
    int master = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) { WARN("no pty available; skipping"); return; }
    ::grantpt(master); ::unlockpt(master);
    int slave = ::open(::ptsname(master), O_RDWR);
    REQUIRE(slave >= 0);

    int res[2];
    REQUIRE(::pipe(res) == 0);

    pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ::close(master); ::close(res[0]);
        ::dup2(res[1], 3);
        if (res[1] != 3) ::close(res[1]);
        term_child(slave);
    }
    ::close(slave); ::close(res[1]);

    CHECK(read_line(res[0], 3000) == "READY");

    // TERM-6: a window-size change delivers SIGWINCH -> exactly one RESIZE token.
    ::usleep(100000);
    struct winsize ws{}; ws.ws_row = 40; ws.ws_col = 120;
    ::ioctl(master, TIOCSWINSZ, &ws);
    CHECK(read_line(res[0], 3000) == "TOK:RESIZE");

    // A plain key still decodes normally.
    ::usleep(50000);
    { char a = 'a'; ssize_t n = ::write(master, &a, 1); (void)n; }
    CHECK(read_line(res[0], 3000) == "TOK:a");

    // TERM-7: a SIGCONT (resume) wakes the reader with a RESIZE so the app repaints.
    ::usleep(50000);
    ::kill(pid, SIGCONT);
    CHECK(read_line(res[0], 3000) == "TOK:RESIZE");

    // TERM-7: [cin suspend] returns with raw mode intact and owes one RESIZE.
    ::usleep(50000);
    { char s = 's'; ssize_t n = ::write(master, &s, 1); (void)n; }
    CHECK(read_line(res[0], 3000) == "TOK:s");
    CHECK(read_line(res[0], 3000) == "SUSPEND:1");
    CHECK(read_line(res[0], 3000) == "RAW_AFTER_SUSPEND:1");
    CHECK(read_line(res[0], 3000) == "TOK:RESIZE");          // the RESIZE suspend owed

    // A keypress after resume/suspend is delivered immediately — proof raw mode is still on.
    ::usleep(50000);
    { char q = 'q'; ssize_t n = ::write(master, &q, 1); (void)n; }
    CHECK(read_line(res[0], 3000) == "TOK:q");
    CHECK(read_line(res[0], 3000) == "RAWFINAL:1");

    int status = 0; ::waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    ::close(master); ::close(res[0]);
}

TEST_CASE("TERM-7: Signal.windowChange / terminalStop numbers", "[terminal][term6][term7]") {
    // The constants live in Yeet.Foundation.OS; here we only pin the raw POSIX numbers the
    // RESIZE/suspend machinery relies on, so a platform change that renumbered them is caught.
    CHECK(SIGWINCH == 28);
    CHECK(SIGTSTP  == 20);
    CHECK(SIGCONT  == 18);
}
