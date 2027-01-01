// yeet_net_http.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_net_http.h"

#include <thread>
#include <mutex>
#include <chrono>
#include <algorithm>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <sys/timerfd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
// yeet_foundation_eventloop.h comes in through yeet_net_http.h.

// libcurl's own header. Until  this file declared libcurl's functions,
// option numbers and the CURLMsg layout by hand ("ABI-stable — no curl/curl.h needed").
// The module's stub has always listed curl/curl.h as a required system header, every
// other native module includes its library's header, and hand-copied numbers took the
// compiler's type checking away from every curl_easy_setopt call — so the header is
// simply included. It stays out of yeet_net_http.h: no Yeet header may define another
// library's names (contract N6).
#include <curl/curl.h>
#include <cstdlib>

// The comma-separated protocol allow-list (ADV-§3 High) arrived in libcurl 7.85.0. On
// older HEADERS the enumerator does not exist, so name its ABI number; at run time an
// older LIBRARY answers CURLE_UNKNOWN_OPTION and the bitmask form is used.
#if LIBCURL_VERSION_NUM < 0x075500
#  define YEET_CURLOPT_PROTOCOLS_STR       static_cast<CURLoption>(10318)
#  define YEET_CURLOPT_REDIR_PROTOCOLS_STR static_cast<CURLoption>(10319)
#else
#  define YEET_CURLOPT_PROTOCOLS_STR       CURLOPT_PROTOCOLS_STR
#  define YEET_CURLOPT_REDIR_PROTOCOLS_STR CURLOPT_REDIR_PROTOCOLS_STR
#endif

namespace Yeet::Net::HTTP {

size_t CurlHelper::write_cb(char* ptr, size_t size, size_t nmemb, ::std::string* out) {
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t CurlHelper::header_cb(char* ptr, size_t size, size_t nmemb, ::std::vector<::std::string>* hdrs) {
    ::std::string h(ptr, size * nmemb);
    while (!h.empty() && (h.back() == '\r' || h.back() == '\n')) h.pop_back();
    // a status line starts a (new) response — a redirect hop, a
    // proxy CONNECT reply, a 100-continue. Drop what the previous one sent, as the
    // streaming and async callbacks do, so the list holds the FINAL response's
    // "Name: value" lines only and header: never answers from an earlier hop.
    if (h.rfind("HTTP/", 0) == 0) hdrs->clear();
    else if (!h.empty())          hdrs->push_back(h);
    return size * nmemb;
}

::std::string HTTPResponse::header(const ::std::string& name) const {
    // tolower takes an int that must hold an unsigned char value: a raw (possibly
    // negative) char from a server-supplied header is undefined behaviour.
    auto lower = [](char c) { return static_cast<char>(::tolower(static_cast<unsigned char>(c))); };
    ::std::string lower_name = name;
    ::std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), lower);
    for (const auto& h : _raw_headers) {
        auto colon = h.find(':');
        if (colon == ::std::string::npos) continue;
        ::std::string key = h.substr(0, colon);
        ::std::transform(key.begin(), key.end(), key.begin(), lower);
        // Optional whitespace around a field value is a space OR a tab, before and after
        // (RFC 9110 §5.5), and is not part of the value. Only a leading space used to be
        // skipped, so "Location:\t/next" came back with the tab — and the redirect
        // follower, which reads Location through here, refused it as "not a valid URL"
        //
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        if (key != lower_name) continue;
        size_t vs = colon + 1, ve = h.size();
        while (vs < ve && (h[vs] == ' ' || h[vs] == '\t')) vs++;
        while (ve > vs && (h[ve - 1] == ' ' || h[ve - 1] == '\t')) ve--;
        return h.substr(vs, ve - vs);
    }
    return "";
}

namespace {

// Response body sink with an optional size cap. Returning a short count from a
// curl write callback aborts the transfer with CURLE_WRITE_ERROR, so when the
// cap is hit we set `exceeded` and return 0; the caller turns that into a clear
// NetworkException rather than a generic write error.
struct WriteCtx {
    ::std::string* out;
    int64_t limit;     // 0 = unlimited
    bool exceeded;
};
size_t write_capped(char* ptr, size_t size, size_t nmemb, void* userp) {
    WriteCtx* ctx = static_cast<WriteCtx*>(userp);
    size_t n = size * nmemb;
    if (ctx->limit > 0 && static_cast<int64_t>(ctx->out->size() + n) > ctx->limit) {
        ctx->exceeded = true;
        return 0;
    }
    ctx->out->append(ptr, n);
    return n;
}

bool _is_timeout(CURLcode c) { return c == CURLE_OPERATION_TIMEDOUT; }
bool _is_dns(CURLcode c)     { return c == CURLE_COULDNT_RESOLVE_HOST || c == CURLE_COULDNT_RESOLVE_PROXY; }
bool _is_connect(CURLcode c) { return c == CURLE_COULDNT_CONNECT; }
// The SSL/TLS CURLcode family (handshake, cert, cipher, CA, pinning, issuer…).
bool _is_tls(CURLcode c) {
    switch (c) {
        case CURLE_SSL_CONNECT_ERROR:        case CURLE_SSL_ENGINE_NOTFOUND:
        case CURLE_SSL_ENGINE_SETFAILED:     case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:               case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_USE_SSL_FAILED:           case CURLE_SSL_ENGINE_INITFAILED:
        case CURLE_SSL_CACERT_BADFILE:       case CURLE_SSL_SHUTDOWN_FAILED:
        case CURLE_SSL_ISSUER_ERROR:         case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        case CURLE_SSL_INVALIDCERTSTATUS:
            return true;
        default: return false;
    }
}

bool _retryable_status(long http) {
    return http == 429 || http == 500 || http == 502 || http == 503 || http == 504;
}
// A failure worth another attempt: a transient transport error, or a retryable
// HTTP status on an otherwise-OK transfer.
bool _is_transient(CURLcode res, long http) {
    if (res == CURLE_OK) return _retryable_status(http);
    switch (res) {
        case CURLE_COULDNT_RESOLVE_PROXY:
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_CONNECT:
        case CURLE_OPERATION_TIMEDOUT:
        case CURLE_GOT_NOTHING:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
            return true;
        default: return false;
    }
}

[[noreturn]] void _throw_classified(CURLcode res, const ::std::string& url, const ::std::string& msg) {
    if (res == CURLE_ABORTED_BY_CALLBACK) throw CancelledException(url, "request cancelled");
    if (_is_timeout(res)) throw TimeoutException(url, msg);
    if (_is_dns(res))     throw DNSException(url, msg);
    if (_is_connect(res)) throw ConnectionException(url, msg);
    if (_is_tls(res))     throw TLSException(url, msg);
    throw NetworkException(url, msg);
}

// libcurl progress callback: publish byte counts to the CancelToken and abort
// the transfer (non-zero return) once it has been cancelled.
int xfer_cb(void* p, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    CancelToken* t = static_cast<CancelToken*>(p);
    if (!t) return 0;
    t->dlTotal.store(static_cast<int64_t>(dltotal));
    t->dlNow.store(static_cast<int64_t>(dlnow));
    t->ulTotal.store(static_cast<int64_t>(ultotal));
    t->ulNow.store(static_cast<int64_t>(ulnow));
    return t->cancelled.load() ? 1 : 0;
}

// libcurl-shaped entry to CurlHelper::header_cb (whose user-data parameter is typed).
size_t collect_header_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    return CurlHelper::header_cb(ptr, size, nmemb, static_cast<::std::vector<::std::string>*>(userp));
}

// Apply the transport/TLS/redirect/cookie options shared by every request path
// ADV-§3 Med (header injection): a request header given as a Yeet string went to
// curl_slist_append verbatim, so an embedded CR/LF split it into extra headers on
// the wire (and a NUL truncates). Reject those bytes; the value must be one line.
struct curl_slist* _append_header_checked(struct curl_slist* hdrs,
                                          const ::std::string& h, const ::std::string& url) {
    if (h.find('\r') != ::std::string::npos
            || h.find('\n') != ::std::string::npos
            || h.find('\0') != ::std::string::npos)
        throw NetworkException(url, "Illegal header (contains CR, LF or NUL): header injection refused");
    struct curl_slist* next = curl_slist_append(hdrs, h.c_str());
    if (!next) throw NetworkException(url, "out of memory building the request headers");   // list is unchanged
    return next;
}

// every request path creates an easy handle and a header list
// and then calls helpers that can throw (an invalid method, a header with CR/LF, a
// libcurl without the protocol allow-list). These guards release both on every exit,
// so a rejected request no longer leaks ~5 KB. Declare the list BEFORE the handle:
// the handle is then destroyed first, while the list it points at is still alive.
struct SlistGuard {
    struct curl_slist* list = nullptr;
    SlistGuard() = default;
    SlistGuard(const SlistGuard&) = delete;
    SlistGuard& operator=(const SlistGuard&) = delete;
    ~SlistGuard() { if (list) curl_slist_free_all(list); }
    struct curl_slist* release() { struct curl_slist* l = list; list = nullptr; return l; }
};
struct EasyGuard {
    CURL* h = nullptr;
    explicit EasyGuard(CURL* c) : h(c) {}
    EasyGuard(const EasyGuard&) = delete;
    EasyGuard& operator=(const EasyGuard&) = delete;
    ~EasyGuard() { if (h) curl_easy_cleanup(h); }
    CURL* release() { CURL* c = h; h = nullptr; return c; }
};

// (plain, streaming and download). Callbacks, method and body are set by the
// caller, since those differ per path.
// ADV-§3 Low: run curl_global_init(CURL_GLOBAL_DEFAULT) exactly once, before any
// handle is created — the implicit init done by the first curl_easy_init is not
// thread-safe, so concurrent first requests could race.
static const int _curl_global_once = []{ curl_global_init(CURL_GLOBAL_DEFAULT); return 0; }();

