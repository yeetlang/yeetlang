// test_term4_keys.cpp — the TERM-4 key decoder (kavik's readKey mis-decode, terminal
// handoff ). Two parts:
//
//  1. Port fidelity. Console::decodeKeyBytes must reproduce the agreed reference rule
//     (keysurvey/models.py proposed(final=True)) for every distinct key byte-sequence the
//     22-terminal survey produced. term4_decode_vectors.h is generated from that reference,
//     so this pins the C++ decoder to it (the reference's correctness against real terminals
//     was established in the survey session).
//
//  2. The live path. readKey / readKeyTimeout: read one key's worth of bytes and decode it
//     through the same decoder, draining a multi-token burst one token per call. Driven here
//     through a real pty (forkpty) because readKey needs a terminal to enter raw mode.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"
#include "term4_decode_vectors.h"

#include <pty.h>
#include <unistd.h>
#include <sys/wait.h>
#include <csignal>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

using namespace ::Yeet::Core;

static std::vector<unsigned char> hex_bytes(const char* h) {
    auto nyb = [](char c) { return (c <= '9') ? (c - '0') : ((c | 0x20) - 'a' + 10); };
    std::vector<unsigned char> v;
    for (const char* p = h; p[0] && p[1]; p += 2) v.push_back((unsigned char)((nyb(p[0]) << 4) | nyb(p[1])));
    return v;
}

TEST_CASE("TERM-4: decodeKeyBytes matches the reference rule on every surveyed sequence", "[term4][decode]") {
    int n = (int)(sizeof(TERM4_VECTORS) / sizeof(TERM4_VECTORS[0]));
    int mismatches = 0;
    for (int i = 0; i < n; ++i) {
        auto b = hex_bytes(TERM4_VECTORS[i].seq);
        auto toks = Console::decodeKeyBytes(b.data(), b.size());
        std::string got;
        for (size_t k = 0; k < toks.size(); ++k) { if (k) got += ","; got += toks[k]; }
        if (got != TERM4_VECTORS[i].toks) {
            ++mismatches;
            UNSCOPED_INFO("seq " << TERM4_VECTORS[i].seq << " (" << TERM4_VECTORS[i].term << " "
                          << TERM4_VECTORS[i].cap << "): got '" << got << "' want '" << TERM4_VECTORS[i].toks << "'");
        }
    }
    CHECK(n == 277);
    CHECK(mismatches == 0);
}

TEST_CASE("TERM-4: decodeKeys: exposes the same decoder to Yeet via a Bytes buffer", "[term4][decode]") {
    // The [ConsoleInputStream decodeKeys:] class method (routed; this is the C++ side of it).
    Bytes b("\x1b[1;5C", 6);                    // CSI with modifier 5 = Ctrl, final C = RIGHT
    auto toks = ConsoleInputStream::decodeKeys(b);
    REQUIRE(toks.size() == 1);
    REQUIRE(toks[0] == "CTRL_RIGHT");
}

// Wait up to ms for pid to exit; fills status on exit, false on timeout.
static bool wait_bounded(pid_t pid, int ms, int& status) {
    for (int waited = 0; waited <= ms; waited += 20) {
        if (::waitpid(pid, &status, WNOHANG) == pid) return true;
        struct timespec ts{0, 20 * 1000000L}; ::nanosleep(&ts, nullptr);
    }
    return false;
}

TEST_CASE("TERM-4: readKey / readKeyTimeout decode a live terminal through the one decoder", "[term4][readkey]") {
    int master = -1;
    pid_t kid = ::forkpty(&master, nullptr, nullptr, nullptr);
    REQUIRE(kid >= 0);

    if (kid == 0) {
        // Child: controlling terminal is the pty. Enter raw mode FIRST and signal the parent,
        // so the parent sends only after raw mode is set — otherwise readKey's first
        // tcsetattr(TCSAFLUSH) would flush the bytes the parent already wrote. Then read the
        // keys: the tokens must come out in order whether the bytes arrive one sequence at a
        // time or as one burst the decoder splits (the pending-token queue drains it).
        auto in = ConsoleInputStream::stdin_stream();
        Console::enableRawMode();
        ssize_t w = ::write(STDOUT_FILENO, "R", 1); (void)w;        // ready
        int rc = 0;
        if (in->readKey() != "UP")   rc = 2;                       // ESC [ A
        else if (in->readKey() != "F5")  rc = 3;                   // ESC [ 1 5 ~
        else if (in->readKey() != "x")   rc = 4;                   // a plain byte
        else if (in->readKey() != "ESC") rc = 5;                   // ESC + TAB: first token…
        else if (in->readKey() != "TAB") rc = 6;                   // …second token (from the queue)
        else if (in->readKeyTimeout(60) != "NONE") rc = 7;         // nothing left -> timeout
        ::_exit(rc);
    }

    // Parent: wait for the child's readiness byte, then send the whole script at once.
    { char r = 0; for (int i = 0; i < 100 && r != 'R'; ++i) { if (::read(master, &r, 1) <= 0) break; } }
    const char* script = "\x1b[A" "\x1b[15~" "x" "\x1b\t";
    ssize_t w = ::write(master, script, ::std::strlen(script)); (void)w;

    int status = 0;
    bool done = wait_bounded(kid, 5000, status);
    if (!done) { ::kill(kid, SIGKILL); ::waitpid(kid, &status, 0); }
    ::close(master);

    REQUIRE(done);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 0);     // 0 = every readKey returned the expected token
}
