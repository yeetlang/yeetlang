// test_proc_pty.cpp — TERM-8: Process pseudo-terminal mode. A child launched with
// setTerminalColumns:rows: runs on a pty (its own session, slave on 0/1/2); the parent drives
// the master with writeInput: / readOutputTimeout: / resizeTerminalColumns:rows:. These are the
// behaviours kavik's Python pty tests relied on, now reachable from the platform itself.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <string>
#include <chrono>
#include <thread>

using ::Yeet::Foundation::OS::Process;
using ::Yeet::Core::Bytes;

static Bytes mk(const std::string& s) { return Bytes(s.data(), s.size()); }
static std::string txt(const Bytes& b) { return std::string(b._buf.begin(), b._buf.end()); }

TEST_CASE("TERM-8: child sees the terminal size we set", "[process][term8][pty]") {
    auto p = Process::command({"stty", "size"}).shared();
    p->setTerminalColumns(120, 40);
    auto r = p->execute();
    CHECK(r.exitCode() == 0);
    // stty prints "rows cols"; a pty applies ONLCR so the newline arrives as "\r\n".
    CHECK(r.stdoutText().find("40 120") != std::string::npos);
}

TEST_CASE("TERM-8: child stdin is a real terminal", "[process][term8][pty]") {
    auto p = Process::command({"tty"}).shared();
    p->setTerminalColumns(80, 24);
    auto r = p->execute();
    CHECK(r.stdoutText().find("/dev/pts/") != std::string::npos);
}

TEST_CASE("TERM-8: writeInput / readOutputTimeout round-trip through the pty", "[process][term8][pty]") {
    auto p = Process::command({"cat"}).shared();
    p->setTerminalColumns(80, 24);
    p->spawn();
    CHECK(p->pid() > 0);
    p->writeInput(mk("hello\n"));
    std::string got;
    for (int i = 0; i < 20 && got.find("hello") == std::string::npos; ++i)
        got += txt(p->readOutputTimeout(500));
    CHECK(got.find("hello") != std::string::npos);
    p->writeInput(mk("\x04"));            // Ctrl-D: EOF to cat in cooked mode
    CHECK(p->wait() == 0);
}

TEST_CASE("TERM-8: readOutputTimeout returns empty on timeout, child still running", "[process][term8][pty]") {
    auto p = Process::command({"sleep", "5"}).shared();
    p->setTerminalColumns(80, 24);
    p->spawn();
    Bytes b = p->readOutputTimeout(100);
    CHECK(b._buf.empty());
    CHECK(p->isRunning());
    p->terminate();
    p->wait();
}

TEST_CASE("TERM-8: resizeTerminalColumns delivers SIGWINCH to the child", "[process][term8][pty]") {
    // bash installs a WINCH trap that prints the new size; the resize must fire it.
    auto p = Process::command({"bash", "-c", "trap 'stty size' WINCH; echo ready; sleep 5"}).shared();
    p->setTerminalColumns(80, 24);
    p->spawn();
    std::string got;
    for (int i = 0; i < 10 && got.find("ready") == std::string::npos; ++i)
        got += txt(p->readOutputTimeout(500));
    REQUIRE(got.find("ready") != std::string::npos);
    p->resizeTerminalColumns(100, 30);
    for (int i = 0; i < 20 && got.find("30 100") == std::string::npos; ++i)
        got += txt(p->readOutputTimeout(500));
    CHECK(got.find("30 100") != std::string::npos);
    p->terminate();
    p->wait();
}
