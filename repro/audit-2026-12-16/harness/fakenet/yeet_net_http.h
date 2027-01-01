// A small blocking HTTP/1.1 client over a plain socket, standing in for Yeet.Net.HTTP's
// libcurl client on a machine without libcurl headers. It does what the OTLP exporter asks of
// the real one: POST a body with headers to http://host:port/path, honour the overall timeout,
// refuse to wait once its CancelToken is cancelled, and throw on a refused connection.
#pragma once
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
namespace Yeet::Net::HTTP {
struct CancelToken { std::atomic<bool> cancelled{false}; void cancel() { cancelled.store(true); } };
struct HTTPOptions { int64_t timeoutMs = 0, connectTimeoutMs = 0, stallTimeoutMs = 0; bool followRedirects = true; std::shared_ptr<CancelToken> cancelToken; };
struct Resp { int status = 0; };
struct HTTPImpl {
  static Resp request(const std::string& method, const std::string& url, const std::string& body,
                      const std::vector<std::string>& headers, std::shared_ptr<HTTPOptions> o) {
    const std::string pre = "http://";
    if (url.compare(0, pre.size(), pre) != 0) throw std::runtime_error("unsupported url");
    const size_t slash = url.find('/', pre.size());
    const std::string hostport = url.substr(pre.size(), slash == std::string::npos ? std::string::npos : slash - pre.size());
    const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
    const size_t colon = hostport.find(':');
    const std::string host = hostport.substr(0, colon);
    const int port = colon == std::string::npos ? 80 : std::stoi(hostport.substr(colon + 1));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(o && o->timeoutMs > 0 ? o->timeoutMs : 3600000);
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct Close { int fd; ~Close() { ::close(fd); } } closer{fd};
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_port = htons(static_cast<uint16_t>(port));
    ::inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) throw std::runtime_error("Couldn't connect to server: " + url);
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + hostport + "\r\n";
    for (const auto& h : headers) req += h + "\r\n";
    req += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    for (size_t off = 0; off < req.size();) {
      const ssize_t n = ::send(fd, req.data() + off, req.size() - off, MSG_NOSIGNAL);
      if (n <= 0) throw std::runtime_error("send failed: " + url);
      off += static_cast<size_t>(n);
    }
    std::string resp; char buf[4096];
    for (;;) {
      if (o && o->cancelToken && o->cancelToken->cancelled.load()) throw std::runtime_error("request cancelled: " + url);
      if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("Timeout was reached: " + url);
      pollfd p{fd, POLLIN, 0};
      if (::poll(&p, 1, 20) <= 0) continue;
      const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      resp.append(buf, static_cast<size_t>(n));
      if (resp.find("\r\n\r\n") != std::string::npos) break;
    }
    if (resp.compare(0, 9, "HTTP/1.1 ") != 0) throw std::runtime_error("no response: " + url);
    return Resp{std::stoi(resp.substr(9, 3))};
  }
};
}
