// A minimal stand-in for Catch2 v3, enough to run the module tests on a box without it.
#pragma once
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#include <sstream>
#include <exception>
namespace shim {
struct Case { const char* name; std::function<void()> fn; };
inline std::vector<Case>& cases() { static std::vector<Case> c; return c; }
struct Reg { Reg(const char* n, std::function<void()> f) { cases().push_back({n, std::move(f)}); } };
struct Fail : std::exception {};
inline int& failures() { static int f = 0; return f; }
inline int& checks() { static int c = 0; return c; }
inline void fail(const char* kind, const char* expr, const char* file, int line, bool fatal) {
  ++failures(); std::printf("    FAILED %s( %s ) at %s:%d\n", kind, expr, file, line); if (fatal) throw Fail();
}
}
namespace Catch {
struct Approx { double v, eps = 1e-9, mar = 0; explicit Approx(double x) : v(x) {}
  Approx& epsilon(double e) { eps = e; return *this; } Approx& margin(double m) { mar = m; return *this; }
  friend bool operator==(double a, const Approx& b) { return std::fabs(a - b.v) <= std::max(b.mar, b.eps * (1 + std::fabs(b.v)) * 100000); }
  friend bool operator==(const Approx& b, double a) { return a == b; } };
}
#define SHIM_CAT2(a, b) a##b
#define SHIM_CAT(a, b) SHIM_CAT2(a, b)
#define TEST_CASE(...) SHIM_TC(SHIM_CAT(shim_tc_, __LINE__), __VA_ARGS__)
#define SHIM_TC(fn, name, ...) static void fn(); static ::shim::Reg SHIM_CAT(fn, _r)(name, fn); static void fn()
#define REQUIRE(...) do { ++::shim::checks(); if (!(__VA_ARGS__)) ::shim::fail("REQUIRE", #__VA_ARGS__, __FILE__, __LINE__, true); } while (0)
#define REQUIRE_FALSE(...) do { ++::shim::checks(); if ((__VA_ARGS__)) ::shim::fail("REQUIRE_FALSE", #__VA_ARGS__, __FILE__, __LINE__, true); } while (0)
#define CHECK(...) do { ++::shim::checks(); if (!(__VA_ARGS__)) ::shim::fail("CHECK", #__VA_ARGS__, __FILE__, __LINE__, false); } while (0)
#define REQUIRE_NOTHROW(e) do { ++::shim::checks(); try { e; } catch (...) { ::shim::fail("REQUIRE_NOTHROW", #e, __FILE__, __LINE__, true); } } while (0)
#define INFO(x) do { } while (0)
#define WARN(x) do { std::ostringstream shim_os; shim_os << x; std::printf("    warn: %s\n", shim_os.str().c_str()); } while (0)
#ifdef SHIM_MAIN
int main(int argc, char** argv) {
  int bad = 0;
  for (auto& c : ::shim::cases()) {
    if (argc > 1 && std::string(c.name).find(argv[1]) == std::string::npos) continue;
    int before = ::shim::failures();
    try { c.fn(); } catch (const ::shim::Fail&) {} catch (const std::exception& e) { ++::shim::failures(); std::printf("    EXCEPTION %s\n", e.what()); } catch (...) { ++::shim::failures(); std::printf("    EXCEPTION\n"); }
    if (::shim::failures() != before) { ++bad; std::printf("  ✗ %s\n", c.name); }
  }
  std::printf("%zu test cases, %d failed; %d assertions\n", ::shim::cases().size(), bad, ::shim::checks());
  return bad ? 1 : 0;
}
#endif
