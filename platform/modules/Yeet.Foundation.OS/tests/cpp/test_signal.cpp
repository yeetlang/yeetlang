// test_signal.cpp — C++ unit tests for the Signal API (yeet_foundation_os.h)
//
// Watch points from the PROC-2 handoff:
//   - Named constants must equal the real POSIX signal numbers.
//   - sendTo delivers a signal to an arbitrary pid (and reports failure for a
//     pid that doesn't exist).
//   - waitForAny / waitFor block until one of the requested signals is delivered
//     and return which. Tested deterministically by pre-blocking the signal and
//     raise()-ing it so it is pending before the wait.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <csignal>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

TEST_CASE("Signal constants map to POSIX numbers", "[proc][signal]") {
    REQUIRE(Signal::interrupt() == SIGINT);
    REQUIRE(Signal::terminate() == SIGTERM);
    REQUIRE(Signal::hangup()    == SIGHUP);
    REQUIRE(Signal::quit()      == SIGQUIT);
    REQUIRE(Signal::user1()     == SIGUSR1);
    REQUIRE(Signal::user2()     == SIGUSR2);
    REQUIRE(Signal::kill()      == SIGKILL);
    REQUIRE(Signal::stop()      == SIGSTOP);
    REQUIRE(Signal::cont()      == SIGCONT);
    REQUIRE(Signal::abort()     == SIGABRT);
    REQUIRE(Signal::alarm()     == SIGALRM);
    REQUIRE(Signal::child()     == SIGCHLD);
    REQUIRE(Signal::pipe()      == SIGPIPE);
}

TEST_CASE("Signal.sendTo delivers a signal to a process", "[proc][signal]") {
    auto p = Process::start({"sleep", "30"});
    REQUIRE(p->isRunning());
    REQUIRE(Signal::sendTo(p->pid(), Signal::kill()));   // SIGKILL — uncatchable
    REQUIRE(p->wait() == -1);                            // died by a signal
    REQUIRE_FALSE(p->isRunning());
}

TEST_CASE("Signal.sendTo to a non-existent pid fails", "[proc][signal]") {
    // Well above Linux pid_max, so guaranteed not to exist -> kill() ESRCH.
    REQUIRE_FALSE(Signal::sendTo(2147483646, Signal::cont()));
}

TEST_CASE("Signal.waitForAny dequeues a delivered signal", "[proc][signal]") {
    // Pre-block SIGUSR1 so raise() leaves it pending instead of running the
    // default disposition; waitForAny then dequeues it deterministically.
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR1);
    sigprocmask(SIG_BLOCK, &s, nullptr);
    raise(SIGUSR1);
    REQUIRE(Signal::waitForAny({Signal::user1()}) == SIGUSR1);
    sigprocmask(SIG_UNBLOCK, &s, nullptr);
}

TEST_CASE("Signal.waitFor handles a single signal", "[proc][signal]") {
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigprocmask(SIG_BLOCK, &s, nullptr);
    raise(SIGUSR2);
    REQUIRE(Signal::waitFor(Signal::user2()) == SIGUSR2);
    sigprocmask(SIG_UNBLOCK, &s, nullptr);
}