// ADV-perf (connection reuse): a process-wide CURLSH lets every easy handle — including
// the fresh one each blocking / streaming / download call creates — reuse one pooled
// connection cache, DNS cache and TLS-session cache, instead of paying a DNS lookup, a
// TCP connect and a full TLS handshake per request to the same host. Measured on a
// loopback HTTPS server: ~2.2 ms/request and one new connection per request without it,
// ~0.1 ms/request and zero new connections with it (a real network, with DNS and RTT,
// saves far more). The async path already reuses connections through its curl_multi; the
// share also lets the blocking and async paths share a pool, which is harmless.
//
// Deliberately NOT shared: CURL_LOCK_DATA_COOKIE — a per-request cookieJar keeps its own
// store, as before. Blocking calls run on arbitrary threads, so the shared data is guarded
// by one mutex per lock-data class (CURLSHOPT_LOCKFUNC); libcurl keys a reusable connection
// on host+port+proxy+TLS options, so a request with different verify / CA / proxy settings
// never reuses a mismatched connection.
struct CurlShare {
    CURLSH* sh = nullptr;
    ::std::mutex locks[CURL_LOCK_DATA_LAST];
    CurlShare() {
        sh = curl_share_init();
        if (!sh) return;
        curl_share_setopt(sh, CURLSHOPT_USERDATA, this);
        curl_share_setopt(sh, CURLSHOPT_LOCKFUNC, &CurlShare::lock_cb);
        curl_share_setopt(sh, CURLSHOPT_UNLOCKFUNC, &CurlShare::unlock_cb);
        curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
        // Sharing the TLS session cache across handles is safe even when requests differ in
        // verify settings: libcurl keys a cached session on the TLS config (verifypeer/verifyhost/
        // CAINFO included), so a session opened with verification off is never resumed by a
        // verifying request. (Reviewed against the min supported libcurl, 8.5.0; this module sets
        // no CURLOPT_SSL_VERIFYSTATUS, so the later OCSP-status resumption fix does not apply.)
        curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
#if LIBCURL_VERSION_NUM >= 0x073900   // the shared connection cache arrived in libcurl 7.57.0
        // On an older LIBRARY this option answers an error; DNS and TLS-session sharing still
        // stand, and connections are simply not pooled across handles (as before this change).
        curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
#endif
    }
    static void lock_cb(CURL*, curl_lock_data data, curl_lock_access, void* userp) {
        CurlShare* s = static_cast<CurlShare*>(userp);
        if (data < CURL_LOCK_DATA_LAST) s->locks[data].lock();
    }
    static void unlock_cb(CURL*, curl_lock_data data, void* userp) {
        CurlShare* s = static_cast<CurlShare*>(userp);
        if (data < CURL_LOCK_DATA_LAST) s->locks[data].unlock();
    }
};
// One process-wide share, built on first use (after _curl_global_once has run global init).
// C++11 "magic statics" make the construction thread-safe.
static CURLSH* _shared_cache() {
    static CurlShare share;
    return share.sh;
}

// --- F-2 (SSRF guard): when HTTPOptions.blockPrivateHosts is set, refuse to connect
// to private / loopback / link-local addresses. The check runs in
// CURLOPT_OPENSOCKETFUNCTION, on the resolved address libcurl is about to connect to,
// for the initial request AND every redirect hop (redirects are followed by hand, one
// curl_easy_perform per hop), so a 302 to http://169.254.169.254/ is refused too.
// Inspecting the connect address rather than the hostname closes the DNS-rebinding gap.
static bool _v4_is_blocked(uint32_t v4 /* host byte order */) {
    static const struct { uint32_t net, mask; } ranges[] = {
        {0x00000000u, 0xFF000000u}, // 0.0.0.0/8      "this network"
        {0x0A000000u, 0xFF000000u}, // 10.0.0.0/8     private
        {0x64400000u, 0xFFC00000u}, // 100.64.0.0/10  CGNAT
        {0x7F000000u, 0xFF000000u}, // 127.0.0.0/8    loopback
        {0xA9FE0000u, 0xFFFF0000u}, // 169.254.0.0/16 link-local (incl. cloud metadata)
        {0xAC100000u, 0xFFF00000u}, // 172.16.0.0/12  private
        {0xC0000000u, 0xFFFFFF00u}, // 192.0.0.0/24   IETF protocol assignments
        {0xC0A80000u, 0xFFFF0000u}, // 192.168.0.0/16 private
        {0xC6120000u, 0xFFFE0000u}, // 198.18.0.0/15  benchmarking
        {0xE0000000u, 0xF0000000u}, // 224.0.0.0/4    multicast
        {0xF0000000u, 0xF0000000u}, // 240.0.0.0/4    reserved (incl. 255.255.255.255 broadcast)
    };
    for (::std::size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); ++i)
        if ((v4 & ranges[i].mask) == ranges[i].net) return true;
    return false;
}
static bool _addr_is_blocked(const struct sockaddr* sa) {
    if (!sa) return true;   // unknown address: refuse
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in* s4 = reinterpret_cast<const struct sockaddr_in*>(sa);
        return _v4_is_blocked(ntohl(s4->sin_addr.s_addr));
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6* s6 = reinterpret_cast<const struct sockaddr_in6*>(sa);
        const unsigned char* b = reinterpret_cast<const unsigned char*>(&s6->sin6_addr);
        static const unsigned char v4mapped[12] = {0,0,0,0,0,0,0,0,0,0,0xFF,0xFF};
        static const unsigned char nat64[12]    = {0,0x64,0xFF,0x9B,0,0,0,0,0,0,0,0};
        if (::std::memcmp(b, v4mapped, 12) == 0 || ::std::memcmp(b, nat64, 12) == 0) {
            uint32_t v4 = (static_cast<uint32_t>(b[12]) << 24) | (static_cast<uint32_t>(b[13]) << 16)
                        | (static_cast<uint32_t>(b[14]) << 8)  |  static_cast<uint32_t>(b[15]);
            return _v4_is_blocked(v4);
        }
        bool all_zero = true;
        for (int i = 0; i < 16; ++i) if (b[i]) { all_zero = false; break; }
        if (all_zero) return true;                               // ::        unspecified
        bool loop = (b[15] == 1);
        if (loop) for (int i = 0; i < 15; ++i) if (b[i]) { loop = false; break; }
        if (loop) return true;                                   // ::1       loopback
        if ((b[0] & 0xFE) == 0xFC) return true;                  // fc00::/7  unique-local
        if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) return true;  // fe80::/10 link-local
        if (b[0] == 0xFF) return true;                           // ff00::/8  multicast
        return false;
    }
    return true;   // a non-IP family on a connection socket: refuse to be safe
}
static curl_socket_t _guarded_opensocket(void* /*clientp*/, curlsocktype purpose,
                                         struct curl_sockaddr* address) {
    if (purpose == CURLSOCKTYPE_IPCXN && address && _addr_is_blocked(&address->addr))
        return CURL_SOCKET_BAD;   // libcurl reports this as a connect failure
    return ::socket(address->family, address->socktype, address->protocol);
}

void _apply_common_options(CURL* curl, const HTTPOptions& o, const ::std::string& url = ::std::string()) {
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);   // ADV-§3 Low: no SIGALRM off-thread
    if (CURLSH* share = _shared_cache()) curl_easy_setopt(curl, CURLOPT_SHARE, share);   // ADV-perf: pooled DNS/TLS/connection reuse
    if (o.cancelToken) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, o.cancelToken.get());
    }
    // ADV-§3: restrict transports to http/https on both the initial request and
    // any redirect target (closes file://, gopher://, dict:// SSRF/file-read).
    // ADV-§3 Med: an https origin must not be silently downgraded to http by a
    // redirect (the redirect target would carry cookies/headers in cleartext), so
    // restrict redirect transports to https when the request started on https.
    // The scheme is case-insensitive (RFC 3986 §3.1): "HTTPS://host" is an https origin too.
    bool _origin_https = false;
    if (url.size() >= 8) {
        ::std::string scheme = url.substr(0, 8);
        for (char& ch : scheme) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
        _origin_https = (scheme == "https://");
    }
    // check the return of the string form and fall back to the bitmask
    // form on a libcurl that predates it; a failure of BOTH is a libcurl we cannot
    // make safe, so refuse the request rather than run it with every scheme open.
    {
        CURLcode pr = curl_easy_setopt(curl, YEET_CURLOPT_PROTOCOLS_STR, "http,https");
        CURLcode rr = curl_easy_setopt(curl, YEET_CURLOPT_REDIR_PROTOCOLS_STR, _origin_https ? "https" : "http,https");
        if (pr != CURLE_OK || rr != CURLE_OK) {
            // The bitmask options are deprecated in favour of the string ones just tried;
            // they are used only against a libcurl too old to know those.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
            pr = curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
            rr = curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS,
                                  _origin_https ? (long)CURLPROTO_HTTPS : (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#pragma GCC diagnostic pop
            if (pr != CURLE_OK || rr != CURLE_OK)
                throw NetworkException(url, "this libcurl accepts neither CURLOPT_PROTOCOLS_STR nor CURLOPT_PROTOCOLS; "
                                            "refusing to send a request with every URL scheme enabled");
        }
    }
    // Redirects are followed by this module, one hop at a time (Redirector, below), not
    // by libcurl: libcurl sends the caller's headers on to whatever host a redirect
    // names (it withholds only Authorization and Cookie), and it keeps a custom verb
    // across a 303. Second, R-1 and R-4.
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, o.timeoutMs > 0 ? (long)o.timeoutMs : 0L);
    if (o.connectTimeoutMs > 0) curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, (long)o.connectTimeoutMs);
    // ADV-§3 Med: stall detection — abort a transfer that moves < 1 byte/s for too
    // long, so a server that connects then goes silent can't park the request forever.
    // How long is the caller's to say: stallTimeoutMs, default 60 s,
    // and 0 turns it off, because for some streams silence is normal — a chat feed
    // with no new messages is not a stalled transfer. libcurl counts in whole seconds
    // and averages speed over about five seconds, so the abort lands up to ~5 s after
    // the limit when data had been flowing (measured: a 1 s limit fires at 1 s on a
    // transfer that never moved, at 6–7 s on one that had).
    if (o.stallTimeoutMs > 0) {
        long secs = (long)::std::min<int64_t>((o.stallTimeoutMs + 999) / 1000, 86400L * 365);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, secs);
    } else {
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 0L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 0L);
    }
    // TCP keep-alive, always: it is what still notices a peer that has GONE (crashed,
    // unplugged, dropped by a NAT) when the stall limit is off or long. A peer that is
    // alive and merely quiet answers the probes and stays connected. Probing starts
    // after 60 s idle, every 30 s.
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, 60L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, 30L);
    if (o.compression) curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");   // "" = every codec libcurl supports
    if (!o.proxy.empty()) curl_easy_setopt(curl, CURLOPT_PROXY, o.proxy.c_str());
    if (o.blockPrivateHosts && o.proxy.empty())   // F-2: a proxy resolves the target itself, so the guard can't see it
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, &_guarded_opensocket);
    if (!o.caPath.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, o.caPath.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, o.verifyPeer ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, o.verifyHost ? 2L : 0L);
    if (!o.cookieJar.empty()) {
        curl_easy_setopt(curl, CURLOPT_COOKIEFILE, o.cookieJar.c_str());   // read cookies in
        curl_easy_setopt(curl, CURLOPT_COOKIEJAR,  o.cookieJar.c_str());   // flush cookies out on cleanup
    }
}

