// Second adversarial pass — Yeet.Net.HTTP as it stands after the fixes.
#include "yeet_net_http.h"
#include <iostream>
#include <chrono>
#include <fstream>
using namespace Yeet::Net::HTTP;
using Clock = std::chrono::steady_clock;
static long ms(Clock::time_point t){ return (long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-t).count(); }
struct Sink : StreamSink { int64_t st=0; size_t n=0; void onStatus(int64_t s) override { st=s; } void onHeader(const std::string&) override {} void onChunk(const std::string& c) override { n+=c.size(); } void onDone() override {} };
int main(int, char** argv) {
    std::string A = std::string("http://127.0.0.1:") + argv[1], B = std::string("http://127.0.0.1:") + argv[2];
    std::string which = argv[3];
    auto last = [&](const std::string& base){ return HTTP::get(base + "/last").body; };
    auto opt = []{ auto o = HTTPOptions::create(); o->setTimeoutMs(4000); return o; };
    try {
    if (which == "case") {
        std::cout << "== method case\n";
        for (const char* m : {"head", "get", "post", "Delete"}) {
            auto t = Clock::now();
            try { auto r = HTTP::requestWithOptions(m, A + "/x", "body", {}, opt());
                  std::cout << "   request:\"" << m << "\" -> status " << r.status << " in " << ms(t) << " ms; server saw " << last(A).substr(0, 60) << "\n"; }
            catch (std::exception& e) { std::cout << "   request:\"" << m << "\" -> threw after " << ms(t) << " ms: " << std::string(e.what()).substr(0, 70) << "\n"; }
        }
        std::cout << "== GET with a body\n";
        HTTP::requestWithOptions("GET", A + "/x", "important", {}, opt());
        std::cout << "   server saw " << last(A).substr(0, 60) << "\n";
    }
    if (which == "redir") {
        for (const char* path : {"/redir", "/redir-host"}) {
            std::cout << "== headers after a redirect from 127.0.0.1:" << argv[1] << " to "
                      << (std::string(path) == "/redir" ? "127.0.0.1:" : "localhost:") << argv[2]
                      << (std::string(path) == "/redir" ? "  (same host, another port)" : "  (a different host)") << "\n";
            HTTP::get(A + path, {"Authorization: Bearer SECRET-TOKEN", "Cookie: session=SECRET-COOKIE", "X-API-Key: SECRET-KEY", "X-Custom: harmless"});
            std::string l = last(B);
            for (const char* h : {"authorization", "cookie", "x-api-key", "x-custom"})
                std::cout << "   " << h << ": " << (l.find(std::string("\"") + h + "\"") != std::string::npos ? "FORWARDED" : "not forwarded") << "\n";
        }
        std::cout << "== 303 after a DELETE\n";
        HTTP::requestWithOptions("DELETE", A + "/see303", "", {}, opt());
        std::cout << "   redirect target received: " << last(A).substr(0, 40) << "\n";
    }
    if (which == "cap") {
        std::cout << "== default size cap on the paths that do not buffer in memory (135 MiB response)\n";
        try { auto r = HTTPStream::downloadToFile(A + "/big", "/tmp/yeet_review2_big.bin", nullptr); std::cout << "   downloadToFile, no options: ok, status " << r.status << "\n"; }
        catch (std::exception& e) { std::cout << "   downloadToFile, no options: threw " << std::string(e.what()).substr(0, 75) << "\n"; }
        std::remove("/tmp/yeet_review2_big.bin");
        auto s = std::make_shared<Sink>();
        try { HTTPStream::streamRequest("GET", A + "/big", "", {}, nullptr, s); std::cout << "   streamRequest, no options: ok, " << s->n << " bytes\n"; }
        catch (std::exception& e) { std::cout << "   streamRequest, no options: threw after " << s->n / (1024*1024) << " MiB: " << std::string(e.what()).substr(0, 60) << "\n"; }
    }
    if (which == "url") {
        std::cout << "== what an exception message contains\n";
        try { HTTP::get("http://admin:hunter2@127.0.0.1:1/path?api_key=SECRET123"); }
        catch (std::exception& e) { std::cout << "   " << e.what() << "\n"; }
        std::cout << "== withQuery on a URL ending in '?'\n   " << URL::withQuery("http://h/p?", {"a"}, {"1"}) << "\n";
    }
    if (which == "retries") {
        std::cout << "== retries on the stream and download paths (server: 503 once, then 200)\n";
        auto o = HTTPOptions::create(); o->setRetries(3); o->setRetryBackoffMs(1); o->setTimeoutMs(4000);
        auto s = std::make_shared<Sink>();
        HTTPStream::streamRequest("GET", A + "/flaky", "", {}, o, s);
        std::cout << "   streamRequest with retries:3 -> status " << s->st << "\n";
        auto r = HTTPStream::downloadToFile(B + "/flaky", "/tmp/yeet_review2_f.bin", o);
        std::cout << "   downloadToFile with retries:3 -> status " << r.status << "\n";
        std::remove("/tmp/yeet_review2_f.bin");
    }
    } catch (std::exception& e) { std::cout << "   UNEXPECTED: " << e.what() << "\n"; }
}
