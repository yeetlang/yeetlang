// test_http.cpp — C++ unit tests for the HTTP module (yeet_net_http.h/.cpp)
//
// Covers the HTTP client behind Yeet's `import HTTP`:
//   • HTTPResponse construction logic (status/body/ok, the 2xx ok boundary) and
//     case-insensitive header() lookup — pure, no network.
//   • SSEParser::extract_content — the streaming delta parser; pure string logic.
//   • Error paths (refused connection, malformed URL) — throw NetworkException.
//   • A loopback round-trip against a one-shot in-process HTTP server, exercising
//     the real libcurl path for GET/POST/headers/method/status.
//
// The loopback server binds 127.0.0.1 on an ephemeral port and serves exactly one
// request per test, capturing what it received so the test can assert both
// directions. It is joined after the (blocking) client call, so the captured data
// is fully written and visible before assertion. Requires libcurl.

#include <catch2/catch_all.hpp>
#include "yeet_net_http.h"

#include <thread>
#include <string>
#include <vector>
#include <cstring>
#include <fstream>
#include <cstdio>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Net::HTTP;

// ── HTTPResponse construction / ok boundary ───────────────────────────────────

TEST_CASE("HTTPResponse — fields and getters reflect the constructor", "[http]") {
    HTTPResponse r(200, "the-body", {});
    REQUIRE(r.status == 200);
    REQUIRE(r.body == "the-body");
    REQUIRE(r.get_status() == 200);
    REQUIRE(r.get_body() == "the-body");
    REQUIRE(r.get_ok() == true);
}

TEST_CASE("HTTPResponse — ok is true only for 2xx", "[http]") {
    REQUIRE(HTTPResponse(199, "", {}).ok == false);
    REQUIRE(HTTPResponse(200, "", {}).ok == true);
    REQUIRE(HTTPResponse(201, "", {}).ok == true);
    REQUIRE(HTTPResponse(299, "", {}).ok == true);
    REQUIRE(HTTPResponse(300, "", {}).ok == false);
    REQUIRE(HTTPResponse(404, "", {}).ok == false);
    REQUIRE(HTTPResponse(500, "", {}).ok == false);
}

TEST_CASE("HTTPResponse — header lookup is case-insensitive and value-trimmed", "[http]") {
    HTTPResponse r(200, "", {"Content-Type: text/html", "X-Custom:   spaced-value"});
    REQUIRE(r.header("Content-Type") == "text/html");
    REQUIRE(r.header("content-type") == "text/html");   // case-insensitive
    REQUIRE(r.header("X-Custom")     == "spaced-value"); // leading spaces trimmed
    REQUIRE(r.header("missing")      == "");             // absent -> empty
}

TEST_CASE("HTTPResponse — get_headers returns the raw header lines in order", "[http]") {
    HTTPResponse r(200, "", {"Content-Type: text/html", "X-Custom: v", "X-Custom: w"});
    auto hs = r.get_headers();
    REQUIRE(hs.size() == 3);
    REQUIRE(hs[0] == "Content-Type: text/html");
    REQUIRE(hs[1] == "X-Custom: v");
    REQUIRE(hs[2] == "X-Custom: w");   // duplicates preserved, not collapsed
    REQUIRE(HTTPResponse(200, "", {}).get_headers().empty());
}

// ── SSEParser::extract_content (pure) ─────────────────────────────────────────

TEST_CASE("SSEParser::extract_content — pulls the content delta", "[http]") {
    REQUIRE(SSEParser::extract_content(R"({"content":"hello"})") == "hello");
    REQUIRE(SSEParser::extract_content(R"(data: {"role":"x","content":"world"})") == "world");
}

TEST_CASE("SSEParser::extract_content — handles escape sequences", "[http]") {
    REQUIRE(SSEParser::extract_content(R"({"content":"a\nb"})")     == "a\nb");
    REQUIRE(SSEParser::extract_content(R"({"content":"say \"hi\""})") == "say \"hi\"");
    REQUIRE(SSEParser::extract_content(R"({"content":"c:\\tmp"})")   == "c:\\tmp");
}

