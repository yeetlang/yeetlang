// yeet_net_http.h — Yeet Standard Library: Yeet.Net.HTTP
// Yeet usage: import Yeet.Net.HTTP: <names>;
// Part of the Yeet stdlib: module Yeet.Net.HTTP. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
// The async core (AsyncHTTP) runs on the shared EventLoop, so the module depends
// on it (manifest build.deps). Exposing the header here — as yeet_net_sockets.h
// does — means a program importing HTTP has the EventLoop declared, which the
// transpiler's generated main() needs when it drains the loop for async work.
#include "yeet_foundation_eventloop.h"

#include <atomic>
#include <exception>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h and
// yeet_foundation_eventloop.h are themselves converted to marks and #undef YEET_API at their
// end, so defining ours earlier would let that #undef remove it. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`).
// The five factories (CancelToken create, HTTPOptions create, AsyncHTTP get:/post:body:/
// request:…) construct their result and never return null, so they are NonNull<T>.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Net::HTTP {

// ---- Module: Network ----

class NetworkException : public ::Yeet::Core::Exception {
public:
/// The URL the request was for, exactly as given (the message shows it without its
/// credentials and query); empty when the error is not about a URL (a bad method).
YEET_PROP ::std::string url;
/// The HTTP status the server answered with, when an error answer is the failure (a 401 or
/// a 500 to [HTTP stream:…]); 0 when the request got no HTTP answer (a timeout, a refusal).
YEET_PROP int64_t status;
/// Creates a network exception for the given URL, carrying the given message and HTTP status.
YEET_API_AS("initWithUrl:message:status:") NetworkException(const ::std::string& url, const ::std::string& msg, int64_t status = 0)
    : ::Yeet::Core::Exception(msg + (status ? " (HTTP " + ::std::to_string(status) + ")" : "") + ": " + redactedUrl(url)),
      url(url), status(status) {}

// The URL as it may appear in a message: without the `user:password@` part and without
// the query string, both of which routinely carry secrets (a password, `?api_key=…`) and
// both of which end up wherever exception text goes — logs, error reports, a UI. The
// `url` field keeps the exact URL for code that needs it.
static ::std::string redactedUrl(const ::std::string& url) {
    ::std::string out = url;
    ::std::size_t scheme = out.find("://");
    ::std::size_t start = (scheme == ::std::string::npos) ? 0 : scheme + 3;
    // The authority ends at the first of / ? #. A password holding one of those,
    // unescaped, breaks the URL — which is exactly when it is reported — and what then
    // looks like the authority is "user:pa", with the rest of the password and the real
    // host after it (third, T-2: "http://alice:pa/ss@host/x" was shown
    // whole). So: if the apparent authority has a ':' that is not followed by a port
    // number, and an '@' comes later, everything up to the LAST '@' is credentials.
    ::std::size_t authEnd = out.find_first_of("/?#", start);
    ::std::size_t authLen = (authEnd == ::std::string::npos ? out.size() : authEnd) - start;
    ::std::string auth = out.substr(start, authLen);
    ::std::size_t at = auth.rfind('@');
    if (at != ::std::string::npos) {
        out.erase(start, at + 1);
    } else if (authEnd != ::std::string::npos && !auth.empty() && auth[0] != '[') {
        ::std::size_t colon = auth.find(':');
        bool portLike = (colon != ::std::string::npos);
        if (portLike) for (::std::size_t i = colon + 1; i < auth.size(); ++i) if (auth[i] < '0' || auth[i] > '9') portLike = false;
        ::std::size_t lastAt = out.rfind('@');
        if (colon != ::std::string::npos && !portLike && lastAt != ::std::string::npos && lastAt > authEnd)
            out.erase(start, lastAt + 1 - start);
    }
    ::std::size_t cut = out.find_first_of("?#", start);
    bool hadQuery = (cut != ::std::string::npos && out[cut] == '?');
    if (cut != ::std::string::npos) out.erase(cut);
    if (hadQuery) out += "?…";
    return out;
}
};

