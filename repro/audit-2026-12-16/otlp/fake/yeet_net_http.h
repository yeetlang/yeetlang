// A stand-in for Yeet.Net.HTTP's client, so the exporter's own code (timer, locking, lifetime)
// can be built and run on a machine without libcurl headers. It models what the exporter uses:
// a blocking request that takes g_delay_ms, honours the timeout, and unwinds when its
// CancelToken is cancelled (the real client polls the token from libcurl's progress callback).
#pragma once
#include <string>
#include <vector>
#include <memory>
#include <atomic>
#include <thread>
#include <chrono>
#include <stdexcept>
namespace Yeet::Net::HTTP {
struct CancelToken { std::atomic<bool> cancelled{false}; void cancel() { cancelled.store(true); } };
struct HTTPOptions { int64_t timeoutMs=0, connectTimeoutMs=0, stallTimeoutMs=0; bool followRedirects=true; std::shared_ptr<CancelToken> cancelToken; };
struct Resp { int status=200; };
inline std::atomic<int> g_posts{0};
inline std::atomic<int> g_trace_posts{0};
inline std::atomic<int> g_delay_ms{0};
struct HTTPImpl {
  static Resp request(const std::string&, const std::string& url, const std::string&, const std::vector<std::string>&, std::shared_ptr<HTTPOptions> o) {
    ++g_posts; if (url.find("traces") != std::string::npos) ++g_trace_posts;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(g_delay_ms.load());
    const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(o && o->timeoutMs > 0 ? o->timeoutMs : 3600000);
    while (std::chrono::steady_clock::now() < end) {
      if (o && o->cancelToken && o->cancelToken->cancelled.load()) throw std::runtime_error("request cancelled");
      if (std::chrono::steady_clock::now() >= limit) throw std::runtime_error("timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return Resp{};
  }
};
}