TEST_CASE("SSEParser::extract_content — no content field or empty yields empty", "[http]") {
    REQUIRE(SSEParser::extract_content("data: keep-alive") == "");
    REQUIRE(SSEParser::extract_content(R"({"content":""})") == "");
}

// ── error paths (no server) ───────────────────────────────────────────────────

TEST_CASE("HTTP — a refused connection throws NetworkException", "[http]") {
    // 127.0.0.1:1 — nothing listens on port 1
    REQUIRE_THROWS_AS(HTTP::get("http://127.0.0.1:1/"), NetworkException);
}

TEST_CASE("HTTP — a malformed URL throws NetworkException", "[http]") {
    REQUIRE_THROWS_AS(HTTP::get("not-a-valid-url"), NetworkException);
}

// ── loopback one-shot HTTP server ─────────────────────────────────────────────

namespace {

struct ServerCapture {
    std::string method;
    std::string path;
    std::string body;
    bool sawCustomHeader = false;
};

// Bind 127.0.0.1:<ephemeral>, listen, and serve exactly one request on a thread.
// Returns the chosen port; `th` receives the joinable server thread.
int start_oneshot(int status, const std::string& reason,
                  const std::string& respBody, ServerCapture* cap, std::thread& th) {
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
    addr.sin_port = 0;  // ephemeral
    REQUIRE(::bind(lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
    REQUIRE(::listen(lfd, 1) == 0);

    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(lfd, (sockaddr*)&addr, &alen) == 0);
    int port = ntohs(addr.sin_port);

    th = std::thread([lfd, status, reason, respBody, cap]() {
        int cfd = ::accept(lfd, nullptr, nullptr);
        if (cfd < 0) { ::close(lfd); return; }

        // bound the read so a misbehaving peer can't hang the thread
        timeval tv{2, 0};
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        std::string req;
        char buf[2048];
        size_t header_end = std::string::npos;
        long content_length = 0;
        // read until headers complete, then until the body is fully received
        while (true) {
            ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, n);
            if (header_end == std::string::npos) {
                header_end = req.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    // parse request line
                    size_t sp1 = req.find(' ');
                    size_t sp2 = req.find(' ', sp1 + 1);
                    if (sp1 != std::string::npos && sp2 != std::string::npos) {
                        cap->method = req.substr(0, sp1);
                        cap->path   = req.substr(sp1 + 1, sp2 - sp1 - 1);
                    }
                    // case-insensitive scan for content-length and the custom header
                    std::string lower = req.substr(0, header_end);
                    std::string ll = lower;
                    for (auto& c : ll) c = (char)::tolower(c);
                    auto clp = ll.find("content-length:");
                    if (clp != std::string::npos)
                        content_length = std::stol(lower.substr(clp + 15));
                    if (ll.find("x-test-header:") != std::string::npos)
                        cap->sawCustomHeader = true;
                }
            }
            if (header_end != std::string::npos) {
                size_t have_body = req.size() - (header_end + 4);
                if ((long)have_body >= content_length) break;
            }
        }
        if (header_end != std::string::npos && content_length > 0)
            cap->body = req.substr(header_end + 4, content_length);

        std::string resp = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n"
                         + "Content-Length: " + std::to_string(respBody.size()) + "\r\n"
                         + "X-Server: yeet-test\r\n"
                         + "Connection: close\r\n\r\n"
                         + respBody;
        // send-all: a single send() can short-write a large body on loopback.
        size_t sent = 0;
        while (sent < resp.size()) {
            ssize_t w = ::send(cfd, resp.data() + sent, resp.size() - sent, 0);
            if (w <= 0) break;
            sent += (size_t)w;
        }
        ::close(cfd);
        ::close(lfd);
    });

    return port;
}

std::string url_for(int port) {
    return "http://127.0.0.1:" + std::to_string(port) + "/";
}

