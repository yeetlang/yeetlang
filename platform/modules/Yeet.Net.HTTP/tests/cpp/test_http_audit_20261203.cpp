// test_http_audit_20261203.cpp — regression tests for the audit findings in
// Yeet.Net.HTTP.
//
// Every test talks to a scripted loopback server: it answers a fixed number of requests,
// one connection each, with whatever the test's responder returns, and records what it
// received. The server thread is bounded by timeouts, so a failing test cannot hang it.

#include <catch2/catch_all.hpp>
#include "yeet_net_http.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <dirent.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Net::HTTP;

namespace {

struct Request {
    std::string method, path, headers, body;
};

std::string response(int status, const std::string& body, const std::string& extraHeaders = "") {
    return "HTTP/1.1 " + std::to_string(status) + " S\r\n" + extraHeaders
         + "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

class Server {
public:
    using Responder = std::function<std::string(const Request&, int index)>;

    Server(int count, Responder r) : _responder(std::move(r)) {
        _lfd = ::socket(AF_INET, SOCK_STREAM, 0);
        REQUIRE(_lfd >= 0);
        int yes = 1;
        ::setsockopt(_lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
        addr.sin_port = 0;
        REQUIRE(::bind(_lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
        REQUIRE(::listen(_lfd, count + 1) == 0);
        socklen_t alen = sizeof(addr);
        REQUIRE(::getsockname(_lfd, (sockaddr*)&addr, &alen) == 0);
        _port = ntohs(addr.sin_port);
        _thread = std::thread([this, count] { run(count); });
    }
    ~Server() { join(); }

    void join() { if (_thread.joinable()) _thread.join(); }
    std::string url(const std::string& path = "/") const { return "http://127.0.0.1:" + std::to_string(_port) + path; }
    // The same server reached under another host name (every *.localhost name is loopback).
    std::string urlAt(const std::string& host, const std::string& path = "/") const { return "http://" + host + ":" + std::to_string(_port) + path; }
    std::vector<Request> requests() { std::lock_guard<std::mutex> g(_m); return _seen; }

private:
    void run(int count) {
        for (int i = 0; i < count; ++i) {
            fd_set rf; FD_ZERO(&rf); FD_SET(_lfd, &rf);
            timeval sel{5, 0};
            if (::select(_lfd + 1, &rf, nullptr, nullptr, &sel) <= 0) break;   // no client in time
            int c = ::accept(_lfd, nullptr, nullptr);
            if (c < 0) break;
            timeval rtv{3, 0};
            ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
            std::string buf;
            char b[4096];
            size_t hdrEnd;
            while ((hdrEnd = buf.find("\r\n\r\n")) == std::string::npos) {
                ssize_t n = ::recv(c, b, sizeof(b), 0);
                if (n <= 0) break;
                buf.append(b, (size_t)n);
            }
            Request rq;
            if (hdrEnd != std::string::npos) {
                rq.headers = buf.substr(0, hdrEnd);
                size_t sp1 = rq.headers.find(' '), sp2 = rq.headers.find(' ', sp1 + 1);
                rq.method = rq.headers.substr(0, sp1);
                rq.path = rq.headers.substr(sp1 + 1, sp2 - sp1 - 1);
                size_t want = 0;
                size_t cl = rq.headers.find("Content-Length: ");
                if (cl != std::string::npos) want = (size_t)std::stoul(rq.headers.substr(cl + 16));
                rq.body = buf.substr(hdrEnd + 4);
                while (rq.body.size() < want) {
                    ssize_t n = ::recv(c, b, sizeof(b), 0);
                    if (n <= 0) break;
                    rq.body.append(b, (size_t)n);
                }
            }
            { std::lock_guard<std::mutex> g(_m); _seen.push_back(rq); }
            std::string resp = _responder(rq, i);
            ::send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
            ::close(c);
        }
        ::close(_lfd);
    }

    int _lfd = -1, _port = 0;
    Responder _responder;
    std::thread _thread;
    std::mutex _m;
    std::vector<Request> _seen;
};

std::string tmp_path(const std::string& tag) {
    static std::atomic<int> n{0};
    return "/tmp/yeet_http_audit_" + std::to_string(::getpid()) + "_" + tag + "_" + std::to_string(n++);
}
std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
void spit(const std::string& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << content;
}
// Files beside `path` whose names start with its file name followed by ".part-".
int leftover_parts(const std::string& path) {
    size_t slash = path.rfind('/');
    std::string dir = path.substr(0, slash), prefix = path.substr(slash + 1) + ".part-";
    int n = 0;
    if (DIR* d = ::opendir(dir.c_str())) {
        while (dirent* e = ::readdir(d)) if (std::string(e->d_name).rfind(prefix, 0) == 0) ++n;
        ::closedir(d);
    }
    return n;
}

struct CollectingHandler : StreamHandler {
    std::vector<std::string> chunks;
    int done = 0;
    void onChunk(const std::string& t) override { chunks.push_back(t); }
    void onDone() override { ++done; }
};
struct ThrowingSink : StreamSink {
    void onStatus(int64_t) override {}
    void onHeader(const std::string&) override {}
    void onChunk(const std::string&) override { throw Exception("sink failed on purpose"); }
    void onDone() override {}
};
struct ThrowingStatusSink : StreamSink {
    void onStatus(int64_t) override { throw Exception("status handler failed on purpose"); }
    void onHeader(const std::string&) override {}
    void onChunk(const std::string&) override {}
    void onDone() override {}
};

// Starts an async request whose body string is destroyed when this returns — what a
// temporary, or a local in a method that returns the handle, does.
std::shared_ptr<AsyncRequest> start_async(const std::string& method, const std::string& url, char fill) {
    std::string body(8192, fill);
    return AsyncHTTP::request(method, url, body, {}, nullptr);
}

}  // namespace

// ── H-1: async request bodies ───────────────────────────────────────────────────

TEST_CASE("H-1 — an async POST sends its own body after the caller's string is gone", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(200, "ok"); });
    auto req = start_async("POST", srv.url("/echo"), 'A');
    // Reuse the freed block before the loop sends the request.
    std::vector<std::unique_ptr<std::string>> other;
    for (int i = 0; i < 64; ++i) other.push_back(std::make_unique<std::string>(8192, 'S'));
    AsyncHTTP::runUntilDone(req);
    srv.join();

    REQUIRE(req->get_status() == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 1);
    REQUIRE(seen[0].method == "POST");
    REQUIRE(seen[0].body == std::string(8192, 'A'));
}

TEST_CASE("H-1 — async PUT and PATCH carry their bodies too", "[http][audit]") {
    for (const char* method : {"PUT", "PATCH"}) {
        Server srv(1, [](const Request&, int) { return response(200, "ok"); });
        auto req = start_async(method, srv.url(), 'B');
        std::vector<std::unique_ptr<std::string>> other;
        for (int i = 0; i < 64; ++i) other.push_back(std::make_unique<std::string>(8192, 'S'));
        AsyncHTTP::runUntilDone(req);
        srv.join();
        auto seen = srv.requests();
        REQUIRE(seen.size() == 1);
        REQUIRE(seen[0].method == method);
        REQUIRE(seen[0].body == std::string(8192, 'B'));
    }
}

// ── H-2: Retry-After ──────────────────────────────────────────────────────────

TEST_CASE("H-2 — a small Retry-After is honoured", "[http][audit]") {
    Server srv(2, [](const Request&, int i) {
        return i == 0 ? response(503, "busy", "Retry-After: 1\r\n") : response(200, "ok");
    });
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    auto t0 = std::chrono::steady_clock::now();
    HTTPResponse r = HTTP::getWithOptions(srv.url(), opts);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(ms >= 900);
    REQUIRE(ms < 10000);
}

TEST_CASE("H-2 — an enormous Retry-After neither overflows nor outlasts a cancel", "[http][audit]") {
    // 2^63 - 1 seconds: `s * 1000` used to overflow, and an optimised build then slept
    // for centuries. It is now clamped to the 2-minute cap, and the back-off sleep
    // notices the CancelToken, so this returns as soon as the token is cancelled.
    Server srv(1, [](const Request&, int) {
        return response(503, "busy", "Retry-After: 9223372036854775807\r\n");
    });
    auto token = CancelToken::create();
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setCancelToken(token);
    std::thread canceller([token] {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        token->cancel();
    });
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_THROWS_AS(HTTP::getWithOptions(srv.url(), opts), CancelledException);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    canceller.join();
    srv.join();
    REQUIRE(ms < 10000);
}

TEST_CASE("H-2 — an unparseable Retry-After falls back to the configured back-off", "[http][audit]") {
    Server srv(2, [](const Request&, int i) {
        return i == 0 ? response(503, "busy", "Retry-After: 99999999999999999999999\r\n") : response(200, "ok");
    });
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setRetryBackoffMs(10);
    auto t0 = std::chrono::steady_clock::now();
    HTTPResponse r = HTTP::getWithOptions(srv.url(), opts);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(ms < 10000);
}

// ── H-3: downloadToFile ───────────────────────────────────────────────────────

TEST_CASE("H-3 — a successful download replaces the target and leaves no temporary", "[http][audit]") {
    std::string payload(100000, 'p');
    Server srv(1, [&](const Request&, int) { return response(200, payload); });
    std::string path = tmp_path("ok");
    spit(path, "old content");
    ::chmod(path.c_str(), 0640);

    HTTPResponse r = HTTPStream::downloadToFile(srv.url(), path, nullptr);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(slurp(path) == payload);
    REQUIRE(leftover_parts(path) == 0);
    struct stat st;
    REQUIRE(::stat(path.c_str(), &st) == 0);
    REQUIRE((st.st_mode & 07777) == 0640);            // the replaced file's mode is kept
    std::remove(path.c_str());
}

TEST_CASE("H-3 — a download to a new path creates the file", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(200, "fresh"); });
    std::string path = tmp_path("new");
    HTTPResponse r = HTTPStream::downloadToFile(srv.url(), path, nullptr);
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(slurp(path) == "fresh");
    REQUIRE(leftover_parts(path) == 0);
    std::remove(path.c_str());
}