// an HTTP method is a token (RFC 7230 §3.2.6). Reject any
// control or separator character — above all CR/LF — so a method passed straight to
// CURLOPT_CUSTOMREQUEST can't inject a second line into the request.
bool _is_http_method_token(const ::std::string& m) {
    if (m.empty()) return false;
    static const ::std::string extra = "!#$%&'*+-.^_`|~";
    for (unsigned char c : m) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
               || (c >= '0' && c <= '9') || extra.find((char)c) != ::std::string::npos;
        if (!ok) return false;
    }
    return true;
}

// The seven standard verbs are upper-cased ("get" plainly means GET, and HTTP methods are
// case-sensitive, so sending it as typed asks the server for an unknown method); any other
// verb is the caller's own and goes out as written.
::std::string _canon_method(const ::std::string& m) {
    ::std::string up = m;
    for (char& ch : up) ch = static_cast<char>(::toupper(static_cast<unsigned char>(ch)));
    for (const char* std_verb : {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"})
        if (up == std_verb) return up;
    return m;
}

// F-4: only idempotent methods are auto-retried. A transient failure on a non-idempotent
// request (POST or PATCH — and any non-standard verb) may have already taken effect on the
// server with only the response lost, so re-sending it could duplicate the operation.
// Callers that know an endpoint is safe to repeat can retry it themselves. The argument is
// a canonical method as produced by _canon_method (the Redirector stores it that way).
bool _is_idempotent_method(const ::std::string& m) {
    return m == "GET" || m == "HEAD" || m == "PUT" || m == "DELETE" || m == "OPTIONS";
}

// Set the request's method and body on a handle, replacing whatever it had (a handle is
// reused across the hops of a redirect, where a POST can become a GET).
//
// copy_body: the transfer will run after this call returns (the async engine), so
// libcurl must take its own copy of the body. H-1: POSTFIELDS only
// borrows the pointer, and the async path handed it a string that was freed before
// the event loop sent the request — the wire carried whatever reused that memory.
//
// A body is sent whenever one is given, whatever the verb: it used to be dropped in
// silence for anything but POST/PUT/PATCH. HEAD is the exception — its response has no
// body to wait for and its request cannot usefully carry one — so a body there throws.
void _set_method_body(CURL* curl, const ::std::string& rawMethod, const ::std::string& body,
                      bool copy_body = false) {
    if (!_is_http_method_token(rawMethod))
        throw NetworkException("", "invalid HTTP method '" + rawMethod +
                                   "': a method must be a token (letters, digits, and !#$%&'*+-.^_`|~), with no spaces or control characters");
    const ::std::string method = _canon_method(rawMethod);
    curl_easy_setopt(curl, CURLOPT_NOBODY, 0L);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, static_cast<const char*>(nullptr));
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);              // back to a plain GET
    if (method == "HEAD") {
        if (!body.empty())
            throw NetworkException("", "a HEAD request cannot carry a body (" + ::std::to_string(body.size()) + " bytes were given)");
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
        return;
    }
    // POST/PUT/PATCH always carry the body (an empty one is a zero-length body).
    bool always = (method == "POST" || method == "PUT" || method == "PATCH");
    bool withBody = always || !body.empty();
    if (withBody) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body.size());   // size first: COPYPOSTFIELDS reads it
        curl_easy_setopt(curl, copy_body ? CURLOPT_COPYPOSTFIELDS : CURLOPT_POSTFIELDS, body.c_str());
    }
    if (method != "POST" && (withBody || method != "GET"))
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
}

// ── Redirects ─────────────────────────────────────────────────────────────────────

bool _is_redirect_status(long code) {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

::std::string _lower(::std::string v) {
    for (char& ch : v) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
    return v;
}

// Scheme and host of an absolute URL, lower-cased, and its port (the scheme's own when
// the URL names none; 0 if the scheme has none); false if it does not parse.
bool _url_parts(const ::std::string& url, ::std::string& scheme, ::std::string& host, long& port) {
    CURLU* u = curl_url();
    if (!u) return false;
    bool ok = false;
    port = 0;
    char* sc = nullptr; char* ho = nullptr; char* po = nullptr;
    // CURLU_NON_SUPPORT_SCHEME: parse a URL of any scheme, so the caller can refuse a
    // redirect to "file:" or "gopher:" by name instead of calling it malformed. Such a
    // URL may have no host; that is reported as an empty one.
    if (curl_url_set(u, CURLUPART_URL, url.c_str(), CURLU_NON_SUPPORT_SCHEME) == CURLUE_OK
            && curl_url_get(u, CURLUPART_SCHEME, &sc, 0) == CURLUE_OK) {
        scheme = _lower(sc);
        host = (curl_url_get(u, CURLUPART_HOST, &ho, 0) == CURLUE_OK && ho) ? _lower(ho) : ::std::string();
        if (curl_url_get(u, CURLUPART_PORT, &po, CURLU_DEFAULT_PORT) == CURLUE_OK && po)
            port = ::std::strtol(po, nullptr, 10);
        ok = true;
    }
    if (sc) curl_free(sc);
    if (ho) curl_free(ho);
    if (po) curl_free(po);
    curl_url_cleanup(u);
    return ok;
}

// A redirect's Location resolved against the URL that sent it (it may be relative).
bool _resolve_location(const ::std::string& base, const ::std::string& location, ::std::string& out) {
    CURLU* u = curl_url();
    if (!u) return false;
    bool ok = false;
    char* full = nullptr;
    if (curl_url_set(u, CURLUPART_URL, base.c_str(), 0) == CURLUE_OK
            && curl_url_set(u, CURLUPART_URL, location.c_str(), CURLU_NON_SUPPORT_SCHEME) == CURLUE_OK
            && curl_url_get(u, CURLUPART_URL, &full, 0) == CURLUE_OK) {
        out = full; ok = true;
    }
    if (full) curl_free(full);
    curl_url_cleanup(u);
    return ok;
}

// Whether two hosts belong to one site, for deciding if the caller's headers may follow
// a redirect: the same host, or one a subdomain of the other (api.example.com and
// example.com, either direction). Two SIBLING subdomains (api.example.com and
// cdn.example.com) are not treated as one site: telling a shared parent the owner
// controls (example.com) from a public suffix anyone can register under (co.uk,
// github.io) needs the Public Suffix List, which this module does not carry — and
// guessing wrong would hand one tenant's credentials to another. IP literals match
// only themselves. A trailing dot is ignored.
bool _same_site(::std::string a, ::std::string b) {
    if (!a.empty() && a.back() == '.') a.pop_back();
    if (!b.empty() && b.back() == '.') b.pop_back();
    if (a == b) return true;
    auto is_ip = [](const ::std::string& h) {
        if (h.find(':') != ::std::string::npos) return true;                   // IPv6 literal
        bool digits = !h.empty();
        for (char c : h) if (!((c >= '0' && c <= '9') || c == '.')) digits = false;
        return digits;                                                         // dotted IPv4
    };
    if (is_ip(a) || is_ip(b)) return false;
    auto under = [](const ::std::string& child, const ::std::string& parent) {
        // parent must itself have at least two labels: "com" is nobody's site
        return parent.find('.') != ::std::string::npos
            && child.size() > parent.size() + 1
            && child.compare(child.size() - parent.size(), parent.size(), parent) == 0
            && child[child.size() - parent.size() - 1] == '.';
    };
    return under(a, b) || under(b, a);
}

// Whether a redirect moves to a different port, for the same decision. The port is part
// of who is being talked to: unrelated services share one host name on different ports.
// The one move that is not a change of service is the standard upgrade — http on 80 to
// https on 443 — so that keeps the headers.
bool _same_port(const ::std::string& schemeA, long portA, const ::std::string& schemeB, long portB) {
    if (portA == portB) return true;
    return schemeA == "http" && portA == 80 && schemeB == "https" && portB == 443;
}

::std::string _header_value(const ::std::vector<::std::string>& headers, const char* name) {
    return HTTPResponse(0, "", headers).header(name);
}

// One request's progress through its redirects. The module follows them itself so that
// three rules hold that libcurl's own following does not give:
//   - the caller's headers go on only to the same site (see _same_site) on the same
//     port (see _same_port); a redirect that leaves either is still followed, without
//     them, and they stay off for the rest of the chain;
//   - a 303 turns any method but HEAD into a GET, and a 301/302 turns a POST into a GET
//     (what browsers and libcurl do); everything else keeps its method and body;
//   - a request that started on https is never sent on to http.
struct Redirector {
    Redirector(const Redirector&) = delete;
    Redirector& operator=(const Redirector&) = delete;
    ~Redirector() { if (ownedHeaders) curl_slist_free_all(ownedHeaders); }

    // The caller's header list (owned by the caller of this struct, and alive for as
    // long as the handle is), and the copy without `Host:` this makes when a redirect
    // moves to another host of the same site — see advance().
    const struct curl_slist* sentHeaders = nullptr;
    struct curl_slist* ownedHeaders = nullptr;

    bool follow = true;
    int64_t maxHops = 10;
    bool startedHttps = false;
    bool callerHeaders = false;      // the caller supplied request headers
    bool headersKept = true;
    int64_t hops = 0;
    ::std::string url, host, scheme, method;
    long port = 0;

    Redirector(const HTTPOptions& o, const ::std::string& startUrl, const ::std::string& m,
               const struct curl_slist* callerHeaderList)
        : sentHeaders(callerHeaderList), follow(o.followRedirects), maxHops(o.maxRedirects >= 0 ? o.maxRedirects : 10),
          callerHeaders(callerHeaderList != nullptr), url(startUrl), method(_canon_method(m)) {
        if (_url_parts(startUrl, scheme, host, port)) startedHttps = (scheme == "https");
    }

    // Is this response a redirect that advance() would follow?
    bool followable(long status, const ::std::vector<::std::string>& headers) const {
        return follow && _is_redirect_status(status) && !_header_value(headers, "Location").empty();
    }

    // Point the handle at the redirect's target. Throws NetworkException when the
    // redirect must not be followed (too many, a downgrade, a target that is not http(s)).
    void advance(CURL* curl, long status, const ::std::vector<::std::string>& headers) {
        if (hops >= maxHops)
            throw NetworkException(url, "too many redirects (the limit is " + ::std::to_string(maxHops) + ")");
        ::std::string next, nextScheme, nextHost;
        long nextPort = 0;
        if (!_resolve_location(url, _header_value(headers, "Location"), next) || !_url_parts(next, nextScheme, nextHost, nextPort))
            throw NetworkException(url, "the server sent a redirect to a location that is not a valid URL");
        if (nextScheme != "http" && nextScheme != "https")
            throw NetworkException(url, "refusing a redirect to a '" + nextScheme + "' URL: only http and https are followed");
        if (startedHttps && nextScheme != "https")
            throw NetworkException(url, "refusing a redirect from https to http: it would send the request in cleartext");
        bool toGet = (status == 303 && method != "HEAD" && method != "GET")
                  || ((status == 301 || status == 302) && method == "POST");
        if (toGet) {
            method = "GET";
            _set_method_body(curl, "GET", "");
        }
        if (headersKept && callerHeaders
                && !(_same_site(host, nextHost) && _same_port(scheme, port, nextScheme, nextPort))) {
            headersKept = false;
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, static_cast<struct curl_slist*>(nullptr));
        } else if (headersKept && callerHeaders && nextHost != host && !ownedHeaders) {
            // the headers stay (same site), but the HOST has
            // changed, and a `Host:` header the caller wrote names the old one — sent on,
            // it asks the new server for the wrong virtual host. libcurl's own following
            // drops a custom Host on a new host; following by hand has to as well. The
            // rest of the list is kept, in a copy this struct owns.
            bool hasHost = false;
            for (const struct curl_slist* h = sentHeaders; h; h = h->next)
                if (h->data && _lower(::std::string(h->data).substr(0, 5)) == "host:") hasHost = true;
            if (hasHost) {
                struct curl_slist* copy = nullptr;
                for (const struct curl_slist* h = sentHeaders; h; h = h->next) {
                    if (!h->data || _lower(::std::string(h->data).substr(0, 5)) == "host:") continue;
                    struct curl_slist* grown = curl_slist_append(copy, h->data);
                    if (!grown) { curl_slist_free_all(copy); throw NetworkException(url, "out of memory building the request headers"); }
                    copy = grown;
                }
                ownedHeaders = copy;       // may be null: Host was the only header
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, ownedHeaders);
            }
        }
        url = next; host = nextHost; scheme = nextScheme; port = nextPort; ++hops;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    }
};