// Accept one connection and hold it open without replying, so the client's own
// timeout is the only way out. Used to prove request timeouts fire.
int start_blackhole(std::thread& th) {
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
    addr.sin_port = 0;
    REQUIRE(::bind(lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
    REQUIRE(::listen(lfd, 1) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(lfd, (sockaddr*)&addr, &alen) == 0);
    int port = ntohs(addr.sin_port);

    th = std::thread([lfd]() {
        // Bounded wait for a client: a pre-cancelled async request may abort
        // before it ever connects, so accept() must not block forever (that would
        // hang join()). If a client arrives, hold the connection open past the
        // slowest client action under test — a synchronous cooperative cancel only
        // fires on curl's progress cadence (~1s on an idle socket), so a shorter
        // hold would let the close race ahead of the cancel. We can't wait on the
        // client to close: the async path keeps the aborted connection in
        // curl_multi's keep-alive cache, so no FIN ever arrives.
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(lfd, &rf);
        timeval sel{3, 0};
        int cfd = -1;
        if (::select(lfd + 1, &rf, nullptr, nullptr, &sel) > 0) {
            cfd = ::accept(lfd, nullptr, nullptr);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        }
        if (cfd >= 0) ::close(cfd);
        ::close(lfd);
    });
    return port;
}

// Serve a scripted sequence of responses on sequential connections: the i-th
// connection is answered with statuses[i]. Exactly statuses.size() connections
// are accepted, each guarded by a 5s select so a short client cannot hang the
// join. Proves retry/backoff — a run of 503s followed by a 200.
int start_sequence(const std::vector<int>& statuses, const std::string& body, std::thread& th) {
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
    addr.sin_port = 0;
    REQUIRE(::bind(lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
    REQUIRE(::listen(lfd, (int)statuses.size() + 1) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(lfd, (sockaddr*)&addr, &alen) == 0);
    int port = ntohs(addr.sin_port);

    th = std::thread([lfd, statuses, body]() {
        for (size_t i = 0; i < statuses.size(); ++i) {
            fd_set rf;
            FD_ZERO(&rf);
            FD_SET(lfd, &rf);
            timeval tv{5, 0};
            if (::select(lfd + 1, &rf, nullptr, nullptr, &tv) <= 0) break;  // no client in time
            int cfd = ::accept(lfd, nullptr, nullptr);
            if (cfd < 0) break;
            timeval rtv{2, 0};
            ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
            char buf[1024];
            std::string req;
            while (req.find("\r\n\r\n") == std::string::npos) {
                ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                req.append(buf, n);
            }
            std::string resp = "HTTP/1.1 " + std::to_string(statuses[i]) + " S\r\n"
                             + "Content-Length: " + std::to_string(body.size()) + "\r\n"
                             + "Connection: close\r\n\r\n" + body;
            ::send(cfd, resp.data(), resp.size(), 0);
            ::close(cfd);
        }
        ::close(lfd);
    });
    return port;
}

// Counts for the keep-alive test; written by the server thread, read after join.
struct KAStats { int accepts = 0; int requests = 0; };

// Serve HTTP/1.1 keep-alive: accept connections (bounded by a select timeout so
// the thread self-terminates), and on each connection serve requests in a loop
// with no "Connection: close", so a client that reuses the socket is answered on
// the same connection. Counts accepts vs requests to prove connection reuse.
int start_keepalive(KAStats* st, std::thread& th) {
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
    addr.sin_port = 0;
    REQUIRE(::bind(lfd, (sockaddr*)&addr, sizeof(addr)) == 0);
    REQUIRE(::listen(lfd, 4) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(lfd, (sockaddr*)&addr, &alen) == 0);
    int port = ntohs(addr.sin_port);

    th = std::thread([lfd, st]() {
        for (;;) {
            fd_set rf; FD_ZERO(&rf); FD_SET(lfd, &rf);
            timeval sel{2, 0};
            if (::select(lfd + 1, &rf, nullptr, nullptr, &sel) <= 0) break;   // no new client -> done
            int c = ::accept(lfd, nullptr, nullptr);
            if (c < 0) break;
            st->accepts++;
            timeval rtv{1, 0};
            ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
            std::string buf;
            bool open = true;
            while (open) {
                size_t hdrEnd;
                while ((hdrEnd = buf.find("\r\n\r\n")) == std::string::npos) {
                    char b[1024];
                    ssize_t n = ::recv(c, b, sizeof(b), 0);
                    if (n <= 0) { open = false; break; }   // peer idle/closed
                    buf.append(b, (size_t)n);
                }
                if (!open) break;
                buf.erase(0, hdrEnd + 4);                  // consume one request
                st->requests++;
                std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nX-Server: yeet-test\r\n\r\nhi";
                ::send(c, resp.data(), resp.size(), 0);    // no Connection: close -> keep-alive
            }
            ::close(c);
        }
        ::close(lfd);
    });
    return port;
}

} // namespace

TEST_CASE("HTTP::get — round-trips status and body from a real server", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "RESPONSE_BODY", &cap, srv);

    HTTPResponse r = HTTP::get(url_for(port));
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.ok == true);
    REQUIRE(r.body == "RESPONSE_BODY");
    REQUIRE(cap.method == "GET");
}

TEST_CASE("HTTP::get — response headers are captured and queryable end to end", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "RESPONSE_BODY", &cap, srv);

    HTTPResponse r = HTTP::get(url_for(port));
    srv.join();

    // The loopback server sends "X-Server: yeet-test" — it must survive libcurl's
    // header callback into both the raw list and the case-insensitive lookup.
    REQUIRE_FALSE(r.get_headers().empty());
    REQUIRE(r.header("X-Server") == "yeet-test");
    REQUIRE(r.header("x-server") == "yeet-test");   // case-insensitive end to end
    REQUIRE(r.header("Content-Length") == std::to_string(std::string("RESPONSE_BODY").size()));
}