// Typed NetworkException subclasses so callers can branch on the failure mode
// (e.g. "was this a timeout or a refusal?") rather than string-matching one
// message. Each derives from NetworkException, so existing
// `catch:(NetworkException)` handlers keep catching every one of them.
class TimeoutException : public NetworkException {
public:
    /// Creates a request-timeout exception for the given URL, carrying the given message and HTTP status.
    YEET_API_AS("initWithUrl:message:status:") TimeoutException(const ::std::string& url, const ::std::string& msg, int64_t status = 0)
        : NetworkException(url, msg, status) {}
};
class ConnectionException : public NetworkException {   // connection refused / reset
public:
    /// Creates a connection-failure exception (refused or reset) for the given URL, with the given message and HTTP status.
    YEET_API_AS("initWithUrl:message:status:") ConnectionException(const ::std::string& url, const ::std::string& msg, int64_t status = 0)
        : NetworkException(url, msg, status) {}
};
class DNSException : public NetworkException {           // name / proxy resolution failed
public:
    /// Creates a name-resolution (DNS/proxy) exception for the given URL, with the given message and HTTP status.
    YEET_API_AS("initWithUrl:message:status:") DNSException(const ::std::string& url, const ::std::string& msg, int64_t status = 0)
        : NetworkException(url, msg, status) {}
};
class TLSException : public NetworkException {           // TLS handshake / verification
public:
    /// Creates a TLS handshake/verification exception for the given URL, with the given message and HTTP status.
    YEET_API_AS("initWithUrl:message:status:") TLSException(const ::std::string& url, const ::std::string& msg, int64_t status = 0)
        : NetworkException(url, msg, status) {}
};
class CancelledException : public NetworkException {     // aborted via a CancelToken
public:
    /// Creates a cancellation exception for an aborted request to the given URL, with the given message and HTTP status.
    YEET_API_AS("initWithUrl:message:status:") CancelledException(const ::std::string& url, const ::std::string& msg, int64_t status = 0)
        : NetworkException(url, msg, status) {}
};

// A cancel + progress handle for an in-flight request. Share one with a request
// (via HTTPOptions.cancelToken) and, from any thread, call `cancel` to abort it
// mid-transfer — the blocked call unwinds with a CancelledException instead of
// running to its timeout. While the request runs it also publishes byte counts,
// readable as the `downloadedBytes` / `totalBytes` / `uploadedBytes` properties.
/// @lane service
struct CancelToken {
    ::std::atomic<bool>    cancelled{false};
    ::std::atomic<int64_t> dlNow{0};
    ::std::atomic<int64_t> dlTotal{0};
    ::std::atomic<int64_t> ulNow{0};
    ::std::atomic<int64_t> ulTotal{0};

    /// Create a fresh cancel/progress token to share with a request via HTTPOptions.
    YEET_API_AS("create") static ::Yeet::Core::NonNull<CancelToken> create() { return ::std::make_shared<CancelToken>(); }

    /// Abort the in-flight request from any thread; the blocked call unwinds with a CancelledException.
    YEET_API_AS("cancel") void cancel() { cancelled.store(true); }
    /// Whether the request has been cancelled.
    YEET_API bool    get_cancelled()      const { return cancelled.load(); }
    /// Bytes downloaded so far.
    YEET_API int64_t get_downloadedBytes() const { return dlNow.load(); }
    /// Total bytes expected to download, when known (else 0).
    YEET_API int64_t get_totalBytes()      const { return dlTotal.load(); }
    /// Bytes uploaded so far.
    YEET_API int64_t get_uploadedBytes()   const { return ulNow.load(); }
};

struct CurlHelper {
    static size_t write_cb(char* ptr, size_t size, size_t nmemb, ::std::string* out);

    static size_t header_cb(char* ptr, size_t size, size_t nmemb, ::std::vector<::std::string>* hdrs);
};