TEST_CASE("H-3 — an error response is reported and never written into the target", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(404, "<html>404 not found</html>"); });
    std::string path = tmp_path("404");
    spit(path, "precious existing content");

    HTTPResponse r = HTTPStream::downloadToFile(srv.url(), path, nullptr);
    srv.join();

    REQUIRE(r.status == 404);
    REQUIRE(r.ok == false);
    REQUIRE(slurp(path) == "precious existing content");
    REQUIRE(leftover_parts(path) == 0);
    std::remove(path.c_str());
}

TEST_CASE("H-3 — an error response for a new path creates no file", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(500, "boom"); });
    std::string path = tmp_path("500");
    HTTPResponse r = HTTPStream::downloadToFile(srv.url(), path, nullptr);
    srv.join();
    REQUIRE(r.status == 500);
    REQUIRE(::access(path.c_str(), F_OK) != 0);
    REQUIRE(leftover_parts(path) == 0);
}

TEST_CASE("H-3 — a failed transfer leaves an existing target untouched", "[http][audit]") {
    std::string path = tmp_path("refused");
    spit(path, "precious existing content");
    // Nothing listens on port 1: the connection is refused.
    REQUIRE_THROWS_AS(HTTPStream::downloadToFile("http://127.0.0.1:1/", path, nullptr), NetworkException);
    REQUIRE(slurp(path) == "precious existing content");
    REQUIRE(leftover_parts(path) == 0);
    std::remove(path.c_str());
}

TEST_CASE("H-3 — a size-capped download leaves an existing target untouched", "[http][audit]") {
    std::string payload(50000, 'x');
    Server srv(1, [&](const Request&, int) { return response(200, payload); });
    std::string path = tmp_path("capped");
    spit(path, "precious existing content");
    auto opts = HTTPOptions::create();
    opts->setMaxResponseBytes(1000);
    REQUIRE_THROWS_AS(HTTPStream::downloadToFile(srv.url(), path, opts), NetworkException);
    srv.join();
    REQUIRE(slurp(path) == "precious existing content");
    REQUIRE(leftover_parts(path) == 0);
    std::remove(path.c_str());
}

TEST_CASE("H-3 — a write failure is an error, not a short file", "[http][audit]") {
    if (::access("/dev/full", W_OK) != 0) { SUCCEED("/dev/full is not available here"); return; }
    std::string payload(200000, 'x');
    Server srv(1, [&](const Request&, int) { return response(200, payload); });
    REQUIRE_THROWS_WITH(HTTPStream::downloadToFile(srv.url(), "/dev/full", nullptr),
                        Catch::Matchers::ContainsSubstring("cannot write the download"));
    srv.join();
}

// ── H-4: sink exceptions ──────────────────────────────────────────────────────

TEST_CASE("H-4 — an exception from StreamSink.onChunk reaches the caller intact", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(200, std::string(50000, 'x')); });
    REQUIRE_THROWS_WITH(HTTPStream::streamRequest("GET", srv.url(), "", {}, nullptr, std::make_shared<ThrowingSink>()),
                        Catch::Matchers::ContainsSubstring("sink failed on purpose"));
    srv.join();
}

TEST_CASE("H-4 — an exception from StreamSink.onStatus reaches the caller intact", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(200, "body"); });
    REQUIRE_THROWS_WITH(HTTPStream::streamRequest("GET", srv.url(), "", {}, nullptr, std::make_shared<ThrowingStatusSink>()),
                        Catch::Matchers::ContainsSubstring("status handler failed on purpose"));
    srv.join();
}

// ── H-5: HTTP.stream ────────────────────────────────────────────────────────────

TEST_CASE("H-5 — HTTP.stream reports an error response instead of an empty stream", "[http][audit]") {
    Server srv(1, [](const Request&, int) {
        return response(401, R"({"error":{"message":"invalid api key"}})", "Content-Type: application/json\r\n");
    });
    auto h = std::make_shared<CollectingHandler>();
    try {
        HTTPStream::stream(srv.url(), "{}", {}, h);
        FAIL("stream returned normally on a 401");
    } catch (const NetworkException& e) {
        REQUIRE(e.status == 401);
        REQUIRE(std::string(e.what()).find("invalid api key") != std::string::npos);
    }
    srv.join();
    REQUIRE(h->chunks.empty());
    REQUIRE(h->done == 0);
}

