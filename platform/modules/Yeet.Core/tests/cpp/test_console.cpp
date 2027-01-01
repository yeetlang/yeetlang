// test_console.cpp — Console over the ConsoleStream singletons: stable handle
// identity, byte-exact output through the routed stdout stream, per-line write
// atomicity under concurrency, and flush behaviour.
//
// Console writes to the process stdout/stderr (it is deliberately NOT injectable
// the way Logger is — that is the out-of-scope redirect API), so output is
// captured at the fd level with dup2 rather than by injecting a capture Stream.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"
#include <unistd.h>
#include <cstdio>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <chrono>
#include <vector>

using namespace ::Yeet::Core;

// Run body() with the process stdout redirected to a temp file; return what was
// written. dup2 swaps only the underlying fd, so the stdout FILE* — and thus the
// ConsoleStream singleton's handle — is unchanged, then restored afterwards.
static ::std::string capture_stdout(const ::std::function<void()>& body) {
    ::std::fflush(stdout);
    int saved = ::dup(::fileno(stdout));
    ::std::FILE* tmp = ::tmpfile();
    ::dup2(::fileno(tmp), ::fileno(stdout));
    body();
    ::std::fflush(stdout);
    ::dup2(saved, ::fileno(stdout));
    ::close(saved);
    ::std::rewind(tmp);
    ::std::string out;
    char buf[4096];
    size_t n;
    while ((n = ::fread(buf, 1, sizeof buf, tmp)) > 0) out.append(buf, n);
    ::std::fclose(tmp);
    return out;
}

// Run body() with the process stdin fed from `content`, then restore stdin.
static void with_stdin(const ::std::string& content, const ::std::function<void()>& body) {
    ::std::FILE* tmp = ::tmpfile();
    if (!content.empty()) ::fwrite(content.data(), 1, content.size(), tmp);
    ::std::rewind(tmp);
    ::std::fflush(stdin);
    int saved = ::dup(::fileno(stdin));
    ::dup2(::fileno(tmp), ::fileno(stdin));
    ::std::cin.clear();                 // drop any prior EOF/fail state
    body();
    ::dup2(saved, ::fileno(stdin));
    ::close(saved);
    ::std::cin.clear();
    ::std::fclose(tmp);
}

// Run body(write_fd) with fd 0 wired to the READ end of a fresh pipe, then restore
// fd 0. The body owns write_fd: it writes bytes to it, withholds them, or closes it
// to signal EOF. Unlike with_stdin's tmpfile, a pipe is NOT always select-ready, so
// this can exercise readByteTimeout's timeout (-1) path, which a regular file never
// can. readByteTimeout reads fd 0 directly (::read, not std::cin), so no TTY is needed.
static void with_stdin_pipe(const ::std::function<void(int write_fd)>& body) {
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    int saved = ::dup(STDIN_FILENO);
    ::dup2(fds[0], STDIN_FILENO);
    ::close(fds[0]);                    // fd 0 is now the read end
    body(fds[1]);                       // body writes to / closes the write end
    ::dup2(saved, STDIN_FILENO);
    ::close(saved);
}

TEST_CASE("readByteTimeout returns a waiting byte as 0..255", "[console]") {
    with_stdin_pipe([](int wr) {
        REQUIRE(::write(wr, "A", 1) == 1);
        auto in = ConsoleInputStream::stdin_stream();
        REQUIRE(in->readByteTimeout(1000) == 65);       // 'A'
        ::close(wr);
    });
}

TEST_CASE("readByteTimeout returns -1 when no byte arrives within ms", "[console]") {
    with_stdin_pipe([](int wr) {
        auto in = ConsoleInputStream::stdin_stream();
        REQUIRE(in->readByteTimeout(20) == -1);         // open, idle -> timeout
        ::close(wr);
    });
}

TEST_CASE("readByteTimeout returns -2 at EOF", "[console]") {
    with_stdin_pipe([](int wr) {
        ::close(wr);                                    // no writer left
        auto in = ConsoleInputStream::stdin_stream();
        REQUIRE(in->readByteTimeout(1000) == -2);       // EOF
    });
}

TEST_CASE("readByteTimeout with ms < 0 blocks until a byte (never times out)", "[console]") {
    with_stdin_pipe([](int wr) {
        REQUIRE(::write(wr, "B", 1) == 1);              // byte already present
        auto in = ConsoleInputStream::stdin_stream();
        REQUIRE(in->readByteTimeout(-1) == 66);         // 'B', returned without timing out
        ::close(wr);
    });
}

// HL-1: the ms < 0 path now waits through the cooperative lane wait (readByteBlockingViaLane)
// rather than a raw unbounded select. These confirm it still has the right read semantics:
// it waits for a byte that only arrives later, and reports EOF instead of hanging.
TEST_CASE("readByteTimeout with ms < 0 waits for a byte that arrives later", "[console]") {
    with_stdin_pipe([](int wr) {
        auto in = ConsoleInputStream::stdin_stream();
        ::std::thread writer([wr] {
            ::std::this_thread::sleep_for(::std::chrono::milliseconds(50));
            ssize_t w = ::write(wr, "C", 1); (void)w;   // byte appears only after the wait starts
        });
        REQUIRE(in->readByteTimeout(-1) == 67);         // 'C', returned once it arrived
        writer.join();
        ::close(wr);
    });
}

TEST_CASE("readByteTimeout with ms < 0 returns -2 at EOF (does not hang)", "[console]") {
    with_stdin_pipe([](int wr) {
        ::close(wr);                                    // no writer left -> immediate EOF
        auto in = ConsoleInputStream::stdin_stream();
        REQUIRE(in->readByteTimeout(-1) == -2);
    });
}