// Per-request configuration, passed to the options-aware HTTP entry points.
// Reference-form (shared_ptr): build one with `[HTTPOptions create]`, set the
// knobs you need, and pass it to `get:options:` / `post:body:options:` /
// `request:url:body:headers:options:`. Defaults reproduce the behaviour of the
// no-options calls (30s per attempt, a 60s stall limit, redirects followed, TLS
// verified). The two time limits are different levers: timeoutMs caps how long an
// attempt may take in all; stallTimeoutMs caps how long it may sit with nothing
// moving. A long-lived stream wants timeoutMs 0, and stallTimeoutMs 0 too if silence
// is normal for it.
/// @lane data
struct HTTPOptions : public ::Yeet::Core::rt::Homed {
    int64_t timeoutMs        = 30000;  // timeout for EACH attempt; 0 = unlimited (retries and their back-off are extra)
    int64_t stallTimeoutMs   = 60000;  // abort after this long without a byte moving; 0 = never (a quiet stream stays open)
    int64_t connectTimeoutMs = 30000;  // ADV-§3: connect-phase timeout default 30s; 0 = libcurl default
    bool    followRedirects  = true;   // follow 3xx Location
    int64_t maxRedirects     = -1;     // cap on redirect hops; -1 = the default cap of 10
    bool    compression      = false;  // send Accept-Encoding, auto-decode gzip/deflate
    ::std::string proxy;               // proxy URL; "" = none (libcurl env still applies)
    ::std::string caPath;              // custom CA bundle file (CURLOPT_CAINFO)
    bool    verifyPeer       = true;   // verify the server certificate chain
    bool    verifyHost       = true;   // verify the certificate's host name
    int64_t maxResponseBytes = 134217728; // ADV-§3: default 128 MiB in-memory body cap; set <=0 for unlimited (a stream or a download with NO options has no cap: nothing is buffered)
    int64_t retries          = 0;      // extra attempts on a transient failure
    int64_t retryBackoffMs   = 500;    // base backoff between attempts (doubles each retry)
    ::std::string cookieJar;           // path to read+write cookies; "" = no cookie store
    ::std::shared_ptr<CancelToken> cancelToken;   // nullptr = not cancellable
    bool    blockPrivateHosts = false; // F-2: refuse connecting to private/loopback/link-local addresses (SSRF guard)

    /// Create a per-request options object with default settings.
    YEET_API_AS("create") static ::Yeet::Core::NonNull<HTTPOptions> create() { return ::std::make_shared<HTTPOptions>(); }

    /// Set the timeout for each attempt, in milliseconds (0 = unlimited). It bounds one attempt, not the whole call: with retries, every attempt gets this long, and the waits between attempts are extra.
    YEET_API_AS("timeoutMs:") void setTimeoutMs(int64_t v)        { timeoutMs = v; }
    /// Set how long a transfer may go without a byte moving before it is aborted with a TimeoutException, in milliseconds (default 60000; 0 = never). The limit is coarse: it is rounded up to whole seconds, and the abort can come about five seconds after it, because the speed is measured over a short window. Use 0 for a stream that is legitimately quiet for long stretches, such as a chat feed with no new messages; a peer that has gone away is still detected, by TCP keep-alive.
    YEET_API_AS("stallTimeoutMs:") void setStallTimeoutMs(int64_t v)   { stallTimeoutMs = v; }
    /// Set the connect-phase timeout in milliseconds (0 = libcurl default).
    YEET_API_AS("connectTimeoutMs:") void setConnectTimeoutMs(int64_t v) { connectTimeoutMs = v; }
    /// Set whether 3xx redirects are followed. Request headers you supply go on only to the same site on the same port — the same host, or a parent or subdomain of it; a redirect to another site or another port is still followed, but without them (http on port 80 to https on port 443 counts as the same port). A 303 is followed with GET, and a request that began on https is never sent on to http.
    YEET_API_AS("followRedirects:") void setFollowRedirects(bool v)     { followRedirects = v; }
    /// Cap the number of redirect hops (-1 = the default cap of 10).
    YEET_API_AS("maxRedirects:") void setMaxRedirects(int64_t v)     { maxRedirects = v; }
    /// Set whether to send Accept-Encoding and auto-decode gzip/deflate responses.
    YEET_API_AS("compression:") void setCompression(bool v)         { compression = v; }
    /// Set the proxy URL ("" = none).
    YEET_API_AS("proxy:") void setProxy(const ::std::string& v)  { proxy = v; }
    /// Set a custom CA bundle file for certificate verification.
    YEET_API_AS("caPath:") void setCaPath(const ::std::string& v) { caPath = v; }
    /// Set whether to verify the server certificate chain.
    YEET_API_AS("verifyPeer:") void setVerifyPeer(bool v)          { verifyPeer = v; }
    /// Set whether to verify the certificate's host name.
    YEET_API_AS("verifyHost:") void setVerifyHost(bool v)          { verifyHost = v; }
    /// Cap the response body size in bytes (0 = unlimited).
    YEET_API_AS("maxResponseBytes:") void setMaxResponseBytes(int64_t v) { maxResponseBytes = v; }
    /// Set the number of extra attempts on a transient failure (blocking, async and download requests alike; a stream is retried only while nothing of it has reached the sink). Only idempotent methods (GET, HEAD, PUT, DELETE, OPTIONS) are retried: a POST or PATCH is never re-sent automatically, because a transient failure may have already reached the server and a second send would duplicate the operation — retry those yourself when the endpoint is safe to repeat. A retry otherwise re-sends the request exactly as it was.
    YEET_API_AS("retries:") void setRetries(int64_t v)          { retries = v; }
    /// Set the base backoff between retries in milliseconds (doubles each attempt).
    YEET_API_AS("retryBackoffMs:") void setRetryBackoffMs(int64_t v)   { retryBackoffMs = v; }
    /// Set a file path to read and write cookies ("" = no cookie store).
    YEET_API_AS("cookieJar:") void setCookieJar(const ::std::string& v) { cookieJar = v; }
    /// Attach a CancelToken so the request can be cancelled and report progress.
    YEET_API_AS("cancelToken:") void setCancelToken(::std::shared_ptr<CancelToken> v) { cancelToken = v; }
    /// Set whether to refuse connecting to private, loopback or link-local addresses (default false). When true, a request whose host resolves to a loopback (127.0.0.0/8, ::1), private (10/8, 172.16/12, 192.168/16, fc00::/7), link-local (169.254.0.0/16 — including the cloud metadata address — and fe80::/10), carrier-grade NAT, multicast or reserved address is refused before any data is sent (the request fails with a connection error), and the same check runs on every redirect hop. Turn it on for any request whose URL comes from an untrusted source, to prevent server-side request forgery. It inspects the address actually connected to, so it has no effect when a proxy is used — the proxy, not this client, resolves and connects to the target.
    YEET_API_AS("blockPrivateHosts:") void setBlockPrivateHosts(bool v) { blockPrivateHosts = v; }
};

