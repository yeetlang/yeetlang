// test_term5_term9.cpp — TERM-5 (opt-in input modes: bracketed paste, mouse, focus) and TERM-9
// (reading keys from the controlling terminal when stdin is redirected). Both are driven through
// the real readKey path on a pty: a child enables the modes and echoes every token (with the
// paste text / mouse detail) to the parent over an out-of-band pipe (fd 3). Each case forks its
// own child, so the process-global input fd that terminal_input_stream sets never leaks between
// tests.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

using namespace ::Yeet::Core;

namespace {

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

[[noreturn]] void term5_child(int slave) {
    ::setsid(); ::ioctl(slave, TIOCSCTTY, 0);
    ::dup2(slave, 0); ::dup2(slave, 1); ::dup2(slave, 2);
    if (slave > 3) ::close(slave);
    auto say = [](const std::string& s) { ssize_t n = ::write(3, s.data(), s.size()); (void)n; };
    Console::enableRawMode();
    Console::enableBracketedPaste();
    Console::enableMouse();
    Console::enableFocusEvents();
    say("READY\n");
    for (;;) {
        std::string t = Console::readKeyTimeout(5000);
        std::string line = "TOK:" + t;
        if (t == "PASTE") line += " TEXT:[" + Console::pastedText() + "]";
        if (t == "MOUSE") {
            MouseEvent m = Console::lastMouse();
            line += " " + m.kind + " b=" + std::to_string(m.button) +
                    " x=" + std::to_string(m.x) + " y=" + std::to_string(m.y);
        }
        say(line + "\n");
        if (t == "q" || t == "EOF") _exit(0);
    }
}

[[noreturn]] void term9_child(int slave) {
    ::setsid(); ::ioctl(slave, TIOCSCTTY, 0);   // slave becomes the controlling terminal
    int devnull = ::open("/dev/null", O_RDONLY);
    ::dup2(devnull, 0);                          // stdin is NOT a terminal (a redirect / pipeline)
    ::dup2(slave, 1); ::dup2(slave, 2);
    if (slave > 3) ::close(slave);
    auto say = [](const std::string& s) { ssize_t n = ::write(3, s.data(), s.size()); (void)n; };
    say(std::string("RAWSTDIN:") + (Console::enableRawMode() ? "1" : "0") + "\n");  // expect 0
    ConsoleInputStream::terminal_input_stream();                                    // route to /dev/tty
    say(std::string("RAWTTY:") + (Console::enableRawMode() ? "1" : "0") + "\n");    // expect 1
    say("READY\n");
    for (;;) {
        std::string t = Console::readKeyTimeout(5000);
        say("TOK:" + t + "\n");
        if (t == "q" || t == "EOF") _exit(0);
    }
}

struct Pty { int master; int res; pid_t pid; };

Pty start_child(void (*child)(int)) {
    int master = ::posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(master >= 0);
    ::grantpt(master); ::unlockpt(master);
    int slave = ::open(::ptsname(master), O_RDWR);
    REQUIRE(slave >= 0);
    int res[2]; REQUIRE(::pipe(res) == 0);
    pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ::close(master); ::close(res[0]);
        ::dup2(res[1], 3); if (res[1] != 3) ::close(res[1]);
        child(slave);
    }
    ::close(slave); ::close(res[1]);
    return { master, res[0], pid };
}

void write_master(int m, const std::string& s) { ssize_t n = ::write(m, s.data(), s.size()); (void)n; }

} // namespace

TEST_CASE("TERM-5: bracketed paste yields one PASTE token with the pasted text", "[terminal][term5]") {
    Pty p = start_child(term5_child);
    CHECK(read_line(p.res, 3000) == "READY");
    ::usleep(50000);
    write_master(p.master, std::string("\x1b[200~") + "paste123" + "\x1b[201~");
    CHECK(read_line(p.res, 3000) == "TOK:PASTE TEXT:[paste123]");
    write_master(p.master, "q");
    read_line(p.res, 3000);
    int st; ::waitpid(p.pid, &st, 0);
    ::close(p.master); ::close(p.res);
}

TEST_CASE("TERM-5: an SGR mouse press is decoded into a MOUSE event", "[terminal][term5]") {
    Pty p = start_child(term5_child);
    CHECK(read_line(p.res, 3000) == "READY");
    ::usleep(50000);
    write_master(p.master, "\x1b[<0;20;10M");          // left button press at col 20, row 10
    CHECK(read_line(p.res, 3000) == "TOK:MOUSE press b=0 x=20 y=10");
    ::usleep(20000);
    write_master(p.master, "\x1b[I");                   // focus in
    CHECK(read_line(p.res, 3000) == "TOK:FOCUS_IN");
    write_master(p.master, "q");
    read_line(p.res, 3000);
    int st; ::waitpid(p.pid, &st, 0);
    ::close(p.master); ::close(p.res);
}

TEST_CASE("TERM-9: terminalInput reads keys from /dev/tty when stdin is redirected", "[terminal][term9]") {
    Pty p = start_child(term9_child);
    CHECK(read_line(p.res, 3000) == "RAWSTDIN:0");      // stdin (/dev/null) is not a terminal
    CHECK(read_line(p.res, 3000) == "RAWTTY:1");        // /dev/tty is
    CHECK(read_line(p.res, 3000) == "READY");
    ::usleep(50000);
    write_master(p.master, "x");
    CHECK(read_line(p.res, 3000) == "TOK:x");
    write_master(p.master, "q");
    read_line(p.res, 3000);
    int st; ::waitpid(p.pid, &st, 0);
    ::close(p.master); ::close(p.res);
}