// How long to wait before retry number `attempt` (0-based), in milliseconds — one rule
// for the blocking and the async paths. The caller's retryBackoffMs doubles each attempt;
// a Retry-After header from the server, in seconds, replaces it. Either way at most 2
// minutes.
int64_t _retry_backoff_ms(const HTTPOptions& o, int64_t attempt, long http_code,
                          const ::std::vector<::std::string>& resp_headers) {
    // ADV-§3 Low: `<< attempt` is UB once attempt >= 63 (shift >= width). Clamp
    // the shift and cap the result at 2 minutes.
    int sh = attempt < 0 ? 0 : (attempt > 20 ? 20 : (int)attempt);
    int64_t backoff = (o.retryBackoffMs > 0)
        ? ::std::min<int64_t>(::std::min<int64_t>(o.retryBackoffMs, 120000) << sh, 120000) : 0;   // exponential by default
    HTTPResponse probe((int64_t)http_code, "", resp_headers);      // reuse header() for Retry-After
    ::std::string ra = probe.header("Retry-After");
    if (!ra.empty()) {
        //  the value is the SERVER's. `s * 1000` overflowed for
        // a large one (undefined behaviour): an optimised build dropped the 2-minute
        // cap and slept for centuries. Compare against the cap before multiplying.
        try { long s = ::std::stol(ra); if (s > 0) backoff = (s >= 120) ? 120000 : (int64_t)s * 1000; }
        catch (...) { /* HTTP-date form, or out of range: fall back to exponential backoff */ }
    }
    return backoff;
}

// The pause between retry attempts. Sleeps in short slices so a CancelToken set while
// the request is backing off takes effect at once (the progress callback that normally
// notices it only runs during a transfer).
void _backoff_sleep(int64_t ms, const HTTPOptions& o, const ::std::string& url) {
    auto until = ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(ms);
    while (true) {
        if (o.cancelToken && o.cancelToken->cancelled.load())
            throw CancelledException(url, "request cancelled");
        auto now = ::std::chrono::steady_clock::now();
        if (now >= until) return;
        auto left = ::std::chrono::duration_cast<::std::chrono::milliseconds>(until - now);
        ::std::this_thread::sleep_for(::std::min<::std::chrono::milliseconds>(left + ::std::chrono::milliseconds(1),
                                                                             ::std::chrono::milliseconds(50)));
    }
}

// ── generic streaming (StreamSink) ────────────────────────────────────────────

struct GenericStreamCtx {
    ::std::shared_ptr<StreamSink> sink;
    CURL* curl;
    ::std::vector<::std::string> headers;   // headers of the latest response seen
    bool delivered = false;                 // onStatus + onHeader already sent?
    int64_t limit = 0;                      // 0 = unlimited
    int64_t received = 0;
    bool exceeded = false;
    ::std::exception_ptr pending;           // a sink exception caught inside a C callback
    // A response that is not the one the caller will get — a redirect about to be
    // followed, or a retryable status with attempts left — is read and dropped: the
    // sink hears only about the final response.
    const Redirector* redirector = nullptr;
    int64_t retriesLeft = 0;
    bool decided = false, swallow = false;
    int64_t swallowed = 0;                  // bytes of the current dropped response
};

bool _swallow_this_response(GenericStreamCtx* ctx) {
    if (!ctx->decided) {
        long code = 0;
        curl_easy_getinfo(ctx->curl, CURLINFO_RESPONSE_CODE, &code);
        ctx->swallow = (ctx->redirector && ctx->redirector->followable(code, ctx->headers))
                    || (ctx->retriesLeft > 0 && _retryable_status(code));
        ctx->decided = true;
    }
    return ctx->swallow;
}

size_t stream_header_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    GenericStreamCtx* ctx = static_cast<GenericStreamCtx*>(userp);
    size_t n = size * nmemb;
    ::std::string h(ptr, n);
    while (!h.empty() && (h.back() == '\r' || h.back() == '\n')) h.pop_back();
    if (h.rfind("HTTP/", 0) == 0) ctx->headers.clear();  // a (new) response starts: drop any 3xx hop's headers
    else if (!h.empty())          ctx->headers.push_back(h);
    return n;
}

// Deliver status + headers to the sink exactly once, just before the first body
// byte (or at end, for an empty body). Uses the final effective status.
void _deliver_head(GenericStreamCtx* ctx) {
    if (ctx->delivered) return;
    long code = 0;
    curl_easy_getinfo(ctx->curl, CURLINFO_RESPONSE_CODE, &code);
    ctx->delivered = true;                  // set first: a throwing sink is not called twice
    ctx->sink->onStatus((int64_t)code);
    for (const auto& h : ctx->headers) ctx->sink->onHeader(h);
}

// onStatus/onHeader/onChunk are Yeet code and may throw. An
// exception must not unwind through libcurl's C frames (undefined behaviour, and it
// skipped the cleanup after perform), so it is caught here, stashed, and the transfer
// aborted; streamRequest rethrows it from a C++ frame — the arrangement
// SSEParser::stream_cb has had.
size_t stream_write_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    GenericStreamCtx* ctx = static_cast<GenericStreamCtx*>(userp);
    size_t n = size * nmemb;
    if (_swallow_this_response(ctx)) {
        // dropped is not free — a redirect or a 503 with an endless
        // body would be read for ever, past the cap the caller set. It counts.
        ctx->swallowed += (int64_t)n;
        if (ctx->limit > 0 && ctx->swallowed > ctx->limit) { ctx->exceeded = true; return 0; }
        return n;
    }
    try {
        _deliver_head(ctx);
        if (ctx->limit > 0 && ctx->received + (int64_t)n > ctx->limit) {
            ctx->exceeded = true;
            return 0;   // abort the transfer
        }
        ctx->received += (int64_t)n;
        ctx->sink->onChunk(::std::string(ptr, n));
    } catch (...) {
        ctx->pending = ::std::current_exception();
        return 0;       // abort the transfer; rethrown after curl_easy_perform
    }
    return n;
}

