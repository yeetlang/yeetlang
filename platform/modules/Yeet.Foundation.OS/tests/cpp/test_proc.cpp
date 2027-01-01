// test_proc.cpp — C++ unit tests for the subprocess API (yeet_foundation_os.h)
//
// Watch points from the PROC-1 handoff:
//   - argv-array exec with NO shell: arguments are passed verbatim, never
//     reinterpreted as shell syntax.
//   - stdout and stderr are captured separately; exit codes propagate;
//     non-zero exit is reported as not-succeeded.
//   - stdin can be fed (one-shot run:input: and the streaming handle).
//   - the Process handle supports incremental readStdout, wait(), pid,
//     isRunning, and terminate()/kill() of a long-running child.
//
// Tests invoke standard coreutils (echo/cat/false/printf/sleep/pwd/sh) that are
// present on any POSIX system.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_os.h"

#include <string>
#include <vector>
#include <csignal>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::OS;

// Drain a handle's stdout to EOF and return it as text. Takes a const reference so a
// NonNull<Process> (what Process::start returns since null-safety A) binds through its
// implicit shared_ptr conversion; the helper never reseats the handle anyway.
static std::string drain_stdout(const std::shared_ptr<Process>& p) {
    std::string acc;
    for (Bytes c = p->readStdout(); !c._buf.empty(); c = p->readStdout())
        acc.append(c._buf.begin(), c._buf.end());
    return acc;
}

TEST_CASE("Process.run captures stdout + exit code, no shell", "[proc][run]") {
    auto r = Process::run({"echo", "hello"});
    REQUIRE(r.exitCode() == 0);
    REQUIRE(r.succeeded());
    REQUIRE(r.stdoutText() == "hello\n");
}

TEST_CASE("Process.run propagates non-zero exit", "[proc][run]") {
    auto r = Process::run({"false"});
    REQUIRE(r.exitCode() == 1);
    REQUIRE_FALSE(r.succeeded());
}

TEST_CASE("Process.run arguments are not shell-interpreted", "[proc][run][safety]") {
    // If this went through a shell, "$(touch x); y" would be expanded/executed.
    // With argv exec it is a single literal argument echoed back verbatim.
    auto r = Process::run({"echo", "$(touch pwned); rm -rf /"});
    REQUIRE(r.exitCode() == 0);
    REQUIRE(r.stdoutText() == "$(touch pwned); rm -rf /\n");
}

TEST_CASE("Process.run feeds stdin (run:input:)", "[proc][run][stdin]") {
    Bytes in("payload-123", 11);
    auto r = Process::runInput({"cat"}, in);
    REQUIRE(r.exitCode() == 0);
    REQUIRE(r.stdoutText() == "payload-123");
}

TEST_CASE("Process.run captures stdout and stderr separately", "[proc][run][stderr]") {
    auto r = Process::run({"sh", "-c", "echo out; echo err 1>&2"});
    REQUIRE(r.stdoutText() == "out\n");
    REQUIRE(r.stderrText() == "err\n");
}

TEST_CASE("Process.runInDir runs in the given directory", "[proc][run][cwd]") {
    auto r = Process::runInDir({"pwd"}, "/");   // root is not a symlink
    REQUIRE(r.exitCode() == 0);
    REQUIRE(r.stdoutText() == "/\n");
}

TEST_CASE("Process handle: incremental readStdout + wait", "[proc][handle]") {
    auto p = Process::start({"printf", "abc"});
    REQUIRE(p);
    REQUIRE(p->pid() > 0);
    REQUIRE(drain_stdout(p) == "abc");
    REQUIRE(p->wait() == 0);
    REQUIRE_FALSE(p->isRunning());
}

TEST_CASE("Process handle: writeStdin then read echoed output", "[proc][handle][stdin]") {
    auto p = Process::start({"cat"});
    p->writeStdin(Bytes("xy", 2));
    p->closeStdin();
    REQUIRE(drain_stdout(p) == "xy");
    REQUIRE(p->wait() == 0);
}

TEST_CASE("Process.terminate / kill stop a long-running child", "[proc][handle][signal]") {
    // This case delivers signals to a child. The signal is targeted at the
    // child pid only (never the harness — verified independently), but Catch2
    // installs its own POSIX signal handlers and its SIGTERM trap can perturb
    // the in-process test reporter when a SIGTERM is delivered anywhere in the
    // process. Restore SIGTERM's default disposition for the duration so the
    // child-only signal cannot interfere with the harness.
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    struct sigaction saved_term{};
    sigaction(SIGTERM, &dfl, &saved_term);

    SECTION("terminate() sends SIGTERM") {
        auto p = Process::start({"sleep", "30"});
        REQUIRE(p->isRunning());
        p->terminate();
        REQUIRE(p->wait() == -1);     // killed by a signal -> not a normal exit
        REQUIRE_FALSE(p->isRunning());
    }

    SECTION("kill() sends SIGKILL") {
        auto p = Process::start({"sleep", "30"});
        REQUIRE(p->isRunning());
        p->kill();
        REQUIRE(p->wait() == -1);
        REQUIRE_FALSE(p->isRunning());
    }

    sigaction(SIGTERM, &saved_term, nullptr);
}