class HTTPResponse {
public:
int64_t status;
::std::string body;
bool ok;
::std::vector<::std::string> _raw_headers;
// Getters for yeet property access
/// The HTTP status code.
YEET_API int64_t get_status() const { return status; }
/// The response body.
YEET_API ::std::string get_body() const { return body; }
/// Whether the status is in the 2xx success range.
YEET_API bool get_ok() const { return ok; }
/// The final response's header lines, each as the raw "Name: value" string, in the order the server sent them (a redirect's own headers are not included).
YEET_API ::std::vector<::std::string> get_headers() const { return _raw_headers; }

HTTPResponse(int64_t s, ::std::string b, ::std::vector<::std::string> h)
    : status(s), body(::std::move(b)), ok(s >= 200 && s < 300), _raw_headers(::std::move(h)) {}

/// Case-insensitive lookup of a single response header's value, or "" if absent.
    YEET_API_AS("header:") ::std::string header(const ::std::string& name) const;
};

// The SYNCHRONOUS HTTP API. request() (and the HTTP:: wrappers below, and the
// streaming / download entry points) call curl_easy_perform, which BLOCKS the
// calling thread until the transfer finishes. This is intentional — it is the
// blocking API. Do NOT call it on the UI thread while a window is live: it parks
// the one thread that drives the window's event loop, freezing the UI. From the
// UI thread use AsyncHTTP (below), whose curl_multi core shares the window's
// EventLoop; to block deliberately, call the sync API from a worker (e.g. a
// ControlBus background lane), never the UI thread.
struct HTTPImpl {
    static HTTPResponse request(const ::std::string& method, const ::std::string& url, const ::std::string& body = "", const ::std::vector<::std::string>& extra_headers = {}, ::std::shared_ptr<HTTPOptions> opts = nullptr);
};