TEST_CASE("HTTP::get — a 404 response has ok == false", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(404, "Not Found", "missing", &cap, srv);

    HTTPResponse r = HTTP::get(url_for(port));
    srv.join();

    REQUIRE(r.status == 404);
    REQUIRE(r.ok == false);
    REQUIRE(r.body == "missing");
}

TEST_CASE("HTTP::post — sends the request body to the server", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "ack", &cap, srv);

    HTTPResponse r = HTTP::post(url_for(port), "name=rex&age=5");
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.body == "ack");
    REQUIRE(cap.method == "POST");
    REQUIRE(cap.body == "name=rex&age=5");
}

TEST_CASE("HTTP::get with headers — custom request headers are sent", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "ok", &cap, srv);

    HTTPResponse r = HTTP::get(url_for(port), {"X-Test-Header: present"});
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(cap.sawCustomHeader == true);
}

TEST_CASE("HTTP::del — the DELETE method reaches the server", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "deleted", &cap, srv);

    HTTPResponse r = HTTP::del(url_for(port));
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(cap.method == "DELETE");
}

TEST_CASE("HTTP::put — the PUT method and body reach the server", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "updated", &cap, srv);

    HTTPResponse r = HTTP::put(url_for(port), "field=value");
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(cap.method == "PUT");
    REQUIRE(cap.body == "field=value");
}

// ── HTTPOptions: timeouts, size caps, typed errors, retries ───────────────────

TEST_CASE("HTTP::getWithOptions — round-trips with a custom options object", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "OPTS_BODY", &cap, srv);

    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(5000);
    opts->setVerifyPeer(false);   // plain HTTP here, but exercises the knob end to end

    HTTPResponse r = HTTP::getWithOptions(url_for(port), opts);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.body == "OPTS_BODY");
    REQUIRE(cap.method == "GET");
}

TEST_CASE("HTTP::requestWithOptions — carries an arbitrary method to the server", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "", &cap, srv);

    auto opts = HTTPOptions::create();
    std::vector<std::string> noHeaders;
    HTTPResponse r = HTTP::requestWithOptions("OPTIONS", url_for(port), "", noHeaders, opts);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(cap.method == "OPTIONS");   // the five named verbs are no longer the only ones
}

TEST_CASE("HTTP options — maxResponseBytes rejects an oversized body", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "0123456789", &cap, srv);   // 10-byte body

    auto opts = HTTPOptions::create();
    opts->setMaxResponseBytes(4);
    REQUIRE_THROWS_AS(HTTP::getWithOptions(url_for(port), opts), NetworkException);
    srv.join();
}

