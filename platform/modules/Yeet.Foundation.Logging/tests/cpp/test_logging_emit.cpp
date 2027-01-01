// test_logging_emit.cpp — Logger emit:level:: a
// structured record is ONE JSON object on one line, through the same threshold and the same
// never-raises write as a text line, with the timestamp, level and logger name as fields.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_logging.h"
#include <regex>
#include <thread>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Logging;
using ::Yeet::Foundation::Observe::LogEvent;

namespace {
class CaptureStream : public Stream {
public:
    ::std::string text;
    void write(const YeetBytes& d) override { text.append(reinterpret_cast<const char*>(d.data()), d.size()); }
};
class FailingStream : public Stream {
public:
    bool fail = true;
    int writes = 0;
    void write(const YeetBytes&) override { if (fail) throw ::std::runtime_error("disk full"); ++writes; }
};
::std::shared_ptr<CaptureStream> cap() { return ::std::make_shared<CaptureStream>(); }
int lines(const ::std::string& s) { int n = 0; for (char c : s) n += c == '\n'; return n; }
}

TEST_CASE("emit: one JSON object per line — ts, time_unix_nano, level, logger, event, then the fields", "[logging][emit]") {
    auto s = cap();
    auto log = Logger::initWithName("api", s);
    auto ev = LogEvent::named("auth_fail");
    ev->str("user", "u1");
    ev->int_("status", 500);
    ev->float_("latency_ms", 88.2);
    ev->bool_("retry", true);
    log->emit(ev.shared(), LogLevel::Warn);
    REQUIRE(lines(s->text) == 1);
    REQUIRE(s->text.back() == '\n');
    const ::std::regex shape(
        R"re(^\{"ts":"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{9}Z","time_unix_nano":"(\d{19})","level":"WARN","logger":"api",)re"
        R"re("event":"auth_fail","user":"u1","status":500,"latency_ms":88\.2,"retry":true\}\n$)re");
    ::std::smatch m;
    REQUIRE(::std::regex_match(s->text, m, shape));
    const long long ns = ::std::stoll(m[1].str());            // epoch nanoseconds, from the wall clock
    REQUIRE(ns > 1700000000000000000LL);
    REQUIRE(::Yeet::Foundation::Observe::rfc3339_nanos(ns) == s->text.substr(7, 30));   // the two timestamps are one reading
}

TEST_CASE("emit: the threshold applies exactly as it does to text", "[logging][emit]") {
    auto s = cap();
    auto log = Logger::initWithName("api", s);                // default threshold: info
    auto ev = LogEvent::named("e");
    log->emit(ev.shared(), LogLevel::Debug);
    REQUIRE(s->text.empty());
    log->emit(ev.shared(), LogLevel::Info);
    REQUIRE(lines(s->text) == 1);
    log->setLevel(LogLevel::Error);
    log->emit(ev.shared(), LogLevel::Warn);
    REQUIRE(lines(s->text) == 1);
    log->emit(ev.shared(), LogLevel::Fatal);
    REQUIRE(lines(s->text) == 2);
    REQUIRE(s->text.find("\"level\":\"FATAL\"") != ::std::string::npos);
    for (auto lvl : {LogLevel::Debug, LogLevel::Info, LogLevel::Warn, LogLevel::Error, LogLevel::Fatal}) {
        auto c = cap();
        auto l = Logger::initWithName("x", c);
        l->setLevel(LogLevel::Debug);
        l->emit(ev.shared(), lvl);
        static const char* const names[] = {"DEBUG", "INFO", "WARN", "ERROR", "FATAL"};
        REQUIRE(c->text.find(::std::string("\"level\":\"") + names[static_cast<int>(lvl)] + "\"") != ::std::string::npos);
    }
}

TEST_CASE("emit: pid and tid are fields when switched on; text and structured lines share a logger", "[logging][emit]") {
    auto s = cap();
    auto log = Logger::initWithName("svc", s);
    log->setShowPid(true);
    log->setShowThreadId(true);
    log->emit(LogEvent::named("e").shared(), LogLevel::Info);
    REQUIRE(::std::regex_search(s->text, ::std::regex(R"re("event":"e","pid":\d+,"tid":\d+\}\n$)re")));
    log->info("plain text");
    REQUIRE(lines(s->text) == 2);
    REQUIRE(s->text.find("INFO  svc [pid ") != ::std::string::npos);   // the text format is untouched
}

TEST_CASE("emit: a field cannot forge a second entry or replace the logger's own keys", "[logging][emit]") {
    auto s = cap();
    auto log = Logger::initWithName("na\"me\n", s);
    auto ev = LogEvent::named("ev\nil");
    ev->str("note", "x\n{\"ts\":\"forged\",\"level\":\"FATAL\"}");
    ev->str("level", "mine");
    ev->str("ts", "mine");
    ev->str("logger", "mine");
    ev->int_("pid", 1);
    log->emit(ev.shared(), LogLevel::Info);
    REQUIRE(lines(s->text) == 1);                             // whatever went in, one line came out
    REQUIRE(s->text.find("\"level\":\"INFO\"") != ::std::string::npos);
    REQUIRE(s->text.find("\"logger\":\"na\\\"me\\n\"") != ::std::string::npos);
    REQUIRE(s->text.find("\"event\":\"ev\\nil\"") != ::std::string::npos);
    REQUIRE(s->text.find("\"field.level\":\"mine\",\"field.ts\":\"mine\",\"field.logger\":\"mine\",\"field.pid\":1") != ::std::string::npos);
    REQUIRE(s->text.find("\"note\":\"x\\n{\\\"ts\\\":\\\"forged\\\"") != ::std::string::npos);
}

TEST_CASE("emit: never raises — a failing stream is reported once, a null event is ignored", "[logging][emit]") {
    auto f = ::std::make_shared<FailingStream>();
    auto log = Logger::initWithName("api", f);
    auto ev = LogEvent::named("e");
    REQUIRE_NOTHROW(log->emit(ev.shared(), LogLevel::Error));
    REQUIRE_NOTHROW(log->emit(ev.shared(), LogLevel::Error));
    f->fail = false;
    REQUIRE_NOTHROW(log->emit(ev.shared(), LogLevel::Error));
    REQUIRE(f->writes == 1);                                  // … and the stream is used again once it works
    REQUIRE_NOTHROW(log->emit(nullptr, LogLevel::Error));
    REQUIRE(f->writes == 1);
    auto none = Logger::initWithName("none", nullptr);
    REQUIRE_NOTHROW(none->emit(ev.shared(), LogLevel::Error));
}

TEST_CASE("emit: lines from several threads never interleave", "[logging][emit]") {
    auto s = cap();
    auto log = Logger::initWithName("mt", s);
    ::std::vector<::std::thread> ts;
    for (int t = 0; t < 4; ++t) {
        ts.emplace_back([&, t] {
            for (int i = 0; i < 500; ++i) {
                auto ev = LogEvent::named("tick");               // each thread builds its own event
                ev->int_("t", t);
                ev->int_("i", i);
                log->emit(ev.shared(), LogLevel::Info);
            }
        });
    }
    for (auto& t : ts) t.join();
    REQUIRE(lines(s->text) == 2000);
    const ::std::regex line(R"re(\{"ts":"[^"]+","time_unix_nano":"\d+","level":"INFO","logger":"mt","event":"tick","t":\d,"i":\d+\})re");
    size_t start = 0;
    int good = 0;
    while (start < s->text.size()) {
        const size_t end = s->text.find('\n', start);
        if (::std::regex_match(s->text.substr(start, end - start), line)) ++good;
        start = end + 1;
    }
    REQUIRE(good == 2000);
}