class HTTP {
public:
/// Blocking GET; returns the response.
/// @blocking
YEET_API_AS("get:") static HTTPResponse get(const ::std::string& url) { return HTTPImpl::request("GET", url); }
/// Blocking GET with extra request headers.
/// @blocking
YEET_API_AS("get:headers:") static HTTPResponse get(const ::std::string& url, const ::std::vector<::std::string>& headers) { return HTTPImpl::request("GET", url, "", headers); }
/// Blocking DELETE.
/// @blocking
YEET_API_AS("delete:") static HTTPResponse del(const ::std::string& url) { return HTTPImpl::request("DELETE", url); }
/// Blocking DELETE with extra request headers.
/// @blocking
YEET_API_AS("delete:headers:") static HTTPResponse del(const ::std::string& url, const ::std::vector<::std::string>& headers) { return HTTPImpl::request("DELETE", url, "", headers); }
/// Blocking POST of a string body.
/// @blocking
YEET_API_AS("post:body:") static HTTPResponse post(const ::std::string& url, const ::std::string& body) { return HTTPImpl::request("POST", url, body); }
/// Blocking POST of a string body with extra request headers.
/// @blocking
YEET_API_AS("post:body:headers:") static HTTPResponse post(const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& headers) { return HTTPImpl::request("POST", url, body, headers); }
/// Blocking PUT of a string body.
/// @blocking
YEET_API_AS("put:body:") static HTTPResponse put(const ::std::string& url, const ::std::string& body) { return HTTPImpl::request("PUT", url, body); }
/// Blocking PUT of a string body with extra request headers.
/// @blocking
YEET_API_AS("put:body:headers:") static HTTPResponse put(const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& headers) { return HTTPImpl::request("PUT", url, body, headers); }
/// Blocking PATCH of a string body.
/// @blocking
YEET_API_AS("patch:body:") static HTTPResponse patch(const ::std::string& url, const ::std::string& body) { return HTTPImpl::request("PATCH", url, body); }
/// Blocking PATCH of a string body with extra request headers.
/// @blocking
YEET_API_AS("patch:body:headers:") static HTTPResponse patch(const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& headers) { return HTTPImpl::request("PATCH", url, body, headers); }

// Options-aware entry points. getWithOptions/postWithOptions cover the common
// cases; requestWithOptions is the general escape hatch — any method (including
// HEAD, OPTIONS or a custom verb), body, headers and options in one call.
/// Blocking GET with per-request options.
/// @blocking
YEET_API_AS("get:options:") static HTTPResponse getWithOptions(const ::std::string& url, ::std::shared_ptr<HTTPOptions> opts) { return HTTPImpl::request("GET", url, "", {}, opts); }
/// Blocking POST with per-request options.
/// @blocking
YEET_API_AS("post:body:options:") static HTTPResponse postWithOptions(const ::std::string& url, const ::std::string& body, ::std::shared_ptr<HTTPOptions> opts) { return HTTPImpl::request("POST", url, body, {}, opts); }
/// Blocking request with any method, body, headers and options — the general escape hatch.
/// @blocking
YEET_API_AS("request:url:body:headers:options:") static HTTPResponse requestWithOptions(const ::std::string& method, const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& headers, ::std::shared_ptr<HTTPOptions> opts) { return HTTPImpl::request(method, url, body, headers, opts); }

// Binary request bodies: take a Bytes payload (not String), so non-UTF-8 data
// — images, files, protobufs — can be uploaded intact. Bytes::toString()
// preserves embedded NULs, and the request path sends by explicit length.
/// Blocking POST of a binary (Bytes) body, sent intact by length.
/// @blocking
YEET_API_AS("post:bytes:") static HTTPResponse postBytes(const ::std::string& url, const ::Yeet::Core::Bytes& body) { return HTTPImpl::request("POST", url, body.toString()); }
/// Blocking request with a binary (Bytes) body, headers and options.
/// @blocking
YEET_API_AS("request:url:bytes:headers:options:") static HTTPResponse requestBytesWithOptions(const ::std::string& method, const ::std::string& url, const ::Yeet::Core::Bytes& body, const ::std::vector<::std::string>& headers, ::std::shared_ptr<HTTPOptions> opts) { return HTTPImpl::request(method, url, body.toString(), headers, opts); }
};

class StreamHandler {
public:
virtual ~StreamHandler() = default;
virtual void onChunk(const ::std::string& text) = 0;
virtual void onDone() = 0;
};

using StreamHandler = StreamHandler;