// ── stream-to-file download ───────────────────────────────────────────────────

struct FileWriteCtx {
    int fd;
    CURL* curl;
    int64_t limit;
    int64_t written;
    bool exceeded;
    bool checked;        // response status looked at yet?
    bool discard;        // an error response: its body is not the file the caller asked for
    int  write_errno;    // non-zero once a write to disk has failed
};

size_t file_write_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    FileWriteCtx* ctx = static_cast<FileWriteCtx*>(userp);
    size_t n = size * nmemb;
    if (!ctx->checked) {
        long code = 0;
        curl_easy_getinfo(ctx->curl, CURLINFO_RESPONSE_CODE, &code);
        ctx->discard = !(code >= 200 && code < 300);
        ctx->checked = true;
    }
    if (ctx->limit > 0 && ctx->written + (int64_t)n > ctx->limit) {
        ctx->exceeded = true;
        return 0;
    }
    ctx->written += (int64_t)n;
    if (ctx->discard) return n;
    // check every write. The ofstream this replaced was never
    // examined, so a full disk produced a truncated file and a normal return.
    size_t off = 0;
    while (off < n) {
        ssize_t w = ::write(ctx->fd, ptr + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ctx->write_errno = errno;
            return 0;   // abort the transfer
        }
        off += static_cast<size_t>(w);
    }
    return n;
}

// Closes the download's file descriptor and removes its temporary file on every exit
// that did not complete the download.
struct DownloadFile {
    int fd = -1;
    ::std::string tmp;       // non-empty while a temporary file exists
    DownloadFile() = default;
    DownloadFile(const DownloadFile&) = delete;
    DownloadFile& operator=(const DownloadFile&) = delete;
    int closeFd() { int r = 0; if (fd >= 0) { r = ::close(fd); fd = -1; } return r; }
    void discardTmp() { if (!tmp.empty()) { ::unlink(tmp.c_str()); tmp.clear(); } }
    ~DownloadFile() { closeFd(); discardTmp(); }
};

}  // namespace

HTTPResponse HTTPImpl::request(const ::std::string& method, const ::std::string& url, const ::std::string& body , const ::std::vector<::std::string>& extra_headers, ::std::shared_ptr<HTTPOptions> opts ) {
    HTTPOptions defaults;
    const HTTPOptions& o = opts ? *opts : defaults;

    SlistGuard hdrs;                       // before the handle: destroyed after it
    EasyGuard easy(curl_easy_init());
    CURL* curl = easy.h;
    if (!curl) throw NetworkException(url, "Failed to initialise libcurl");

    ::std::string resp_body;
    ::std::vector<::std::string> resp_headers;
    WriteCtx wctx{&resp_body, o.maxResponseBytes, false};

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_capped);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, collect_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp_headers);
    _apply_common_options(curl, o, url);

    _set_method_body(curl, method, body);
    for (const auto& h : extra_headers) hdrs.list = _append_header_checked(hdrs.list, h, url);
    if (hdrs.list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs.list);

    // Perform. Each hop of a redirect is its own transfer on the same handle (so the
    // connection and cookies carry over); each transfer is retried on a transient
    // failure, up to opts.retries times over the whole call.
    Redirector redir(o, url, method, hdrs.list);
    CURLcode res = CURLE_OK;
    long http_code = 0;
    int64_t attempt = 0;
    while (true) {
        while (true) {
            resp_body.clear();
            resp_headers.clear();
            wctx.exceeded = false;
            res = curl_easy_perform(curl);
            http_code = 0;
            if (res == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

            if (res == CURLE_OK && !_retryable_status(http_code)) break;   // clean, final response
            if (attempt >= o.retries || !_is_transient(res, http_code)) break;
            if (!_is_idempotent_method(redir.method)) break;   // F-4: never auto-retry POST/PATCH

            int64_t backoff = _retry_backoff_ms(o, attempt, http_code, resp_headers);
            if (backoff > 0) _backoff_sleep(backoff, o, redir.url);   // throws CancelledException if cancelled meanwhile
            ++attempt;
        }
        if (res != CURLE_OK || !redir.followable(http_code, resp_headers)) break;
        redir.advance(curl, http_code, resp_headers);
    }

    if (res != CURLE_OK) {
        ::std::string msg = wctx.exceeded ? ("response exceeded maxResponseBytes (" + ::std::to_string(o.maxResponseBytes) + ")")
                                          : ::std::string(curl_easy_strerror(res));
        if (wctx.exceeded) throw NetworkException(redir.url, msg);
        _throw_classified(res, redir.url, msg);
    }
    return HTTPResponse((int64_t)http_code, resp_body, resp_headers);
}

namespace {

void _sse_append_utf8(::std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Reads 4 hex digits at line[pos]; returns false if they aren't there.
bool _sse_read_hex4(const ::std::string& line, size_t pos, uint32_t& out) {
    if (pos + 4 > line.size()) return false;
    uint32_t v = 0;
    for (size_t k = 0; k < 4; ++k) {
        char h = line[pos + k];
        v <<= 4;
        if      (h >= '0' && h <= '9') v |= static_cast<uint32_t>(h - '0');
        else if (h >= 'a' && h <= 'f') v |= static_cast<uint32_t>(h - 'a' + 10);
        else if (h >= 'A' && h <= 'F') v |= static_cast<uint32_t>(h - 'A' + 10);
        else return false;
    }
    out = v;
    return true;
}

}  // namespace

// Pulls the first `"content": "<string>"` value out of an SSE data line and
// decodes its JSON escapes (\n \t \r \b \f \" \\ \/ and \uXXXX, including
// UTF-16 surrogate pairs, to UTF-8). Whitespace is allowed around the colon.
// A "content" key whose value isn't a string (e.g. null) is skipped.
::std::string SSEParser::extract_content(const ::std::string& line) {
    static const ::std::string key = "\"content\"";
    size_t search = 0;
    while (true) {
        size_t pos = line.find(key, search);
        if (pos == ::std::string::npos) return "";
        search = pos + key.size();
        pos = search;
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
        if (pos >= line.size() || line[pos] != ':') continue;   // not a key
        ++pos;
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
        if (pos >= line.size() || line[pos] != '"') continue;   // not a string value
        ++pos;
        ::std::string result;
        while (pos < line.size()) {
            char c = line[pos++];
            if (c == '"') return result;                          // closing quote
            if (c != '\\' || pos >= line.size()) { result += c; continue; }
            char esc = line[pos++];
            switch (esc) {
                case 'n':  result += '\n'; break;
                case 't':  result += '\t'; break;
                case 'r':  result += '\r'; break;
                case 'b':  result += '\b'; break;
                case 'f':  result += '\f'; break;
                case '"':  result += '"';  break;
                case '\\': result += '\\'; break;
                case '/':  result += '/';  break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!_sse_read_hex4(line, pos, cp)) { result += "\\u"; break; }
                    pos += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        uint32_t lo = 0;
                        if (pos + 6 <= line.size() && line[pos] == '\\' && line[pos + 1] == 'u'
                            && _sse_read_hex4(line, pos + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            pos += 6;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            cp = 0xFFFD;   // unpaired high surrogate
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFD;       // unpaired low surrogate
                    }
                    _sse_append_utf8(result, cp);
                    break;
                }
                default:   result += '\\'; result += esc; break;
            }
        }
        return result;   // unterminated string: return what was read
    }
}

void SSEParser::process_line(const ::std::string& line) {
    // The SSE format makes the space after the colon optional ("data:x" == "data: x").
    if (line.compare(0, 5, "data:") != 0) return;
    size_t at = 5;
    if (at < line.size() && line[at] == ' ') ++at;
    ::std::string payload = line.substr(at);
    if (payload == "[DONE]") { finish(); return; }
    ::std::string text = extract_content(payload);
    if (!text.empty()) handler->onChunk(text);
}

// Tell the handler the stream is over — once, whether that was the [DONE] sentinel or
// the end of the transfer.
void SSEParser::finish() {
    if (done_sent) return;
    done_sent = true;
    handler->onDone();
}

size_t SSEParser::stream_cb(char* ptr, size_t size, size_t nmemb, SSEParser* ctx) {
    size_t total = size * nmemb;
    // bound the carry — a server that streams bytes without a
    // newline must not grow it without limit. Returning < total aborts the transfer.
    if ((int64_t)(ctx->carry.size() + total) > ctx->carry_limit) {
        ctx->overflowed = true;
        return 0;
    }
    ctx->carry.append(ptr, total);
    // Process all complete lines in carry. process_line calls into the Yeet handler
    // (onChunk/onDone); a Yeet exception must NOT unwind through this C callback, so
    // catch it, stash it, and abort — HTTPStream::stream rethrows after perform.
    size_t start = 0;
    try {
        while (true) {
            auto nl = ctx->carry.find('\n', start);
            if (nl == ::std::string::npos) break;
            ::std::string line = ctx->carry.substr(start, nl - start);
            // Strip trailing \r
            if (!line.empty() && line.back() == '\r') line.pop_back();
            ctx->process_line(line);
            start = nl + 1;
        }
    } catch (...) {
        ctx->pending = ::std::current_exception();
        ctx->carry.clear();
        return 0;
    }
    ctx->carry = ctx->carry.substr(start);  // keep partial line
    return total;
}