TEST_CASE("H-5 — HTTP.stream delivers chunks and exactly one onDone with a [DONE] sentinel", "[http][audit]") {
    Server srv(1, [](const Request&, int) {
        return response(200, "data: {\"content\":\"one\"}\n\ndata: {\"content\":\"two\"}\n\ndata: [DONE]\n\n");
    });
    auto h = std::make_shared<CollectingHandler>();
    HTTPStream::stream(srv.url(), "{}", {}, h);
    srv.join();
    REQUIRE(h->chunks == std::vector<std::string>{"one", "two"});
    REQUIRE(h->done == 1);
}

TEST_CASE("H-5 — HTTP.stream signals onDone when the stream simply ends", "[http][audit]") {
    // No [DONE], no space after "data:", and no newline after the last line.
    Server srv(1, [](const Request&, int) {
        return response(200, "data:{\"content\":\"one\"}\n\ndata: {\"content\":\"last\"}");
    });
    auto h = std::make_shared<CollectingHandler>();
    HTTPStream::stream(srv.url(), "{}", {}, h);
    srv.join();
    REQUIRE(h->chunks == std::vector<std::string>{"one", "last"});
    REQUIRE(h->done == 1);
}

// ── H-6: headers after a redirect ───────────────────────────────────────────────

TEST_CASE("H-6 — a blocking response carries only the final response's headers", "[http][audit]") {
    std::string location;
    Server srv(2, [&](const Request&, int i) {
        if (i == 0) return response(302, "moved", "Location: " + location + "\r\nContent-Type: text/hop\r\nX-Hop: first\r\n");
        return response(200, "final-body", "Content-Type: text/final\r\n");
    });
    location = srv.url("/final");

    HTTPResponse r = HTTP::get(srv.url("/start"));
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.body == "final-body");
    REQUIRE(r.header("Content-Type") == "text/final");
    REQUIRE(r.header("X-Hop") == "");
    for (const auto& h : r.get_headers()) {
        REQUIRE(h.rfind("HTTP/", 0) != 0);                 // no status lines
        REQUIRE(h.find(':') != std::string::npos);         // every entry is "Name: value"
    }
}

// ── H-7: `retries` means the same thing on the async path ───────────────────────

TEST_CASE("H-7 — an async request honours retries", "[http][audit]") {
    Server srv(2, [](const Request&, int i) { return i == 0 ? response(503, "busy") : response(200, "ok"); });
    auto opts = HTTPOptions::create();
    opts->setRetries(2);
    opts->setRetryBackoffMs(10);
    auto req = AsyncHTTP::request("GET", srv.url(), "", {}, opts);
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_failed() == false);
    REQUIRE(req->get_status() == 200);
    REQUIRE(req->get_body() == "ok");                      // the 503's body is not left in front
    REQUIRE(srv.requests().size() == 2);
}

// F-4 revised H-7's retry contract: auto-retry is now limited to idempotent
// methods. The body-faithful-retry check moves to PUT (still retried); POST/PATCH gain
// explicit "not re-sent" coverage on both the async and blocking paths.
TEST_CASE("H-7 — an async PUT retry re-sends the request as it was, body included", "[http][audit]") {
    Server srv(2, [](const Request&, int i) { return i == 0 ? response(503, "busy") : response(200, "ok"); });
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setRetryBackoffMs(10);
    std::shared_ptr<AsyncRequest> req;
    {
        std::string body(5000, 'R');                       // gone before the first attempt is even sent
        req = AsyncHTTP::request("PUT", srv.url(), body, {}, opts);
    }
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_status() == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 2);
    REQUIRE(seen[0].method == "PUT");
    REQUIRE(seen[1].method == "PUT");                      // an idempotent retry re-sends the request
    REQUIRE(seen[0].body == std::string(5000, 'R'));
    REQUIRE(seen[1].body == std::string(5000, 'R'));
}

TEST_CASE("H-7 / F-4 — an async POST is not auto-retried", "[http][audit]") {
    // A transient failure on a non-idempotent request may already have reached the server,
    // so a POST is never re-sent automatically — the first response stands.
    Server srv(1, [](const Request&, int) { return response(503, "busy"); });
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setRetryBackoffMs(10);
    auto req = AsyncHTTP::request("POST", srv.url(), "charge=100", {}, opts);
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_status() == 503);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 1);
    REQUIRE(seen[0].method == "POST");
}

TEST_CASE("H-7 / F-4 — the blocking path does not auto-retry a POST", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(503, "busy"); });
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setRetryBackoffMs(10);
    HTTPResponse r = HTTP::postWithOptions(srv.url(), "charge=100", opts);
    srv.join();
    REQUIRE(r.status == 503);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 1);
    REQUIRE(seen[0].method == "POST");
}

TEST_CASE("H-7 — without retries an async request reports the first response", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(503, "busy"); });
    auto req = AsyncHTTP::get(srv.url());
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_status() == 503);
    REQUIRE(srv.requests().size() == 1);
}

TEST_CASE("H-7 — an async request that runs out of retries reports the last response", "[http][audit]") {
    Server srv(2, [](const Request&, int) { return response(503, "still busy"); });
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setRetryBackoffMs(10);
    auto req = AsyncHTTP::request("GET", srv.url(), "", {}, opts);
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_status() == 503);
    REQUIRE(req->get_body() == "still busy");
    REQUIRE(srv.requests().size() == 2);
}

TEST_CASE("H-7 — cancelling an async request during its back-off ends it at once", "[http][audit]") {
    Server srv(1, [](const Request&, int) {
        return response(503, "busy", "Retry-After: 9223372036854775807\r\n");
    });
    auto token = CancelToken::create();
    auto opts = HTTPOptions::create();
    opts->setRetries(1);
    opts->setCancelToken(token);
    auto req = AsyncHTTP::request("GET", srv.url(), "", {}, opts);
    auto t0 = std::chrono::steady_clock::now();
    bool cancelled = false;
    for (int i = 0; i < 400 && !req->get_done(); ++i) {
        AsyncHTTP::poll(25);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (!cancelled && ms > 400) { token->cancel(); cancelled = true; }
    }
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    srv.join();
    REQUIRE(req->get_done() == true);
    REQUIRE(req->get_failed() == true);
    REQUIRE(req->get_error() == "request cancelled");
    REQUIRE(ms < 5000);
}

// ── The stall limit is the caller's to set (HTTPOptions stallTimeoutMs:) ────────