struct SSEParser {
::std::shared_ptr<StreamHandler> handler;
::std::string carry;  // partial line carry-over between curl callbacks
// bound the carry so a server that never sends a newline
// cannot grow it without limit; capture a Yeet handler exception thrown inside the
// C write callback so it is rethrown after curl_easy_perform instead of unwinding
// through libcurl's C frames (undefined behaviour).
int64_t carry_limit = 8 * 1024 * 1024;   // 8 MiB of unterminated line data
bool overflowed = false;
::std::exception_ptr pending;
bool done_sent = false;   // onDone delivered (the [DONE] sentinel, or the end of the transfer)

// Extract the content delta from a single SSE data line.
// Looks for: "content":"..." handling \" escapes.
    static ::std::string extract_content(const ::std::string& line);

// Process a complete SSE line
    void process_line(const ::std::string& line);

// Deliver onDone to the handler, at most once.
    void finish();

// curl write callback — splits incoming bytes into lines, processes each
    static size_t stream_cb(char* ptr, size_t size, size_t nmemb, SSEParser* ctx);
};

// A general streaming sink: unlike StreamHandler (which only ever sees the
// streaming "content" delta), a StreamSink is told the HTTP status and each
// response header, then handed the raw body bytes exactly as they arrive — so
// it works for any method, any content type, and any streaming protocol (plain
// chunked downloads, arbitrary SSE events, NDJSON, …). onStatus fires once,
// before any chunk, so an error status on a stream is finally visible.
class StreamSink {
public:
virtual ~StreamSink() = default;
virtual void onStatus(int64_t status) = 0;              // once, before the body
virtual void onHeader(const ::std::string& line) = 0;   // once per response header, "Name: value"
virtual void onChunk(const ::std::string& bytes) = 0;   // a raw body chunk, as received
virtual void onDone() = 0;                              // transfer completed
};

// HTTP::stream — send a streaming POST, dispatching chunks to handler
// [HTTP stream:url body:body headers:headers handler:obj]
// Preserved verbatim (a streaming client adapter builds on this exact contract).
// Surfaced to Yeet under the HTTP receiver (see the stub's `sugar`): the methods
// live on the internal HTTPStream struct but read as `[HTTP stream:...]`, so they
// can't be derived from marks on this struct (which would route them to HTTPStream).
// The /// lines below carry the descriptions the stub's sugar entries mirror
// (verify_docs matches each against a verbatim /// block in this header).
struct HTTPStream {
    /// Send a streaming POST, dispatching each content delta to the handler and onDone when the stream ends. Throws a NetworkException carrying the status on an HTTP error response.
    static void stream(const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& extra_headers, ::std::shared_ptr<StreamHandler> handler);

    /// Generic streaming request: status and headers go to the sink, then raw body chunks as they arrive; options honoured. A transport failure throws; an HTTP error status arrives through onStatus. With no options (nil) a stream has no total timeout, no stall limit and no size cap; with options it has theirs — set timeoutMs:0, stallTimeoutMs:0 and maxResponseBytes:0 on them to keep a long-lived, quiet stream open.
    static void streamRequest(const ::std::string& method, const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& extra_headers, ::std::shared_ptr<HTTPOptions> opts, ::std::shared_ptr<StreamSink> sink);

    /// Stream a GET response straight to a file without buffering it in memory; returns the status and headers with an empty body. The file is replaced only by a complete 2xx download: an error response or a failed transfer leaves it as it was. With no options (nil) there is no total timeout and no size cap; with options, theirs apply.
    static HTTPResponse downloadToFile(const ::std::string& url, const ::std::string& filePath, ::std::shared_ptr<HTTPOptions> opts);
};

// URL / query / form helpers, so callers stop hand-rolling percent-encoding and
// query strings. Percent-encoding is RFC 3986 (unreserved A-Za-z0-9-._~ kept,
// everything else %XX, space as %20); decode also accepts '+' as space. The
// query/form builders take parallel keys+values arrays (paired by index, shorter
// length wins) for deterministic ordering.
struct URL {
    /// Percent-encode one URL component (RFC 3986).
    YEET_API_AS("encode:") static ::std::string encode(const ::std::string& s);                 // percent-encode one component
    /// Percent-decode one URL component ('+' is accepted as space).
    YEET_API_AS("decode:") static ::std::string decode(const ::std::string& s);                 // percent-decode one component
    /// Build a "k=v&k2=v2" query string from parallel keys and values arrays, both sides encoded.
    YEET_API_AS("query:values:") static ::std::string query(const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values);      // "k=v&k2=v2", both sides encoded
    /// Append an encoded query string to a URL, choosing "?" or "&" as needed.
    YEET_API_AS("withQuery:keys:values:") static ::std::string withQuery(const ::std::string& url, const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values);  // url + "?"/"&" + query
    /// Build an application/x-www-form-urlencoded body from parallel keys and values arrays.
    YEET_API_AS("formBody:values:") static ::std::string formBody(const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values);   // application/x-www-form-urlencoded body
};