namespace {
struct SseCtx {
    SSEParser* parser;
    CURL* curl;
    const Redirector* redirector;
    ::std::vector<::std::string> headers;
};
// libcurl-shaped entry to SSEParser::stream_cb (whose user-data parameter is typed). A
// redirect that is about to be followed has a body too; it is not part of the stream.
size_t sse_write_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    SseCtx* c = static_cast<SseCtx*>(userp);
    long code = 0;
    curl_easy_getinfo(c->curl, CURLINFO_RESPONSE_CODE, &code);
    if (c->redirector->followable(code, c->headers)) return size * nmemb;
    return SSEParser::stream_cb(ptr, size, nmemb, c->parser);
}
}  // namespace

void HTTPStream::stream(const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& extra_headers, ::std::shared_ptr<StreamHandler> handler) {
    // a nil handler was dereferenced on the first chunk —
    // a segfault, from Yeet code that passed nil. Say so instead, before any request.
    if (!handler) throw NetworkException(url, "HTTPStream.stream: the handler is nil");

    SlistGuard hdrs;                       // before the handle: destroyed after it
    EasyGuard easy(curl_easy_init());
    CURL* curl = easy.h;
    if (!curl) throw NetworkException(url, "Failed to initialise libcurl");

    SSEParser parser;
    parser.handler = handler;

    // this path previously set FOLLOWLOCATION/TIMEOUT by hand
    // and skipped _apply_common_options entirely — so it had none of the hardening
    // the other request paths got: no http/https protocol allow-list (file://,
    // gopher:// were accepted), an unbounded redirect cap, no NOSIGNAL, no stall
    // detection. Route it through the shared options like streamRequest/download do.
    // A default options block preserves the old 120s overall cap.
    HTTPOptions o; o.timeoutMs = 120000;

    for (const auto& h : extra_headers) hdrs.list = _append_header_checked(hdrs.list, h, url);
    Redirector redir(o, url, "POST", hdrs.list);
    SseCtx sctx{&parser, curl, &redir, {}};

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    _set_method_body(curl, "POST", body);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sse_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, collect_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &sctx.headers);
    // Disable Nagle — get chunks as soon as they arrive
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    _apply_common_options(curl, o, url);
    if (hdrs.list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs.list);

    CURLcode res = CURLE_OK;
    long http_code = 0;
    while (true) {
        sctx.headers.clear();
        res = curl_easy_perform(curl);
        http_code = 0;
        if (res == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        if (res != CURLE_OK || parser.pending || parser.overflowed) break;
        if (!redir.followable(http_code, sctx.headers)) break;
        redir.advance(curl, http_code, sctx.headers);
    }

    // A Yeet handler exception caught in the C callback is rethrown here, in a C++
    // frame, instead of unwinding through libcurl (audit #4b).
    if (parser.pending) ::std::rethrow_exception(parser.pending);
    if (parser.overflowed)
        throw NetworkException(redir.url, "stream response exceeded the line-carry cap (no newline within "
                                          + ::std::to_string(parser.carry_limit) + " bytes)");
    if (res != CURLE_OK)
        _throw_classified(res, redir.url, curl_easy_strerror(res));   // a timeout is a TimeoutException here too (T-5)

    // an error response (a 401 for a bad key, a 500) carries no
    // "data:" lines, so it used to look exactly like an empty reply — a normal return,
    // no chunks, no onDone. Report it, with the status and the start of the body.
    if (!(http_code >= 200 && http_code < 300)) {
        ::std::string detail = parser.carry.substr(0, 200);
        for (char& ch : detail) if (ch == '\r' || ch == '\n') ch = ' ';
        throw NetworkException(redir.url, detail.empty() ? ::std::string("stream request failed")
                                                         : "stream request failed: " + detail, (int64_t)http_code);
    }
    // A last line the server did not terminate with a newline is still a line; and the
    // end of the transfer is the end of the stream even without a [DONE] sentinel.
    // Both run here, in a C++ frame, so a handler exception propagates normally.
    if (!parser.carry.empty()) {
        ::std::string last = parser.carry;
        parser.carry.clear();
        if (last.back() == '\r') last.pop_back();
        parser.process_line(last);
    }
    parser.finish();
}

void HTTPStream::streamRequest(const ::std::string& method, const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& extra_headers, ::std::shared_ptr<HTTPOptions> opts, ::std::shared_ptr<StreamSink> sink) {
    // Streaming defaults: no total timeout, no stall limit and no size cap — a long-lived
    // stream must not be guillotined by the 30s request default, a quiet one by the 60s
    // stall default, or a long one by the 128 MiB cap, which exists to bound what a
    // BUFFERED response may hold in memory and has nothing to bound here (second review
    // R-2). A caller can still set any of them on an options object.
    HTTPOptions defaults; defaults.timeoutMs = 0; defaults.stallTimeoutMs = 0; defaults.maxResponseBytes = 0;
    const HTTPOptions& o = opts ? *opts : defaults;
    if (!sink) throw NetworkException(url, "HTTPStream.streamRequest: the sink is nil");   // U-1, as above

    SlistGuard hdrs;                       // before the handle: destroyed after it
    EasyGuard easy(curl_easy_init());
    CURL* curl = easy.h;
    if (!curl) throw NetworkException(url, "Failed to initialise libcurl");

    for (const auto& h : extra_headers) hdrs.list = _append_header_checked(hdrs.list, h, url);
    Redirector redir(o, url, method, hdrs.list);

    GenericStreamCtx ctx;
    ctx.sink  = sink;
    ctx.curl  = curl;
    ctx.limit = o.maxResponseBytes;
    ctx.redirector = &redir;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, stream_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, stream_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);   // deliver chunks as soon as they arrive
    _apply_common_options(curl, o, url);

    _set_method_body(curl, method, body);
    if (hdrs.list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs.list);

    // `retries` applies here as far as it can: an attempt is retried
    // while the sink has heard NOTHING of it — a transport failure before the response,
    // or a retryable status, whose body is read and dropped. Once a status or a chunk
    // has reached the sink, the stream is the caller's and a failure is theirs to see.
    CURLcode res = CURLE_OK;
    long http_code = 0;
    int64_t attempt = 0;
    while (true) {
        while (true) {
            ctx.headers.clear();
            ctx.received = 0;
            ctx.swallowed = 0;
            ctx.decided = ctx.swallow = false;
            ctx.retriesLeft = o.retries - attempt;
            res = curl_easy_perform(curl);
            http_code = 0;
            if (res == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
            if (ctx.pending || ctx.delivered) break;                       // the sink is involved: no retry
            if (res == CURLE_OK && !_retryable_status(http_code)) break;
            if (attempt >= o.retries || ctx.exceeded || !_is_transient(res, http_code)) break;
            if (!_is_idempotent_method(redir.method)) break;   // F-4: never auto-retry a non-idempotent method
            int64_t backoff = _retry_backoff_ms(o, attempt, http_code, ctx.headers);
            if (backoff > 0) _backoff_sleep(backoff, o, redir.url);
            ++attempt;
        }
        if (ctx.pending || ctx.delivered || res != CURLE_OK) break;
        if (!redir.followable(http_code, ctx.headers)) break;
        redir.advance(curl, http_code, ctx.headers);
    }

    // A sink exception caught in the C callback is rethrown here, from a C++ frame
    //the guards above release the handle and the header list.
    if (ctx.pending) ::std::rethrow_exception(ctx.pending);
    if (res != CURLE_OK) {
        ::std::string msg = ctx.exceeded ? ("response exceeded maxResponseBytes (" + ::std::to_string(o.maxResponseBytes) + ")")
                                         : ::std::string(curl_easy_strerror(res));
        if (ctx.exceeded) throw NetworkException(redir.url, msg);
        _throw_classified(res, redir.url, msg);   // transport failure: typed, as the non-streaming path
    }
    _deliver_head(&ctx);   // a bodyless response (e.g. 204) still gets its status + headers
    sink->onDone();
}

