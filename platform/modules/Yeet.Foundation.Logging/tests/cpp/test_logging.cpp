// test_logging.cpp — leveled text logging (RT-3): threshold, format, pid/tid,
// thread-safety surface. Pure C++ over the core Stream interface.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_logging.h"
#include <regex>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Logging;

// A Stream that captures everything written, for assertions.
class CaptureStream : public Stream {
public:
    ::std::string text;
    void write(const YeetBytes& d) override { text.append(reinterpret_cast<const char*>(d.data()), d.size()); }
};

static ::std::shared_ptr<CaptureStream> cap() { return ::std::make_shared<CaptureStream>(); }

TEST_CASE("Logger defaults to info; debug is dropped, info passes", "[logging]") {
    auto s = cap();
    auto log = Logger::initWithName("net", s);
    REQUIRE(log->get_name() == "net");
    REQUIRE(log->get_level() == LogLevel::Info);
    log->debug("hidden");
    REQUIRE(s->text.empty());                         // below threshold
    log->info("server started");
    REQUIRE_FALSE(s->text.empty());
    REQUIRE(s->text.find("INFO") != ::std::string::npos);
    REQUIRE(s->text.find("net:") != ::std::string::npos);
    REQUIRE(s->text.find("server started") != ::std::string::npos);
    REQUIRE(s->text.back() == '\n');                  // one line, newline-terminated
}

TEST_CASE("Logger line is ISO-8601 timestamped and well formed", "[logging]") {
    auto s = cap();
    auto log = Logger::initWithName("db", s);
    log->error("connection refused");
    // 3T19:45:12Z ERROR db: connection refused
    ::std::regex re(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z  ERROR  db: connection refused\n$)");
    REQUIRE(::std::regex_match(s->text, re));
}

TEST_CASE("setLevel raises the threshold", "[logging]") {
    auto s = cap();
    auto log = Logger::initWithName("x", s);
    log->setLevel(LogLevel::Warn);
    REQUIRE(log->get_level() == LogLevel::Warn);
    log->info("dropped");
    REQUIRE(s->text.empty());
    log->warn("kept");
    REQUIRE(s->text.find("WARN") != ::std::string::npos);
    log->error("kept2");
    REQUIRE(s->text.find("ERROR") != ::std::string::npos);
}

TEST_CASE("pid / thread-id toggles decorate the prefix", "[logging]") {
    auto s = cap();
    auto log = Logger::initWithName("svc", s);

    log->info("plain");
    REQUIRE(s->text.find('[') == ::std::string::npos);   // off by default

    s->text.clear();
    log->setShowPid(true);
    log->info("with pid");
    REQUIRE(std::regex_search(s->text, std::regex(R"(svc \[pid \d+\]: with pid)")));

    s->text.clear();
    log->setShowThreadId(true);
    log->info("with both");
    REQUIRE(std::regex_search(s->text, std::regex(R"(svc \[pid \d+, tid \d+\]: with both)")));

    s->text.clear();
    log->setShowPid(false);
    log->info("tid only");
    REQUIRE(std::regex_search(s->text, std::regex(R"(svc \[tid \d+\]: tid only)")));
}

TEST_CASE("fatal logs at top severity and does not terminate", "[logging]") {
    auto s = cap();
    auto log = Logger::initWithName("k", s);
    log->fatal("the end");
    REQUIRE(s->text.find("FATAL") != ::std::string::npos);
    REQUIRE(s->text.find("the end") != ::std::string::npos);
    // reaching here proves fatal did not exit the process
    REQUIRE(true);
}

TEST_CASE("all five levels emit their label at debug threshold", "[logging]") {
    auto s = cap();
    auto log = Logger::initWithName("a", s);
    log->setLevel(LogLevel::Debug);
    log->debug("d"); log->info("i"); log->warn("w"); log->error("e"); log->fatal("f");
    for (const char* lbl : {"DEBUG", "INFO", "WARN", "ERROR", "FATAL"})
        REQUIRE(s->text.find(lbl) != ::std::string::npos);
}