TEST_CASE("stdout/stderr streams are canonical singletons", "[console]") {
    REQUIRE(ConsoleStream::stdout_stream().get() == ConsoleStream::stdout_stream().get());
    REQUIRE(ConsoleStream::stderr_stream().get() == ConsoleStream::stderr_stream().get());
    REQUIRE(ConsoleStream::stdout_stream().get() != ConsoleStream::stderr_stream().get());
    REQUIRE(ConsoleStream::init().get() == ConsoleStream::stdout_stream().get());
}

TEST_CASE("Console output is byte-exact through the routed stdout stream", "[console]") {
    auto out = capture_stdout([] {
        Console::printLine(::std::string("hello"));
        Console::print(::std::string("no-nl"));
        Console::printLine(::std::string("!"));
        Console::printLine(static_cast<int64_t>(42));           // generic overload
        Console::printLine(true);                               // bool -> "true"
        Console::printLines(::std::vector<::std::string>{"x", "y"});
        Console::printAll(::std::vector<::std::string>{"a", "b"});
    });
    REQUIRE(out == "hello\nno-nl!\n42\ntrue\nx\ny\nab");
}

TEST_CASE("Console renders an empty optional as null", "[console]") {
    auto out = capture_stdout([] {
        ::std::optional<::std::string> none;
        Console::printLine(none);
        Console::print(::std::string("z"));
    });
    REQUIRE(out == "null\nz");
}

TEST_CASE("writeLines/writeAll on the stdout stream are byte-exact", "[console]") {
    auto out = capture_stdout([] {
        auto st = ConsoleStream::stdout_stream();
        st->writeLines(::std::vector<::std::string>{"one", "two", "three"});  // each + '\n'
        st->writeAll(::std::vector<::std::string>{"a", "b", "c"});            // no newlines
        st->writeText("|");
        st->writeLine("done");
        st->flush();
    });
    REQUIRE(out == "one\ntwo\nthree\nabc|done\n");
}

TEST_CASE("writeLines holds the lock for the whole batch (no inter-line interleave)", "[console]") {
    // Each thread writes a batch of N identical lines via a SINGLE writeLines call.
    // Because writeLines takes the lock once for the whole batch, every thread's N
    // lines appear as one contiguous run; a per-line lock would let runs interleave.
    auto out = capture_stdout([] {
        const int NT = 8, N = 50;
        auto st = ConsoleStream::stdout_stream();
        ::std::vector<::std::thread> ths;
        for (int t = 0; t < NT; ++t)
            ths.emplace_back([&, t] {
                ::std::vector<::std::string> batch(N, ::std::string(1, char('A' + t)));
                st->writeLines(batch);
            });
        for (auto& th : ths) th.join();
        st->flush();
    });
    // Count maximal runs of identical lines. Per-batch locking yields exactly NT
    // runs (each thread uses a distinct char); per-line locking would yield more.
    ::std::stringstream ss(out);
    ::std::string ln, prev;
    int runs = 0, total = 0; bool first = true;
    while (::std::getline(ss, ln)) {
        ++total;
        if (first || ln != prev) ++runs;
        prev = ln; first = false;
    }
    REQUIRE(total == 8 * 50);
    REQUIRE(runs == 8);             // each thread's 50-line batch stayed contiguous
}

TEST_CASE("writeLine is atomic per line under concurrency", "[console]") {
    auto out = capture_stdout([] {
        const int NT = 8, N = 500;
        ::std::vector<::std::string> pats;
        for (int t = 0; t < NT; ++t) pats.push_back(::std::string(220, char('A' + t)));
        auto st = ConsoleStream::stdout_stream();
        ::std::vector<::std::thread> ths;
        for (int t = 0; t < NT; ++t)
            ths.emplace_back([&, t] { for (int i = 0; i < N; ++i) st->writeLine(pats[t]); });
        for (auto& th : ths) th.join();
        st->flush();
    });
    int lines = 0;
    bool clean = true;
    ::std::stringstream ss(out);
    ::std::string ln;
    while (::std::getline(ss, ln)) {
        ++lines;
        if (ln.size() != 220 || ln.find_first_not_of(ln[0]) != ::std::string::npos
            || ln[0] < 'A' || ln[0] > 'H') { clean = false; break; }
    }
    REQUIRE(clean);                 // no line was split by another thread's write
    REQUIRE(lines == 8 * 500);
}

TEST_CASE("print without newline becomes visible after flush()", "[console]") {
    auto out = capture_stdout([] {
        Console::print(::std::string("partial"));   // no newline, no implicit flush
        Console::flush();                            // explicit flush makes it visible
    });
    REQUIRE(out == "partial");
}

// ── Handle API: [Console stdout]/[Console stderr]/[Console stdin] ──────────────

TEST_CASE("stdout handle writes through the singleton", "[console]") {
    auto out = capture_stdout([] {
        auto o = ConsoleStream::stdout_stream();     // what [Console stdout] returns
        o->writeText("x");
        o->writeLine("y");
        o->flush();
    });
    REQUIRE(out == "xy\n");
}

TEST_CASE("stdin handle is a singleton and reads lines", "[console]") {
    with_stdin("first\nsecond\nthird\n", [] {
        auto in  = ConsoleInputStream::stdin_stream();   // what [Console stdin] returns
        auto in2 = ConsoleInputStream::stdin_stream();
        REQUIRE(in.get() == in2.get());                  // singleton
        REQUIRE(in->readLine() == "first");
        auto rest = in->readLines();                     // drains the remainder
        REQUIRE(rest.size() == 2);
        REQUIRE(rest[0] == "second");
        REQUIRE(rest[1] == "third");
        REQUIRE(in->isEOF());
        REQUIRE(in->readLine() == "");                   // empty string on EOF (Socket-handle convention)
    });
}