TEST_CASE("HTTP options — maxResponseBytes allows a body within the cap", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "0123456789", &cap, srv);

    auto opts = HTTPOptions::create();
    opts->setMaxResponseBytes(64);
    HTTPResponse r = HTTP::getWithOptions(url_for(port), opts);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.body == "0123456789");
}

TEST_CASE("HTTP — a refused connection is a ConnectionException and a NetworkException", "[http]") {
    // 127.0.0.1:1 — nothing listens on port 1.
    REQUIRE_THROWS_AS(HTTP::get("http://127.0.0.1:1/"), ConnectionException);
    REQUIRE_THROWS_AS(HTTP::get("http://127.0.0.1:1/"), NetworkException);   // base still catches it
}

TEST_CASE("HTTP — a request that outlives its timeout throws TimeoutException", "[http]") {
    std::thread srv;
    int port = start_blackhole(srv);

    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(300);
    REQUIRE_THROWS_AS(HTTP::getWithOptions(url_for(port), opts), TimeoutException);
    srv.join();
}

TEST_CASE("HTTP options — retries recover from transient 503s", "[http]") {
    std::thread srv;
    int port = start_sequence({503, 503, 200}, "DONE", srv);   // fail twice, then succeed

    auto opts = HTTPOptions::create();
    opts->setRetries(2);
    opts->setRetryBackoffMs(1);   // keep the test fast
    HTTPResponse r = HTTP::getWithOptions(url_for(port), opts);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.body == "DONE");
}

TEST_CASE("HTTP options — with no retries the first 503 is returned as-is", "[http]") {
    std::thread srv;
    int port = start_sequence({503}, "NOPE", srv);

    auto opts = HTTPOptions::create();
    opts->setRetries(0);
    HTTPResponse r = HTTP::getWithOptions(url_for(port), opts);
    srv.join();

    REQUIRE(r.status == 503);
    REQUIRE(r.ok == false);
}

// ── CancelToken: cooperative cancellation and progress ────────────────────────

TEST_CASE("CancelToken — cancel aborts an in-flight request with CancelledException", "[http]") {
    std::thread srv;
    int port = start_blackhole(srv);   // accepts, then never replies

    auto token = CancelToken::create();
    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(5000);          // long, so a timeout can't be mistaken for the cancel
    opts->setCancelToken(token);

    std::thread canceller([token]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        token->cancel();
    });

    // CancelledException (not TimeoutException) proves the abort came from cancel.
    REQUIRE_THROWS_AS(HTTP::getWithOptions(url_for(port), opts), CancelledException);
    REQUIRE(token->get_cancelled() == true);

    canceller.join();
    srv.join();
}

TEST_CASE("CancelToken — a CancelledException is still a NetworkException", "[http]") {
    std::thread srv;
    int port = start_blackhole(srv);

    auto token = CancelToken::create();
    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(5000);
    opts->setCancelToken(token);
    std::thread canceller([token]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        token->cancel();
    });

    REQUIRE_THROWS_AS(HTTP::getWithOptions(url_for(port), opts), NetworkException);

    canceller.join();
    srv.join();
}

TEST_CASE("CancelToken — reports transfer progress on a download", "[http]") {
    std::string big(200000, 'x');   // large enough that the progress hook fires
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", big, &cap, srv);

    auto token = CancelToken::create();
    auto opts = HTTPOptions::create();
    opts->setCancelToken(token);
    std::string path = "/tmp/yeet_http_prog_" + std::to_string(::getpid()) + ".bin";
    HTTPResponse r = HTTPStream::downloadToFile(url_for(port), path, opts);
    srv.join();
    std::remove(path.c_str());

    REQUIRE(r.status == 200);
    REQUIRE(token->get_totalBytes() == (int64_t)big.size());   // from Content-Length
    REQUIRE(token->get_downloadedBytes() > 0);
    REQUIRE(token->get_downloadedBytes() <= (int64_t)big.size());
}

// ── Generic streaming (StreamSink) and stream-to-file download ────────────────

