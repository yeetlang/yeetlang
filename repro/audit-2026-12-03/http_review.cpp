// Adversarial review harness — Yeet.Net.HTTP
#include "yeet_net_http.h"
#include <iostream>
#include <fstream>
#include <vector>
#include <memory>
using namespace Yeet::Net::HTTP;
static std::string BASE;

struct ThrowingSink : StreamSink {
    void onStatus(int64_t) override {}
    void onHeader(const std::string&) override {}
    void onChunk(const std::string&) override { throw ::Yeet::Core::Exception("handler failed on purpose"); }
    void onDone() override {}
};
struct CountingHandler : StreamHandler {
    int chunks=0; bool done=false;
    void onChunk(const std::string&) override { ++chunks; }
    void onDone() override { done=true; }
};

// Starts an async POST whose body string dies as soon as this function returns —
// exactly what a temporary or a local in a helper method does.
static std::shared_ptr<AsyncRequest> start_post() {
    std::string body(4096, 'A');                       // the payload we mean to send
    return AsyncHTTP::post(BASE + "/echo", body);
}

int main(int argc, char** argv) {
    BASE = std::string("http://127.0.0.1:") + argv[1];
    std::string which = argc > 2 ? argv[2] : "all";
    auto on = [&](const char* n){ return which == "all" || which == n; };

    if (on("async")) {
        std::cout << "== H1 async POST body lifetime\n";
        auto req = start_post();
        // Unrelated work reuses the freed heap block before the loop sends the request.
        std::vector<std::unique_ptr<std::string>> other;
        for (int i = 0; i < 64; ++i) other.push_back(std::make_unique<std::string>(4096, 'S'));   // 'S' = someone else's secret
        AsyncHTTP::runUntilDone(req);
        std::string got = req->get_body();
        size_t a = 0, s = 0, o = 0; for (char c : got) { if (c=='A') ++a; else if (c=='S') ++s; else ++o; }
        std::cout << "   sent 4096 x 'A'; server received " << got.size() << " bytes: " << a << " x 'A', " << s << " x 'S' (other allocation), " << o << " other\n";
    }
    if (on("leak")) {
        std::cout << "== H2 handle leak on a rejected request (see LeakSanitizer output)\n";
        int threw = 0;
        for (int i = 0; i < 50; ++i) { try { HTTP::requestWithOptions("BAD METHOD", BASE + "/final", "", {}, nullptr); } catch (...) { ++threw; } }
        for (int i = 0; i < 50; ++i) { try { HTTP::get(BASE + "/final", {"X-A: 1", "X-B: evil\r\nInjected: 1"}); } catch (...) { ++threw; } }
        std::cout << "   " << threw << " requests rejected\n";
    }
    if (on("redir")) {
        std::cout << "== H3 response headers after a redirect\n";
        auto r = HTTP::get(BASE + "/redir");
        std::cout << "   sync : status " << r.status << ", " << r.get_headers().size() << " header lines, first = '" << r.get_headers()[0]
                  << "', header(Content-Type) = '" << r.header("Content-Type") << "', header(X-Hop) = '" << r.header("X-Hop") << "'\n";
        auto a = AsyncHTTP::get(BASE + "/redir"); AsyncHTTP::runUntilDone(a);
        auto ar = a->response();
        std::cout << "   async: status " << ar.status << ", " << ar.get_headers().size() << " header lines, first = '" << ar.get_headers()[0]
                  << "', header(Content-Type) = '" << ar.header("Content-Type") << "', header(X-Hop) = '" << ar.header("X-Hop") << "'\n";
    }
    if (on("download")) {
        std::cout << "== H4 downloadToFile failure handling\n";
        try { auto r = HTTPStream::downloadToFile(BASE + "/big", "/dev/full", nullptr);
              std::cout << "   200 KB to a full disk (/dev/full): returned normally, status " << r.status << "\n"; }
        catch (std::exception& e) { std::cout << "   full disk: threw " << e.what() << "\n"; }
        { std::ofstream f("/tmp/yeet_review_keep.txt"); f << "precious existing content"; }
        try { auto r = HTTPStream::downloadToFile(BASE + "/missing", "/tmp/yeet_review_keep.txt", nullptr);
              std::ifstream f("/tmp/yeet_review_keep.txt"); std::string c((std::istreambuf_iterator<char>(f)), {});
              std::cout << "   404 response: returned status " << r.status << ", file now contains: '" << c << "'\n"; }
        catch (std::exception& e) { std::cout << "   404: threw " << e.what() << "\n"; }
        { std::ofstream f("/tmp/yeet_review_keep.txt"); f << "precious existing content"; }
        try { HTTPStream::downloadToFile("http://127.0.0.1:1/nothing-listens-here", "/tmp/yeet_review_keep.txt", nullptr); }
        catch (std::exception& e) { std::ifstream f("/tmp/yeet_review_keep.txt"); std::string c((std::istreambuf_iterator<char>(f)), {});
              std::cout << "   connection refused: threw, existing file now " << c.size() << " bytes\n"; }
    }
    if (on("sink")) {
        std::cout << "== H5 exception thrown by a StreamSink handler\n";
        try { HTTPStream::streamRequest("GET", BASE + "/big", "", {}, nullptr, std::make_shared<ThrowingSink>()); std::cout << "   returned normally\n"; }
        catch (std::exception& e) { std::cout << "   exception reached the caller: " << e.what() << "\n"; }
    }
    if (on("retryafter")) {
        std::cout << "== H6 Retry-After from the server (UBSan)\n";
        auto o = HTTPOptions::create(); o->setRetries(1); o->setRetryBackoffMs(1);
        auto r = HTTP::getWithOptions(BASE + "/retry", o);
        std::cout << "   final status " << r.status << "\n";
    }
    if (on("sse")) {
        std::cout << "== H7 HTTP.stream against an error response\n";
        auto h = std::make_shared<CountingHandler>();
        try { HTTPStream::stream(BASE + "/sse401", "{}", {}, h); std::cout << "   401 response: returned normally, chunks=" << h->chunks << ", onDone called=" << h->done << "\n"; }
        catch (std::exception& e) { std::cout << "   threw " << e.what() << "\n"; }
    }
    if (on("post-retry")) {
        std::cout << "== H8 retries re-send a POST\n";
        auto o = HTTPOptions::create(); o->setRetries(2); o->setRetryBackoffMs(1);
        auto r = HTTP::postWithOptions(BASE + "/flaky", "charge=100", o);
        std::cout << "   final status " << r.status << " '" << r.body << "', server saw " << HTTP::get(BASE + "/count").body << " POSTs\n";
    }
    if (on("url")) {
        std::cout << "== H9 URL.withQuery and a fragment\n";
        std::cout << "   " << URL::withQuery("http://h/page#section", {"k"}, {"v"}) << "\n";
        std::cout << "== H10 DELETE with a body\n";
        HTTP::requestWithOptions("DELETE", BASE + "/x", "{\"id\":1}", {}, nullptr);
        std::cout << "   server received: '" << HTTP::get(BASE + "/last").body << "'\n";
        std::cout << "== H11 HEAD request\n";
        auto o = HTTPOptions::create(); o->setTimeoutMs(4000);
        try { auto r = HTTP::requestWithOptions("HEAD", BASE + "/x", "", {}, o);
              std::cout << "   status " << r.status << ", X-Head = '" << r.header("X-Head") << "'\n"; }
        catch (std::exception& e) { std::cout << "   threw: " << e.what() << "\n"; }
    }
    return 0;
}
