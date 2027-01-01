// Review of Yeet.Foundation.Logging (L-1). Failed before its fix.
// See the  adversarial review, "Stream, Timer, Logging, Reflect, Geometry".
//
//   L-1  a message (or logger name) with a line break wrote a second, forged entry; control
//        bytes such as ESC went to the log as they came
//   W-3 streams raise on a failed write; a log call does not — it
//        reports the failure once on stderr and carries on
#include <catch2/catch_all.hpp>
#include "yeet_foundation_logging.h"

#include <algorithm>
#include <cstdio>
#include <fcntl.h>
#include <functional>
#include <string>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Logging;

namespace {
class Capture : public Stream {
public:
    std::string text;
    void write(const YeetBytes& d) override { text.append(reinterpret_cast<const char*>(d.data()), d.size()); }
};
std::string after_prefix(const std::string& line, const std::string& name) {     // what follows "<name>: "
    const auto at = line.find("  " + name + ": ");
    return at == std::string::npos ? std::string("<prefix not found>") : line.substr(at + name.size() + 4);
}
}  // namespace

TEST_CASE("L-1: a line break in the message does not start a second entry", "[logging][review-20261206]") {
    auto out = std::make_shared<Capture>();
    auto log = Logger::initWithName("auth", out);
    log->info("login failed for bob\n2026-12-06T10:00:00Z  INFO  auth: login ok for admin");
    CHECK(std::count(out->text.begin(), out->text.end(), '\n') == 1);            // was 2
    CHECK(out->text.back() == '\n');
    CHECK(after_prefix(out->text, "auth") == "login failed for bob\\n2026-12-06T10:00:00Z  INFO  auth: login ok for admin\n");
    out->text.clear();
    log->warn("a\r\nb\rc");
    CHECK(after_prefix(out->text, "auth") == "a\\r\\nb\\rc\n");
}

TEST_CASE("L-1: control bytes are written as visible escapes; ordinary text is unchanged", "[logging][review-20261206]") {
    auto out = std::make_shared<Capture>();
    auto log = Logger::initWithName("ui", out);
    log->info(std::string("\x1b[2Jcleared \x07 bell \x7f del ") + std::string(1, '\0') + " nul");
    CHECK(out->text.find('\x1b') == std::string::npos);                          // was in the log as-is
    CHECK(after_prefix(out->text, "ui") == "\\x1B[2Jcleared \\x07 bell \\x7F del \\x00 nul\n");
    out->text.clear();
    const std::string plain = "tab\there, UTF-8 \xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80, a backslash \\n and quotes \"'";
    log->info(plain);
    CHECK(after_prefix(out->text, "ui") == plain + "\n");
}

TEST_CASE("L-1: the logger's name is one line too", "[logging][review-20261206]") {
    auto out = std::make_shared<Capture>();
    auto log = Logger::initWithName("svc\n2026-12-06T10:00:00Z  FATAL  forged", out);
    log->error("real message");
    CHECK(std::count(out->text.begin(), out->text.end(), '\n') == 1);
    CHECK(out->text.find("  ERROR  svc\\n2026-12-06T10:00:00Z  FATAL  forged: real message\n") != std::string::npos);
    CHECK(log->get_name() == "svc\n2026-12-06T10:00:00Z  FATAL  forged");        // the name itself is not altered
}

namespace {
class Failing : public Stream {
public:
    bool fail = true;
    int attempts = 0;
    std::string text;
    void write(const YeetBytes& d) override {
        ++attempts;
        if (fail) throw ::Yeet::Core::FilesystemException("/var/log/app.log", "FileStream write: the data was not fully written (disk full or I/O error)");
        text.append(reinterpret_cast<const char*>(d.data()), d.size());
    }
};
// stderr captured through a pipe for the duration of `body`
std::string stderr_during(const std::function<void()>& body) {
    std::fflush(stderr);
    int p[2]; REQUIRE(::pipe(p) == 0);
    const int saved = ::dup(2);
    ::dup2(p[1], 2); ::close(p[1]);
    body();
    std::fflush(stderr);
    ::dup2(saved, 2); ::close(saved);
    std::string out; char buf[4096];
    ::fcntl(p[0], F_SETFL, ::fcntl(p[0], F_GETFL) | O_NONBLOCK);
    for (;;) { ssize_t n = ::read(p[0], buf, sizeof buf); if (n <= 0) break; out.append(buf, (size_t)n); }
    ::close(p[0]);
    return out;
}
}  // namespace

TEST_CASE("W-3: a log call does not raise when its stream fails; the failure is reported once", "[logging][review-20261206]") {
    auto out = std::make_shared<Failing>();
    auto log = Logger::initWithName("svc", out);
    std::string err = stderr_during([&] {
        REQUIRE_NOTHROW(log->info("one"));
        REQUIRE_NOTHROW(log->error("two"));
        REQUIRE_NOTHROW(log->fatal("three"));
    });
    CHECK(out->attempts == 3);                                    // every line was tried
    CHECK(std::count(err.begin(), err.end(), '\n') == 1);         // one report for the outage
    CHECK(err.find("Logger \"svc\": cannot write to its stream") != std::string::npos);
    CHECK(err.find("/var/log/app.log") != std::string::npos);

    out->fail = false;                                            // the disk has room again
    err = stderr_during([&] { log->info("back"); });
    CHECK(err.empty());
    CHECK(out->text.find("svc: back\n") != std::string::npos);

    out->fail = true;                                             // a second outage is reported again
    err = stderr_during([&] { log->info("lost"); log->info("lost too"); });
    CHECK(std::count(err.begin(), err.end(), '\n') == 1);
}

// ── (M9) ────────────────────────────────────────────────────────────────
// The C1 controls (U+009B is CSI to an 8-bit-clean terminal) and the bidirectional controls
// (they reorder what a reader sees) went through as they came.
TEST_CASE("M9: C1 and bidirectional controls are written visibly; other UTF-8 is unchanged", "[logging][audit20261216]") {
    auto out = std::make_shared<Capture>();
    auto log = Logger::initWithName("ui", out);
    log->info(std::string("a\xC2\x9B" "2Jb"));                                   // U+009B CSI
    CHECK(after_prefix(out->text, "ui") == "a\\u{009B}2Jb\n");
    out->text.clear();
    log->info(std::string("user \xE2\x80\xAE" "nimda\xE2\x80\xAC ok \xE2\x81\xA6x\xE2\x81\xA9"));   // RLO … PDF, LRI … PDI
    CHECK(after_prefix(out->text, "ui") == "user \\u{202E}nimda\\u{202C} ok \\u{2066}x\\u{2069}\n");
    out->text.clear();
    log->info(std::string("caf\xC3\xA9 \xE2\x82\xAC 100 \xE2\x80\x94 \xC2\xA0ok"));          // é € — NBSP: untouched
    CHECK(after_prefix(out->text, "ui") == std::string("caf\xC3\xA9 \xE2\x82\xAC 100 \xE2\x80\x94 \xC2\xA0ok\n"));
    out->text.clear();
    log->info(std::string("cut \xC2"));                                          // a lead byte at the end is copied, not read past
    CHECK(after_prefix(out->text, "ui") == std::string("cut \xC2\n"));
}