namespace {
// A StreamSink that records everything it is told, for assertions.
struct RecordingSink : StreamSink {
    int64_t status = -1;
    std::vector<std::string> headers;
    std::string body;
    bool done = false;
    void onStatus(int64_t s) override { status = s; }
    void onHeader(const std::string& h) override { headers.push_back(h); }
    void onChunk(const std::string& c) override { body += c; }
    void onDone() override { done = true; }
};

bool headers_contain(const std::vector<std::string>& hs, const std::string& needle) {
    for (const auto& h : hs) if (h.find(needle) != std::string::npos) return true;
    return false;
}
} // namespace

TEST_CASE("HTTPStream::streamRequest — surfaces status, headers and raw body (GET)", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "STREAMED-BODY", &cap, srv);

    auto sink = std::make_shared<RecordingSink>();
    HTTPStream::streamRequest("GET", url_for(port), "", {}, nullptr, sink);
    srv.join();

    REQUIRE(cap.method == "GET");               // streaming is no longer POST-only
    REQUIRE(sink->status == 200);               // status is surfaced (was invisible before)
    REQUIRE(sink->body == "STREAMED-BODY");     // raw body, not SSE-content-extracted
    REQUIRE(sink->done == true);
    REQUIRE(headers_contain(sink->headers, "X-Server: yeet-test"));
}

TEST_CASE("HTTPStream::streamRequest — an HTTP error status is reported, not swallowed", "[http]") {
    // The whole point of #5: a 500 on a stream used to come back as an empty,
    // statusless stream. Now onStatus sees the 500 and the error body still flows.
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(500, "Server Error", "ERR-DETExplained", &cap, srv);

    auto sink = std::make_shared<RecordingSink>();
    HTTPStream::streamRequest("GET", url_for(port), "", {}, nullptr, sink);   // does NOT throw on 500
    srv.join();

    REQUIRE(sink->status == 500);
    REQUIRE(sink->body == "ERR-DETExplained");
    REQUIRE(sink->done == true);
}

TEST_CASE("HTTPStream::streamRequest — honours maxResponseBytes", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "0123456789", &cap, srv);

    auto opts = HTTPOptions::create();
    opts->setMaxResponseBytes(4);
    auto sink = std::make_shared<RecordingSink>();
    REQUIRE_THROWS_AS(HTTPStream::streamRequest("GET", url_for(port), "", {}, opts, sink), NetworkException);
    srv.join();
}

TEST_CASE("HTTPStream::downloadToFile — writes the body to disk, preserving bytes", "[http]") {
    // Embedded NUL proves the binary path: a String-based buffer would truncate.
    std::string payload = std::string("AB\x00\x01\x02", 5) + "tail";
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", payload, &cap, srv);

    std::string path = "/tmp/yeet_http_dl_" + std::to_string(::getpid()) + ".bin";
    HTTPResponse r = HTTPStream::downloadToFile(url_for(port), path, nullptr);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(r.body.empty());   // body is on disk, never buffered in memory

    std::ifstream in(path, std::ios::binary);
    std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::remove(path.c_str());
    REQUIRE(got.size() == payload.size());
    REQUIRE(got == payload);
}

TEST_CASE("HTTPStream::downloadToFile — honours maxResponseBytes", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "0123456789", &cap, srv);

    auto opts = HTTPOptions::create();
    opts->setMaxResponseBytes(4);
    std::string path = "/tmp/yeet_http_dl_cap_" + std::to_string(::getpid()) + ".bin";
    REQUIRE_THROWS_AS(HTTPStream::downloadToFile(url_for(port), path, opts), NetworkException);
    srv.join();
    std::remove(path.c_str());
}

// ── URL / query / form helpers (pure) ─────────────────────────────────────────

TEST_CASE("URL::encode — percent-encodes reserved chars, keeps unreserved", "[http]") {
    REQUIRE(URL::encode("a b&c=d") == "a%20b%26c%3Dd");
    REQUIRE(URL::encode("AZaz09-_.~") == "AZaz09-_.~");   // unreserved pass through
    REQUIRE(URL::encode("/?#") == "%2F%3F%23");
}