// H-3. The download used to open the target with truncation before
// connecting and never looked at a write result, so:
//   - a full disk returned normally with a short file;
//   - an error response (a 404 page) was written into the target;
//   - a refused connection left a file that already existed at 0 bytes.
// Now the body goes to a temporary file beside the target, every write is checked, and
// the target is replaced (one rename) only by a complete 2xx download. An error
// response's body is not written at all; the caller still gets its status and headers.
// A target that exists and is not a regular file (a device, a FIFO, a symlink) cannot
// be replaced by rename, so it is written in place as before — with the write checks.
HTTPResponse HTTPStream::downloadToFile(const ::std::string& url, const ::std::string& filePath, ::std::shared_ptr<HTTPOptions> opts) {
    // A large download must not hit the 30s default — nor the 128 MiB cap, which bounds
    // what a BUFFERED response may hold in memory; this one goes to disk (second review
    // R-2). A caller can still set either on an options object.
    HTTPOptions defaults; defaults.timeoutMs = 0; defaults.maxResponseBytes = 0;
    const HTTPOptions& o = opts ? *opts : defaults;

    DownloadFile file;
    struct stat st;
    bool exists  = (::lstat(filePath.c_str(), &st) == 0);
    bool inPlace = exists && !S_ISREG(st.st_mode);
    if (!inPlace) {
        // A new file gets the usual 0666-minus-umask; a replacement keeps the mode of
        // the file it replaces. O_EXCL: never write through a name someone else made.
        static ::std::atomic<uint64_t> seq{0};
        ::std::string tmp = filePath + ".part-" + ::std::to_string((long long)::getpid()) + "-"
                          + ::std::to_string((unsigned long long)seq.fetch_add(1));
        mode_t mode = exists ? (st.st_mode & 0777) : 0666;
        file.fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
        if (file.fd >= 0) {
            file.tmp = tmp;
            // open() takes the umask off `mode`, so under umask 022 a 0664 file came back
            // 0644. The mode of an existing file is not the umask's
            // business; set it outright. The setuid/setgid/sticky bits are not carried
            // over: the content is new.
            if (exists) (void)::fchmod(file.fd, st.st_mode & 0777);
        }
        else if (exists)  inPlace = true;   // e.g. a writable file in a read-only directory
    }
    if (inPlace) file.fd = ::open(filePath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (file.fd < 0) throw NetworkException(url, "cannot open file for download: " + filePath);

    EasyGuard easy(curl_easy_init());
    CURL* curl = easy.h;
    if (!curl) throw NetworkException(url, "Failed to initialise libcurl");

    ::std::vector<::std::string> resp_headers;
    FileWriteCtx fctx{file.fd, curl, o.maxResponseBytes, 0, false, false, false, 0};

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, file_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, collect_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp_headers);
    _apply_common_options(curl, o, url);

    // Redirect hops and retries. Nothing
    // has been handed to the caller until the rename below, so every attempt starts the
    // file again from empty.
    Redirector redir(o, url, "GET", nullptr);
    CURLcode res = CURLE_OK;
    long http_code = 0;
    int64_t attempt = 0;
    while (true) {
        while (true) {
            resp_headers.clear();
            fctx.written = 0; fctx.exceeded = false; fctx.checked = false; fctx.discard = false;
            if (::ftruncate(file.fd, 0) != 0 && errno != EINVAL) fctx.write_errno = errno;   // EINVAL: not a regular file
            ::lseek(file.fd, 0, SEEK_SET);
            res = curl_easy_perform(curl);
            http_code = 0;
            if (res == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
            if (fctx.write_errno || fctx.exceeded) break;
            if (res == CURLE_OK && !_retryable_status(http_code)) break;
            if (attempt >= o.retries || !_is_transient(res, http_code)) break;
            if (!_is_idempotent_method(redir.method)) break;   // F-4: download is GET, so this stays retryable
            int64_t backoff = _retry_backoff_ms(o, attempt, http_code, resp_headers);
            if (backoff > 0) _backoff_sleep(backoff, o, redir.url);
            ++attempt;
        }
        if (fctx.write_errno || res != CURLE_OK || !redir.followable(http_code, resp_headers)) break;
        redir.advance(curl, http_code, resp_headers);
    }
    // Reach the disk before the rename makes this the file: a crash just after must not
    // leave the target as an empty name. (EINVAL/EROFS: a target that cannot be synced.)
    if (!fctx.write_errno && res == CURLE_OK && ::fsync(file.fd) != 0 && errno != EINVAL && errno != EROFS)
        fctx.write_errno = errno;
    int close_rc = file.closeFd();
    int close_errno = errno;

    if (fctx.write_errno)
        throw NetworkException(url, "cannot write the download to " + filePath + ": " + ::std::strerror(fctx.write_errno));
    if (res != CURLE_OK) {
        ::std::string msg = fctx.exceeded ? ("response exceeded maxResponseBytes (" + ::std::to_string(o.maxResponseBytes) + ")")
                                          : ::std::string(curl_easy_strerror(res));
        if (fctx.exceeded) throw NetworkException(url, msg);
        _throw_classified(res, url, msg);
    }
    if (close_rc != 0)
        throw NetworkException(url, "cannot write the download to " + filePath + ": " + ::std::strerror(close_errno));

    bool ok = (http_code >= 200 && http_code < 300);
    if (!file.tmp.empty()) {
        if (!ok) {
            file.discardTmp();                     // the target is left exactly as it was
        } else if (::rename(file.tmp.c_str(), filePath.c_str()) != 0) {
            int e = errno;
            throw NetworkException(url, "cannot move the finished download to " + filePath + ": " + ::std::strerror(e));
        } else {
            file.tmp.clear();                      // it is the target now
        }
    }
    return HTTPResponse((int64_t)http_code, "", resp_headers);
}

// ── URL / query / form helpers ────────────────────────────────────────────────

namespace {
::std::string _pct_encode(const ::std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    ::std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}
int _hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}  // namespace

::std::string URL::encode(const ::std::string& s) { return _pct_encode(s); }

::std::string URL::decode(const ::std::string& s) {
    ::std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+') {
            out += ' ';
        } else if (c == '%' && i + 2 < s.size()) {
            int h = _hexval(s[i + 1]), l = _hexval(s[i + 2]);
            if (h >= 0 && l >= 0) { out += static_cast<char>((h << 4) | l); i += 2; }
            else out += c;
        } else {
            out += c;
        }
    }
    return out;
}

::std::string URL::query(const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values) {
    ::std::string out;
    size_t n = ::std::min(keys.size(), values.size());
    for (size_t i = 0; i < n; ++i) {
        if (i) out += '&';
        out += _pct_encode(keys[i]);
        out += '=';
        out += _pct_encode(values[i]);
    }
    return out;
}

::std::string URL::withQuery(const ::std::string& url, const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values) {
    ::std::string q = query(keys, values);
    if (q.empty()) return url;
    // The query goes BEFORE any fragment: appended after "#section" it would become
    // part of the fragment, which is never sent to the server.
    size_t hash = url.find('#');
    ::std::string base = url.substr(0, hash);
    ::std::string frag = (hash == ::std::string::npos) ? ::std::string() : url.substr(hash);
    ::std::string sep = (base.find('?') == ::std::string::npos) ? "?" : "&";
    if (!base.empty() && (base.back() == '?' || base.back() == '&')) sep.clear();   // already has its separator
    return base + sep + q + frag;
}

::std::string URL::formBody(const ::std::vector<::std::string>& keys, const ::std::vector<::std::string>& values) {
    return query(keys, values);   // x-www-form-urlencoded has the same k=v&… shape
}

// ── Async core: a curl_multi driven by the shared EventLoop ───────────────────

namespace {

using ::Yeet::Foundation::EventLoop::EventLoop;
using ::Yeet::Foundation::EventLoop::IoInterest;

size_t async_write_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    AsyncRequest* r = static_cast<AsyncRequest*>(userp);
    size_t n = size * nmemb;
    if (r->_limit > 0 && static_cast<int64_t>(r->body.size() + n) > r->_limit) { r->_exceeded = true; return 0; }
    r->body.append(ptr, n);
    return n;
}
size_t async_header_cb(char* ptr, size_t size, size_t nmemb, void* userp) {
    AsyncRequest* r = static_cast<AsyncRequest*>(userp);
    size_t n = size * nmemb;
    ::std::string h(ptr, n);
    while (!h.empty() && (h.back() == '\r' || h.back() == '\n')) h.pop_back();
    if (h.rfind("HTTP/", 0) == 0) r->headers.clear();     // drop a redirect hop's headers
    else if (!h.empty())          r->headers.push_back(h);
    return n;
}

// One process-wide multi handle, its fds and timeout multiplexed onto the shared
// EventLoop. curl tells us which sockets to watch (socket_cb -> add/modify/remove
// on the loop) and when it next needs servicing (timer_cb -> a timerfd); we feed
// readiness back via curl_multi_socket_action and reap finished transfers.
class AsyncEngine {
public:
    static AsyncEngine& shared() { static AsyncEngine e; return e; }

    void start(const ::std::shared_ptr<AsyncRequest>& req, const ::std::string& method,
               const ::std::string& body, const ::std::vector<::std::string>& extra_headers) {
        // Guards until the handle is registered: an invalid method or header throws
        // out of here, and used to leak the handle and leave req->_easy dangling.
        SlistGuard hdrs;                       // before the handle: destroyed after it
        EasyGuard guard(curl_easy_init());
        CURL* easy = guard.h;
        if (!easy) { req->failed = true; req->error = "Failed to initialise libcurl"; req->done = true; return; }

        HTTPOptions defaults; defaults.timeoutMs = 30000;
        const HTTPOptions& o = req->_opts ? *req->_opts : defaults;
        req->_limit = o.maxResponseBytes;

        curl_easy_setopt(easy, CURLOPT_URL, req->_url.c_str());
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, async_write_cb);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, req.get());
        curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, async_header_cb);
        curl_easy_setopt(easy, CURLOPT_HEADERDATA, req.get());
        _apply_common_options(easy, o, req->_url);        // timeouts, TLS, redirects, cookies, cancel-token
        // copy_body: this transfer runs later, on the event loop, after the caller's
        // body string is gone.
        _set_method_body(easy, method, body, /*copy_body=*/true);
        for (const auto& h : extra_headers) hdrs.list = _append_header_checked(hdrs.list, h, req->_url);
        if (hdrs.list) curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdrs.list);
        req->_redirect = ::std::make_shared<Redirector>(o, req->_url, method, hdrs.list);

        if (curl_multi_add_handle(_multi, easy) != CURLM_OK) {   // triggers timer_cb — the loop picks it up
            req->failed = true; req->error = "Failed to start the request (curl_multi_add_handle)"; req->done = true;
            return;                            // the guards release the handle and the list
        }
        req->_easy  = guard.release();
        req->_slist = hdrs.release();
        _active[easy] = req;                   // keeps the handle alive until it completes
    }

    int poll(int timeoutMs) { return _loop.runOnce(timeoutMs); }

