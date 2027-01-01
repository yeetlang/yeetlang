// test_nonnull.cpp — C++ unit tests for Yeet::Core::NonNull<T> (null-safety, Option A;
// docs/yeet_null_safety_design_v0_1.md §3.2, §12.3).
//
// NonNull<T> is the compiler-checked claim that a shared_ptr<T> return is never null.
// These pin the whole contract a module author and the generator rely on:
//   * construction: implicit from shared_ptr<T> and shared_ptr<Derived>; from another
//     NonNull<Derived>; NOT from nullptr or by default (compile-time, static_assert);
//   * the one invariant: a null shared_ptr aborts loudly at construction (checked in a
//     forked child — the parent must see SIGABRT and the "non-null violation" report);
//   * interop: operator-> / operator* / get(), implicit decay to shared_ptr<T> AND to a
//     base's shared_ptr<U>, .shared(), comparisons against nullptr (constant), another
//     NonNull and a shared_ptr (pointer identity), explicit bool (always true);
//   * copy-only semantics: a moved-from NonNull is still non-null (moves copy);
//   * size: no bigger than a shared_ptr; yeet_make_opt(NonNull) decays to shared_ptr.

#include <catch2/catch_all.hpp>
#include "yeet_core.h"

#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <cstring>
#include <string>
#include <vector>

using namespace ::Yeet::Core;

namespace {

struct Base { virtual ~Base() = default; int v = 1; };
struct Derived : Base { int w = 2; };

NonNull<Base>    makeBase()    { ::std::shared_ptr<Derived> p = ::std::make_shared<Derived>(); return p; }   // shared_ptr<Derived> -> NonNull<Base>
NonNull<Derived> makeDerived() { return NonNull<Derived>{::std::make_shared<Derived>()}; }
int readBase(::std::shared_ptr<Base> b) { return b ? b->v : -1; }

// Run fn() in a forked child with everything it writes to stderr captured. Returns the
// child's termination: (exit code 0..255 for a normal exit, or 256+signo for a signal)
// and the captured stderr text.
struct ChildResult { int status; ::std::string err; };
ChildResult run_child(void (*fn)()) {
    int fds[2];
    if (::pipe(fds) != 0) return {-1, "pipe failed"};
    pid_t pid = ::fork();
    if (pid == 0) {
        ::close(fds[0]);
        ::dup2(fds[1], STDERR_FILENO);
        ::close(fds[1]);
        fn();
        _exit(0);
    }
    ::close(fds[1]);
    ::std::string out; char buf[4096]; ssize_t n;
    while ((n = ::read(fds[0], buf, sizeof(buf))) > 0) out.append(buf, (size_t)n);
    ::close(fds[0]);
    int st = 0; ::waitpid(pid, &st, 0);
    int status = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 256 + WTERMSIG(st) : -1;
    return {status, out};
}

void child_builds_nonnull_from_null() {
    // Catch2 installs its own fatal-signal handlers in the parent; yeet_fail_nonnull resets
    // SIGABRT to default before aborting, so the child dies by plain SIGABRT.
    ::std::shared_ptr<Base> none;
    NonNull<Base> bad{none};          // must not return
    (void)bad;
    _exit(7);                         // reached only if the invariant was not enforced
}

void child_structured_block() {
    ::setenv("YEET_CRASH_STRUCTURED", "1", 1);
    _yeet_install_signals("prog.yeet");
    _yeet_line = 42;
    ::std::shared_ptr<Derived> none;
    NonNull<Derived> bad{none};
    (void)bad;
    _exit(7);
}

}  // namespace

// ── construction ─────────────────────────────────────────────────────────────

TEST_CASE("NonNull — compile-time: no default, no nullptr, sized like a shared_ptr", "[nonnull]") {
    STATIC_REQUIRE(!::std::is_default_constructible_v<NonNull<Base>>);
    STATIC_REQUIRE(!::std::is_constructible_v<NonNull<Base>, ::std::nullptr_t>);
    STATIC_REQUIRE(::std::is_constructible_v<NonNull<Base>, ::std::shared_ptr<Base>>);
    STATIC_REQUIRE(::std::is_constructible_v<NonNull<Base>, ::std::shared_ptr<Derived>>);
    STATIC_REQUIRE(::std::is_constructible_v<NonNull<Base>, NonNull<Derived>>);
    STATIC_REQUIRE(!::std::is_constructible_v<NonNull<Derived>, ::std::shared_ptr<Base>>);   // no downcast
    STATIC_REQUIRE(sizeof(NonNull<Base>) == sizeof(::std::shared_ptr<Base>));
    STATIC_REQUIRE(::std::is_same_v<decltype(yeet_make_opt(::std::declval<NonNull<Base>>())), ::std::shared_ptr<Base>>);
}