TEST_CASE("URL::decode — reverses encoding and accepts '+' as space", "[http]") {
    REQUIRE(URL::decode("a%20b%26c%3Dd") == "a b&c=d");
    REQUIRE(URL::decode("a+b") == "a b");
    REQUIRE(URL::decode("%41%42") == "AB");
    std::string tricky = "hello world/?#&= stuff";
    REQUIRE(URL::decode(URL::encode(tricky)) == tricky);   // round-trip
}

TEST_CASE("URL::query — builds an encoded query string from parallel arrays", "[http]") {
    REQUIRE(URL::query({"q", "n"}, {"a b", "x&y"}) == "q=a%20b&n=x%26y");
    REQUIRE(URL::query({}, {}) == "");
    REQUIRE(URL::query({"a", "b"}, {"1"}) == "a=1");   // shorter length wins, no dangling key
}

TEST_CASE("URL::withQuery — appends with the right separator", "[http]") {
    REQUIRE(URL::withQuery("http://h/p", {"a"}, {"1"}) == "http://h/p?a=1");
    REQUIRE(URL::withQuery("http://h/p?x=0", {"a"}, {"1"}) == "http://h/p?x=0&a=1");
    REQUIRE(URL::withQuery("http://h/p", {}, {}) == "http://h/p");   // nothing to add -> unchanged
}

TEST_CASE("URL::formBody — same k=v& shape as a query string", "[http]") {
    REQUIRE(URL::formBody({"user", "pw"}, {"a@b", "p q"}) == "user=a%40b&pw=p%20q");
}

// ── Binary request bodies (Bytes) ─────────────────────────────────────────────

TEST_CASE("HTTP::postBytes — uploads a binary body intact (embedded NUL)", "[http]") {
    std::string payload = std::string("\x00\x01\x02\xFF", 4) + "end";
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "", &cap, srv);

    HTTPResponse r = HTTP::postBytes(url_for(port), Bytes(payload));
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(cap.method == "POST");
    REQUIRE(cap.body.size() == payload.size());
    REQUIRE(cap.body == payload);   // byte-exact, NUL and 0xFF preserved
}

TEST_CASE("HTTP::requestBytesWithOptions — sends a binary body with any method", "[http]") {
    std::string payload = std::string("\x00img\x00", 5);
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "", &cap, srv);

    auto opts = HTTPOptions::create();
    HTTPResponse r = HTTP::requestBytesWithOptions("PUT", url_for(port), Bytes(payload), {}, opts);
    srv.join();

    REQUIRE(r.status == 200);
    REQUIRE(cap.method == "PUT");
    REQUIRE(cap.body == payload);
}

// ── Async core (curl_multi on the shared EventLoop) ───────────────────────────

TEST_CASE("AsyncHTTP::get — completes with status and body, non-blocking", "[http]") {
    ServerCapture cap;
    std::thread srv;
    int port = start_oneshot(200, "OK", "ASYNC-BODY", &cap, srv);

    auto req = AsyncHTTP::get(url_for(port));
    REQUIRE(req->get_done() == false);   // returns immediately — nothing ran yet

    AsyncHTTP::runUntilDone(req);         // pump the shared loop until it finishes
    srv.join();

    REQUIRE(req->get_done() == true);
    REQUIRE(req->get_failed() == false);
    REQUIRE(req->get_status() == 200);
    REQUIRE(req->get_body() == "ASYNC-BODY");
    REQUIRE(req->response().header("X-Server") == "yeet-test");   // headers captured too
}

TEST_CASE("AsyncHTTP — two requests run concurrently on one loop", "[http]") {
    ServerCapture c1, c2;
    std::thread s1, s2;
    int p1 = start_oneshot(200, "OK", "ONE", &c1, s1);
    int p2 = start_oneshot(201, "Created", "TWO", &c2, s2);

    auto r1 = AsyncHTTP::get(url_for(p1));
    auto r2 = AsyncHTTP::get(url_for(p2));

    // one loop services both, interleaved — neither blocks the other
    for (int i = 0; i < 200 && (!r1->get_done() || !r2->get_done()); ++i) AsyncHTTP::poll(50);
    s1.join();
    s2.join();

    REQUIRE(r1->get_done());
    REQUIRE(r2->get_done());
    REQUIRE(r1->get_status() == 200);
    REQUIRE(r1->get_body() == "ONE");
    REQUIRE(r2->get_status() == 201);
    REQUIRE(r2->get_body() == "TWO");
}