private:
    AsyncEngine() : _loop(EventLoop::shared()) {
        _multi = curl_multi_init();
        curl_multi_setopt(_multi, CURLMOPT_SOCKETFUNCTION, &AsyncEngine::s_socket_cb);
        curl_multi_setopt(_multi, CURLMOPT_SOCKETDATA, this);
        curl_multi_setopt(_multi, CURLMOPT_TIMERFUNCTION, &AsyncEngine::s_timer_cb);
        curl_multi_setopt(_multi, CURLMOPT_TIMERDATA, this);
        _timerfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        // ref=false: curl's own timeout timer must not keep an idle loop alive.
        _loop.addFd(_timerfd, static_cast<uint32_t>(IoInterest::Read), [this](uint32_t) { onTimer(); }, false);
    }

    static int s_socket_cb(CURL*, curl_socket_t s, int what, void* userp, void*) {
        return static_cast<AsyncEngine*>(userp)->onSocket(s, what);
    }
    static int s_timer_cb(CURLM*, long timeout_ms, void* userp) {
        static_cast<AsyncEngine*>(userp)->armTimer(timeout_ms);
        return 0;
    }

    int onSocket(int fd, int what) {
        if (what == CURL_POLL_REMOVE) {
            if (_fds.erase(fd)) _loop.removeFd(fd);
        } else {
            uint32_t interest = (what == CURL_POLL_IN)  ? static_cast<uint32_t>(IoInterest::Read)
                              : (what == CURL_POLL_OUT) ? static_cast<uint32_t>(IoInterest::Write)
                              : (static_cast<uint32_t>(IoInterest::Read) | static_cast<uint32_t>(IoInterest::Write));
            if (_fds.count(fd)) {
                _loop.modifyFd(fd, interest);
            } else {
                _fds.insert(fd);
                // ref=true: an in-flight transfer's socket keeps the loop alive.
                _loop.addFd(fd, interest, [this, fd](uint32_t ev) { onSocketReady(fd, ev); }, true);
            }
        }
        return 0;
    }

    void onSocketReady(int fd, uint32_t ev) {
        int flags = 0;
        if (ev & static_cast<uint32_t>(IoInterest::Read))   flags |= CURL_CSELECT_IN;
        if (ev & static_cast<uint32_t>(IoInterest::Write))  flags |= CURL_CSELECT_OUT;
        if (ev & static_cast<uint32_t>(IoInterest::Hangup)) flags |= CURL_CSELECT_ERR;   //
        int running = 0;
        curl_multi_socket_action(_multi, fd, flags, &running);
        reap();
    }

    void onTimer() {
        uint64_t ticks; ssize_t rd = ::read(_timerfd, &ticks, sizeof(ticks)); (void)rd;
        int running = 0;
        curl_multi_socket_action(_multi, CURL_SOCKET_TIMEOUT, 0, &running);
        reap();
    }

    void armTimer(long timeout_ms) {
        struct itimerspec its;
        ::memset(&its, 0, sizeof(its));
        if (timeout_ms >= 0) {
            long ms = (timeout_ms == 0) ? 1 : timeout_ms;   // timerfd 0 disarms, so fire in 1ms
            its.it_value.tv_sec  = ms / 1000;
            its.it_value.tv_nsec = (ms % 1000) * 1000000L;
        }
        timerfd_settime(_timerfd, 0, &its, nullptr);         // all-zero its disarms (timeout_ms < 0)
    }

    void reap() {
        int msgs = 0;
        struct CURLMsg* m;
        while ((m = curl_multi_info_read(_multi, &msgs)) != nullptr) {
            if (m->msg != CURLMSG_DONE) continue;
            CURL* easy = m->easy_handle;
            CURLcode res = m->data.result;
            auto it = _active.find(easy);
            ::std::shared_ptr<AsyncRequest> req = (it != _active.end()) ? it->second : nullptr;
            long code = 0;
            if (res == CURLE_OK) curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &code);
            curl_multi_remove_handle(_multi, easy);
            if (req && shouldRetry(*req, res, code)) { scheduleRetry(easy, req, code); continue; }
            if (req && res == CURLE_OK && followRedirect(easy, req, code)) continue;
            finish(easy, req, res, code);
        }
    }

    // `retries` means on the async path what it means on the blocking one. It used to be
    // read by the blocking path only — an async request with retries set just did not
    // retry, and said nothing.
    bool shouldRetry(const AsyncRequest& req, CURLcode res, long code) const {
        if (!req._opts) return false;
        const HTTPOptions& o = *req._opts;
        if (req._attempt >= o.retries) return false;
        if (req._exceeded) return false;                                   // too big will be too big again
        if (o.cancelToken && o.cancelToken->cancelled.load()) return false;
        auto redir = ::std::static_pointer_cast<Redirector>(req._redirect);
        if (redir && !_is_idempotent_method(redir->method)) return false;  // F-4: never auto-retry POST/PATCH
        return _is_transient(res, code);
    }

    void scheduleRetry(CURL* easy, const ::std::shared_ptr<AsyncRequest>& req, long code) {
        int64_t backoff = _retry_backoff_ms(*req->_opts, req->_attempt, code, req->headers);
        ++req->_attempt;
        req->body.clear();
        req->headers.clear();
        req->_exceeded = false;
        if (backoff <= 0) { resubmit(easy, req); return; }
        // Wait on the loop, never by sleeping: a timerfd ticking every 50 ms, so a
        // CancelToken set during the wait is noticed at once (as in the blocking path).
        int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        if (tfd < 0) { resubmit(easy, req); return; }
        struct itimerspec its;
        ::memset(&its, 0, sizeof(its));
        its.it_value.tv_nsec = its.it_interval.tv_nsec = 50 * 1000000L;
        timerfd_settime(tfd, 0, &its, nullptr);
        auto until = ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(backoff);
        // ref=true: a request waiting to retry is in flight, and keeps the loop alive.
        _loop.addFd(tfd, static_cast<uint32_t>(IoInterest::Read), [this, tfd, easy, until](uint32_t) {
            uint64_t ticks; ssize_t rd = ::read(tfd, &ticks, sizeof(ticks)); (void)rd;
            auto it = _active.find(easy);
            ::std::shared_ptr<AsyncRequest> r = (it != _active.end()) ? it->second : nullptr;
            bool cancelled = r && r->_opts && r->_opts->cancelToken && r->_opts->cancelToken->cancelled.load();
            if (r && !cancelled && ::std::chrono::steady_clock::now() < until) return;   // keep waiting
            _loop.removeFd(tfd);
            ::close(tfd);
            if (!r) return;
            if (cancelled) finish(easy, r, CURLE_ABORTED_BY_CALLBACK, 0);
            else           resubmit(easy, r);
        }, true);
    }

    // If the response is a redirect to follow, point the handle at its target and put it
    // back in the multi (the same rules as the blocking path: Redirector). Returns true
    // when the request is no longer this function's caller's to finish.
    bool followRedirect(CURL* easy, const ::std::shared_ptr<AsyncRequest>& req, long code) {
        auto redir = ::std::static_pointer_cast<Redirector>(req->_redirect);
        if (!redir || !redir->followable(code, req->headers)) return false;
        try {
            redir->advance(easy, code, req->headers);
        } catch (const ::std::exception& e) {          // too many hops, a downgrade, a bad Location
            req->failed = true;
            req->error = e.what();
            release(easy, req);
            return true;
        }
        req->body.clear();
        req->headers.clear();
        req->_exceeded = false;
        resubmit(easy, req);
        return true;
    }

    void resubmit(CURL* easy, const ::std::shared_ptr<AsyncRequest>& req) {
        if (curl_multi_add_handle(_multi, easy) != CURLM_OK) {
            req->failed = true; req->error = "Failed to restart the request (curl_multi_add_handle)";
            release(easy, req);
        }
    }

    // Record the outcome on the handle and release the transfer. `easy` is already out
    // of the multi.
    void finish(CURL* easy, const ::std::shared_ptr<AsyncRequest>& req, CURLcode res, long code) {
        if (req) {
            if (res == CURLE_OK) {
                req->statusCode = (int64_t)code;
            } else {
                req->failed = true;
                if (res == CURLE_ABORTED_BY_CALLBACK)   req->error = "request cancelled";
                else if (req->_exceeded)                req->error = "response exceeded maxResponseBytes (" + ::std::to_string(req->_limit) + ")";
                else                                    req->error = curl_easy_strerror(res);
            }
        }
        release(easy, req);
    }

    void release(CURL* easy, ::std::shared_ptr<AsyncRequest> req) {   // by value: outlives the erase below
        if (req && req->_slist) { curl_slist_free_all(static_cast<struct curl_slist*>(req->_slist)); req->_slist = nullptr; }
        curl_easy_cleanup(easy);
        if (req) { req->_easy = nullptr; req->done = true; }   // publish done last
        _active.erase(easy);                                   // drops the engine's ref
    }

    CURLM* _multi = nullptr;
    int    _timerfd = -1;
    EventLoop& _loop;
    ::std::unordered_map<CURL*, ::std::shared_ptr<AsyncRequest>> _active;
    ::std::unordered_set<int> _fds;
};

}  // namespace

// Declared NonNull<AsyncRequest> (null-safety, Option A): these three always construct
// their handle, so the return type now says never-null in a form the compiler checks.
::Yeet::Core::NonNull<AsyncRequest> AsyncHTTP::request(const ::std::string& method, const ::std::string& url, const ::std::string& body, const ::std::vector<::std::string>& headers, ::std::shared_ptr<HTTPOptions> opts) {
    auto req = ::std::make_shared<AsyncRequest>();
    req->_url  = url;
    req->_opts = opts;
    AsyncEngine::shared().start(req, method, body, headers);
    return req;
}
::Yeet::Core::NonNull<AsyncRequest> AsyncHTTP::get(const ::std::string& url) { return request("GET", url, "", {}, nullptr); }
::Yeet::Core::NonNull<AsyncRequest> AsyncHTTP::post(const ::std::string& url, const ::std::string& body) { return request("POST", url, body, {}, nullptr); }
int64_t AsyncHTTP::poll(int64_t timeoutMs) { return (int64_t)AsyncEngine::shared().poll((int)timeoutMs); }
void AsyncHTTP::runUntilDone(::std::shared_ptr<AsyncRequest> req) {
    while (req && !req->done.load()) AsyncEngine::shared().poll(50);
}

}  // namespace Yeet::Net::HTTP