namespace {
// Accepts one connection, sends the response head and "first", then says nothing for
// `pauseMs` before sending "second" and closing — a stream that is quiet, not dead.
struct QuietServer {
    int lfd = -1, port = 0;
    std::thread th;
    explicit QuietServer(int pauseMs) {
        lfd = ::socket(AF_INET, SOCK_STREAM, 0);
        int yes = 1;
        ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
        addr.sin_port = 0;
        REQUIRE(::bind(lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
        REQUIRE(::listen(lfd, 2) == 0);
        socklen_t alen = sizeof(addr);
        REQUIRE(::getsockname(lfd, (sockaddr*)&addr, &alen) == 0);
        port = ntohs(addr.sin_port);
        th = std::thread([this, pauseMs] {
            fd_set rf; FD_ZERO(&rf); FD_SET(lfd, &rf);
            timeval sel{5, 0};
            if (::select(lfd + 1, &rf, nullptr, nullptr, &sel) > 0) {
                int c = ::accept(lfd, nullptr, nullptr);
                if (c >= 0) {
                    timeval rtv{3, 0};
                    ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
                    std::string buf; char b[2048];
                    while (buf.find("\r\n\r\n") == std::string::npos) {
                        ssize_t n = ::recv(c, b, sizeof(b), 0);
                        if (n <= 0) break;
                        buf.append(b, (size_t)n);
                    }
                    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\nfirst";
                    ::send(c, head.data(), head.size(), MSG_NOSIGNAL);
                    std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
                    ::send(c, "second", 6, MSG_NOSIGNAL);
                    ::close(c);
                }
            }
            ::close(lfd);
        });
    }
    ~QuietServer() { if (th.joinable()) th.join(); }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port) + "/"; }
};
struct BodySink : StreamSink {
    std::string body; bool done = false;
    void onStatus(int64_t) override {}
    void onHeader(const std::string&) override {}
    void onChunk(const std::string& c) override { body += c; }
    void onDone() override { done = true; }
};
}  // namespace

TEST_CASE("stallTimeoutMs — a stream with no options rides out a quiet spell", "[http][audit]") {
    QuietServer srv(2500);
    auto sink = std::make_shared<BodySink>();
    HTTPStream::streamRequest("GET", srv.url(), "", {}, nullptr, sink);
    REQUIRE(sink->body == "firstsecond");
    REQUIRE(sink->done == true);
}

TEST_CASE("stallTimeoutMs — 0 turns the stall limit off", "[http][audit]") {
    QuietServer srv(2500);
    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(0);
    opts->setStallTimeoutMs(0);
    auto sink = std::make_shared<BodySink>();
    HTTPStream::streamRequest("GET", srv.url(), "", {}, opts, sink);
    REQUIRE(sink->body == "firstsecond");
    REQUIRE(sink->done == true);
}

TEST_CASE("stallTimeoutMs — a short limit ends a quiet stream with a TimeoutException", "[http][audit]") {
    // libcurl averages speed over ~5 s, so a 1 s limit fires about 6 s into the silence.
    QuietServer srv(14000);
    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(0);
    opts->setStallTimeoutMs(1000);
    auto sink = std::make_shared<BodySink>();
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_THROWS_AS(HTTPStream::streamRequest("GET", srv.url(), "", {}, opts, sink), TimeoutException);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(sink->body == "first");            // what arrived before the silence was delivered
    REQUIRE(sink->done == false);
    REQUIRE(ms < 11000);                       // well before the server spoke again
}

TEST_CASE("stallTimeoutMs — applies to a blocking request too, and rounds up to a second", "[http][audit]") {
    QuietServer srv(14000);
    auto opts = HTTPOptions::create();
    opts->setStallTimeoutMs(300);              // less than a second: still a one-second limit
    auto t0 = std::chrono::steady_clock::now();
    REQUIRE_THROWS_AS(HTTP::getWithOptions(srv.url(), opts), TimeoutException);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(ms >= 900);
    REQUIRE(ms < 11000);
}

// ── H-8: rejected requests ──────────────────────────────────────────────────────

TEST_CASE("H-8 — rejected requests still throw, on every entry point", "[http][audit]") {
    // The leak itself is for a sanitizer to see; these pin that the guards changed no
    // behaviour: the same inputs are refused, and nothing is sent.
    Server srv(1, [](const Request&, int) { return response(200, "ok"); });
    std::vector<std::string> bad = {"X-A: 1", "X-B: evil\r\nInjected: 1"};
    REQUIRE_THROWS_AS(HTTP::requestWithOptions("BAD METHOD", srv.url(), "", {}, nullptr), NetworkException);
    REQUIRE_THROWS_AS(HTTP::get(srv.url(), bad), NetworkException);
    REQUIRE_THROWS_AS(HTTPStream::streamRequest("BAD METHOD", srv.url(), "", {}, nullptr, std::make_shared<ThrowingSink>()), NetworkException);
    REQUIRE_THROWS_AS(HTTPStream::stream(srv.url(), "{}", bad, std::make_shared<CollectingHandler>()), NetworkException);
    REQUIRE_THROWS_AS(AsyncHTTP::request("BAD METHOD", srv.url(), "", {}, nullptr), NetworkException);
    REQUIRE_THROWS_AS(AsyncHTTP::request("GET", srv.url(), "", bad, nullptr), NetworkException);
    // The server is still waiting for its one request: a good one goes through.
    REQUIRE(HTTP::get(srv.url()).status == 200);
    srv.join();
    REQUIRE(srv.requests().size() == 1);
}

// ── H-9: smaller items ──────────────────────────────────────────────────────────

TEST_CASE("H-9 — URL::withQuery puts the query before a fragment", "[http][audit]") {
    REQUIRE(URL::withQuery("http://h/page#section", {"k"}, {"v"}) == "http://h/page?k=v#section");
    REQUIRE(URL::withQuery("http://h/page?x=0#section", {"k"}, {"v"}) == "http://h/page?x=0&k=v#section");
    REQUIRE(URL::withQuery("http://h/page#a?b", {"k"}, {"v"}) == "http://h/page?k=v#a?b");
    REQUIRE(URL::withQuery("http://h/page#section", {}, {}) == "http://h/page#section");
}

TEST_CASE("H-9 — a body given with DELETE is sent", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(200, "deleted"); });
    HTTPResponse r = HTTP::requestWithOptions("DELETE", srv.url("/item"), R"({"id":1})", {}, nullptr);
    srv.join();
    REQUIRE(r.status == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 1);
    REQUIRE(seen[0].method == "DELETE");
    REQUIRE(seen[0].body == R"({"id":1})");
}

TEST_CASE("H-9 — a DELETE without a body sends none", "[http][audit]") {
    Server srv(1, [](const Request&, int) { return response(200, "deleted"); });
    HTTPResponse r = HTTP::del(srv.url("/item"));
    srv.join();
    REQUIRE(r.status == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 1);
    REQUIRE(seen[0].method == "DELETE");
    REQUIRE(seen[0].body.empty());
    REQUIRE(seen[0].headers.find("Content-Length") == std::string::npos);
}

TEST_CASE("H-9 — a HEAD request returns its headers without waiting for a body", "[http][audit]") {
    // A HEAD response announces the length the GET would have and sends no body.
    Server srv(1, [](const Request&, int) {
        return std::string("HTTP/1.1 200 OK\r\nContent-Length: 12345\r\nX-Head: yes\r\nConnection: close\r\n\r\n");
    });
    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(4000);                 // it used to sit here until this fired
    auto t0 = std::chrono::steady_clock::now();
    HTTPResponse r = HTTP::requestWithOptions("HEAD", srv.url(), "", {}, opts);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(r.header("X-Head") == "yes");
    REQUIRE(r.body.empty());
    REQUIRE(ms < 3000);
    REQUIRE(srv.requests()[0].method == "HEAD");
}

TEST_CASE("H-9 — header lookup tolerates non-ASCII bytes in a header line", "[http][audit]") {
    HTTPResponse r(200, "", {"X-Caf\xC3\xA9: latte", "Content-Type: text/plain"});
    REQUIRE(r.header("content-type") == "text/plain");
    REQUIRE(r.header("X-Caf\xC3\xA9") == "latte");
}