// ── Async core (curl_multi, driven by the shared EventLoop) ───────────────────
// AsyncRequest is an in-flight request handle. Start one with AsyncHTTP: it is
// added to a process-wide curl_multi that the shared EventLoop services, so the
// calling thread is never parked in curl. An app's main loop drives it
// automatically; a standalone caller pumps it with [AsyncHTTP poll:] or
// [AsyncHTTP runUntilDone:]. Read the result off the handle once `done` is true.
// Many requests run concurrently on one loop and reuse connections (keep-alive)
// through the multi's connection cache. Cancellation reuses a CancelToken set on
// the request's HTTPOptions. Note: start a request and pump the loop on one
// thread (curl_multi is single-threaded) — the usual event-loop model.
/// @lane handle
struct AsyncRequest : public ::Yeet::Core::rt::Homed {
    ::std::atomic<bool>    done{false};
    ::std::atomic<bool>    failed{false};
    ::std::atomic<int64_t> statusCode{0};
    ::std::string body;
    ::std::vector<::std::string> headers;
    ::std::string error;

    // Engine-managed internals — not part of the Yeet surface.
    void* _easy = nullptr;
    void* _slist = nullptr;
    int64_t _limit = 0;
    bool    _exceeded = false;
    int64_t _attempt = 0;    // retries already made (HTTPOptions.retries applies here too)
    ::std::shared_ptr<void> _redirect;   // the engine's redirect state for this request (opaque here)
    ::std::string _url;
    ::std::shared_ptr<HTTPOptions> _opts;   // keeps options (and any CancelToken) alive

    /// Whether the request has finished.
    YEET_API bool    get_done()   const { return done.load(); }
    /// Whether the request finished with a transport failure.
    YEET_API bool    get_failed() const { return failed.load(); }
    /// The HTTP status code, once available.
    YEET_API int64_t get_status() const { return statusCode.load(); }
    /// The response body, once available.
    YEET_API ::std::string get_body()  const { return body; }
    /// The error message when the request failed.
    YEET_API ::std::string get_error() const { return error; }
    /// Snapshot the completed request as an HTTPResponse.
    YEET_API_AS("response") HTTPResponse response() const { return HTTPResponse(statusCode.load(), body, headers); }
};

struct AsyncHTTP {
    /// Start an async GET on the shared event loop; read the result off the handle once done.
    YEET_API_AS("get:") static ::Yeet::Core::NonNull<AsyncRequest> get(const ::std::string& url);
    /// Start an async POST of a string body on the shared event loop.
    YEET_API_AS("post:body:") static ::Yeet::Core::NonNull<AsyncRequest> post(const ::std::string& url, const ::std::string& body);
    /// Start an async request with any method, body, headers and options.
    YEET_API_AS("request:url:body:headers:options:") static ::Yeet::Core::NonNull<AsyncRequest> request(const ::std::string& method, const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& headers, ::std::shared_ptr<HTTPOptions> opts);
    /// Service the shared event loop once, waiting up to timeoutMs; returns the number of fds serviced.
    YEET_API_AS("poll:") static int64_t poll(int64_t timeoutMs);                            // service the shared loop once; returns fds serviced
    /// Pump the shared event loop until the given request finishes.
    /// @blocking
    YEET_API_AS("runUntilDone:") static void    runUntilDone(::std::shared_ptr<AsyncRequest> req);  // pump until this request finishes
    // poll()/runUntilDone() drive the shared EventLoop directly. Use them ONLY
    // when nothing else drives the loop (a standalone, window-less caller). With
    // a live window the window already drives the loop, so async requests finish
    // on their own — do NOT also call these on the UI thread: that nests runOnce()
    // on the same loop (it is not reentrant). Instead read the handle once
    // get_done() is true (e.g. check it from a UI timer tick), or act on the
    // completion in your own code path. (T5 Step 4: window + async HTTP share the
    // one loop — see tests/test_ui_http_coexist.cpp.)
};

}  // namespace Yeet::Net::HTTP

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