TEST_CASE("NonNull — implicit construction from a shared_ptr<T> and a shared_ptr<Derived>", "[nonnull]") {
    auto p = ::std::make_shared<Base>();
    NonNull<Base> a = p;                      // implicit: what `return p;` does in a module
    REQUIRE(a.get() == p.get());
    REQUIRE(a.shared().use_count() == 2);     // one here, one in p — no extra allocation, plain refcount
    NonNull<Base> b = makeBase();             // shared_ptr<Derived> -> NonNull<Base>
    REQUIRE(b->v == 1);
    NonNull<Base> c = makeDerived();          // NonNull<Derived> -> NonNull<Base>
    REQUIRE((*c).v == 1);
}

// ── the invariant ────────────────────────────────────────────────────────────

TEST_CASE("NonNull — a null shared_ptr aborts loudly at construction (yeet_fail_nonnull)", "[nonnull][abort]") {
    ChildResult r = run_child(child_builds_nonnull_from_null);
    REQUIRE(r.status == 256 + SIGABRT);                           // died by SIGABRT, did not reach _exit(7)
    REQUIRE(r.err.find("yeet: non-null violation") != ::std::string::npos);
    REQUIRE(r.err.find("NonNull<") != ::std::string::npos);        // names the pointee type
    REQUIRE(r.err.find("Base") != ::std::string::npos);
    REQUIRE(r.err.find("bug in the native module") != ::std::string::npos);
}

TEST_CASE("NonNull — under `yeet run` the abort emits the structured crash block with cause=nonnull", "[nonnull][abort]") {
    ChildResult r = run_child(child_structured_block);
    REQUIRE(r.status == 256 + SIGABRT);
    REQUIRE(r.err.find("YEET_CRASH signal=SIGABRT cause=nonnull") != ::std::string::npos);
    REQUIRE(r.err.find("type=") != ::std::string::npos);
    REQUIRE(r.err.find("Derived") != ::std::string::npos);
    REQUIRE(r.err.find("line=42 file=prog.yeet") != ::std::string::npos);
    REQUIRE(r.err.find("YEET_STACK_BEGIN") != ::std::string::npos);
}

// ── interop ──────────────────────────────────────────────────────────────────

TEST_CASE("NonNull — reads like a shared_ptr and decays to one (same T and a base)", "[nonnull]") {
    NonNull<Derived> d = makeDerived();
    REQUIRE(d->w == 2);
    REQUIRE((*d).v == 1);
    REQUIRE(d.get() != nullptr);
    REQUIRE(static_cast<bool>(d));
    ::std::shared_ptr<Derived> same = d;      // exact decay
    ::std::shared_ptr<Base>    base = d;      // base decay (shared_ptr<Stream> s = FileStream::open...)
    REQUIRE(same.get() == d.get());
    REQUIRE(base.get() == d.get());
    REQUIRE(readBase(d) == 1);                // passes where a shared_ptr<Base> is expected
    REQUIRE(d.shared().get() == d.get());     // the generator's explicit decay
    ::std::vector<::std::shared_ptr<Base>> v; v.push_back(d);
    REQUIRE(v.size() == 1);
    REQUIRE(yeet_make_opt(d).get() == d.get());
}

TEST_CASE("NonNull — comparisons: nullptr (constant), another NonNull, a shared_ptr", "[nonnull]") {
    NonNull<Base> a = makeBase();
    NonNull<Base> b = a;
    NonNull<Base> c = makeBase();
    ::std::shared_ptr<Base> s = a;
    REQUIRE(a != nullptr);  REQUIRE(nullptr != a);
    REQUIRE_FALSE(a == nullptr);  REQUIRE_FALSE(nullptr == a);
    REQUIRE(a == b);  REQUIRE_FALSE(a != b);
    REQUIRE(a != c);
    REQUIRE(a == s);  REQUIRE(s == a);  REQUIRE_FALSE(a != s);
    REQUIRE(c != s);
    STATIC_REQUIRE(noexcept(a != nullptr));
}

// ── copy-only ────────────────────────────────────────────────────────────────

TEST_CASE("NonNull — moving copies: a moved-from NonNull is still non-null", "[nonnull]") {
    NonNull<Base> a = makeBase();
    Base* raw = a.get();
    NonNull<Base> b = ::std::move(a);         // no move ctor is declared, so this copies
    REQUIRE(a.get() == raw);                  // the source still holds its object
    REQUIRE(b.get() == raw);
    REQUIRE(a.shared().use_count() >= 2);
    NonNull<Base> c = makeBase();
    c = ::std::move(b);                       // assignment: likewise a copy
    REQUIRE(b.get() == raw);
    REQUIRE(c.get() == raw);
}