// ═══ Second review: R-1 … R-7 ════════════════════

namespace {
bool has_header(const Request& r, const std::string& name) {
    std::string h = "\r\n" + r.headers + "\r\n", n = "\r\n" + name + ":";
    for (auto& c : h) c = (char)::tolower((unsigned char)c);
    for (auto& c : n) c = (char)::tolower((unsigned char)c);
    return h.find(n) != std::string::npos;
}
const std::vector<std::string> kSecrets = {"Authorization: Bearer SECRET", "Cookie: session=SECRET", "X-API-Key: SECRET", "X-Custom: plain"};
const char* kSecretNames[] = {"Authorization", "Cookie", "X-API-Key", "X-Custom"};

// libcurl resolves every "*.localhost" name to loopback itself (since 7.78), which is
// what lets these tests use distinct host names with no DNS. On an older libcurl the
// names do not resolve, and the tests that need them are skipped.
bool localhost_names_resolve() {
    static int cached = -1;
    if (cached < 0) {
        Server srv(1, [](const Request&, int) { return response(200, "ok"); });
        auto o = HTTPOptions::create(); o->setTimeoutMs(3000);
        try { cached = (HTTP::getWithOptions(srv.urlAt("api.example.localhost"), o).status == 200) ? 1 : 0; }
        catch (...) { cached = 0; HTTP::get(srv.url()); }     // let the server's one request through
        srv.join();
    }
    return cached == 1;
}

// GET `from` with the four secret-bearing headers; the server redirects once to `toHost`.
// Returns the request the redirect target received.
Request redirected_request(const std::string& fromHost, const std::string& toHost) {
    std::string target;
    Server srv(2, [&](const Request&, int i) {
        return i == 0 ? response(302, "", "Location: " + target + "\r\n") : response(200, "landed");
    });
    target = srv.urlAt(toHost, "/landing");
    HTTPResponse r = HTTP::get(srv.urlAt(fromHost, "/start"), kSecrets);
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(r.body == "landed");
    auto seen = srv.requests();
    REQUIRE(seen.size() == 2);
    for (const char* n : kSecretNames) REQUIRE(has_header(seen[0], n));   // the first request always carries them
    return seen[1];
}
}  // namespace

// ── R-1: which redirects the caller's headers follow ────────────────────────────

TEST_CASE("R-1 — headers follow a redirect on the same host", "[http][audit]") {
    Request landed = redirected_request("127.0.0.1", "127.0.0.1");
    for (const char* n : kSecretNames) REQUIRE(has_header(landed, n));
}

TEST_CASE("R-1 — headers do not follow a redirect to a different host", "[http][audit]") {
    Request landed = redirected_request("127.0.0.1", "localhost");     // an IP is only ever itself
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(landed, n));
    REQUIRE(landed.path == "/landing");                                // …but the redirect is still followed
}

TEST_CASE("R-1 — headers follow a redirect to a subdomain or to the parent domain", "[http][audit]") {
    if (!localhost_names_resolve()) { SUCCEED("this libcurl does not resolve *.localhost names"); return; }
    Request down = redirected_request("example.localhost", "api.example.localhost");
    for (const char* n : kSecretNames) REQUIRE(has_header(down, n));
    Request up = redirected_request("api.example.localhost", "example.localhost");
    for (const char* n : kSecretNames) REQUIRE(has_header(up, n));
    Request deep = redirected_request("example.localhost", "a.b.example.localhost");
    for (const char* n : kSecretNames) REQUIRE(has_header(deep, n));
}

TEST_CASE("R-1 — headers do not follow a redirect to another site", "[http][audit]") {
    if (!localhost_names_resolve()) { SUCCEED("this libcurl does not resolve *.localhost names"); return; }
    Request other = redirected_request("api.example.localhost", "evil.localhost");
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(other, n));
    // A look-alike suffix is not a subdomain: "notexample.localhost" does not end in ".example.localhost".
    Request lookalike = redirected_request("example.localhost", "notexample.localhost");
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(lookalike, n));
    // A bare top-level name is nobody's site: "localhost" is not a parent that vouches for its children.
    Request tld = redirected_request("example.localhost", "localhost");
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(tld, n));
}

TEST_CASE("R-1 — sibling subdomains are not assumed to be one site", "[http][audit]") {
    // api.example.com and cdn.example.com share an owner; a.co.uk and b.co.uk do not, and
    // telling the two apart needs the Public Suffix List. Without it, siblings are refused.
    if (!localhost_names_resolve()) { SUCCEED("this libcurl does not resolve *.localhost names"); return; }
    Request sib = redirected_request("api.example.localhost", "cdn.example.localhost");
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(sib, n));
}

TEST_CASE("R-1 — headers do not follow a redirect to another port on the same host", "[http][audit]") {
    // Unrelated services share one host name on different ports.
    Server landing(1, [](const Request&, int) { return response(200, "landed"); });
    std::string target = landing.url("/landing");
    Server start(1, [&](const Request&, int) { return response(302, "", "Location: " + target + "\r\n"); });
    HTTPResponse r = HTTP::get(start.url("/start"), kSecrets);
    start.join(); landing.join();
    REQUIRE(r.status == 200);
    REQUIRE(r.body == "landed");                                       // still followed
    REQUIRE(start.requests().size() == 1);
    for (const char* n : kSecretNames) REQUIRE(has_header(start.requests()[0], n));
    REQUIRE(landing.requests().size() == 1);
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(landing.requests()[0], n));
}

TEST_CASE("R-1 — once dropped, headers stay off for the rest of the chain", "[http][audit]") {
    std::string away, back;
    Server srv(3, [&](const Request&, int i) {
        if (i == 0) return response(302, "", "Location: " + away + "\r\n");
        if (i == 1) return response(302, "", "Location: " + back + "\r\n");
        return response(200, "end");
    });
    away = srv.urlAt("localhost", "/away");
    back = srv.urlAt("127.0.0.1", "/back");
    HTTPResponse r = HTTP::get(srv.url("/start"), kSecrets);
    srv.join();
    REQUIRE(r.status == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 3);
    REQUIRE_FALSE(has_header(seen[1], "X-API-Key"));
    REQUIRE_FALSE(has_header(seen[2], "X-API-Key"));       // back on the first host, still without them
}

TEST_CASE("R-1 — the async path applies the same rule", "[http][audit]") {
    std::string target;
    Server srv(2, [&](const Request&, int i) {
        return i == 0 ? response(302, "", "Location: " + target + "\r\n") : response(200, "landed");
    });
    target = srv.urlAt("localhost", "/landing");
    auto req = AsyncHTTP::request("GET", srv.url("/start"), "", kSecrets, nullptr);
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_status() == 200);
    REQUIRE(req->get_body() == "landed");
    auto seen = srv.requests();
    REQUIRE(seen.size() == 2);
    REQUIRE(has_header(seen[0], "X-API-Key"));
    for (const char* n : kSecretNames) REQUIRE_FALSE(has_header(seen[1], n));
}