TEST_CASE("AsyncHTTP — a token-cancelled request fails with a cancel error", "[http]") {
    std::thread srv;
    int port = start_blackhole(srv);   // accepts, never replies

    auto token = CancelToken::create();
    auto opts = HTTPOptions::create();
    opts->setTimeoutMs(5000);          // backstop so a stuck transfer can't hang the test
    opts->setCancelToken(token);

    auto req = AsyncHTTP::request("GET", url_for(port), "", {}, opts);
    token->cancel();                   // cancel before pumping: the first progress tick aborts it

    for (int i = 0; i < 200 && !req->get_done(); ++i) AsyncHTTP::poll(50);
    srv.join();

    REQUIRE(req->get_done() == true);
    REQUIRE(req->get_failed() == true);
    REQUIRE(req->get_error() == "request cancelled");
}

TEST_CASE("AsyncHTTP — sequential requests reuse one keep-alive connection (#9)", "[http]") {
    KAStats st;
    std::thread srv;
    int port = start_keepalive(&st, srv);

    auto r1 = AsyncHTTP::get(url_for(port));
    AsyncHTTP::runUntilDone(r1);
    auto r2 = AsyncHTTP::get(url_for(port));   // same host:port, right after
    AsyncHTTP::runUntilDone(r2);
    srv.join();

    REQUIRE(r1->get_status() == 200);
    REQUIRE(r2->get_status() == 200);
    REQUIRE(r1->get_body() == "hi");
    REQUIRE(r2->get_body() == "hi");
    REQUIRE(st.requests == 2);     // two requests served…
    REQUIRE(st.accepts == 1);      // …on a single connection — curl_multi reused it
}

// ── SSEParser::extract_content — JSON escapes and spacing ─────────────────────

TEST_CASE("SSEParser::extract_content — decodes \\uXXXX to UTF-8", "[http]") {
    REQUIRE(SSEParser::extract_content(R"({"content":"Done — ok"})") == "Done \xE2\x80\x94 ok");
    REQUIRE(SSEParser::extract_content(R"({"content":"é"})") == "\xC3\xA9");
    REQUIRE(SSEParser::extract_content(R"({"content":"A"})") == "A");
}

TEST_CASE("SSEParser::extract_content — decodes surrogate pairs", "[http]") {
    // U+1F600 GRINNING FACE
    REQUIRE(SSEParser::extract_content(R"({"content":"😀"})") == "\xF0\x9F\x98\x80");
    // unpaired surrogate -> U+FFFD
    REQUIRE(SSEParser::extract_content(R"({"content":"\ud83dx"})") == "\xEF\xBF\xBDx");
}

TEST_CASE("SSEParser::extract_content — decodes \\/ \\b \\f", "[http]") {
    REQUIRE(SSEParser::extract_content(R"({"content":"a\/b"})") == "a/b");
    REQUIRE(SSEParser::extract_content(R"({"content":"\b\f"})") == "\b\f");
}

TEST_CASE("SSEParser::extract_content — tolerates whitespace around the colon", "[http]") {
    REQUIRE(SSEParser::extract_content(R"({"content": "spaced"})") == "spaced");
    REQUIRE(SSEParser::extract_content(R"({"content" :  "more"})") == "more");
}

TEST_CASE("SSEParser::extract_content — skips non-key and non-string matches", "[http]") {
    REQUIRE(SSEParser::extract_content(R"({"role":"content","content":"real"})") == "real");
    REQUIRE(SSEParser::extract_content(R"({"content":null,"delta":{"content":"x"}})") == "x");
    REQUIRE(SSEParser::extract_content(
        R"(data: {"choices":[{"delta":{"content":"Done — ok"}}]})") == "Done \xE2\x80\x94 ok");
}