TEST_CASE("R-1 — a stream follows a redirect and the sink hears only the final response", "[http][audit]") {
    std::string target;
    Server srv(2, [&](const Request&, int i) {
        return i == 0 ? response(302, "redirect body, not for the sink", "Location: " + target + "\r\n")
                      : response(200, "the stream");
    });
    target = srv.url("/final");
    struct S : StreamSink {
        std::vector<int64_t> statuses; std::string body; int done = 0;
        void onStatus(int64_t s) override { statuses.push_back(s); }
        void onHeader(const std::string&) override {}
        void onChunk(const std::string& c) override { body += c; }
        void onDone() override { ++done; }
    };
    auto sink = std::make_shared<S>();
    HTTPStream::streamRequest("GET", srv.url("/start"), "", {}, nullptr, sink);
    srv.join();
    REQUIRE(sink->statuses == std::vector<int64_t>{200});
    REQUIRE(sink->body == "the stream");
    REQUIRE(sink->done == 1);
}

TEST_CASE("R-1 — redirect plumbing: relative Location, the hop limit, following switched off", "[http][audit]") {
    {   // a relative Location is resolved against the URL that sent it
        Server srv(2, [](const Request&, int i) { return i == 0 ? response(302, "", "Location: ../b/final?x=1\r\n") : response(200, "ok"); });
        HTTPResponse r = HTTP::get(srv.url("/a/start"));
        srv.join();
        REQUIRE(r.status == 200);
        REQUIRE(srv.requests()[1].path == "/b/final?x=1");
    }
    {   // a redirect loop ends at the limit, with a message that says why
        Server srv(4, [&](const Request& rq, int) {
            return rq.path == "/drain" ? response(200, "ok") : response(302, "", "Location: /again\r\n");
        });
        auto o = HTTPOptions::create(); o->setMaxRedirects(2);
        REQUIRE_THROWS_WITH(HTTP::getWithOptions(srv.url(), o), Catch::Matchers::ContainsSubstring("too many redirects"));
        REQUIRE(srv.requests().size() == 3);            // the request and two hops
        HTTP::get(srv.url("/drain"));                    // the server's fourth request
        srv.join();
    }
    {   // followRedirects:false hands the 3xx back
        Server srv(1, [](const Request&, int) { return response(302, "moved", "Location: /elsewhere\r\n"); });
        auto o = HTTPOptions::create(); o->setFollowRedirects(false);
        HTTPResponse r = HTTP::getWithOptions(srv.url(), o);
        srv.join();
        REQUIRE(r.status == 302);
        REQUIRE(r.header("Location") == "/elsewhere");
    }
    {   // a redirect to a scheme that is not http(s) is refused, not attempted
        Server srv(1, [](const Request&, int) { return response(302, "", "Location: file:///etc/passwd\r\n"); });
        REQUIRE_THROWS_WITH(HTTP::get(srv.url()), Catch::Matchers::ContainsSubstring("only http and https"));
        srv.join();
    }
}

// ── R-4: what a redirect does to the method ─────────────────────────────────────

TEST_CASE("R-4 — the method after a redirect follows the status code", "[http][audit]") {
    struct Case { const char* method; int status; const char* expectMethod; bool expectBody; };
    const Case cases[] = {
        {"DELETE", 303, "GET",    false},     // See Other: fetch the result with GET
        {"PUT",    303, "GET",    false},
        {"POST",   303, "GET",    false},
        {"POST",   302, "GET",    false},     // what browsers and libcurl do
        {"POST",   301, "GET",    false},
        {"PUT",    302, "PUT",    true},      // only POST changes on 301/302
        {"DELETE", 301, "DELETE", true},
        {"POST",   307, "POST",   true},      // 307/308: same method, same body
        {"PATCH",  308, "PATCH",  true},
    };
    for (const Case& c : cases) {
        int status = c.status;
        Server srv(2, [status](const Request&, int i) { return i == 0 ? response(status, "", "Location: /target\r\n") : response(200, "ok"); });
        HTTPResponse r = HTTP::requestWithOptions(c.method, srv.url("/start"), "payload", {}, nullptr);
        srv.join();
        INFO(c.method << " then " << c.status);
        REQUIRE(r.status == 200);
        auto seen = srv.requests();
        REQUIRE(seen.size() == 2);
        REQUIRE(seen[0].method == c.method);
        REQUIRE(seen[0].body == "payload");
        REQUIRE(seen[1].method == c.expectMethod);
        REQUIRE(seen[1].body == (c.expectBody ? "payload" : ""));
    }
}

TEST_CASE("R-4 — an async POST keeps its body across a 307", "[http][audit]") {
    Server srv(2, [](const Request&, int i) { return i == 0 ? response(307, "", "Location: /target\r\n") : response(200, "ok"); });
    std::shared_ptr<AsyncRequest> req;
    { std::string body(3000, 'Q'); req = AsyncHTTP::request("POST", srv.url("/start"), body, {}, nullptr); }
    AsyncHTTP::runUntilDone(req);
    srv.join();
    REQUIRE(req->get_status() == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 2);
    REQUIRE(seen[1].method == "POST");
    REQUIRE(seen[1].body == std::string(3000, 'Q'));
}

// ── R-2: no size cap where nothing is buffered ──────────────────────────────────

TEST_CASE("R-2 — the in-memory cap still applies to a buffered response, and to explicit options", "[http][audit]") {
    std::string payload(200000, 'x');
    {
        Server srv(1, [&](const Request&, int) { return response(200, payload); });
        auto o = HTTPOptions::create(); o->setMaxResponseBytes(1000);
        REQUIRE_THROWS_AS(HTTP::getWithOptions(srv.url(), o), NetworkException);
        srv.join();
    }
    {
        Server srv(1, [&](const Request&, int) { return response(200, payload); });
        auto o = HTTPOptions::create(); o->setTimeoutMs(0); o->setMaxResponseBytes(1000);
        REQUIRE_THROWS_AS(HTTPStream::streamRequest("GET", srv.url(), "", {}, o, std::make_shared<ThrowingStatusSink>()), Exception);
        srv.join();
    }
}

TEST_CASE("R-2 — a stream with no options is not cut off at 128 MiB", "[http][audit]") {
    // 129 MiB, sent from one reused megabyte; the sink only counts.
    const size_t total = 129u * 1024 * 1024;
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1; ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
    REQUIRE(::bind(lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
    REQUIRE(::listen(lfd, 1) == 0);
    socklen_t alen = sizeof(addr); ::getsockname(lfd, (sockaddr*)&addr, &alen);
    std::thread th([lfd, total] {
        int c = ::accept(lfd, nullptr, nullptr);
        if (c >= 0) {
            char b[2048]; ::recv(c, b, sizeof(b), 0);
            std::string head = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(total) + "\r\nConnection: close\r\n\r\n";
            ::send(c, head.data(), head.size(), MSG_NOSIGNAL);
            std::string mb(1024 * 1024, 'x');
            for (size_t sent = 0; sent < total; sent += mb.size()) {
                size_t off = 0;
                while (off < mb.size()) { ssize_t n = ::send(c, mb.data() + off, mb.size() - off, MSG_NOSIGNAL); if (n <= 0) { off = mb.size(); sent = total; break; } off += (size_t)n; }
            }
            ::close(c);
        }
        ::close(lfd);
    });
    struct Count : StreamSink {
        size_t n = 0; bool done = false;
        void onStatus(int64_t) override {} void onHeader(const std::string&) override {}
        void onChunk(const std::string& c) override { n += c.size(); }
        void onDone() override { done = true; }
    };
    auto sink = std::make_shared<Count>();
    HTTPStream::streamRequest("GET", "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port)) + "/", "", {}, nullptr, sink);
    th.join();
    REQUIRE(sink->n == total);
    REQUIRE(sink->done);
}

// ── R-3: retries on the download and stream paths ────────────────────────────────

TEST_CASE("R-3 — downloadToFile honours retries, and the file holds only the final body", "[http][audit]") {
    Server srv(2, [](const Request&, int i) { return i == 0 ? response(503, "temporary failure page") : response(200, "the file"); });
    std::string path = tmp_path("retry");
    auto o = HTTPOptions::create(); o->setRetries(2); o->setRetryBackoffMs(10);
    HTTPResponse r = HTTPStream::downloadToFile(srv.url(), path, o);
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(slurp(path) == "the file");
    REQUIRE(srv.requests().size() == 2);
    std::remove(path.c_str());
}

TEST_CASE("R-3 — a stream is retried while the sink has heard nothing", "[http][audit]") {
    Server srv(2, [](const Request&, int i) { return i == 0 ? response(503, "busy") : response(200, "data"); });
    struct S : StreamSink {
        std::vector<int64_t> statuses; std::string body;
        void onStatus(int64_t s) override { statuses.push_back(s); }
        void onHeader(const std::string&) override {}
        void onChunk(const std::string& c) override { body += c; }
        void onDone() override {}
    };
    auto sink = std::make_shared<S>();
    auto o = HTTPOptions::create(); o->setTimeoutMs(0); o->setRetries(1); o->setRetryBackoffMs(10);
    HTTPStream::streamRequest("GET", srv.url(), "", {}, o, sink);
    srv.join();
    REQUIRE(sink->statuses == std::vector<int64_t>{200});     // the 503 was never shown to the sink
    REQUIRE(sink->body == "data");
}

TEST_CASE("R-3 — a stream out of retries shows the sink the last response", "[http][audit]") {
    Server srv(2, [](const Request&, int) { return response(503, "busy"); });
    struct S : StreamSink {
        std::vector<int64_t> statuses; std::string body;
        void onStatus(int64_t s) override { statuses.push_back(s); }
        void onHeader(const std::string&) override {}
        void onChunk(const std::string& c) override { body += c; }
        void onDone() override {}
    };
    auto sink = std::make_shared<S>();
    auto o = HTTPOptions::create(); o->setTimeoutMs(0); o->setRetries(1); o->setRetryBackoffMs(10);
    HTTPStream::streamRequest("GET", srv.url(), "", {}, o, sink);
    srv.join();
    REQUIRE(sink->statuses == std::vector<int64_t>{503});
    REQUIRE(sink->body == "busy");
    REQUIRE(srv.requests().size() == 2);
}

// ── R-5: what an exception message contains ───────────────────────────────────────

TEST_CASE("R-5 — exception messages leave out credentials and the query string", "[http][audit]") {
    const std::string url = "http://admin:hunter2@127.0.0.1:1/path?api_key=SECRET123#frag";
    try {
        HTTP::get(url);
        FAIL("a refused connection did not throw");
    } catch (const NetworkException& e) {
        std::string msg = e.what();
        REQUIRE(msg.find("hunter2") == std::string::npos);
        REQUIRE(msg.find("admin") == std::string::npos);
        REQUIRE(msg.find("SECRET123") == std::string::npos);
        REQUIRE(msg.find("http://127.0.0.1:1/path") != std::string::npos);   // still says where
        REQUIRE(e.url == url);                                               // the field is exact
    }
    REQUIRE(NetworkException::redactedUrl("https://h/p") == "https://h/p");
    REQUIRE(NetworkException::redactedUrl("https://u:p@h/p?q=1") == "https://h/p?…");
    REQUIRE(NetworkException::redactedUrl("https://h/a@b") == "https://h/a@b");           // an @ in the path is not userinfo
    REQUIRE(NetworkException::redactedUrl("h/p?q") == "h/p?…");
}

// ── R-7: methods and bodies are sent as meant ─────────────────────────────────────

TEST_CASE("R-7 — standard methods are upper-cased; custom verbs go out as written", "[http][audit]") {
    for (const char* m : {"get", "Post", "delete"}) {
        Server srv(1, [](const Request&, int) { return response(200, "ok"); });
        HTTP::requestWithOptions(m, srv.url(), "", {}, nullptr);
        srv.join();
        std::string up = m; for (auto& c : up) c = (char)::toupper((unsigned char)c);
        REQUIRE(srv.requests()[0].method == up);
    }
    Server srv(1, [](const Request&, int) { return response(200, "ok"); });
    HTTP::requestWithOptions("Purge", srv.url(), "", {}, nullptr);
    srv.join();
    REQUIRE(srv.requests()[0].method == "Purge");
}

TEST_CASE("R-7 — a body given with GET is sent; a body given with HEAD is refused", "[http][audit]") {
    Server srv(2, [](const Request&, int) { return response(200, "ok"); });
    HTTP::requestWithOptions("GET", srv.url("/search"), R"({"query":"x"})", {}, nullptr);
    HTTP::get(srv.url("/plain"));
    srv.join();
    auto seen = srv.requests();
    REQUIRE(seen[0].method == "GET");
    REQUIRE(seen[0].body == R"({"query":"x"})");
    REQUIRE(seen[1].method == "GET");
    REQUIRE(seen[1].body.empty());
    REQUIRE(seen[1].headers.find("Content-Length") == std::string::npos);     // an ordinary GET is unchanged
    REQUIRE_THROWS_WITH(HTTP::requestWithOptions("HEAD", "http://127.0.0.1:1/", "body", {}, nullptr),
                        Catch::Matchers::ContainsSubstring("HEAD request cannot carry a body"));
}

TEST_CASE("R-8 — URL::withQuery does not double the separator", "[http][audit]") {
    REQUIRE(URL::withQuery("http://h/p?", {"a"}, {"1"}) == "http://h/p?a=1");
    REQUIRE(URL::withQuery("http://h/p?x=0&", {"a"}, {"1"}) == "http://h/p?x=0&a=1");
}

// ═══ Third review: T-1 … T-5 ═══════════════════════════════════════

namespace {
// The value of a request's Host header, as the server received it.
std::string host_header_of(const Request& r) {
    std::string h = "\r\n" + r.headers + "\r\n";
    std::string low = h;
    for (auto& c : low) c = (char)::tolower((unsigned char)c);
    size_t p = low.find("\r\nhost:");
    if (p == std::string::npos) return "";
    size_t s = p + 7, e = h.find("\r\n", s);
    std::string v = h.substr(s, e - s);
    while (!v.empty() && v.front() == ' ') v.erase(0, 1);
    return v;
}
}  // namespace

TEST_CASE("T-1 — a Host header the caller wrote does not follow the request to another host", "[http][audit]") {
    if (!localhost_names_resolve()) { SUCCEED("this libcurl does not resolve *.localhost names"); return; }
    std::string target;
    Server srv(2, [&](const Request&, int i) {
        return i == 0 ? response(302, "", "Location: " + target + "\r\n") : response(200, "landed");
    });
    target = srv.urlAt("api.example.localhost", "/landing");
    std::string oldHost = srv.urlAt("example.localhost", "").substr(7);            // "example.localhost:<port>"
    std::string newHost = srv.urlAt("api.example.localhost", "").substr(7);
    HTTPResponse r = HTTP::get(srv.urlAt("example.localhost", "/start"), {"Host: " + oldHost, "X-API-Key: SECRET"});
    srv.join();
    REQUIRE(r.status == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 2);
    REQUIRE(host_header_of(seen[0]) == oldHost);
    REQUIRE(host_header_of(seen[1]) == newHost);          // the new server is asked for ITS name
    REQUIRE(has_header(seen[1], "X-API-Key"));            // same site: the other headers stay
}

TEST_CASE("T-1 — a Host header stays through a redirect on the same host", "[http][audit]") {
    std::string target;
    Server srv(2, [&](const Request&, int i) {
        return i == 0 ? response(302, "", "Location: " + target + "\r\n") : response(200, "landed");
    });
    target = srv.url("/landing");
    HTTPResponse r = HTTP::get(srv.url("/start"), {"Host: virtual.example", "X-API-Key: SECRET"});
    srv.join();
    REQUIRE(r.status == 200);
    auto seen = srv.requests();
    REQUIRE(seen.size() == 2);
    REQUIRE(host_header_of(seen[1]) == "virtual.example");
    REQUIRE(has_header(seen[1], "X-API-Key"));
}

TEST_CASE("T-2 — credentials that break the URL are still kept out of the message", "[http][audit]") {
    // An unescaped / ? or # in a password ends the authority early; the URL is malformed,
    // which is exactly when it gets reported.
    REQUIRE(NetworkException::redactedUrl("http://alice:pa/ss@host.example/x") == "http://host.example/x");
    REQUIRE(NetworkException::redactedUrl("http://alice:pa?ss@host.example/x") == "http://host.example/x");
    REQUIRE(NetworkException::redactedUrl("http://alice:pa#ss@host.example/x?k=v") == "http://host.example/x?…");
    // …and ordinary URLs read as before.
    REQUIRE(NetworkException::redactedUrl("http://alice:hunter2@host.example/x?k=v") == "http://host.example/x?…");
    REQUIRE(NetworkException::redactedUrl("http://host.example:8080/users/@me") == "http://host.example:8080/users/@me");
    REQUIRE(NetworkException::redactedUrl("http://host.example/@handle?q=a@b") == "http://host.example/@handle?…");
    REQUIRE(NetworkException::redactedUrl("http://[::1]:8080/p@q") == "http://[::1]:8080/p@q");
    REQUIRE(NetworkException::redactedUrl("host.example/path") == "host.example/path");
    try { HTTP::get("http://alice:s3cr/et@127.0.0.1:1/x"); FAIL("expected a throw"); }
    catch (const NetworkException& e) {
        REQUIRE(std::string(e.what()).find("s3cr") == std::string::npos);
        REQUIRE(std::string(e.what()).find("alice") == std::string::npos);
    }
}

TEST_CASE("T-3 — a download that replaces a file keeps that file's mode, whatever the umask", "[http][audit]") {
    std::string path = "/tmp/yeet_http_audit_mode_" + std::to_string(::getpid()) + ".bin";
    for (mode_t um : {(mode_t)022, (mode_t)077}) {
        { std::ofstream o(path); o << "old"; }
        REQUIRE(::chmod(path.c_str(), 0664) == 0);
        Server srv(1, [](const Request&, int) { return response(200, "new contents"); });
        mode_t before = ::umask(um);
        HTTPResponse r = HTTPStream::downloadToFile(srv.url("/f"), path, nullptr);
        ::umask(before);
        srv.join();
        REQUIRE(r.status == 200);
        struct stat st;
        REQUIRE(::stat(path.c_str(), &st) == 0);
        REQUIRE((st.st_mode & 07777) == 0664);
        ::unlink(path.c_str());
    }
}

TEST_CASE("T-4 — a response that is read and dropped still counts against the cap", "[http][audit]") {
    // A redirect has a body too. The stream path drops it — and used to drop it without
    // counting, so a redirect with an endless body was read for ever, past the cap.
    std::string target;
    Server srv(1, [&](const Request&, int) {
        return response(302, std::string(200 * 1024, 'x'), "Location: " + target + "\r\n");
    });
    target = srv.url("/landing");
    auto o = HTTPOptions::create(); o->setMaxResponseBytes(1024); o->setTimeoutMs(5000);
    auto sink = std::make_shared<BodySink>();
    try { HTTPStream::streamRequest("GET", srv.url("/start"), "", {}, o, sink); FAIL("expected a throw"); }
    catch (const NetworkException& e) { REQUIRE(std::string(e.what()).find("maxResponseBytes") != std::string::npos); }
    srv.join();
    REQUIRE(sink->body.empty());
    REQUIRE_FALSE(sink->done);
}

TEST_CASE("T-5 — HTTPStream.stream reports a refused connection as a ConnectionException", "[http][audit]") {
    auto h = std::make_shared<CollectingHandler>();
    REQUIRE_THROWS_AS(HTTPStream::stream("http://127.0.0.1:1/", "{}", {}, h), ConnectionException);
}

// ═══ Fourth review: U-1, U-2 ══════════════════════════════════════

TEST_CASE("U-1 — a nil handler or sink is refused with an exception, not a crash", "[http][audit]") {
    // No server: the check comes before any request is made.
    REQUIRE_THROWS_AS(HTTPStream::stream("http://127.0.0.1:1/", "{}", {}, nullptr), NetworkException);
    REQUIRE_THROWS_AS(HTTPStream::streamRequest("GET", "http://127.0.0.1:1/", "", {}, nullptr, nullptr), NetworkException);
    try { HTTPStream::streamRequest("GET", "http://127.0.0.1:1/", "", {}, nullptr, nullptr); FAIL("expected a throw"); }
    catch (const NetworkException& e) { REQUIRE(std::string(e.what()).find("sink is nil") != std::string::npos); }
}

TEST_CASE("U-2 — whitespace around a header value is not part of it", "[http][audit]") {
    Server srv(1, [](const Request&, int) {
        return response(200, "", "X-Tab:\tvalue\r\nX-Trail: value \t \r\nX-Both: \t two words\t \r\nX-Empty:   \r\n");
    });
    HTTPResponse r = HTTP::get(srv.url("/"));
    srv.join();
    REQUIRE(r.header("X-Tab") == "value");
    REQUIRE(r.header("X-Trail") == "value");
    REQUIRE(r.header("x-both") == "two words");          // inner whitespace is the value's own
    REQUIRE(r.header("X-Empty") == "");
}

TEST_CASE("U-2 — a redirect whose Location follows a tab is followed", "[http][audit]") {
    Server srv(2, [](const Request&, int i) {
        return i == 0 ? response(302, "", "Location:\t/landing  \r\n") : response(200, "landed");
    });
    HTTPResponse r = HTTP::get(srv.url("/start"));
    srv.join();
    REQUIRE(r.status == 200);
    REQUIRE(r.body == "landed");
    REQUIRE(srv.requests().size() == 2);
    REQUIRE(srv.requests()[1].path == "/landing");
}
