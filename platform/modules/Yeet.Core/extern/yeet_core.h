// yeet_core.h — Yeet Standard Library: Yeet.Core
// Part of the Yeet stdlib: module Yeet.Core, the prelude. Every program includes it first.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once
// A named guard beside the pragma: a compiler ignores `#pragma once` in the main file (clang,
// which gen_manifest and the contract tools run on this header directly), so a header of
// Core's that brings Core in for standalone use (yeet_core_value.h) tests this macro, not
// the pragma. R3: it carries the module prefix and is meant to stay defined.
#define YEET_CORE_H_INCLUDED 1

// The prelude's C++: the runtime (crash reporting, the signal handler), the
// exception hierarchy, NativeHandle (native wad contract R5), YTObject and
// Equatable, Payload, Console and the console streams, the string, number and array
// helpers behind the prelude types' selectors, Entry/YeetMap/YeetSet, Math,
// MutableString, StringBuilder, Match/MatchResult and the regex helper behind
// [String matches:]. The transpiler includes this header first in every
// program, then the header of each module the program imports; every other
// stdlib header, and every native module's, compiles on its own after it
// (contract R3).
//
// Known issues / design notes:
//   - dayOfWeek: ISO 8601 (1=Mon..7=Sun) via ((tm_wday+6)%7)+1 — correct as of v0.80
//   - Bytes(const char*, size_t) constructor added to handle null bytes in binary data

#pragma once


#include <tuple>
#include <iostream>
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <optional>
#include <map>
#include <initializer_list>   // yeet_interpolate
#include <stdexcept>
#include <chrono>
#include <exception>
#include <limits>
#include <cstdio>   // std::exception_ptr — the ask carries the home lane's exception back (Homelane H4)
#include <cstdint>
#include <algorithm>
#include <sstream>
#include <charconv>   // ADV-§2: std::to_chars — shortest round-trip double formatting
#include <type_traits>
#include <typeinfo>
#include <csignal>
#include <pthread.h>   // per-thread stack bounds for the recursion guard

// ---- Yeet Runtime ----

// ---- Additional stdlib headers ----
#include <unordered_map>
#include <unordered_set>
#include <cmath>
#include <random>
#include <fstream>
#include <filesystem>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <deque>
#include <atomic>
#include <climits>
#include <cstring>
#include <cstdlib>
#include <iomanip>
#include <set>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <execinfo.h>
#include <cxxabi.h>

// System headers — included at global scope, never inside a namespace.
#include <csignal>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <cmath>
#include <random>
#include <sys/wait.h>
#include <poll.h>
#include <sys/eventfd.h>   // Lane::wakefd
#include <sys/select.h>  // select, fd_set, FD_* (ConsoleInputStream::readByteTimeout)
#include <cerrno>        // errno, EINTR

// The regex engine behind [String matches:]: Yeet's
// own linear-time Pike VM, header-only, namespace Yeet::Core::regex. Core links
// nothing and this keeps it so; <regex> is no longer included anywhere in Core.
#include "yeet_core_regex.h"
#include "yeet_core_fd.h"   // ADV sweep: CLOEXEC-by-default fd helpers (yeet_open/socket/accept/pipe/fopen)
#include "yeet_core_unicode_width.h"   // TERM-3: String displayWidth / graphemes / truncatedToWidth:

// Yeet API breadcrumb macros for Core's own marked members. Core is included first by every module,
// and some modules define their own YEET_* BEFORE including it (define-before-include). So Core save/
// restores the includer's macros with push_macro/pop_macro: it uses its own definitions internally and
// leaves nothing defined afterward (R3 — no unprefixed macro leaks), while never clobbering a module's.
#pragma push_macro("YEET_API")
#pragma push_macro("YEET_API_AS")
#pragma push_macro("YEET_PROP")
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Core {

using TypeRef = ::std::string;

// ADV-§1 (hash-flood DoS): std::hash<K> is identical across every run of every
// Yeet process, so an attacker who controls map/set keys (JSON object keys, HTTP
// header or query-param names, …) can precompute keys that all fall in one bucket
// and drive insertion/lookup to O(n^2). yeet_hash_seed() is a per-process secret
// read once at first use. Set the environment variable YEET_HASH_SEED to a fixed
// unsigned integer for reproducible runs (tests, debugging); unset, the seed is
// drawn from the system RNG. Output order is unaffected where it is defined
// elsewhere (e.g. DataTree stringifies from its insertion-ordered child vector).
//
// for a STRING key the old scheme computed std::hash<string>
// and *then* XOR-folded the seed in. That does not help: std::hash<string> is a
// fixed, many-to-one MurmurHash variant, and if two strings collide there they
// collide for every seed (the seed is applied after the collision). Public
// seed-independent multicollisions for libstdc++'s string hash exist, so a 3.7 MB
// JSON body could take 17 s to parse. A string key must be hashed with a *keyed*
// function over its bytes — SipHash-2-4 below — so the whole hash depends on the
// secret seed and collisions cannot be precomputed. Integer / pointer / enum keys
// are safe under the old finalizer (splitmix is a bijection, so a seeded mix of an
// identity hash collides only for equal keys), so the generic template keeps it.
inline ::std::uint64_t yeet_hash_seed() {
    static const ::std::uint64_t seed = [] () -> ::std::uint64_t {
        if (const char* e = ::std::getenv("YEET_HASH_SEED")) {
            char* end = nullptr;
            unsigned long long v = ::std::strtoull(e, &end, 10);
            if (end != e) {
                return static_cast<::std::uint64_t>(v);
            }
        }
        ::std::random_device rd;
        return (static_cast<::std::uint64_t>(rd()) << 32) ^ static_cast<::std::uint64_t>(rd());
    }();
    return seed;
}

// The SipHash second key word. Derived from the secret k0 with a strong mix when a
// fixed YEET_HASH_SEED is set (so reproducible runs stay reproducible), otherwise an
// independent random draw.
inline ::std::uint64_t yeet_hash_seed_k1() {
    static const ::std::uint64_t k1 = [] () -> ::std::uint64_t {
        if (::std::getenv("YEET_HASH_SEED")) {
            ::std::uint64_t x = yeet_hash_seed() ^ 0x9e3779b97f4a7c15ULL;
            x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27; x *= 0x94d049bb133111ebULL;
            x ^= x >> 31;
            return x;
        }
        ::std::random_device rd;
        return (static_cast<::std::uint64_t>(rd()) << 32) ^ static_cast<::std::uint64_t>(rd());
    }();
    return k1;
}

// SipHash-2-4 (Aumasson & Bernstein, 2012): a keyed PRF. With a secret 128-bit key
// an attacker cannot construct colliding inputs, which is exactly what defeats
// hash-flooding. Fast enough for the hash-table hot path.
//
// the same function, bit for bit, with fewer
// instructions. The message words were assembled a byte at a time (g++ -O2 does not merge
// that loop into a load) and so was the 0-7 byte tail; both are word loads now, the tail
// as two overlapping ones. 179 -> 133 instructions for a 5-byte key, 887 -> 417 for 64
// bytes. In TIME a key under 8 bytes is unchanged (~12.5 ns: the six rounds are the
// critical path, and they are untouched); 16 bytes is 16% faster, 64 bytes 33%. The rounds
// and the constants are as they were: test_map.cpp pins the function against a
// byte-at-a-time SipHash-2-4 at every tail length.
inline ::std::uint64_t yeet_siphash_load64_(const unsigned char* p) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    ::std::uint64_t m; ::std::memcpy(&m, p, 8); return m;
#else
    ::std::uint64_t m = 0;
    for (int j = 0; j < 8; ++j) m |= static_cast<::std::uint64_t>(p[j]) << (8 * j);
    return m;
#endif
}
inline ::std::uint64_t yeet_siphash_load32_(const unsigned char* p) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    ::std::uint32_t m; ::std::memcpy(&m, p, 4); return m;
#else
    return static_cast<::std::uint64_t>(p[0]) | static_cast<::std::uint64_t>(p[1]) << 8
         | static_cast<::std::uint64_t>(p[2]) << 16 | static_cast<::std::uint64_t>(p[3]) << 24;
#endif
}
inline ::std::uint64_t yeet_siphash(const void* data, ::std::size_t len,
                                    ::std::uint64_t k0, ::std::uint64_t k1) noexcept {
    auto rotl = [](::std::uint64_t x, int b) noexcept { return (x << b) | (x >> (64 - b)); };
    ::std::uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
    ::std::uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
    ::std::uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
    ::std::uint64_t v3 = 0x7465646279746573ULL ^ k1;
    auto round = [&]() noexcept {
        v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32);
        v2 += v3; v3 = rotl(v3, 16); v3 ^= v2;
        v0 += v3; v3 = rotl(v3, 21); v3 ^= v0;
        v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32);
    };
    const unsigned char* in = static_cast<const unsigned char*>(data);
    const ::std::size_t left = len & 7;
    ::std::uint64_t b = static_cast<::std::uint64_t>(len) << 56;
    const unsigned char* end = in + (len - left);
    for (; in != end; in += 8) {
        const ::std::uint64_t m = yeet_siphash_load64_(in);
        v3 ^= m; round(); round(); v0 ^= m;
    }
    // The last 0-7 bytes, little-endian, without a byte loop. 4-7: the first four and the
    // last four, which overlap on equal bytes at equal positions. 1-3: the first, the
    // middle and the last byte (for 1 they are one byte, for 2 the middle is the last).
    if (left >= 4) {
        b |= yeet_siphash_load32_(in) | yeet_siphash_load32_(in + left - 4) << (8 * (left - 4));
    } else if (left > 0) {
        b |= static_cast<::std::uint64_t>(in[0])
           | static_cast<::std::uint64_t>(in[left >> 1]) << (8 * (left >> 1))
           | static_cast<::std::uint64_t>(in[left - 1]) << (8 * (left - 1));
    }
    v3 ^= b; round(); round(); v0 ^= b;
    v2 ^= 0xff; round(); round(); round(); round();
    return v0 ^ v1 ^ v2 ^ v3;
}

// Keyed hash of raw bytes — the one string/byte entry point, shared by
// YeetSeededHash<std::string> and Value::hash so a string and the Value that holds
// it land in the same bucket.
inline ::std::size_t yeet_seeded_hash_bytes(const char* p, ::std::size_t n) noexcept {
    return static_cast<::std::size_t>(yeet_siphash(p, n, yeet_hash_seed(), yeet_hash_seed_k1()));
}

template <class K>
struct YeetSeededHash {
    ::std::size_t operator()(const K& key) const noexcept {
        ::std::uint64_t x = static_cast<::std::uint64_t>(::std::hash<K>{}(key)) ^ yeet_hash_seed();
        x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
        x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
        x ^= x >> 33;
        return static_cast<::std::size_t>(x);
    }
};

// string keys go through the keyed SipHash, not std::hash.
template <>
struct YeetSeededHash<::std::string> {
    ::std::size_t operator()(const ::std::string& key) const noexcept {
        return yeet_seeded_hash_bytes(key.data(), key.size());
    }
};

}  // namespace Yeet::Core

// keep each string key's hash in its table node.
// libstdc++ stores the hash beside the key only when it believes the hash function is slow;
// for a user-supplied hasher it assumes fast, so a Map / Set / DataTree keyed by String ran
// SipHash again over every stored key each time the table grew, and over a NEIGHBOURING key
// whenever a lookup or an erase had to tell where a bucket ends. The second made a lookup's
// cost depend on the seed: a 16-key DataTree read took 38 ns or 62 ns depending on whether
// the key happened to be first in its bucket (6 of 16 seeds were the slow kind).
//
// Two switches, both on the hasher type:
//   __is_fast_hash = false   libstdc++'s documented switch (bits/functional_hash.h, "Users
//       can specialize this"): the table remembers each key's hash — 8 bytes per entry, one
//       SipHash per key for the life of the entry, a stored-hash comparison before any
//       string comparison.
//   __small_size_threshold = 0   an INTERNAL trait (bits/hashtable_policy.h, GCC 12+). With
//       a "slow" hash libstdc++ stops hashing in tables of 20 entries or fewer and compares
//       the key against every entry instead. Measured on the same 16-key read that is 40-63
//       ns (mean 53) against 36-41 (mean 39) with hashing kept, so it is switched off. If a
//       future libstdc++ renames this trait the specialization below stops compiling —
//       loudly, here; deleting it is then safe (only speed is affected) and the Scorecard's
//       memory.datatree_read says what it cost.
// Storing the hash changes the layout of these tables, so every library and program must be
// built against the same header — as the SDK build does. Other standard libraries are
// unaffected (libc++ always stores the hash).
#if defined(__GLIBCXX__)
namespace std {
template <>
struct __is_fast_hash<::Yeet::Core::YeetSeededHash<::std::string>> : public ::std::false_type {};
#if _GLIBCXX_RELEASE >= 12
namespace __detail {
template <>
struct _Hashtable_hash_traits<::Yeet::Core::YeetSeededHash<::std::string>> {
    static constexpr ::std::size_t __small_size_threshold() noexcept { return 0; }
};
}  // namespace __detail
#endif
}  // namespace std
#endif

namespace Yeet::Core {

// Covariance: copy an Array#T (vector<shared_ptr<Derived>>) into an expected
// Array#<Protocol> (vector<shared_ptr<Base>>) element-wise. A conforming Yeet class inherits
// the protocol's C++ base, so shared_ptr<Derived> -> shared_ptr<Base> is an implicit
// per-element upcast; C++ will not convert the vectors wholesale. Yeet collections are value
// types, so the boundary copy is sound. Emitted only by the transpiler's _coerce hook at a
// covariant crossing (never a bare/untyped collection, which is vector<Value>).
template <typename Base, typename Derived>
::std::vector<::std::shared_ptr<Base>>
yeet_array_upcast(const ::std::vector<::std::shared_ptr<Derived>>& src) {
    ::std::vector<::std::shared_ptr<Base>> out;
    out.reserve(src.size());
    for (const auto& e : src) {
        out.push_back(e);
    }
    return out;
}

class Exception : public ::std::runtime_error {
public:
    /// The message this exception was raised with.
    YEET_PROP ::std::string message;
    /// Creates an exception carrying the given message.
    YEET_API_AS("initWithMessage:") explicit Exception(const ::std::string& msg) : ::std::runtime_error(msg), message(msg) {}
    const char* what() const noexcept override { return message.c_str(); }
};

class GuardException : public Exception {
public:
    /// Creates a guard-failure exception carrying the given message.
    YEET_API_AS("initWithMessage:") explicit GuardException(const ::std::string& msg) : Exception(msg) {}
};

// runaway (unbounded) recursion used to exhaust the C++ stack and
// raise SIGSEGV — an uncatchable process kill. With crash-trace instrumentation on (debug
// builds, and release under --keep-crash-trace) the frame guard now throws this BEFORE the
// real stack overflows, so a `catch:(Exception)` can intercept it like any other error.
// Not YEET_API: thrown only from the runtime (the frame guard), and caught like any
// other error through `catch:(Exception)` — a C++ catch by the base. It is deliberately
// not a Core export / prelude name, so it adds no public surface; code that wants to single
// it out can check the message, but the common case is catching it as an Exception.
class StackOverflowException : public Exception {
public:
    explicit StackOverflowException(const ::std::string& msg) : Exception(msg) {}
};

class IndexOutOfBoundsException : public Exception {
public:
    /// The index that was out of range.
    YEET_PROP int64_t index;
    /// The number of elements there were.
    YEET_PROP int64_t count;
    /// Creates an out-of-bounds exception for the given index into a collection of the given size.
    YEET_API_AS("initWithIndex:count:") IndexOutOfBoundsException(int64_t index, int64_t count)
        : Exception("Index " + ::std::to_string(index) + " out of bounds for size " + ::std::to_string(count)),
          index(index), count(count) {}
};

// yeet_narrow_int: a 64-bit Yeet Int handed to a native that takes a C `int`. The
// boundary used to narrow silently (the T5 conversion pass found
// seven such routes, parked in tools/param_types_allowlist.txt). Each of those natives
// now takes int64_t and narrows here: out of int range is a catchable Exception that
// names the parameter, never a wrapped value. Not YEET_API: a C++-side helper.
inline int yeet_narrow_int(int64_t v, const char* what) {
    if (v < INT32_MIN || v > INT32_MAX) {
        throw Exception(::std::string(what) + ": " + ::std::to_string(v) + " is outside the native int range");
    }
    return static_cast<int>(v);
}

class NullReferenceException : public Exception {
public:
    /// Creates a null-reference exception ("Message sent to null").
    YEET_API NullReferenceException() : Exception("Message sent to null") {}
    // C++-side detail (not surfaced as a selector): a queued cross-lane send whose serialized
    // receiver was released before the send ran is a message sent to null —
    // not a special case, not a silent drop.
    explicit NullReferenceException(const ::std::string& detail) : Exception("Message sent to null: " + detail) {}
};

// A send to a receiver that is null. Generated code
// passes the receiver of every send to an object of the program's own classes through
// yeet_nn — except `self`, which is never null. It used to dereference the pointer
// unchecked: a method that read no field then RAN on null and returned a normal value
// (a null `this`, so an optimised build was entitled to do anything), and one that did
// read a field died on a signal that no `catch` could see. Now a nil send is the same
// thing in every build: a NullReferenceException at the send, catchable, with a line.
// The check is one predicted branch on a pointer the call was about to load anyway.
[[noreturn]] __attribute__((noinline, cold)) inline void yeet_nil_send(const char* type, const char* sel) {
    throw NullReferenceException(::std::string("[") + type + " " + sel + "]");
}
template <class P>
__attribute__((always_inline)) inline P&& yeet_nn(P&& p, const char* type, const char* sel) {
    if (__builtin_expect(!p, 0)) {
        yeet_nil_send(type, sel);
    }
    return static_cast<P&&>(p);
}

// yeet_ordered — evaluate operands LEFT TO RIGHT and hand them to a callable, all inside
// ONE full-expression.
//
// Yeet evaluates a send's receiver and arguments, and a binary operator's operands, in
// source order; C++ leaves the order of function arguments unspecified. The generated
// code used to get the order by binding each operand in its own statement of an
// immediately-invoked lambda:
//
//     ([&]() -> decltype(auto) { auto&& _yr = yeet_nn(makeWorker(), …);
//                                auto&& _ya0 = name(); return _yr->greet(_ya0); })()
//
// But a statement is a full-expression, and a temporary dies at the end of the
// full-expression that made it. yeet_nn returns a REFERENCE to its argument, so `_yr`
// referred to a shared_ptr that was destroyed before `_ya0` was evaluated: when nothing
// else owned the object, the method ran on freed memory (`[[self worker] greet:[self
// name]]`, found in an application: `this == nullptr` inside the callee). The same holds
// for any operand that is a reference into a temporary — a field of a fresh object, a
// value returned by reference.
//
// A braced-init-list evaluates its elements in order ([dcl.init.list]/4) and is one
// expression, so here every operand's temporaries live until the call has returned —
// exactly as in the plain `recv->m(args)` the wrapper replaced. The operands are held by
// reference (an lvalue stays that lvalue, so a mutating send still mutates the receiver).
template <class... T>
struct yeet_ordered {
    ::std::tuple<T&&...> _t;
    yeet_ordered(T&&... v) : _t(static_cast<T&&>(v)...) {}
    template <class F>
    decltype(auto) call(F&& f) && { return ::std::apply(static_cast<F&&>(f), ::std::move(_t)); }
};
template <class... T> yeet_ordered(T&&...) -> yeet_ordered<T...>;

// An owner pinned for the length of the enclosing expression: a copy (a shared_ptr, +1),
// as an operand of yeet_ordered.
template <class T>
inline ::std::decay_t<T> yeet_pin(T&& v) { return static_cast<T&&>(v); }

// yeet_hold — what to bind a receiver to when it must be a named local for several
// statements (`auto&& r = yeet_hold(<receiver>);`). A temporary is returned BY VALUE, so
// the `auto&&` extends its life to the end of the block (bound directly, a reference
// returned by yeet_nn would dangle — see yeet_ordered). An lvalue object handle is copied
// (the same object, kept alive even if it was a field of a temporary); any other lvalue
// stays a reference, so a mutating send still reaches it.
template <class T>
inline T yeet_hold(T&& v) { return static_cast<T&&>(v); }
template <class U>
inline ::std::shared_ptr<U> yeet_hold(::std::shared_ptr<U>& v) { return v; }
template <class U>
inline ::std::shared_ptr<U> yeet_hold(const ::std::shared_ptr<U>& v) { return v; }

class FileNotFoundException : public Exception {
public:
    /// The path that was not found.
    YEET_PROP ::std::string path;
    /// Creates a file-not-found exception for the given path.
    YEET_API_AS("initWithPath:") explicit FileNotFoundException(const ::std::string& path)
        : Exception("File not found: " + path), path(path) {}
};

class ParseException : public Exception {
public:
    /// The name of the source that failed to parse.
    YEET_PROP ::std::string source;
    /// The line the parse failed on.
    YEET_PROP int64_t line;
    /// Creates a parse exception at the given source and line, carrying the given message.
    YEET_API_AS("initWithSource:line:message:") ParseException(const ::std::string& source, int64_t line, const ::std::string& msg)
        : Exception(msg), source(source), line(line) {}
    // Convenience constructor for parsers (JSON, XML, etc.)
    /// Creates a parse exception carrying the given message, with no source location.
    YEET_API_AS("initWithMessage:") explicit ParseException(const ::std::string& msg) : Exception(msg), source(""), line(0) {}
};

class FilesystemException : public Exception {
public:
    /// The path the filesystem operation failed on.
    YEET_PROP ::std::string path;
    /// Creates a filesystem exception for the given path, carrying the given message.
    YEET_API_AS("initWithPath:message:") explicit FilesystemException(const ::std::string& path, const ::std::string& msg)
        : Exception(msg + ": " + path), path(path) {}
};

// HandleClosedException — a native handle (a port, a connection, …) was used
// after it was closed, or a handle that never opened was used (native wad
// contract R5). `type` is the handle's Yeet type, e.g. "SerialPort".
class HandleClosedException : public Exception {
public:
    /// The type of the handle that was closed.
    YEET_PROP ::std::string type;
    /// Creates a handle-closed exception naming the given handle type.
    YEET_API_AS("initWithType:") explicit HandleClosedException(const ::std::string& type)
        : Exception(type + ": the handle is closed"), type(type) {}
};

// ── Homed: the home word of a native `handle` ─────────
// Internal runtime facility (no Yeet surface — unmarked, never harvested). Every native
// type whose module header says `/// @lane handle` (HOMELANE-design §6.3: a socket, a file,
// a process, a device — one owner at a time) inherits this one word: the lane that owns it.
//
//   H1  — set at construction to the lane bound to the CREATING thread, or nullptr when that
//         thread is unbound (the offload pool; a thread before lane 0 is bound): the H1
//         amendment of spike 2 — a pool-created handle is UNHOMED until a lane receives it.
//   H9  — rewritten at a cross-lane capture (the handle MOVES;  emits the re-home at
//         the capture site;  adopts captured handles on entry to a `background` body —
//         rt::yeet_adopt_handle) and at a registration (§6.2: a socket handed to a reactor by
//         onReadable:/onConnection: is homed on that reactor from then on — Socket does it).
//   H11 — every call to a NON-`service` member compiles to one load and one compare before
//         the direct call (rt::yeet_home_check); off-home is a hard LaneException naming the
//         member, the handle's home and the calling lane — never a race. Spike 2 built seven
//         adversarial programs (§12 Q2) and four of them defeat any static analysis; this is
//         the backstop that makes the static rules honest. Precedent: Qt's thread-affinity
//         check on every QObject slot invocation.
//
// Declared here, ahead of the Core handles (ConsoleInputStream, Invocation) that inherit it;
// rt::Lane itself is defined further down, so the members that need it complete are defined
// there (after LaneRegistry). Bundle-1 scope of the fault is documented at rt::yeet_home_check.
namespace rt {
class Lane;
Lane* yeet_current_lane() noexcept;            // Lane::current(): the lane bound to this thread, or nullptr
struct Homed {
    Lane* _yeet_home_lane = yeet_current_lane();
    // True when the calling thread may touch this handle's non-service state: it is on the
    // home lane, or the handle is unhomed (and so single-owned by whoever holds it).
    bool yeet_on_home_lane() const noexcept;
    // Re-home to the lane bound to the calling thread (H9: "the lane that receives it"), or to
    // unhomed when the calling thread is the pool.
    void yeet_adopt_here() noexcept { _yeet_home_lane = yeet_current_lane(); }
    // (D19) a `data` native whose children are themselves Homed (DataTree) declares
    //     void yeet_adopt_children(Lane* home) noexcept;
    // and rt::yeet_adopt_data calls it after the root is adopted, so the GRAPH changes home
    // together (adopting only the root would leave children unhomed — passing every check —
    // while two threads hold them). Detected statically (yeet_has_adopt_children); no vtable.
};

// LaneException — a non-`service` member of a `handle` was called from a lane that is not
// the handle's home (H11). Derives from Exception so a Yeet `catch:(Exception)` sees it and
// a C++ test can catch it by type; the message names the member, the home and the caller.
class LaneException : public ::Yeet::Core::Exception {
public:
    ::std::string member;      // "Socket readLine"
    ::std::string home;        // "main", "lane 2", "(unhomed)"
    ::std::string caller;      // "main", "lane 1", "(not a lane: the pool)"
    LaneException(const ::std::string& member_, const ::std::string& home_, const ::std::string& caller_)
        : ::Yeet::Core::Exception("[" + member_ + "] was called from " + caller_ + ", but the handle lives on " +
                                  home_ + " — a handle has one owner at a time: use it on its home lane, "
                                  "or send it a `service` member (HOMELANE-design §3.5, H11)"),
          member(member_), home(home_), caller(caller_) {}
};
}  // namespace rt

// ── NonNull<T> — a compiler-checked non-null shared_ptr (null-safety, Option A) ──
//
// A bare ::std::shared_ptr<T> is legally null, so a native return typed shared_ptr<T>
// is NULLABLE: under a module's `"derive_ptr_nullability": true` stub flag the
// generator projects it to the Yeet surface as `T?`. A return typed NonNull<T> is the
// explicit, compiler-enforced claim that it is never null, and projects as a plain `T`.
// Non-null is the written claim; nullable is the absence of that claim — the C++ dual
// of how Yeet code writes `T` vs `T?`.
//
// Same size as a shared_ptr (one pointer + one control block), no extra allocation,
// no refcount change. The only cost is one null check at construction, which is the
// enforcement: constructing a NonNull from a null shared_ptr loud-fails at the SOURCE
// of the lie (yeet_fail_nonnull, below), consistent with the nil-send loud-fail policy
// — never a silent null flowing into a receiver typed non-null. Constructing one from a
// literal nullptr does not compile at all (deleted).
//
// Interop (internal to module C++; invisible to Yeet code): a function returning
// NonNull<T> writes `return p;` / `return NonNull<T>{p};` — the implicit ctor checks
// it. Callers read it through operator-> / operator* like a shared_ptr, convert it
// implicitly to a shared_ptr<T>, or take `.shared()`. The manifest generator emits
// `.shared()` on every wrapped return's call template, so generated C++ stays
// shared_ptr-typed exactly as before — NonNull never reaches a transpiled program's
// `auto` locals, containers, or std::any boxes. A private helper: it has no Yeet name.
[[noreturn]] void yeet_fail_nonnull(const char* mangled_type);   // defined with the crash reporting below

template <class T>
class NonNull {
    ::std::shared_ptr<T> _p;
public:
    NonNull() = delete;
    NonNull(::std::nullptr_t) = delete;                     // `return nullptr;` is a compile error
    NonNull(::std::shared_ptr<T> p) : _p(::std::move(p)) {  // implicit: `return p;` checks p
        if (!_p) {
            yeet_fail_nonnull(typeid(T).name());
        }
    }
    template <class U, class = ::std::enable_if_t<::std::is_convertible_v<U*, T*>>>
    NonNull(::std::shared_ptr<U> p) : _p(::std::move(p)) {  // a shared_ptr<Derived> is a NonNull<Base>
        if (!_p) {
            yeet_fail_nonnull(typeid(T).name());
        }
    }
    template <class U, class = ::std::enable_if_t<::std::is_convertible_v<U*, T*>>>
    NonNull(const NonNull<U>& o) : _p(o.shared()) {}
    // Copy only — no move ops are declared, so an rvalue copies too: a moved-from
    // NonNull would hold null, breaking the one invariant this type exists for.
    NonNull(const NonNull&) = default;
    NonNull& operator=(const NonNull&) = default;

    operator ::std::shared_ptr<T>() const { return _p; }   // implicit decay for interop
    template <class U, class = ::std::enable_if_t<!::std::is_same_v<U, T> && ::std::is_convertible_v<T*, U*>>>
    operator ::std::shared_ptr<U>() const { return _p; }   // ... and to a base's shared_ptr (shared_ptr<Stream> s = FileStream::open...)
    const ::std::shared_ptr<T>& shared() const noexcept { return _p; }
    T* operator->() const noexcept { return _p.get(); }
    T& operator*() const noexcept { return *_p; }
    T* get() const noexcept { return _p.get(); }
    explicit operator bool() const noexcept { return true; }

    // Comparisons a shared_ptr supports, so C++ that held a shared_ptr (module tests'
    // `REQUIRE(x != nullptr)`, `auto`-typed locals) keeps compiling when the return it
    // reads becomes NonNull. Against nullptr the answer is a constant: never null.
    friend constexpr bool operator==(const NonNull&, ::std::nullptr_t) noexcept { return false; }
    friend constexpr bool operator==(::std::nullptr_t, const NonNull&) noexcept { return false; }
    friend constexpr bool operator!=(const NonNull&, ::std::nullptr_t) noexcept { return true; }
    friend constexpr bool operator!=(::std::nullptr_t, const NonNull&) noexcept { return true; }
    template <class U> friend bool operator==(const NonNull& a, const NonNull<U>& b) noexcept { return a.get() == b.get(); }
    template <class U> friend bool operator!=(const NonNull& a, const NonNull<U>& b) noexcept { return a.get() != b.get(); }
    template <class U> friend bool operator==(const NonNull& a, const ::std::shared_ptr<U>& b) noexcept { return a.get() == b.get(); }
    template <class U> friend bool operator!=(const NonNull& a, const ::std::shared_ptr<U>& b) noexcept { return a.get() != b.get(); }
    template <class U> friend bool operator==(const ::std::shared_ptr<U>& a, const NonNull& b) noexcept { return a.get() == b.get(); }
    template <class U> friend bool operator!=(const ::std::shared_ptr<U>& a, const NonNull& b) noexcept { return a.get() != b.get(); }
};

// NativeHandle — the one reference-counted wrapper behind every native handle
// type (native wad contract R5). A private helper: it has no Yeet name. A
// module's handle type derives from it (class SerialPort : public NativeHandle)
// and adds the operations its C ABI offers, so native code has no lifetime
// code of its own:
//   - copying a handle shares the resource;
//   - the release function runs exactly once: on close(), or when the last
//     copy goes away, whichever comes first. It must accept nullptr, must not
//     throw, and may run on any thread;
//   - close() is optional, and closing twice is harmless; isOpen() and the bool
//     conversion (`if (port)`) ask without using the resource;
//   - raw(type) hands an operation the C ABI pointer, and throws
//     HandleClosedException once the handle is closed. A handle made from
//     nullptr (an open that failed), or default-constructed, is closed.
// Closing a handle while another thread is using it is the program's to avoid.
class NativeHandle {
public:
    using Release = void (*)(void*);

    NativeHandle() noexcept = default;
    NativeHandle(::std::nullptr_t) noexcept {}
    NativeHandle(void* raw, Release release)
        : _state(raw ? ::std::make_shared<State>(raw, release) : nullptr) {}

    void close() noexcept {
        if (_state) {
            _state->close();
        }
    }
    bool isOpen() const noexcept { return _state && _state->get() != nullptr; }
    explicit operator bool() const noexcept { return isOpen(); }
    friend bool operator==(const NativeHandle& h, ::std::nullptr_t) noexcept { return !h.isOpen(); }
    friend bool operator==(::std::nullptr_t, const NativeHandle& h) noexcept { return !h.isOpen(); }
    friend bool operator!=(const NativeHandle& h, ::std::nullptr_t) noexcept { return h.isOpen(); }
    friend bool operator!=(::std::nullptr_t, const NativeHandle& h) noexcept { return h.isOpen(); }

protected:
    void* raw(const char* type) const {
        void* p = _state ? _state->get() : nullptr;
        if (!p) {
            throw HandleClosedException(type);
        }
        return p;
    }

private:
    struct State {
        ::std::mutex lock;
        void* raw;
        Release release;
        State(void* r, Release rel) : raw(r), release(rel) {}
        State(const State&) = delete;
        State& operator=(const State&) = delete;
        ~State() {
            if (raw && release) {
                release(raw);
            }
        }
        void close() noexcept {
            void* r = nullptr;
            {
                ::std::lock_guard<::std::mutex> g(lock);
                r = raw;
                raw = nullptr;
            }
            if (r && release) {
                release(r);
            }
        }
        void* get() noexcept {
            ::std::lock_guard<::std::mutex> g(lock);
            return raw;
        }
    };
    ::std::shared_ptr<State> _state;
};

class YTObject : public ::std::enable_shared_from_this<YTObject> {
public:
    virtual ::std::string describe() const {
        return "YTObject()";
    }

    ::std::string toString() const { return describe(); }

    virtual bool equals(const ::std::shared_ptr<YTObject>& other) const {
        return this == other.get();
    }

    virtual ~YTObject() = default;
};

class Equatable {
public:
    virtual ~Equatable() = default;
};

// Payload — the program's compile-time constants (yeet.json's payload section)
// and the files it embeds ([Payload file:"path"]); a prelude name. Core declares
// it, and every program defines its data: generated code defines _constants()
// and _assets() (imports design D13, step 3-6). A lookup is a map find.
class Payload {
public:
    static const ::std::unordered_map<::std::string, ::std::string>& _constants();
    static const ::std::unordered_map<::std::string, ::std::string>& _assets();
    /// Look up a compile-time constant from the project's payload (yeet.json's payload section); returns an empty string if the key is absent.

    static ::std::string get(const ::std::string& key) {
        const auto& m = _constants();
        auto it = m.find(key);
        return it != m.end() ? it->second : ::std::string("");
    }
    /// Whether the project's payload defines the given constant key.
    static bool has(const ::std::string& key) { return _constants().count(key) > 0; }
    /// The contents of an asset file embedded from the project's assets/ folder; an empty string if the name isn't bundled.
    static ::std::string file(const ::std::string& key) {
        const auto& m = _assets();
        auto it = m.find(key);
        return it != m.end() ? it->second : ::std::string("");
    }
    /// Whether the given asset file is embedded in the build.
    static bool hasFile(const ::std::string& key) { return _assets().count(key) > 0; }
};

// ── Console output routing ────────────────────────────────────────────────
// Console is a thin facade over the process stdout/stderr as ConsoleStream
// singletons (defined further down this header). Routing every write through
// those singletons — rather than std::cout/std::cerr directly — means (1) all
// console output shares one buffering layer, and (2) each logical print is
// lock-atomic, so lines from concurrent threads never interleave mid-line.
// These bridge functions are declared here (Console, which precedes
// ConsoleStream, needs them) and defined in yeet_core.cpp, where
// ConsoleStream is a complete type.
//   newline=true  -> write the string then '\n', then flush (matches the old
//                    std::endl behaviour exactly).
//   newline=false -> write the string with no newline and no flush.
void _console_write_out(const ::std::string& s, bool newline);
void _console_write_err(const ::std::string& s, bool newline);
void _console_flush_out();

// The one runtime representation of a Yeet value (Project Onevalue). Defined in
// yeet_core_value.h, which this header includes last; declared here because the
// helpers below name it (an untyped collection's element is a Value since phase 2).
struct Value;
// A String Value as the std::string a `Map#String` / `Set#String` keys on, with no
// promotion: a heap String's block by reference, an inline String copied into a
// per-lane scratch (SSO, no allocation) that lives until the next call on that lane
// — one lookup argument at a time. Defined in yeet_core_value.h (phase 4).
const ::std::string& yeet_key_view(const Value& v);
// The member templates below enable for a Value handed to a container keyed on a
// primitive — a std::string (phase 4), or an int64_t / double / bool / enum (phase 5,
// when those slots became Values too). yeet_key_conv<K>::get spells the key: the
// string view above for a String key, Value::unbox<K> for the rest (yeet_core_value.h).
template<typename K, typename U>
inline constexpr bool yeet_is_value_key_v = ::std::is_same_v<U, Value>
    && (::std::is_same_v<K, ::std::string> || ::std::is_arithmetic_v<K> || ::std::is_enum_v<K>);
template<typename K> struct yeet_key_conv;

// TERM-5: a decoded SGR (?1006) mouse event, surfaced by [cin lastMouse] after readKey returns
// the MOUSE token. Value type (plain fields, like MatchResult).
struct MouseEvent {
    /// Column, 1-based (0 when unknown).
    YEET_PROP int64_t x = 0;
    /// Row, 1-based (0 when unknown).
    YEET_PROP int64_t y = 0;
    /// Button: 0 left, 1 middle, 2 right, 3 none; 4 wheel-up, 5 wheel-down (-1 when unknown).
    YEET_PROP int64_t button = -1;
    /// What happened: "press", "release", "drag" or "wheel" ("" when unknown).
    YEET_PROP ::std::string kind;
    /// Shift was held.
    YEET_PROP bool shift = false;
    /// Alt (Meta) was held.
    YEET_PROP bool alt = false;
    /// Ctrl was held.
    YEET_PROP bool ctrl = false;
};

class Console {
public:
    static void print(bool value)     { _console_write_out(value ? "true" : "false", false); }
    static void printLine(bool value) { _console_write_out(value ? "true" : "false", true); }

    // optional overloads — print value or "null"
    template<typename T>
    static void print(const ::std::optional<T>& value)     {
        if (value) {
            print(*value);
        } else {
            _console_write_out("null", false);
        }
    }
    template<typename T>
    static void printLine(const ::std::optional<T>& value) {
        if (value) {
            printLine(*value);
        } else {
            _console_write_out("null", true);
        }
    }

    // generic overloads — stringify via the same operator<< as before (so the
    // bytes are identical), but capture to a buffer so they flow through the
    // routed stdout stream rather than std::cout.
    template<typename T>
    static void print(const T& value)     { ::std::ostringstream _o; _o << value; _console_write_out(_o.str(), false); }
    template<typename T>
    static void printLine(const T& value) { ::std::ostringstream _o; _o << value; _console_write_out(_o.str(), true); }

    static void print(const ::std::string& value)     { _console_write_out(value, false); }
    static void flush() { _console_flush_out(); }
    static void printLine(const ::std::string& value) { _console_write_out(value, true); }

    // printLines — print each element of an untyped array, one per line, as
    // interpolation would print it (Onevalue: the element is a Value; the old
    // std::any form silently skipped anything that was not a String)
    static void printLines(const ::std::vector<Value>& lines);
    static void printLines(const ::std::vector<::std::string>& lines) {
        for (const auto& s : lines) {
            _console_write_out(s, true);
        }
    }

    // printAll — concatenate array elements and print without newline
    static void printAll(const ::std::vector<Value>& parts);
    static void printAll(const ::std::vector<::std::string>& parts) {
        for (const auto& s : parts) {
            _console_write_out(s, false);
        }
    }

    static void printErr(const ::std::string& value)     { _console_write_err(value, false); }
    static void printErrLine(const ::std::string& value) { _console_write_err(value, true); }

    static ::std::optional<::std::string> readLine();

    static ::std::optional<::std::string> prompt(const ::std::string& msg);

    static ::std::vector<::std::string> readLines();

    static bool isEOF() { return ::std::cin.eof(); }

    // ---- Interactive terminal input (POSIX/termios) ------------------------
    // readPassword — print msg, read a line with terminal echo disabled, then
    // restore echo and emit a newline. Returns nullopt on EOF. Falls back to a
    // normal (echoed) read when stdin is not a TTY.
    static ::std::optional<::std::string> readPassword(const ::std::string& msg);

    // enableRawMode — put the terminal into raw mode (no line buffering, no
    // echo, keystrokes delivered immediately) so readKey can return single
    // keypresses. Returns false if stdin is not a TTY (caller should fall back
    // to line-oriented input). Safe to call repeatedly. Original settings are
    // restored by disableRawMode or automatically at process exit.
    /// Puts the terminal into raw mode (no echo or line buffering) so keypresses arrive immediately; returns false when stdin is not a TTY. Safe to call repeatedly.
    static bool enableRawMode();

    // disableRawMode — restore the terminal settings saved by enableRawMode.
    /// Restores the terminal settings saved by enableRawMode.
    static void disableRawMode();

    // readKey — read a single keypress in raw mode and return a semantic token:
    //   "UP" "DOWN" "LEFT" "RIGHT" "ENTER" "TAB" "BACKSPACE" "ESC" "DELETE"
    //   "HOME" "END" "EOF", a "CTRL_X" token for other control keys (e.g.
    //   "CTRL_N", "CTRL_C"), or the literal character(s) for a printable key
    //   (UTF-8 aware). If raw mode is not active it is enabled for the call.
    static ::std::string readKey();

    // HL-1: read a single raw byte from fd 0, waiting indefinitely THROUGH the calling
    // lane (rt::yeet_blocking_wait, as readKey does) so an unbounded wait serves the lane
    // instead of parking it. Returns 0..255 for a byte, or -2 on EOF/error. Backs
    // ConsoleInputStream::readByteTimeout(ms) when ms < 0 (the bounded ms >= 0 path stays a
    // plain select). Defined in the .cpp, where yeet_blocking_wait is in scope.
    static int64_t readByteBlockingViaLane();

    // TERM-4: the single key decoder. Turns a buffer of terminal input bytes into a list
    // of key tokens by the one agreed rule (CSI/SS3 parsing, modifier values, and the
    // terminal-specific exceptions surveyed across 22 terminals). readKey, readKeyTimeout
    // and [ConsoleInputStream decodeKeys:] all go through this, so there is one decoder and
    // no second parser to drift. Pure (no I/O); defined in the .cpp.
    static ::std::vector<::std::string> decodeKeyBytes(const unsigned char* b, ::std::size_t n);
    // TERM-4: read one keypress with a timeout. Returns a key token, or "NONE" if nothing
    // arrives within ms milliseconds (ms < 0 waits indefinitely, like readKey). Waits
    // through the calling lane, like readKey.
    static ::std::string readKeyTimeout(int64_t ms);
    // TERM-4: the inter-byte delay (ms) used to tell a bare Esc from the start of an escape
    // sequence (the ESCDELAY). Default 50. A negative value is clamped to 0.
    static void setEscapeDelay(int64_t ms);

    // TERM-7: suspend the program the way a shell's Ctrl-Z would — restore the terminal
    // (leave the alternate screen, show the cursor, cooked mode), raise SIGTSTP so the
    // process actually stops, and on resume (SIGCONT) re-apply raw mode and the alternate
    // screen(s). Returns false (a no-op) when standard input is not a terminal. After it
    // returns the next readKey / readKeyTimeout: yields one RESIZE token so the caller
    // repaints. Defined in the .cpp.
    static bool suspend();

    // TERM-5: opt-in terminal input modes. Each enable writes the mode's escape sequence to
    // stdout and arms the matching disable in _yeet_restore_terminal, so the terminal is never
    // left in mouse/paste/focus mode however the program ends. readKey/readKeyTimeout: then yield
    // PASTE (text via pastedText), MOUSE (event via lastMouse) and FOCUS_IN / FOCUS_OUT tokens.
    static void enableBracketedPaste();   static void disableBracketedPaste();   // DEC ?2004
    static void enableMouse();            static void disableMouse();            // DEC ?1000 + ?1002 + ?1006
    static void enableFocusEvents();      static void disableFocusEvents();      // DEC ?1004
    // The detail behind the most recent PASTE / MOUSE token.
    static ::std::string pastedText();
    static MouseEvent    lastMouse();

    // TERM-1: window size via TIOCGWINSZ on stdout. Not Yeet-visible
    // (TERM-2): the size is a property of a STREAM — `[Console stdout].width` — because
    // every terminal fact is per file descriptor (stdout may be a pipe while stderr is a
    // terminal). Kept as C++ delegates for native callers.
    static int64_t terminalWidth();
    static int64_t terminalHeight();
};

// TERM-2: the terminal is put back however the program ends. A program has
// CHANGED the terminal when it entered the alternate screen, enabled raw mode, or wrote any
// escape sequence (an ESC byte) to a stream that is a terminal — ConsoleStream notices the
// last one itself, so a program that hides the cursor or sets colours by hand is covered,
// not only one that used the Console API. The first change arms the restore: at exit, in
// the crash handlers (fatal signals, an uncaught exception, a NonNull lie) and on SIGINT /
// SIGTERM / SIGHUP (restored, then the default action). A program that never changed the
// terminal emits nothing at exit.
//
// _yeet_restore_terminal: leave every entered alternate screen, then on every changed
// terminal reset attributes and show the cursor (ESC[0m ESC[?25h), then restore the
// termios saved by raw mode. Signal-safe (constant writes, tcsetattr); idempotent.
void _yeet_restore_terminal() noexcept;
// Mark `fd` (a terminal) as changed and arm the restore (idempotent).
void _yeet_terminal_touched(int fd) noexcept;
void _yeet_leave_alternate_screens() noexcept;      // the alternate-screen part alone
void _yeet_install_terminal_restore_signals();      // SIGINT/SIGTERM/SIGHUP (+ TERM-6/7 SIGWINCH/SIGTSTP/SIGCONT) → restore, then default (idempotent)
// TERM-7: like _yeet_restore_terminal but KEEPS the alternate-screen / raw-mode tracking so a
// SIGCONT resume can re-apply it. Signal-safe (constant writes, tcsetattr). Used by the SIGTSTP handler.
void _yeet_suspend_terminal() noexcept;

// ADV-§2 (float formatting): the single canonical double→string conversion.
// std::ostringstream's default was 6 significant digits, so 1234567.891 printed
// as "1.23457e+06" and 0.1+0.2 as "0.3". std::to_chars (no precision argument)
// produces the SHORTEST string that round-trips back to the same double — the
// behaviour users expect. Every path that stringifies a Float (toString,
// interpolation, join:) routes through here so they can no longer disagree.
inline ::std::string yeet_dtoa(double val) {
    if (::std::isnan(val)) {
        return "nan";
    }
    if (::std::isinf(val)) {
        return val < 0 ? "-inf" : "inf";
    }
    char buf[40];
    auto res = ::std::to_chars(buf, buf + sizeof(buf), val);
    ::std::string r(buf, res.ptr);
    // `to_chars` with no format gives the SHORTEST round-tripping
    // string, which picks scientific notation whenever it is shorter — so 100000.0
    // printed "1e+05", 5000000.0 "5e+06" and 0.0001 "1e-04". Those magnitudes read
    // wrong to people. Re-render in FIXED notation across the ordinary range and keep
    // scientific only for genuine extremes, matching what JS/Swift print: exponential
    // only when |val| >= 1e21 or (val != 0 and |val| < 1e-6). The fixed form of
    // `to_chars` is also shortest-round-tripping, so no precision is lost.
    if (r.find('e') != ::std::string::npos || r.find('E') != ::std::string::npos) {
        double a = ::std::fabs(val);
        if (a != 0.0 && a >= 1e-6 && a < 1e21) {
            char fb[64];
            auto fr = ::std::to_chars(fb, fb + sizeof(fb), val, ::std::chars_format::fixed);
            r.assign(fb, fr.ptr);
        }
    }
    // Yeet convention: a whole value still shows a trailing ".0".
    if (r.find('.') == ::std::string::npos && r.find('e') == ::std::string::npos && r.find('E') == ::std::string::npos) {
        r += ".0";
    }
    return r;
}

// yeet_to_string: type-specific string conversion
inline ::std::string yeet_to_string(bool val) { return val ? "true" : "false"; }
inline ::std::string yeet_to_string(int64_t val) { return ::std::to_string(val); }
inline ::std::string yeet_to_string(int val) { return ::std::to_string(val); }
inline ::std::string yeet_to_string(double val) { return yeet_dtoa(val); }
inline ::std::string yeet_to_string(const ::std::string& val) { return val; }
inline ::std::string yeet_to_string(const char* val) { return ::std::string(val); }

// Reading a weak property (issue 2.1): a ::std::weak_ptr, or an optional one
// for a nullable `T?` property, read as a shared owner — empty when unset or
// when the object is gone — so it compares with null and takes messages.
template<typename T>
::std::shared_ptr<T> yeet_weak_lock(const ::std::weak_ptr<T>& w) { return w.lock(); }
template<typename T>
::std::shared_ptr<T> yeet_weak_lock(const ::std::optional<::std::weak_ptr<T>>& w) {
    return w.has_value() ? w->lock() : ::std::shared_ptr<T>();
}
template<typename T>
const ::std::shared_ptr<T>& yeet_weak_lock(const ::std::shared_ptr<T>& p) { return p; }

// The empty array literal `@[]`. Its element type isn't written, so it is an
// empty Array<Int> (a ::std::vector<int>, as it always was: `const xs = @[]`,
// template deduction) that also converts to an empty Array of any other
// element type, so it can be passed where an Array<String> (or Array<T>) is
// expected (issue 2.22).
struct YeetEmptyArray : ::std::vector<int> {
    template<typename T, typename = ::std::enable_if_t<!::std::is_same_v<T, int>>>
    operator ::std::vector<T>() const { return ::std::vector<T>(); }
};

// yeet_to_string: optional — prints value or "null"
template<typename T>
::std::string yeet_to_string(const ::std::optional<T>& val) {
    if (val.has_value()) {
        return yeet_to_string(val.value());
    }
    return "null";
}

// yeet_to_string: shared_ptr — prints via ostringstream or "null"
template<typename T>
::std::string yeet_to_string(const ::std::shared_ptr<T>& val) {
    if (!val) {
        return "null";
    }
    ::std::ostringstream s;
    s << *val;
    return s.str();
}

// yeet_to_string: generic fallback
template<typename T>
::std::string yeet_to_string(const T& val) {
    ::std::ostringstream s;
    s << val;
    return s.str();
}

// yeet_interpolate — the lowering of $"..." (codegen_expressions). Takes the
// literal chunks and stringified slots as ONE braced-init-list, whose elements the
// standard sequences left to right, so a slot with a side effect ([s readLine])
// runs in source order; the former `a + b + c` chain left that order to the
// compiler (g++ ran it right to left). One reserve, one pass of appends.
inline ::std::string yeet_interpolate(::std::initializer_list<::std::string> parts) {
    ::std::size_t n = 0;
    for (const auto& p : parts) {
        n += p.size();
    }
    ::std::string out;
    out.reserve(n);
    for (const auto& p : parts) {
        out += p;
    }
    return out;
}

// ADV-§2: `String formatWith:` was removed (it was a footgun — a positional-'%'
// template with no mismatch checking, and a '%' inside an argument value was
// consumed as the next placeholder). Use string interpolation instead:
// $"...{expr}..." — each value is named explicitly at its position, interpolation
// slots may contain nested string literals, and there is nothing to miscount.

// ?. null propagation helpers
// yeet_make_opt: wrap value — shared_ptr stays as-is, values wrap in optional
template<typename T>
::std::shared_ptr<T> yeet_make_opt(const ::std::shared_ptr<T>& val) { return val; }

template<typename T>
::std::optional<T> yeet_make_opt(const T& val) { return val; }

// A NonNull<T> decays to its shared_ptr<T> (never optional<NonNull<T>>) — generated
// code already appends `.shared()` on wrapped returns, so this only matters for a
// hand-written module template that forwards a NonNull result bare.
template<typename T>
::std::shared_ptr<T> yeet_make_opt(const NonNull<T>& val) { return val.shared(); }

// Idempotent on an already-optional value: a nil-guarded send or access whose
// callee itself returns optional<T> — every DataTree leaf accessor (boolValue,
// stringValue, …) does — must stay a single optional<T>, never
// optional<optional<T>>. Otherwise `?? default` peels only one layer and the
// result is still nullable (e.g. `[?node boolValue] ?? true` came out Bool?,
// not Bool). More specialized than the `const T&` overload, so it wins here.
template<typename T>
::std::optional<T> yeet_make_opt(const ::std::optional<T>& val) { return val; }

// yeet_make_null_like: return null matching the type
template<typename T>
::std::shared_ptr<T> yeet_make_null_like(const ::std::shared_ptr<T>&) { return nullptr; }

template<typename T>
::std::optional<T> yeet_make_null_like(const T&) { return ::std::nullopt; }

// yeet_null_like<E>::make(): the same null, chosen from a TYPE rather than a
// value, so the `?.` lowering can write
//     if (!recv) return yeet_null_like<decltype(recv->member)>::make();
// with the member expression as an unevaluated decltype operand. The value
// form above evaluates its argument: `yeet_make_null_like(recv->get_x())` on
// a null receiver CALLED get_x() on nullptr (a segfault) — fine for a stored
// field, whose reference was never read, fatal once `?.` routed computed
// properties and extension methods (ANOMALIES A8). Matches yeet_make_opt's
// result type: shared_ptr<T> for a shared_ptr member, optional<T> otherwise.
template<typename E>
struct yeet_null_like {
    using type = ::std::optional<::std::decay_t<E>>;
    static type make() { return ::std::nullopt; }
};
template<typename T>
struct yeet_null_like<::std::shared_ptr<T>> {
    using type = ::std::shared_ptr<T>;
    static type make() { return nullptr; }
};
template<typename T> struct yeet_null_like<::std::shared_ptr<T>&>        : yeet_null_like<::std::shared_ptr<T>> {};
template<typename T> struct yeet_null_like<const ::std::shared_ptr<T>&>  : yeet_null_like<::std::shared_ptr<T>> {};
template<typename T> struct yeet_null_like<::std::shared_ptr<T>&&>       : yeet_null_like<::std::shared_ptr<T>> {};
template<typename T> struct yeet_null_like<const ::std::shared_ptr<T>>   : yeet_null_like<::std::shared_ptr<T>> {};

// An already-optional member/result stays a single optional<T> (the dual of the
// yeet_make_opt optional overload above): the null branch of a guarded send or
// access must have the same single-optional type as the value branch.
template<typename T>
struct yeet_null_like<::std::optional<T>> {
    using type = ::std::optional<T>;
    static type make() { return ::std::nullopt; }
};
template<typename T> struct yeet_null_like<::std::optional<T>&>       : yeet_null_like<::std::optional<T>> {};
template<typename T> struct yeet_null_like<const ::std::optional<T>&> : yeet_null_like<::std::optional<T>> {};
template<typename T> struct yeet_null_like<::std::optional<T>&&>      : yeet_null_like<::std::optional<T>> {};
template<typename T> struct yeet_null_like<const ::std::optional<T>>  : yeet_null_like<::std::optional<T>> {};

// yeet_or: null coalescing for shared_ptr (nullable reference types)
template<typename T, typename D>
auto yeet_or(const ::std::shared_ptr<T>& val, D&& def) {
    return val ? val : ::std::forward<D>(def);
}

// yeet_or: null coalescing for ::std::optional (nullable value types)
template<typename T, typename D>
auto yeet_or(const ::std::optional<T>& val, D&& def) {
    return val.has_value() ? val.value() : static_cast<T>(::std::forward<D>(def));
}

// yeet_or: a non-nullable ::std::string with a C-string literal default.
// A ::std::string is never "null", so ?? is a no-op here — return the value.
// WHY THIS EXISTS: without it, the call (::std::string, const char*) cannot
// pick the identity overload below (T can't unify ::std::string with const
// char*), so it falls through to the ::std::any overload — implicitly boxing
// the string into a ::std::any and then any_cast<const char*> fails, silently
// yielding "". This overload is an exact, non-template match and so is chosen
// ahead of the ::std::any overload, fixing reads like [field text] ?? "".
inline ::std::string yeet_or(const ::std::string& val, const char* /*def*/) {
    return val;
}

// (The std::any rung of yeet_or is gone: an untyped element is a Value, and
// `??` on a Value is in yeet_core_value.h — one definition, typed, no silent
// any_cast failure returning the default.)

// yeet_or: identity fallback for non-nullable value types
// Handles cases like [str toFloat] ?? 0.0 where toFloat already
// returns a concrete value.  The ?? becomes a no-op at runtime.
// Not for shared_ptr: `a ?? b` with both sides the same shared_ptr type (e.g.
// [JSON tryParse:s] ?? [JSON parse:"{}"]) matched this and the shared_ptr
// overload above equally well and was ambiguous (issue 2.8); a shared_ptr can
// be null, so the shared_ptr overload is the right one.
// Nor for a Value (yeet_core_value.h): `a ?? b` with two nullable primitives would
// match this and the Value overload there equally well.
template<typename T> struct _yeet_is_shared_ptr : ::std::false_type {};
template<typename T> struct _yeet_is_shared_ptr<::std::shared_ptr<T>> : ::std::true_type {};
template<typename T, typename = ::std::enable_if_t<!_yeet_is_shared_ptr<T>::value && !::std::is_same_v<T, Value>>>
T yeet_or(T val, T def) { (void)def; return val; }

// ---- Yeet Standard Library ----

// Forward declaration needed by MutableString
inline ::std::string yeet_float_toString(double v);

// MutableString is defined lower down, just before the end of namespace
// Yeet::Core (Step C.6): it is a serialized object, so it must appear after
// rt::Lane / rt::Serialized, which it inherits. See the class there.

// ── Yeet runtime crash reporting ─────────────────────────────

// Thread-locals updated at every Yeet statement by emit_marker().
struct _YeetFrame {
    const char* method;
    const char* file;
    int64_t     line;
    const void* obj = nullptr;   // the receiver whose method this frame is, when the frame says (home-laned classes)
};
inline thread_local int64_t _yeet_line = 0;
inline thread_local const char* _yeet_file = nullptr;
inline thread_local ::std::vector<_YeetFrame> _yeet_call_stack;

// the frame guard throws a catchable StackOverflowException just
// before the REAL C++ stack overflows (an uncatchable SIGSEGV), so unbounded recursion is
// catchable. A fixed frame COUNT can't do this safely — a big frame overflows an 8 MiB
// stack in a few thousand calls, a tiny one takes hundreds of thousands — so the guard
// measures stack space actually left on THIS thread (its bounds read once via
// pthread_getattr_np) and throws when less than a margin remains. A frame-count cap
// (YEET_MAX_CALL_DEPTH, default 100000, 0 disables) is a backstop for the rare thread
// whose bounds can't be read.
// ── Bounded-depth release ────────────────────
// A class's object-typed properties are shared_ptrs, and the implicit destructor
// releases each one in place: ~Node releases `next`, whose destructor releases ITS
// `next` — one set of C++ frames per node — so dropping the head of a long chain (a
// linked list, an undo history, a degenerate tree) overflowed the stack: SIGSEGV from
// about 20,000 nodes in a debug build and 200,000 in a release one, uncatchable, and
// in a structure the ownership analysis blesses ("a lone self-reference is a spine").
//
// The generated destructor of every class that owns objects hands each owned pointer
// to yeet_release instead. It releases in place while the nesting is shallow — the
// common case costs one counter — and once the nesting passes LIMIT it PARKS the
// pointer; the outermost release on this thread drains what was parked, each from the
// top of the stack again. Depth is bounded by LIMIT whatever the shape of the graph.
// The parked list is a lazily allocated raw pointer, so the thread_local state is
// trivially destructible and safe to touch during thread or process teardown.
struct _YeetRelease {
    static constexpr int LIMIT = 200;
    static int& depth() noexcept { static thread_local int d = 0; return d; }
    static ::std::vector<::std::shared_ptr<void>>*& parked() noexcept {
        static thread_local ::std::vector<::std::shared_ptr<void>>* q = nullptr; return q;
    }
};
template <class T>
inline void yeet_release(::std::shared_ptr<T>& p) noexcept {
    if (!p) {
        return;
    }
    int& d = _YeetRelease::depth();
    if (d >= _YeetRelease::LIMIT) {
        try {
            auto*& q = _YeetRelease::parked();
            if (!q) {
                q = new ::std::vector<::std::shared_ptr<void>>();
            }
            q->push_back(::std::shared_ptr<void>(::std::move(p)));
            return;
        } catch (...) { /* no memory to park it: release in place, as before */ }
    }
    ++d;
    p.reset();
    --d;
    if (d == 0) {
        auto*& q = _YeetRelease::parked();
        if (q) {
            while (!q->empty()) {
                ::std::shared_ptr<void> x = ::std::move(q->back());
                q->pop_back();
                ++d; x.reset(); --d;
            }
            delete q; q = nullptr;
        }
    }
}

inline thread_local char* _yeet_stack_floor = nullptr;   // throw once SP drops below this
inline thread_local bool  _yeet_stack_probed = false;    // bounds lookup attempted

inline void _yeet_probe_stack() {
    _yeet_stack_probed = true;
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) != 0) {
        return;
    }
    void* base = nullptr; size_t size = 0;
    if (pthread_attr_getstack(&attr, &base, &size) == 0 && base && size > 0) {
        // The stack grows down from base+size toward base (its lowest address). Leave a
        // margin above the floor for the throw, unwinding, and the catch to run in.
        size_t margin = 256 * 1024;
        if (size > margin * 2) {
            _yeet_stack_floor = static_cast<char*>(base) + margin;
        }
    }
    pthread_attr_destroy(&attr);
}

inline int64_t _yeet_max_call_depth() {
    static const int64_t _limit = []() -> int64_t {
        if (const char* e = ::getenv("YEET_MAX_CALL_DEPTH")) {
            char* end = nullptr; long v = ::strtol(e, &end, 10);
            if (end && *end == '\0' && v >= 0) {
                return (int64_t)v;
            }
        }
        return 100000;
    }();
    return _limit;
}

inline void _yeet_check_call_depth() {
    if (!_yeet_stack_probed) {
        _yeet_probe_stack();
    }
    if (_yeet_stack_floor) {
        // use the real frame address, NOT the address of a local.
        // Under ASan with detect_stack_use_after_return (on by default on recent g++) an
        // address-taken local lives on ASan's heap-allocated "fake stack", so &probe is far
        // below the real stack floor and the very first guarded call throws "recursion too
        // deep (0 frames)" — every YEET_ASAN=1 binary died at startup. __builtin_frame_address
        // is the real stack frame in both normal and fake-stack modes.
        char* sp = static_cast<char*>(__builtin_frame_address(0));
        if (sp < _yeet_stack_floor) {
            throw StackOverflowException(
                "recursion too deep (" + ::std::to_string(_yeet_call_stack.size()) + " frames) — the call stack is nearly exhausted. This is usually unbounded "
                                                                                     "recursion; restructure it iteratively if the depth is intended.");
        }
    }
    int64_t lim = _yeet_max_call_depth();    // backstop when stack bounds are unknown
    if (lim > 0 && (int64_t)_yeet_call_stack.size() >= lim) {
        throw StackOverflowException(
            "recursion too deep (" + ::std::to_string(_yeet_call_stack.size()) + " frames; limit " + ::std::to_string(lim) + "). Raise YEET_MAX_CALL_DEPTH if the depth is intended.");
    }
}

// RAII guard: push on entry, pop on exit (even via exception)
struct _YeetFrameGuard {
    _YeetFrameGuard(const char* method, const char* file, int64_t line) {
        _yeet_check_call_depth();   // #10: throw BEFORE pushing, so the stack stays balanced
        _yeet_call_stack.push_back({method, file, line, nullptr});
    }
    _YeetFrameGuard(const char* method, const char* file, int64_t line, const void* obj) {
        _yeet_check_call_depth();
        _yeet_call_stack.push_back({method, file, line, obj});
    }
    ~_YeetFrameGuard() {
        if (!_yeet_call_stack.empty()) {
            _yeet_call_stack.pop_back();
        }
    }
};

// Native C/C++ backtrace. Uses backtrace_symbols_fd (NOT
// backtrace_symbols) so it never calls malloc — safe to run from a
// signal handler or terminate handler even after heap corruption.
inline void _yeet_print_native_trace() {
    void* _bt[64];
    int _btn = ::backtrace(_bt, 64);
    const char* _nb = "YEET_NATIVE_BEGIN\n";
    ::write(STDERR_FILENO, _nb, ::strlen(_nb));
    ::backtrace_symbols_fd(_bt, _btn, STDERR_FILENO);
    const char* _ne = "YEET_NATIVE_END\n";
    ::write(STDERR_FILENO, _ne, ::strlen(_ne));
}

// When set, crash handlers emit the machine-readable YEET_CRASH / YEET_STACK /
// YEET_NATIVE block for `yeet run` to parse into a clean panel. When unset (a
// binary run directly, with no `yeet run` wrapper to render that block), the
// handlers print a concise human-readable report instead of the raw dump.
// Read once at startup from the YEET_CRASH_STRUCTURED environment variable, so
// the signal handler only ever reads a plain bool (async-signal-safe).
inline bool _yeet_crash_structured = false;

// Human-readable Yeet call stack (most recent first), for direct runs.
inline void _yeet_print_readable_stack() {
    const char* lbl = "  call stack (most recent first):\n";
    ::write(STDERR_FILENO, lbl, ::strlen(lbl));
    if (_yeet_call_stack.empty()) {
        const char* none = "    (no frames)\n";
        ::write(STDERR_FILENO, none, ::strlen(none));
        return;
    }
    for (int64_t i = (int64_t)_yeet_call_stack.size()-1; i >= 0; --i) {
        auto& f = _yeet_call_stack[i];
        char fb[640];
        ::std::snprintf(fb, sizeof(fb), "    %s (%s:%lld)\n",
            f.method ? f.method : "<anonymous>",
            f.file ? f.file : "<unknown>", (long long)f.line);
        ::write(STDERR_FILENO, fb, ::strlen(fb));
    }
}

// Precise failing location + readable call stack, for direct runs.
inline void _yeet_print_human_location_and_stack() {
    if (_yeet_file) {
        char lb[640];
        ::std::snprintf(lb, sizeof(lb), "  at %s:%lld\n",
            _yeet_file, (long long)_yeet_line);
        ::write(STDERR_FILENO, lb, ::strlen(lb));
    }
    _yeet_print_readable_stack();
}

// Signal handler — prints Yeet crash report to stderr. Installed with SA_SIGINFO
// so a SIGSEGV/SIGBUS carries its faulting address: a fault at a null / near-null
// address is, in practice, a message sent to a nil receiver (recv->method() with
// recv null dereferences a small offset off nullptr) or a nil result used without
// a guard. We flag that as `cause=nil-access` so yeetc renders a precise message
// instead of a generic "invalid memory access".
inline void _yeet_signal_handler(int sig, ::siginfo_t* info, void* /*ucontext*/) {
    _yeet_restore_terminal();   // TERM-2: the report must land on the normal screen, cursor visible
    // ADV-§8 Med: flush buffered stdout before the report and the re-raise, so the
    // program's last `print:` output is not swallowed by the crash. (An uncaught
    // non-Yeet C++ exception reaches here too, via std::terminate -> abort ->
    // SIGABRT.) fflush is not strictly async-signal-safe, but we are about to die;
    // losing the user's output is the worse outcome.
    _console_flush_out();
    // Write crash marker that yeetc parses
    const char* signame = (sig == SIGSEGV) ? "SIGSEGV" :
                          (sig == SIGABRT) ? "SIGABRT" :
                          (sig == SIGFPE)  ? "SIGFPE"  :
                          (sig == SIGBUS)  ? "SIGBUS"  : "SIGNAL";

    const bool nilish = (sig == SIGSEGV || sig == SIGBUS) && info &&
                        (reinterpret_cast<::std::uintptr_t>(info->si_addr) < 4096u);

    if (_yeet_crash_structured) {
        // `yeet run` wrapper present: emit the machine-readable block it parses.
        // Format: YEET_CRASH signal=X [cause=nil-access] line=N file=path
        char crash_buf[1024];
        const char* cf = _yeet_file ? _yeet_file : "<unknown>";
        ::std::snprintf(crash_buf, sizeof(crash_buf),
            "YEET_CRASH signal=%s%s line=%lld file=%s\n",
            signame, nilish ? " cause=nil-access" : "", (long long)_yeet_line, cf);
        ::write(STDERR_FILENO, crash_buf, ::strlen(crash_buf));

        // Print Yeet-level call stack (innermost first)
        const char* stack_hdr = "YEET_STACK_BEGIN\n";
        ::write(STDERR_FILENO, stack_hdr, ::strlen(stack_hdr));
        for (int64_t i = (int64_t)_yeet_call_stack.size()-1; i >= 0; --i) {
            auto& f = _yeet_call_stack[i];
            char frame_buf[512];
            ::std::snprintf(frame_buf, sizeof(frame_buf),
                "YEET_FRAME method=%s file=%s line=%lld\n",
                f.method, f.file ? f.file : "<unknown>", (long long)f.line);
            ::write(STDERR_FILENO, frame_buf, ::strlen(frame_buf));
        }
        const char* stack_end = "YEET_STACK_END\n";
        ::write(STDERR_FILENO, stack_end, ::strlen(stack_end));
        _yeet_print_native_trace();
    } else {
        // Direct run: a concise, human-readable report instead of the raw dump.
        if (nilish) {
            const char* h = "\nyeet: nil access\n"
                "  A message was sent to a nil value, or a nil result was used "
                "without a guard.\n";
            ::write(STDERR_FILENO, h, ::strlen(h));
        } else {
            char hb[128];
            ::std::snprintf(hb, sizeof(hb), "\nyeet: crash (%s)\n", signame);
            ::write(STDERR_FILENO, hb, ::strlen(hb));
        }
        _yeet_print_human_location_and_stack();
        if (nilish) {
            const char* hint =
                "  Fix: guard the send with [?recv sel:...] (or a dotted value "
                "with .?member), and supply a default with `?? ...`.\n";
            ::write(STDERR_FILENO, hint, ::strlen(hint));
        }
    }

    // Re-raise with default handler so core dump still works
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}

static void _yeet_install_signals(const char* source_file) {
    _yeet_file = source_file;
    // `yeet run` sets YEET_CRASH_STRUCTURED so the handler emits the machine
    // block it parses into a panel; a directly-run binary leaves it unset and
    // gets the human-readable report. Read once here (not in the handler).
    _yeet_crash_structured = (::getenv("YEET_CRASH_STRUCTURED") != nullptr);
    // ADV-§8 Med: run the handler on a dedicated ALTERNATE stack. A stack overflow
    // (runaway recursion) raises SIGSEGV with the normal stack exhausted; without
    // an alternate stack the handler has no room to run, so the crash report is
    // lost and the process dies silently (or double-faults). sigaltstack + the
    // SA_ONSTACK flag below give the handler its own stack, so the report — and the
    // nil-access/overflow diagnosis — still lands on an overflow. Installed once.
    {
        static bool _alt_ready = false;
        // hold the alt-stack in a static so it stays a live root —
        // the kernel keeps using it, but LeakSanitizer (ASan lane) otherwise reports the
        // malloc as leaked on every run because no C++ pointer retained it.
        static void* _mem = nullptr;
        if (!_alt_ready) {
            // SIGSTKSZ is a runtime value on modern glibc; floor it at 64 KiB.
            ::std::size_t _sz = (::std::size_t)SIGSTKSZ;
            if (_sz < (::std::size_t)(64 * 1024)) {
                _sz = (::std::size_t)(64 * 1024);
            }
            _mem = ::std::malloc(_sz);
            if (_mem) {
                stack_t _ss;
                ::memset(&_ss, 0, sizeof(_ss));
                _ss.ss_sp = _mem;
                _ss.ss_size = _sz;
                _ss.ss_flags = 0;
                if (::sigaltstack(&_ss, nullptr) == 0) {
                    _alt_ready = true;
                } else {
                    ::std::free(_mem);
                    _mem = nullptr;
                }
            }
        }
    }
    // SA_SIGINFO so the handler receives siginfo_t (the faulting address, used to
    // tell a nil-receiver access from any other segfault). SA_ONSTACK so it runs on
    // the alternate stack installed above (survives a stack-overflow SIGSEGV).
    struct ::sigaction sa;
    ::memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = _yeet_signal_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    ::sigemptyset(&sa.sa_mask);
    ::sigaction(SIGSEGV, &sa, nullptr);
    ::sigaction(SIGABRT, &sa, nullptr);
    ::sigaction(SIGFPE,  &sa, nullptr);
    ::sigaction(SIGBUS,  &sa, nullptr);
    // a write to a pipe or socket whose reader has gone raises SIGPIPE,
    // whose default action kills the process silently — exit status 141, no crash
    // report, no catch. Every Yeet writer already handles the EPIPE that write()
    // returns once the signal is ignored (Process::writeStdin stops, the socket
    // writers use MSG_NOSIGNAL), so ignoring it here, in the prelude's startup, is
    // what makes "the peer went away" a value instead of a death. It used to be
    // ignored only by a static initialiser in Yeet.Net.Sockets, so a program that
    // imported Process but not Sockets died. A disposition the program set itself
    // (a Yeet Signal wait) is left alone.
    {
        struct ::sigaction cur;
        ::memset(&cur, 0, sizeof(cur));
        if (::sigaction(SIGPIPE, nullptr, &cur) == 0 && cur.sa_handler == SIG_DFL) {
            ::signal(SIGPIPE, SIG_IGN);
        }
    }
    // standard output is written a
    // line at a time wherever it goes. C leaves stdout line-buffered on a terminal but
    // block-buffered into a file or a pipe, so a server started with `> log` showed an
    // empty log for as long as it ran, and lost every line still in the buffer when it
    // was stopped with a signal. On a terminal nothing changes. (This runs at program
    // start, before anything has been written, which is when setvbuf may be called.)
    if (!::isatty(STDOUT_FILENO)) {
        ::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
    }
}

// yeet_fail_nonnull — a NonNull<T> was constructed from a null shared_ptr: a native
// return declared non-null produced nil. Loud, readable, always on (not a debug-only
// assert): the lie is reported at its SOURCE, with the Yeet location and call stack,
// then the process aborts. Under `yeet run` (YEET_CRASH_STRUCTURED) it emits the same
// machine-readable YEET_CRASH block the signal handler does, with `cause=nonnull`, so
// yeetc renders its panel; yeetc keeps only the first block, so the SIGABRT handler's
// own block (if any) is ignored — we reset SIGABRT to default anyway so a direct run
// does not print two reports. Not a signal context: snprintf/malloc are fine here.
[[noreturn]] inline void yeet_fail_nonnull(const char* mangled_type) {
    _yeet_restore_terminal();   // TERM-2
    int st = 0;
    char* dem = mangled_type ? ::abi::__cxa_demangle(mangled_type, nullptr, nullptr, &st) : nullptr;
    const char* tn = (dem && st == 0) ? dem : (mangled_type ? mangled_type : "?");
    if (_yeet_crash_structured) {
        char buf[1024];
        const char* cf = _yeet_file ? _yeet_file : "<unknown>";
        ::std::snprintf(buf, sizeof(buf), "YEET_CRASH signal=SIGABRT cause=nonnull type=%s line=%lld file=%s\n",
                        tn, (long long)_yeet_line, cf);
        ::write(STDERR_FILENO, buf, ::strlen(buf));
        const char* sb = "YEET_STACK_BEGIN\n";
        ::write(STDERR_FILENO, sb, ::strlen(sb));
        for (int64_t i = (int64_t)_yeet_call_stack.size()-1; i >= 0; --i) {
            auto& f = _yeet_call_stack[i];
            ::std::snprintf(buf, sizeof(buf), "YEET_FRAME method=%s file=%s line=%lld\n",
                            f.method ? f.method : "<anonymous>", f.file ? f.file : "<unknown>", (long long)f.line);
            ::write(STDERR_FILENO, buf, ::strlen(buf));
        }
        const char* se = "YEET_STACK_END\n";
        ::write(STDERR_FILENO, se, ::strlen(se));
        _yeet_print_native_trace();
    } else {
        char hb[768];
        ::std::snprintf(hb, sizeof(hb),
            "\nyeet: non-null violation\n"
            "  A native return declared non-null produced nil (NonNull<%s> built from null).\n", tn);
        ::write(STDERR_FILENO, hb, ::strlen(hb));
        _yeet_print_human_location_and_stack();
        const char* hint =
            "  This is a bug in the native module, not in the Yeet program: either the return\n"
            "  really can be nil (type it as a bare shared_ptr, so Yeet sees T?) or its producer\n"
            "  must not hand back null.\n";
        ::write(STDERR_FILENO, hint, ::strlen(hint));
    }
    if (dem) {
        ::free(dem);
    }
    ::signal(SIGABRT, SIG_DFL);
    ::std::abort();
}

// YeetBytes — raw byte buffer, used by Stream and Bytes (below)
using YeetBytes = ::std::vector<uint8_t>;
// Entry — key/value pair for Map traversal
template<typename K, typename V>
class Entry {
public:
    K key;
    V value;
    Entry(const K& k, const V& v) : key(k), value(v) {}
};


template<typename Elem, typename X> inline Elem yeet_elem_as(X&& x);   // defined below; YeetMap::set_to's Value form names it

template<typename K, typename V>
/// A collection of key–value pairs kept in insertion order (set:to: inserts or replaces, get: reads, remove: deletes, containsKey: tests, and count / keys / values report the contents).
class YeetMap {
public:
    // ONE table. `_order` is the data — dense, in
    // insertion order; `_index` maps a live key to its slot. One SipHash pass and one
    // key copy per new insert (the #6 insertion-order + O(1)-remove design kept a value
    // map AND a position map AND the key vector — three hashes and three key copies).
    // A removed slot is tombstoned (its value moved out, so it is null) and compacted
    // when the dead slots pass half; slot i is live iff _index[_order[i].first] == i, so
    // a key removed and re-inserted gets a fresh slot and is never double-listed.
    ::std::vector<::std::pair<K, V>> _order;
    ::std::unordered_map<K, ::std::size_t, YeetSeededHash<K>> _index;
    ::std::size_t _dead = 0;

    YeetMap() {}
private:
    bool _slot_live(::std::size_t i) const {
        auto p = _index.find(_order[i].first);
        return p != _index.end() && p->second == i;
    }
    void _compact() {
        ::std::vector<::std::pair<K, V>> dense; dense.reserve(_index.size());
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                dense.push_back(::std::move(_order[i]));
            }
        }
        _order.swap(dense);
        _index.clear();
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            _index[_order[i].first] = i;
        }
        _dead = 0;
    }
public:

    ::std::optional<V> get(const K& key) const {
        auto it = _index.find(key);
        if (it != _index.end()) {
            return _order[it->second].second;
        }
        return ::std::nullopt;
    }

    void set_to(const K& key, const V& value) { put_(key, value); }
    // A Value VALUE into a typed map (`Map#String,String m; [m set:k to:v]` with v a String
    // Value): converted through yeet_elem_as<V> — the explicit form of what the implicit
    // const std::string& conversion did. Only
    // when V is not Value and the argument is one; the exact-match forms stay above.
    template<typename KK, typename X, typename = ::std::enable_if_t<
        !::std::is_same_v<V, Value> && ::std::is_same_v<::std::decay_t<X>, Value>
        && (::std::is_same_v<::std::decay_t<KK>, K> || yeet_is_value_key_v<K, ::std::decay_t<KK>>
            || ::std::is_convertible_v<KK, K>)>>
    void set_to(const KK& key, const X& value) { set_to_conv_(key, yeet_elem_as<V>(value)); }
private:
    // The one choke point that keeps _index in step with _order on every insert. try_emplace
    // is one hash: it inserts (key -> new slot) if absent, else leaves the slot and we
    // overwrite the value in place.
    void put_(const K& key, const V& value) {
        auto [it, inserted] = _index.try_emplace(key, _order.size());
        if (inserted) { _order.emplace_back(key, value); }
        else { _order[it->second].second = value; }
    }
    void set_to_conv_(const K& key, const V& value) { put_(key, value); }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<K, U>>>
    void set_to_conv_(const U& key, const V& value) { put_(yeet_key_conv<K>::get(key), value); }
public:

    ::std::optional<V> remove(const K& key) {
        auto it = _index.find(key);
        if (it != _index.end()) {
            ::std::size_t pos = it->second;
            V v = ::std::move(_order[pos].second);   // tombstone: value moved out (now empty/null)
            _index.erase(it);
            ++_dead;
            if (_dead > 8 && _dead * 2 > _order.size()) {
                _compact();
            }
            return v;
        }
        return ::std::nullopt;
    }

    // A String Value key into a Map#String…: looked up through yeet_key_view, so an inline
    // key is never promoted to a heap block for the lookup (phase 4; the last per-identifier
    // cost in the lexer profile). Exact-match overloads, so they win over the conversion.
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<K, U>>>
    ::std::optional<V> get(const U& key) const { return get(yeet_key_conv<K>::get(key)); }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<K, U>>>
    void set_to(const U& key, const V& value) { put_(yeet_key_conv<K>::get(key), value); }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<K, U>>>
    ::std::optional<V> remove(const U& key) { return remove(yeet_key_conv<K>::get(key)); }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<K, U>>>
    bool containsKey(const U& key) const { return _index.count(yeet_key_conv<K>::get(key)) > 0; }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<K, U>>>
    V getOrDefault_default(const U& key, const V& def) const { return getOrDefault_default(yeet_key_conv<K>::get(key), def); }

    void removeAll() { _order.clear(); _index.clear(); _dead = 0; }

    /// True when the map has an entry for the key.
    bool containsKey(const K& key) const { return _index.count(key) > 0; }

    V getOrDefault_default(const K& key, const V& def) const {
        auto it = _index.find(key);
        return (it != _index.end()) ? _order[it->second].second : def;
    }

    void merge(const YeetMap<K,V>& other) {
        for (::std::size_t i = 0; i < other._order.size(); ++i) {
            if (!other._slot_live(i)) {
                continue;
            }
            put_(other._order[i].first, other._order[i].second);
        }
    }

    int64_t get_count() const { return static_cast<int64_t>(_index.size()); }
    bool get_isEmpty() const { return _index.empty(); }

    // Iteration is in insertion order (see _order). Snapshots, as before — skipping
    // tombstoned slots.
    ::std::vector<K> get_keys() const {
        ::std::vector<K> result; result.reserve(_index.size());
        if (_dead == 0) {
            for (const auto& e : _order) {
                result.push_back(e.first);
            }
            return result;
        }
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                result.push_back(_order[i].first);
            }
        }
        return result;
    }

    ::std::vector<V> get_values() const {
        ::std::vector<V> result; result.reserve(_index.size());
        if (_dead == 0) {
            for (const auto& e : _order) {
                result.push_back(e.second);
            }
            return result;
        }
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                result.push_back(_order[i].second);
            }
        }
        return result;
    }

    ::std::vector<Entry<K,V>> get_entries() const {
        ::std::vector<Entry<K,V>> result; result.reserve(_index.size());
        if (_dead == 0) {
            for (const auto& e : _order) {
                result.emplace_back(e.first, e.second);
            }
            return result;
        }
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                result.emplace_back(_order[i].first, _order[i].second);
            }
        }
        return result;
    }

    static YeetMap<K,V> initWithKeys_withValues() { return YeetMap<K,V>(); }
};


template<typename T>
/// An unordered collection of unique values.
class YeetSet {
public:
    // (perf #1): single table, as YeetMap. Membership, O(1) remove and
    // insertion order all come from _pos (element -> slot) plus _order; no second table.
    ::std::vector<T> _order;
    // O(1) remove via tombstones, as YeetMap — see its _pos note.
    ::std::unordered_map<T, ::std::size_t, YeetSeededHash<T>> _pos;
    ::std::size_t _dead = 0;

    YeetSet() {}
private:
    bool _slot_live(::std::size_t i) const {
        auto p = _pos.find(_order[i]);
        return p != _pos.end() && p->second == i;
    }
    void _compact() {
        ::std::vector<T> dense; dense.reserve(_pos.size());
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                dense.push_back(::std::move(_order[i]));
            }
        }
        _order.swap(dense);
        _pos.clear();
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            _pos[_order[i]] = i;
        }
        _dead = 0;
    }
public:

    /// Adds a value to the set; a duplicate is ignored.
    void add(const T& value) {
        if (_pos.try_emplace(value, _order.size()).second) {
            _order.push_back(value);
        }
    }

    /// Removes a value from the set; true when it was present.
    bool remove(const T& value) {
        auto pit = _pos.find(value);
        if (pit != _pos.end()) {
            _pos.erase(pit); ++_dead;
            if (_dead > 8 && _dead * 2 > _order.size()) {
                _compact();
            }
            return true;
        }
        return false;
    }

    /// Removes every element from the set.
    void removeAll() { _order.clear(); _pos.clear(); _dead = 0; }

    /// True when the set contains the value.
    bool contains(const T& value) const { return _pos.count(value) > 0; }

    // A String Value into a Set#String: through yeet_key_view, no promotion (phase 4).
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<T, U>>>
    bool contains(const U& value) const { return _pos.count(yeet_key_conv<T>::get(value)) > 0; }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<T, U>>>
    void add(const U& value) { add(static_cast<T>(yeet_key_conv<T>::get(value))); }
    template<typename U, typename = ::std::enable_if_t<yeet_is_value_key_v<T, U>>>
    bool remove(const U& value) { return remove(static_cast<T>(yeet_key_conv<T>::get(value))); }

    int64_t get_count() const { return static_cast<int64_t>(_pos.size()); }
    bool get_isEmpty() const { return _pos.empty(); }

    /// A new set with the elements of both sets (insertion order: this, then other).
    YeetSet<T> union_op(const YeetSet<T>& other) const {
        YeetSet<T> result;
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                result.add(_order[i]);
            }
        }
        for (::std::size_t i = 0; i < other._order.size(); ++i) {
            if (other._slot_live(i)) {
                result.add(other._order[i]);
            }
        }
        return result;
    }

    /// A new set with the elements present in both sets.
    YeetSet<T> intersection(const YeetSet<T>& other) const {
        YeetSet<T> result;
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i) && other._pos.count(_order[i])) {
                result.add(_order[i]);
            }
        }
        return result;
    }

    /// A new set with the elements in this set but not in the other.
    YeetSet<T> difference(const YeetSet<T>& other) const {
        YeetSet<T> result;
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i) && !other._pos.count(_order[i])) {
                result.add(_order[i]);
            }
        }
        return result;
    }

    /// True when every element is also in the other set.
    bool isSubset(const YeetSet<T>& other) const {
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i) && !other._pos.count(_order[i])) {
                return false;
            }
        }
        return true;
    }

    /// True when every element of the other set is also in this set.
    bool isSuperset(const YeetSet<T>& other) const { return other.isSubset(*this); }

    /// The set's elements as an array, in insertion order.
    ::std::vector<T> toArray() const {
        ::std::vector<T> result; result.reserve(_pos.size());
        if (_dead == 0) {
            for (const auto& e : _order) {
                result.push_back(e);
            }
            return result;
        }
        for (::std::size_t i = 0; i < _order.size(); ++i) {
            if (_slot_live(i)) {
                result.push_back(_order[i]);
            }
        }
        return result;
    }

    static YeetSet<T> initWithType() { return YeetSet<T>(); }
/// Create a set from the unique values of an array.

    static YeetSet<T> initWithArray(const ::std::vector<T>& arr) {
        YeetSet<T> result;
        for (auto& v : arr) {
            result.add(v);
        }
        return result;
    }
};

// Set#<Protocol> and Map#<Protocol> are covariant like Array#<Protocol>
// (yeet_array_upcast): a Set#Dog or Map#Dog whose element class conforms to the protocol is
// copied, element by element and in insertion order, into a fresh collection of the
// protocol. A Set of class elements hashes by identity, and a Dog converts to the same
// protocol pointer every time, so membership in the copy is the original's. Emitted only by
// the transpiler's _coerce hook at a crossing where both element types are known.
template <typename Base, typename Derived>
YeetSet<::std::shared_ptr<Base>> yeet_set_upcast(const YeetSet<::std::shared_ptr<Derived>>& src) {
    YeetSet<::std::shared_ptr<Base>> out;
    for (const auto& e : src.toArray()) {
        out.add(::std::shared_ptr<Base>(e));
    }
    return out;
}
template <typename Base, typename K, typename Derived>
YeetMap<K, ::std::shared_ptr<Base>> yeet_map_upcast(const YeetMap<K, ::std::shared_ptr<Derived>>& src) {
    YeetMap<K, ::std::shared_ptr<Base>> out;
    for (const auto& e : src.get_entries()) {
        out.set_to(e.key, ::std::shared_ptr<Base>(e.value));
    }
    return out;
}


// ADV-§1 Med: static_cast<int64_t>(double) is undefined behaviour for NaN, ±inf,
// or a value outside int64 range (observed to yield INT64_MIN). Convert through
// this guard so a bad Float→Int conversion throws a catchable Exception instead.
inline int64_t yeet_double_to_int64(double x) {
    if (!::std::isfinite(x)) {
        throw Exception("Float -> Int: value is not finite (NaN or infinity)");
    }
    // 2^63 is exactly representable as a double; INT64_MIN (= -2^63) is valid.
    if (x >= 9223372036854775808.0 || x < -9223372036854775808.0) {
        throw Exception("Float -> Int: value out of Int range");
    }
    return static_cast<int64_t>(x);
}

class Math {
public:
    /// The ratio of a circle's circumference to its diameter (π).
    static constexpr double pi = 3.14159265358979323846;
    /// Euler's number, the base of the natural logarithm (e).
    static constexpr double e = 2.71828182845904523536;
    /// The absolute value of a number.

    static int64_t abs(int64_t x) {
        // ADV-§1 Med: -INT64_MIN overflows int64 (undefined behaviour).
        if (x == INT64_MIN) {
            throw Exception("Math.abs: INT64_MIN has no representable absolute value");
        }
        return x < 0 ? -x : x;
    }
    static double abs(double x) { return ::std::fabs(x); }
    /// The smaller of two numbers.

    static int64_t min_b(int64_t a, int64_t b) { return a < b ? a : b; }
    /// The larger of two numbers.
    static int64_t max_b(int64_t a, int64_t b) { return a > b ? a : b; }
    static double min_b(double a, double b) { return a < b ? a : b; }
    static double max_b(double a, double b) { return a > b ? a : b; }
    // Phase 5: an Int / Float argument is a Value, and `abs(Value)` / `min_b(Value, Value)`
    // would be ambiguous between the int64_t and the double overloads. Exact-match
    // templates (enabled only for a Value) dispatch on the tag: Int stays Int, anything
    // else goes the double way, as the Yeet types would have picked. Defined where
    // Value is complete (yeet_core_value.h).
    template<typename V, typename = ::std::enable_if_t<::std::is_same_v<V, Value>>>
    static V abs(const V& x);
    template<typename V, typename W, typename = ::std::enable_if_t<::std::is_same_v<V, Value> || ::std::is_same_v<W, Value>>>
    static Value min_b(const V& a, const W& b);
    template<typename V, typename W, typename = ::std::enable_if_t<::std::is_same_v<V, Value> || ::std::is_same_v<W, Value>>>
    static Value max_b(const V& a, const W& b);
    /// The largest integer not greater than the given value.

    static int64_t floor(double x) { return yeet_double_to_int64(::std::floor(x)); }
    /// The smallest integer not less than the given value.
    static int64_t ceil(double x) { return yeet_double_to_int64(::std::ceil(x)); }
    /// The given value rounded to the nearest integer.
    static int64_t round(double x) { return yeet_double_to_int64(::std::round(x)); }
    /// A base raised to the given exponent.

    static double pow_exp(double base, double exp) { return ::std::pow(base, exp); }
    /// The square root of a number.
    static double sqrt(double x) { return ::std::sqrt(x); }
    /// The sine of an angle given in radians.

    static double sin(double x) { return ::std::sin(x); }
    /// The cosine of an angle given in radians.
    static double cos(double x) { return ::std::cos(x); }
    /// The angle, in radians, of the point (x, y) measured from the positive x-axis (atan2).
    static double atan2_y(double y, double x) { return ::std::atan2(y, x); }
    /// A random non-negative integer.

    static int64_t randomInt();
    /// A random integer in the inclusive range from the first argument to the second.

    static int64_t randomIntFrom_to(int64_t from, int64_t to);
    /// A random floating-point number in the half-open range [0, 1).

    static double randomFloat();
};

// String methods — yeet_string_* helpers

/// True when the string contains the substring.
inline bool yeet_string_contains(const ::std::string& s, const ::std::string& sub) { return s.find(sub) != ::std::string::npos; }
/// True when the string starts with the prefix.
inline bool yeet_string_startsWith(const ::std::string& s, const ::std::string& prefix) { return s.rfind(prefix, 0) == 0; }
/// True when the string ends with the suffix.
inline bool yeet_string_endsWith(const ::std::string& s, const ::std::string& suffix) { return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0; }
inline int64_t yeet_string_codepoints(const ::std::string& s) { int64_t n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) {
            n++;
        }
    }
    return n;
}

/// The index of the first occurrence of the substring, or -1 if absent.
inline int64_t yeet_string_indexOf(const ::std::string& s, const ::std::string& sub) {
    auto pos = s.find(sub);
    return (pos == ::std::string::npos) ? -1 : static_cast<int64_t>(pos);
}

/// The index of the last occurrence of the substring, or -1 if absent.
inline int64_t yeet_string_lastIndexOf(const ::std::string& s, const ::std::string& sub) {
    auto pos = s.rfind(sub);
    return (pos == ::std::string::npos) ? -1 : static_cast<int64_t>(pos);
}

/// The one-character string at the given index; raises if the index is out of bounds.
inline ::std::string yeet_string_charAt(const ::std::string& s, int64_t index) {
    int64_t sz = static_cast<int64_t>(s.size());
    if (index < 0 || index >= sz) {
        throw Exception("String.charAt: index " + ::std::to_string(index) + " out of bounds (length=" + ::std::to_string(sz) + ")");
    }
    return ::std::string(1, s[static_cast<size_t>(index)]);
}
/// The unsigned byte (0–255) at the given index; raises if the index is out of bounds. The allocation-free fast path for scanning a string's bytes (charAt: builds a one-character String per call).
inline int64_t yeet_string_byteAt(const ::std::string& s, int64_t index) {
    int64_t sz = static_cast<int64_t>(s.size());
    if (index < 0 || index >= sz) {
        throw Exception("String.byteAt: index " + ::std::to_string(index) + " out of bounds (length=" + ::std::to_string(sz) + ")");
    }
    return static_cast<int64_t>(static_cast<unsigned char>(s[static_cast<size_t>(index)]));
}
/// The substring of the given length starting at an index; raises if the range is out of bounds.
inline ::std::string yeet_string_substring_length(const ::std::string& s, int64_t start, int64_t len) {
    int64_t sz = static_cast<int64_t>(s.size());
    // P2-14: out-of-bounds start now matches element access (IndexOutOfBoundsException).
    if (start < 0 || start > sz) {
        throw IndexOutOfBoundsException(start, sz);
    }
    // P2-14: `len > sz - start` instead of `start + len > sz` so a huge len (e.g. INT64_MAX)
    // cannot wrap the sum negative and slip past the check.
    if (len < 0 || len > sz - start) {
        throw Exception("String.substring: length " + ::std::to_string(len) + " exceeds available characters from index " + ::std::to_string(start) + " (length=" + ::std::to_string(sz) + ")");
    }
    return s.substr(static_cast<size_t>(start), static_cast<size_t>(len));
}
/// The substring between two indices, end exclusive; raises if the range is out of bounds.
inline ::std::string yeet_string_substringFrom_to(const ::std::string& s, int64_t start, int64_t end) {
    int64_t sz = static_cast<int64_t>(s.size());
    if (start < 0 || start > sz) {
        throw IndexOutOfBoundsException(start, sz);
    }
    if (end < start || end > sz) {
        throw Exception("String.substringFrom: end " + ::std::to_string(end) + " out of bounds (length=" + ::std::to_string(sz) + ")");
    }
    return s.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
}

/// The string with the first occurrence of the target replaced.
inline ::std::string yeet_string_replace_with(const ::std::string& s, const ::std::string& target, const ::std::string& replacement) {
    ::std::string result = s;
    auto pos = result.find(target);
    if (pos != ::std::string::npos) {
        result.replace(pos, target.size(), replacement);
    }
    return result;
}

/// The string with every occurrence of the target replaced.
inline ::std::string yeet_string_replaceAll_with(const ::std::string& s, const ::std::string& target, const ::std::string& replacement) {
    // find("", pos) returns pos, so an empty target looped forever —
    // growing the result until std::bad_alloc (or hanging when the replacement
    // was empty too). There is nothing to replace; return the input unchanged.
    if (target.empty()) {
        return s;
    }
    ::std::string result = s;
    size_t pos = 0;
    while ((pos = result.find(target, pos)) != ::std::string::npos) {
        result.replace(pos, target.size(), replacement);
        pos += replacement.size();
    }
    return result;
}

// ADV-§1 Low: cap pad/repeat result size so a width or count like 10^12 can't
// request a terabyte-scale allocation. 256 MiB is far above any legitimate use.
#define YEET_CORE_STRING_MAX_RESULT_BYTES (256u * 1024u * 1024u)

/// The string padded on the left to the given width using the fill string's first character.
inline ::std::string yeet_string_padLeft_with(const ::std::string& s, int64_t width, const ::std::string& ch) {
    if (static_cast<int64_t>(s.size()) >= width) {
        return s;
    }
    // ADV-§1 Low: an empty fill string would index ch[0] out of range (UB) — fall
    // back to a space; and refuse an absurd width before allocating.
    if (width > (int64_t)YEET_CORE_STRING_MAX_RESULT_BYTES) {
        throw Exception("String.padLeft: width " + ::std::to_string(width) + " exceeds the maximum string size");
    }
    char fill = ch.empty() ? ' ' : ch[0];
    return ::std::string(static_cast<size_t>(width) - s.size(), fill) + s;
}

/// The string padded on the right to the given width using the fill string's first character.
inline ::std::string yeet_string_padRight_with(const ::std::string& s, int64_t width, const ::std::string& ch) {
    if (static_cast<int64_t>(s.size()) >= width) {
        return s;
    }
    if (width > (int64_t)YEET_CORE_STRING_MAX_RESULT_BYTES) {
        throw Exception("String.padRight: width " + ::std::to_string(width) + " exceeds the maximum string size");
    }
    char fill = ch.empty() ? ' ' : ch[0];
    return s + ::std::string(static_cast<size_t>(width) - s.size(), fill);
}

/// The string repeated the given number of times.
inline ::std::string yeet_string_repeat(const ::std::string& s, int64_t count) {
    if (count <= 0) {
        return "";
    }
    // ADV-§1 Low: refuse a result that would exceed the maximum string size,
    // rather than attempting a terabyte-scale allocation for a huge count.
    if (!s.empty() && count > (int64_t)(YEET_CORE_STRING_MAX_RESULT_BYTES / s.size())) {
        throw Exception("String.repeat: result exceeds the maximum string size");
    }
    ::std::string result;
    result.reserve(s.size() * static_cast<size_t>(count));
    for (int64_t i = 0; i < count; ++i) {
        result += s;
    }
    return result;
}

/// The string split on the delimiter into an array of parts; an empty delimiter splits into single characters.
inline ::std::vector<::std::string> yeet_string_split(const ::std::string& s, const ::std::string& delim) {
    ::std::vector<::std::string> result;
    if (delim.empty()) {
        for (char c : s) {
            result.push_back(::std::string(1, c));
        }
        return result;
    }
    size_t start = 0, end;
    while ((end = s.find(delim, start)) != ::std::string::npos) {
        result.push_back(s.substr(start, end - start));
        start = end + delim.size();
    }
    result.push_back(s.substr(start));
    return result;
}

// ASCII letters only, whatever the C locale: the bytes of a multi-byte UTF-8 character are
// never touched. (std::toupper on a plain `char` is undefined for bytes ≥ 0x80, and under
// a single-byte locale it would rewrite them.)
/// The string with every letter uppercased.
inline ::std::string yeet_string_uppercased(const ::std::string& s) { ::std::string r = s;
    for (auto& c : r) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return r;
}
/// The string with every letter lowercased.
inline ::std::string yeet_string_lowercased(const ::std::string& s) { ::std::string r = s;
    for (auto& c : r) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return r;
}
/// The string with leading and trailing whitespace removed.
inline ::std::string yeet_string_trimmed(const ::std::string& s) {
    size_t start = s.find_first_not_of(" \t\n\r");
    if (start == ::std::string::npos) {
        return "";
    }
    return s.substr(start, s.find_last_not_of(" \t\n\r") - start + 1);
}
/// The string with its characters in reverse order.
inline ::std::string yeet_string_reversed(const ::std::string& s) { return ::std::string(s.rbegin(), s.rend()); }

// Character classification (operate on single-char strings from charAt:)
/// True when the first character is a letter.
inline bool yeet_string_isLetter(const ::std::string& s) { return !s.empty() && ::std::isalpha((unsigned char)s[0]); }
/// True when the first character is a digit.
inline bool yeet_string_isDigit(const ::std::string& s) { return !s.empty() && ::std::isdigit((unsigned char)s[0]); }
/// True when the first character is a letter or digit.
inline bool yeet_string_isAlphanumeric(const ::std::string& s) { return !s.empty() && ::std::isalnum((unsigned char)s[0]); }
/// True when the first character is an uppercase letter.
inline bool yeet_string_isUppercase(const ::std::string& s) { return !s.empty() && ::std::isupper((unsigned char)s[0]); }
/// True when the first character is a lowercase letter.
inline bool yeet_string_isLowercase(const ::std::string& s) { return !s.empty() && ::std::islower((unsigned char)s[0]); }
/// True when the first character is whitespace.
inline bool yeet_string_isWhitespace(const ::std::string& s) { return !s.empty() && ::std::isspace((unsigned char)s[0]); }
/// True when the first character is punctuation.
inline bool yeet_string_isPunctuation(const ::std::string& s) { return !s.empty() && ::std::ispunct((unsigned char)s[0]); }
/// The ASCII code of the first character, or 0 when the string is empty.
inline int64_t yeet_string_asciiValue(const ::std::string& s) { return s.empty() ? 0 : (int64_t)(unsigned char)s[0]; }
// P2-14: a code outside a single byte used to be masked to its low 8 bits (`fromAscii:300`
// gave ','), hiding the bug. It now raises a catchable Exception.
/// A one-character string from an ASCII code.
inline ::std::string yeet_string_fromAscii(int64_t code) {
    if (code < 0 || code > 255) {
        throw Exception("String.fromAscii: code " + ::std::to_string(code) + " out of range 0..255");
    }
    return ::std::string(1, (char)(code & 0xFF));
}
/// The first / last character as a one-character string, or "" when empty (String.first / .last).
inline ::std::string yeet_string_first(const ::std::string& s) { return s.empty() ? ::std::string() : ::std::string(1, s.front()); }
inline ::std::string yeet_string_last(const ::std::string& s)  { return s.empty() ? ::std::string() : ::std::string(1, s.back()); }
// Whole-string query
/// True when the string is empty or contains only whitespace.
inline bool yeet_string_isBlank(const ::std::string& s) { return s.find_first_not_of(" \t\n\r") == ::std::string::npos; }

/// This string with the elements of an array appended, concatenated with no separator.
/// The parts joined into one string with a separator between them.
inline ::std::string yeet_string_join(const ::std::vector<::std::string>& parts, const ::std::string& sep) {
    ::std::string result;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            result += sep;
        }
        result += parts[i];
    }
    return result;
}

/// The string split into lines. A final newline does not yield a trailing empty line, and a
/// carriage return before a newline is stripped (so "\r\n" endings work). Matches the line split
/// of Rust's str::lines, Java's String.lines and Python's str.splitlines.
inline ::std::vector<::std::string> yeet_string_lines(const ::std::string& s) {
    ::std::vector<::std::string> result = yeet_string_split(s, ::std::string("\n"));
    if (!result.empty() && result.back().empty()) {
        result.pop_back(); // a final '\n' adds no empty line
    }
    for (auto& line : result) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back(); // strip a '\r' from a "\r\n" ending
        }
    }
    return result;
}
/// The string split into whitespace-separated words.
inline ::std::vector<::std::string> yeet_string_words(const ::std::string& s) {
    ::std::vector<::std::string> result;
    ::std::istringstream iss(s);
    ::std::string word;
    while (iss >> word) {
        result.push_back(word);
    }
    return result;
}

// [s toInt] — : a string that is not an integer is ABSENCE, not zero.
// Before this returned 0 for "abc", "" and "99999999999999999999" alike, so a
// miss was indistinguishable from a parsed zero (and `?? 0` was the identity),
// while toIntWithRadix: next door already returned null. Now every String
// parse is a T?: null for not-a-number, trailing junk, an empty string, and a
// value that does not fit in 64 bits (the same rule as Swift's Int(_:) and
// Rust's parse()). Leading/trailing whitespace is not trimmed — [[s trimmed] toInt].
/// The string parsed as a decimal integer (an optional leading sign is allowed), or nil when it is empty, has any character that is not part of the number, or does not fit in 64 bits.
inline ::std::optional<int64_t> yeet_string_toInt(const ::std::string& s) {
    if (s.empty() || ::std::isspace(static_cast<unsigned char>(s[0]))) {
        return ::std::nullopt; // stoll would skip leading blanks
    }
    try { size_t pos; auto v = ::std::stoll(s, &pos);
        if (pos == s.size()) {
            return v;
        }
    } catch (...) {
    }
    return ::std::nullopt;
}

// [s toIntWithRadix:r] — parse s as an integer in base r (2–36). An optional
// leading '+' or '-' is allowed; letters are case-insensitive. Returns null
// (empty optional) for an empty string, a bad digit, a bad radix, or overflow.
/// The string parsed as an integer in the given radix (2-36), or nil when it is not valid.
inline ::std::optional<int64_t> yeet_string_toIntWithRadix(const ::std::string& s, int64_t radix) {
    if (radix < 2 || radix > 36) {
        return ::std::nullopt;
    }
    size_t i = 0;
    bool neg = false;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) { neg = (s[i] == '-'); ++i; }
    if (i >= s.size()) {
        return ::std::nullopt;
    }
    const uint64_t limit = neg ? (static_cast<uint64_t>(INT64_MAX) + 1) : static_cast<uint64_t>(INT64_MAX);
    uint64_t acc = 0;
    for (; i < s.size(); ++i) {
        char c = s[i];
        int64_t d;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'z') {
            d = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'Z') {
            d = c - 'A' + 10;
        } else {
            return ::std::nullopt;
        }
        if (d >= radix) {
            return ::std::nullopt;
        }
        if (acc > (limit - static_cast<uint64_t>(d)) / static_cast<uint64_t>(radix)) {
            return ::std::nullopt;
        }
        acc = acc * static_cast<uint64_t>(radix) + static_cast<uint64_t>(d);
    }
    if (neg) {
        return acc == static_cast<uint64_t>(INT64_MAX) + 1 ? INT64_MIN : -static_cast<int64_t>(acc);
    }
    return static_cast<int64_t>(acc);
}

// [s hexValue] — "ff" / "FF" / "0xff" -> 255. Null if s isn't hex digits.
/// The string parsed as a hexadecimal integer (an optional 0x prefix is allowed), or nil when it is not valid hex.
inline ::std::optional<int64_t> yeet_string_hexValue(const ::std::string& s) {
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        return yeet_string_toIntWithRadix(s.substr(2), 16);
    }
    if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
        return ::std::nullopt;
    }
    return yeet_string_toIntWithRadix(s, 16);
}

/// The string parsed as a finite floating-point number ("1.5", "-2e3"), or nil when it is empty, has any character that is not part of the number, is a hex-float ("0x1p3"), is non-finite ("inf", "nan"), or overflows a Float.
inline ::std::optional<double> yeet_string_toFloat(const ::std::string& s) {
    if (s.empty() || ::std::isspace(static_cast<unsigned char>(s[0]))) {
        return ::std::nullopt;
    }
    // P2-14: `std::stod` also parses "inf", "nan" and hex-floats ("0x1p3"). A NaN from
    // user input poisons every later comparison, so toFloat accepts only ordinary finite
    // decimal/scientific numbers; reject the hex-float form and any non-finite result.
    size_t j = 0;
    if (s[j] == '+' || s[j] == '-') {
        ++j;
    }
    if (j + 1 < s.size() && s[j] == '0' && (s[j + 1] == 'x' || s[j + 1] == 'X')) {
        return ::std::nullopt;
    }
    try { size_t pos; auto v = ::std::stod(s, &pos);
        if (pos == s.size() && ::std::isfinite(v)) {
            return v;
        }
    } catch (...) {
    }
    return ::std::nullopt;
}

/// The string percent-encoded for safe use in a URL.
inline ::std::string yeet_string_urlEncoded(const ::std::string& s) {
    ::std::string result;
    char buf[4];
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            result += c;
        } else {
            ::std::snprintf(buf, sizeof(buf), "%%%02X", c);
            result += buf;
        }
    }
    return result;
}

/// The string with percent-escapes (and "+") decoded.
inline ::std::string yeet_string_urlDecoded(const ::std::string& s) {
    auto hexval = [](char c, int& out) -> bool {
        if (c>='0'&&c<='9') { out = c-'0';    return true; }
        if (c>='A'&&c<='F') { out = c-'A'+10; return true; }
        if (c>='a'&&c<='f') { out = c-'a'+10; return true; }
        return false;
    };
    ::std::string result;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%') {
            // ADV-§1 Low: a '%' must be followed by exactly two hex digits. The old
            // loop treated a non-hex nibble as 0, so "%zz" or a trailing "%" decoded
            // silently to a NUL byte. Reject a malformed escape instead.
            int hi = 0, lo = 0;
            if (i + 2 >= s.size() || !hexval(s[i + 1], hi) || !hexval(s[i + 2], lo)) {
                throw Exception("String.urlDecoded: malformed percent-escape at index " + ::std::to_string(i));
            }
            result += static_cast<char>((hi << 4) | lo); i += 2;
        } else if (s[i] == '+') { result += ' '; }
        else { result += s[i]; }
    }
    return result;
}

/// The string escaped for embedding in JSON text.
inline ::std::string yeet_string_jsonEscaped(const ::std::string& s) {
    ::std::string result;
    result.reserve(s.size());
    for (unsigned char c : s) {
        if      (c == 0x22) { result += '\\'; result += '"';  }
        else if (c == 0x5C) { result += '\\'; result += '\\'; }
        else if (c == 0x08) { result += '\\'; result += 'b';  }
        else if (c == 0x0C) { result += '\\'; result += 'f';  }
        else if (c == 0x0A) { result += '\\'; result += 'n';  }
        else if (c == 0x0D) { result += '\\'; result += 'r';  }
        else if (c == 0x09) { result += '\\'; result += 't';  }
        else if (c < 0x20) {
            char buf[7];
            ::std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
            result += buf;
        } else { result += static_cast<char>(c); }
    }
    return result;
}

// An element of an untyped collection is a Value (Onevalue phase 2; it was a
// std::any). The routing layer still names the call-site element type of such a
// property array (`yeet_array_at<ConcreteElem>`, the `elem_targ` hook), and the
// one cast from the Value to it is here: a wrong tag is a loud Exception from
// Value::unbox, never a bad_any_cast or a default. A typed element passes through.
template<typename Elem, typename X>
inline Elem yeet_elem_as(X&& x) {
    if constexpr (::std::is_same_v<::std::decay_t<X>, Value>) {
        return x.template unbox<Elem>();
    } else {
        return static_cast<Elem>(::std::forward<X>(x));
    }
}

// `Elem` is an explicit, defaulted element-type parameter. Elem=void (the
// deduced default) is the typed-array path: returns `const T&` exactly as before
// — byte-identical for every existing call site. When the routing layer knows
// the call-site element type of a property array (::std::vector<Value>), it
// passes it as `yeet_array_at<ConcreteElem>(...)`, and the unbox happens here.
template<typename Elem = void, typename T>
/// The element at the given index; raises if the index is out of bounds.
inline auto yeet_array_at(const ::std::vector<T>& v, int64_t i, const char* file, int line)
        -> ::std::conditional_t<::std::is_same_v<Elem, void>, const T&, Elem> {
    if (i < 0 || i >= (int64_t)v.size()) {
        throw IndexOutOfBoundsException(i, (int64_t)v.size());
    }
    if constexpr (::std::is_same_v<Elem, void>) {
        return v[(size_t)i];
    } else {
        return yeet_elem_as<Elem>(v[(size_t)i]);
    }
}
// Array#Bool is a ::std::vector<bool>, whose element access yields a PROXY, not a bool
// lvalue: the generic overload's `const T&` return would bind to that temporary and dangle
// (undefined behaviour — a crash in practice, found by the Broker demo's World#isFreeX:y:).
// So a bool array returns its element by value. A non-template overload wins over the
// template for a plain `yeet_array_at(bools, i, …)` call; an explicit `<Elem>` call (the
// Value path) still selects the template.
inline bool yeet_array_at(const ::std::vector<bool>& v, int64_t i, const char* file, int line) {
    (void)file; (void)line;
    if (i < 0 || i >= (int64_t)v.size()) {
        throw IndexOutOfBoundsException(i, (int64_t)v.size());
    }
    return v[(size_t)i];
}
template<typename T>
inline T& yeet_array_at_mut(::std::vector<T>& v, int64_t i, const char* file, int line) {
    if (i < 0 || i >= (int64_t)v.size()) {
        throw IndexOutOfBoundsException(i, (int64_t)v.size());
    }
    return v[(size_t)i];
}

/// The elements joined into one string with a separator between them.
inline ::std::string yeet_array_join(const ::std::vector<::std::string>& arr, const ::std::string& sep) {
    ::std::string result;
    for (size_t i = 0; i < arr.size(); ++i) {
        if (i > 0) {
            result += sep;
        }
        result += arr[i];
    }
    return result;
}

// Templated join for non-string vectors (Int, Float, etc.)
template<typename T, typename = ::std::enable_if_t<!::std::is_same_v<T, ::std::string>>>
::std::string yeet_array_join(const ::std::vector<T>& arr, const ::std::string& sep) {
    // ADV-§2: go through yeet_to_string so a Float joins with shortest round-trip
    // and a Bool joins as "true"/"false" (the ostringstream `<< bool` printed
    // 1/0). static_cast<T> collapses a std::vector<bool> proxy to a real bool so
    // the bool overload is chosen rather than the generic ostringstream fallback.
    ::std::string result;
    for (size_t i = 0; i < arr.size(); ++i) {
        if (i > 0) {
            result += sep;
        }
        result += yeet_to_string(static_cast<T>(arr[i]));
    }
    return result;
}

template<typename T>
/// A new array with the elements sorted in ascending order.
::std::vector<T> yeet_array_sorted(const ::std::vector<T>& arr) {
    auto result = arr;
    ::std::sort(result.begin(), result.end());
    return result;
}

template<typename T>
/// A new array with the elements in reverse order.
::std::vector<T> yeet_array_reversed(const ::std::vector<T>& arr) {
    return ::std::vector<T>(arr.rbegin(), arr.rend());
}

// ── Higher-order helpers (typed-receiver path). The transpiler passes the
// Yeet closure as a C++ callable; T is deduced from the vector element type,
// so the closure receives a typed value with no any_cast needed.
// ── Higher-order helpers (typed-receiver path). Forwarding-reference container
// + lvalue element-type deduction via *arr.begin(), mirroring the old inlined
// forms exactly: cv-qualification is preserved (not forced const) and the
// closure's element parameter (often auto&) binds to an lvalue, not an rvalue.
// `Elem` is an explicit, defaulted element-type parameter. Elem=void (the
// deduced default) keeps the typed-receiver path byte-identical. When the
// receiver is a property array (::std::vector<Value> of a user type), the
// routing layer passes the call-site element type as `yeet_array_map<Elem>(...)`
// and the helper unboxes each element here (yeet_elem_as). The cast result is materialized
// into a NAMED LOCAL (lvalue) before calling fn/cmp, because the Yeet closure is
// emitted as a generic `[](auto& a){...}` whose param cannot bind to the rvalue
// that yeet_elem_as<Elem> returns. (That lvalue subtlety is what defeated the earlier
// closure-introspecting approach; it is preserved here.)
// yeet_call_elem: the closure applied to one element. A typed closure parameter
// (`@(String)s do:{…}` is `const std::string& s`) over Value elements (an untyped array,
// a `map:` result) used to bind through Value's implicit conversion to const
// std::string&; that conversion is explicit now,
// so when the closure is not directly invocable with the element, the element is
// converted to the closure's string parameter here — one named local, as the
// Elem path below does, since a generic `auto&` parameter cannot bind an rvalue.
template<typename F, typename E>
inline decltype(auto) yeet_call_elem(F& fn, E&& el) {
    if constexpr (::std::is_invocable_v<F&, E&&>) {
        return fn(::std::forward<E>(el));
    } else {
        ::std::string _s = yeet_elem_as<::std::string>(::std::forward<E>(el));
        return fn(_s);
    }
}

template<typename Elem = void, typename C, typename F>
/// A new array of the elements for which the closure returns true.
::std::decay_t<C> yeet_array_filter(C&& arr, F fn) {
    ::std::decay_t<C> result;
    // iterate by index, re-reading size each step, and copy
    // the element out (as the container's value_type, so a vector<bool> proxy does
    // not dangle) BEFORE calling the closure. A body that grows the array (forcing
    // a reallocation) or shrinks it can then no longer leave the walk reading freed
    // storage. (Destroying the array's OWNER mid-walk is closed at the call site,
    // which pins the owner — see codegen.)
    using _VT = typename ::std::decay_t<C>::value_type;
    if constexpr (::std::is_same_v<Elem, void>) {
        for (size_t _i = 0; _i < arr.size(); ++_i) { _VT _el = arr[_i];
            if (yeet_call_elem(fn, _el)) {
                result.push_back(_el);
            }
        }
    } else {
        for (size_t _i = 0; _i < arr.size(); ++_i) { _VT _el = arr[_i]; Elem _c = yeet_elem_as<Elem>(_el);
            if (fn(_c)) {
                result.push_back(_el);
            }
        }
    }
    return result;
}

// What `map:` hands back (Onevalue phase 5): a vector of the closure's results — a
// std::vector in every way — that also CONVERTS to a vector of any other element type
// the receiving slot names (`Array#Int ys = [xs map:…]` where the closure's result is a
// Value, because it added a captured Value; `Array#String` from Values, …), element by
// element through yeet_elem_as. Declaration, assignment, return and argument all
// take the conversion; used in place (`.count`, a further HOF) it is the vector.
template<typename U>
struct YeetMapped : ::std::vector<U> {
    using ::std::vector<U>::vector;
    YeetMapped(::std::vector<U>&& v) : ::std::vector<U>(::std::move(v)) {}
    template<typename T, typename = ::std::enable_if_t<!::std::is_same_v<T, U>>>
    operator ::std::vector<T>() const& {
        ::std::vector<T> r; r.reserve(this->size());
        for (const auto& x : *this) {
            r.push_back(yeet_elem_as<T>(x));
        }
        return r;
    }
    template<typename T, typename = ::std::enable_if_t<!::std::is_same_v<T, U>>>
    operator ::std::vector<T>() && {
        ::std::vector<T> r; r.reserve(this->size());
        for (auto& x : *this) {
            r.push_back(yeet_elem_as<T>(::std::move(x)));
        }
        return r;
    }
};

template<typename Elem = void, typename C, typename F>
/// A new array holding the closure's result for each element.
auto yeet_array_map(C&& arr, F fn) {
    // index iteration + copy-out, re-reading size each step.
    using _VT = typename ::std::decay_t<C>::value_type;
    if constexpr (::std::is_same_v<Elem, void>) {
        using _R = ::std::decay_t<decltype(yeet_call_elem(fn, *arr.begin()))>;
        ::std::vector<_R> result;
        for (size_t _i = 0; _i < arr.size(); ++_i) { _VT _el = arr[_i]; result.push_back(yeet_call_elem(fn, _el)); }
        return YeetMapped<_R>(::std::move(result));
    } else {
        ::std::vector<::std::decay_t<decltype(fn(::std::declval<Elem&>()))>> result;
        for (size_t _i = 0; _i < arr.size(); ++_i) { Elem _c = yeet_elem_as<Elem>(arr[_i]); result.push_back(fn(_c)); }
        return YeetMapped<::std::decay_t<decltype(fn(::std::declval<Elem&>()))>>(::std::move(result));
    }
}

// the result type of `find:` — a `T?` in Yeet terms. An object element
// (shared_ptr) is its own null; an untyped element (a Value) is Null on a miss; a VALUE element (Int, String, Bool, Float, …) used
// to come back as `T{}` — 0 / "" / false — so `[nums find:…] ?? -1` was silently
// the identity and a miss was indistinguishable from a found zero. It is now a
// std::optional<T>, which is what the spec promised and what Map get: returns.
template<typename T>
struct yeet_find_result { using type = ::std::optional<T>; };
template<typename T>
struct yeet_find_result<::std::shared_ptr<T>> { using type = ::std::shared_ptr<T>; };
template<typename T>
struct yeet_find_result<::std::weak_ptr<T>> { using type = ::std::weak_ptr<T>; };
template<>
struct yeet_find_result<Value> { using type = Value; };   // an untyped element: the Value itself, Null on a miss
template<typename T>
struct yeet_find_result<::std::optional<T>> { using type = ::std::optional<T>; };

// The element type comes from the container's value_type, not decltype(*begin()):
// for a vector<bool> the latter is a proxy (_Bit_reference), which cannot sit in an
// optional.
template<typename Elem = void, typename C, typename F>
/// The first element for which the closure returns true, or null if none match.
auto yeet_array_find(C&& arr, F fn)
        -> typename yeet_find_result<::std::conditional_t<::std::is_same_v<Elem, void>,
                                                         typename ::std::decay_t<C>::value_type, Elem>>::type {
    using V = ::std::conditional_t<::std::is_same_v<Elem, void>, typename ::std::decay_t<C>::value_type, Elem>;
    using R = typename yeet_find_result<V>::type;
    // index iteration + copy-out, re-reading size each step.
    if constexpr (::std::is_same_v<Elem, void>) {
        for (size_t _i = 0; _i < arr.size(); ++_i) { V _el = arr[_i];
            if (yeet_call_elem(fn, _el)) {
                return R(static_cast<V>(_el));
            }
        }
        return R{};
    } else {
        // Property-array find returns the CAST element (Elem), so the result is
        // assignable to a typed binding — e.g. `Animal? f = [arr find:...]`.
        for (size_t _i = 0; _i < arr.size(); ++_i) { Elem _c = yeet_elem_as<Elem>(arr[_i]);
            if (fn(_c)) {
                return R(_c);
            }
        }
        return R{};
    }
}

template<typename Elem = void, typename C, typename F>
/// Runs the closure once for each element.
void yeet_array_forEach(C&& arr, F fn) {
    // index iteration + copy-out, re-reading size each step,
    // so the body may grow or shrink the array without the walk reading freed
    // storage. (Replacing the array's OWNER mid-walk is closed at the call site.)
    using _VT = typename ::std::decay_t<C>::value_type;
    if constexpr (::std::is_same_v<Elem, void>) {
        for (size_t _i = 0; _i < arr.size(); ++_i) { _VT _el = arr[_i]; yeet_call_elem(fn, _el); }
    } else {
        for (size_t _i = 0; _i < arr.size(); ++_i) { Elem _c = yeet_elem_as<Elem>(arr[_i]); fn(_c); }
    }
}

// ADV-§1 High: std::sort is undefined behaviour — and in practice corrupts the
// heap — when the comparator is not a strict weak ordering (e.g. a user closure
// returning `a <= b`, or `compareTo:` yielding -1/0/1, exactly as the syntax
// reference's own example shows). This bottom-up merge sort is stable, O(n log n),
// and drives every index from the merge structure, never from the comparator's
// result, so it is memory-safe for ANY predicate: a bad comparator can only make
// the order wrong, never read or write out of bounds.
template<typename T, typename F>
void yeet_safe_merge_sort(::std::vector<T>& a, F less) {
    const size_t n = a.size();
    if (n < 2) {
        return;
    }
    ::std::vector<T> buf(n);
    for (size_t width = 1; width < n; width *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * width) {
            const size_t mid = ::std::min(lo + width, n);
            const size_t hi  = ::std::min(lo + 2 * width, n);
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                // Stable: keep the left element unless the right is strictly less.
                if (less(a[j], a[i])) {
                    buf[k++] = ::std::move(a[j++]);
                } else {
                    buf[k++] = ::std::move(a[i++]);
                }
            }
            while (i < mid) {
                buf[k++] = ::std::move(a[i++]);
            }
            while (j < hi) {
                buf[k++] = ::std::move(a[j++]);
            }
        }
        a.swap(buf);
    }
}

template<typename Elem = void, typename C, typename F>
/// A new array sorted by the closure used as a less-than comparator.
::std::decay_t<C> yeet_array_sortedBy(C&& arr, F cmp) {
    ::std::decay_t<C> result(arr.begin(), arr.end());
    if constexpr (::std::is_same_v<Elem, void>) {
        yeet_safe_merge_sort(result, cmp);
    } else {
        yeet_safe_merge_sort(result, [&](auto&& _a, auto&& _b) {
            Elem _x = yeet_elem_as<Elem>(_a); Elem _y = yeet_elem_as<Elem>(_b); return cmp(_x, _y); });
    }
    return result;
}

template<typename Elem = void, typename C, typename F>
/// True when the closure returns true for at least one element.
bool yeet_array_any(C&& arr, F fn) {
    // index iteration + copy-out, re-reading size each step.
    using _VT = typename ::std::decay_t<C>::value_type;
    if constexpr (::std::is_same_v<Elem, void>) {
        for (size_t _i = 0; _i < arr.size(); ++_i) { _VT _el = arr[_i];
            if (yeet_call_elem(fn, _el)) {
                return true;
            }
        }
        return false;
    } else {
        for (size_t _i = 0; _i < arr.size(); ++_i) { Elem _c = yeet_elem_as<Elem>(arr[_i]);
            if (fn(_c)) {
                return true;
            }
        }
        return false;
    }
}

template<typename Elem = void, typename C, typename F>
/// True when the closure returns true for every element.
bool yeet_array_all(C&& arr, F fn) {
    // index iteration + copy-out, re-reading size each step.
    using _VT = typename ::std::decay_t<C>::value_type;
    if constexpr (::std::is_same_v<Elem, void>) {
        for (size_t _i = 0; _i < arr.size(); ++_i) { _VT _el = arr[_i];
            if (!yeet_call_elem(fn, _el)) {
                return false;
            }
        }
        return true;
    } else {
        for (size_t _i = 0; _i < arr.size(); ++_i) { Elem _c = yeet_elem_as<Elem>(arr[_i]);
            if (!fn(_c)) {
                return false;
            }
        }
        return true;
    }
}

// ── Array mutators (move the old inlined IIFEs into helpers so the selectors
// can route via core.manifest). Forwarding-ref receiver; element type deduced
// from *arr.begin(). Behavior matches the old inlined forms exactly.
template<typename C>
/// Removes and returns the last element; raises if the array is empty.
auto yeet_array_removeLast(C&& arr) -> ::std::decay_t<decltype(*arr.begin())> {
    if (arr.empty()) {
        throw Exception("Array.removeLast: empty");
    }
    auto _v = arr.back();
    arr.pop_back();
    return _v;
}

template<typename C>
/// Removes and returns the element at the given index.
auto yeet_array_removeAt(C&& arr, int64_t i) -> ::std::decay_t<decltype(*arr.begin())> {
    // ADV-§1 High: this was the one accessor with no bounds check — a raw arr[i]
    // and erase() that segfaulted on an out-of-range index. Match yeet_array_at.
    if (i < 0 || i >= (int64_t)arr.size()) {
        throw IndexOutOfBoundsException(i, (int64_t)arr.size());
    }
    auto _v = arr[(size_t)i];
    arr.erase(arr.begin() + i);
    return _v;
}

template<typename C, typename D>
/// Appends every element of another array.
void yeet_array_appendAll(C&& arr, D&& other) {
    if constexpr (::std::is_same_v<::std::decay_t<D>, YeetEmptyArray>) {
        (void)arr; (void)other;  // appending @[] — nothing to add, any element type
        return;
    } else {
        auto _yeet_app = other;  // materialize once (avoid double-eval / aliasing)
        arr.insert(arr.end(), _yeet_app.begin(), _yeet_app.end());
    }
}

template<typename T>
/// True when the array contains the value.
bool yeet_array_contains(const ::std::vector<T>& arr, const T& val) {
    return ::std::find(arr.begin(), arr.end(), val) != arr.end();
}
// The needle in another spelling of the element type — a String Value into an
// Array#String (Onevalue phase 3) — is converted once, then compared as a T.
template<typename T, typename U, typename = ::std::enable_if_t<!::std::is_same_v<T, ::std::decay_t<U>>>>
bool yeet_array_contains(const ::std::vector<T>& arr, const U& val) {
    return yeet_array_contains(arr, static_cast<const T&>(T(val)));
}

template<typename T>
/// The index of the first element equal to the value, or -1 if absent.
int64_t yeet_array_indexOf(const ::std::vector<T>& arr, const T& val) {
    auto it = ::std::find(arr.begin(), arr.end(), val);
    if (it == arr.end()) {
        return -1;
    }
    return static_cast<int64_t>(::std::distance(arr.begin(), it));
}
template<typename T, typename U, typename = ::std::enable_if_t<!::std::is_same_v<T, ::std::decay_t<U>>>>
int64_t yeet_array_indexOf(const ::std::vector<T>& arr, const U& val) {
    return yeet_array_indexOf(arr, static_cast<const T&>(T(val)));
}

template<typename T>
/// True when both arrays have equal elements in the same order.
bool yeet_array_equals(const ::std::vector<T>& a, const ::std::vector<T>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (!(a[i] == b[i])) {
            return false;
        }
    }
    return true;
}

template<typename T>
/// A new array of the given length starting at an index; raises if the range is out of bounds.
::std::vector<T> yeet_array_slice_length(const ::std::vector<T>& arr, int64_t start, int64_t length) {
    int64_t sz = static_cast<int64_t>(arr.size());
    if (start < 0 || start > sz) {
        throw Exception("Array.slice: start index " + ::std::to_string(start) + " out of bounds (count=" + ::std::to_string(sz) + ")");
    }
    if (length < 0 || length > sz - start) { // P2-14: overflow-safe (no start+length wrap)
        throw Exception("Array.slice: length " + ::std::to_string(length) + " exceeds available elements from index " + ::std::to_string(start) + " (count=" + ::std::to_string(sz) + ")");
    }
    return ::std::vector<T>(arr.begin() + start, arr.begin() + start + length);
}

template<typename T>
/// A new array of the elements between two indices, end exclusive; raises if the range is out of bounds.
::std::vector<T> yeet_array_sliceFrom_to(const ::std::vector<T>& arr, int64_t start, int64_t end) {
    int64_t sz = static_cast<int64_t>(arr.size());
    if (start < 0 || start > sz) {
        throw Exception("Array.sliceFrom: start index " + ::std::to_string(start) + " out of bounds (count=" + ::std::to_string(sz) + ")");
    }
    if (end < start || end > sz) {
        throw Exception("Array.sliceFrom: end index " + ::std::to_string(end) + " out of bounds (count=" + ::std::to_string(sz) + ")");
    }
    return ::std::vector<T>(arr.begin() + start, arr.begin() + end);
}

// Int methods
/// The integer as a decimal string.
inline ::std::string yeet_int_toString(int64_t x) { return ::std::to_string(x); }
/// The integer as a Float.
inline double yeet_int_toFloat(int64_t x) { return static_cast<double>(x); }
// P2-14: inverted bounds (lo > hi) used to return lo silently, hiding the caller's bug.
/// The value limited to the range [min, max].
inline int64_t yeet_int_clamp_max(int64_t x, int64_t lo, int64_t hi) {
    if (lo > hi) {
        throw Exception("Int.clamp:max: bounds are inverted (min " + ::std::to_string(lo) + " > max " + ::std::to_string(hi) + ")");
    }
    return x < lo ? lo : (x > hi ? hi : x);
}
// ADV-§1 Med: INT64_MIN / -1 (and % -1) overflow int64 and raise SIGFPE, which
// Yeet code cannot catch. Guard the one overflowing case; the result of mod is 0.
inline int64_t yeet_int_divide(int64_t a, int64_t b) {
    if (b == 0) {
        throw Exception("Integer division by zero");
    }
    if (b == -1 && a == INT64_MIN) {
        throw Exception("Integer division overflow (INT64_MIN / -1)");
    }
    return a / b;
}
// the `%` operator. C++ truncated-division remainder (the result takes
// the DIVIDEND's sign, so -7 % 2 == -1, unlike `mod:` below), guarded the same way
// `/` is: a zero divisor throws a catchable Exception instead of raising SIGFPE,
// and INT64_MIN % -1 (which traps on x86-64) is 0.
inline int64_t yeet_int_remainder(int64_t a, int64_t b) {
    if (b == 0) {
        throw Exception("Integer remainder (%) by zero");
    }
    if (b == -1) {
        return 0;
    }
    return a % b;
}
// Int arithmetic that leaves the 64-bit
// range throws a catchable Exception — no silent wrap, and no wrapping/checked
// variants to thread through user code. These back the `+ - *` operators and
// unary `-` on Int (codegen routes them here when both operands are Int; Float
// and mixed Int/Float arithmetic keep IEEE semantics). The builtins compile to
// the plain instruction plus one branch on the overflow flag.
// The throw is out of line and cold: with the string building inline, GCC outlined the
// whole helper (24 instructions for a `mul` + branch) instead of inlining it into the
// operator. Same message, same exception.
[[noreturn]] __attribute__((noinline, cold))
inline void yeet_int_overflow_(const char* op, int64_t a, int64_t b) {
    throw Exception(::std::string("Integer overflow in ") + op + ": " + ::std::to_string(a) + " " + op + " "
                    + ::std::to_string(b) + " does not fit in 64 bits");
}
__attribute__((always_inline)) inline int64_t yeet_int_add(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) {
        yeet_int_overflow_("+", a, b);
    }
    return r;
}
__attribute__((always_inline)) inline int64_t yeet_int_sub(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) {
        yeet_int_overflow_("-", a, b);
    }
    return r;
}
__attribute__((always_inline)) inline int64_t yeet_int_mul(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0)) {
        yeet_int_overflow_("*", a, b);
    }
    return r;
}
inline int64_t yeet_int_negate(int64_t a) {
    if (a == INT64_MIN) {
        throw Exception("Integer overflow in unary -: -(-9223372036854775808) does not fit in 64 bits");
    }
    return -a;
}
// Shifts: a count outside 0…63 is undefined behaviour in C++ (and silently masked
// or zeroed elsewhere); here it throws. The shift itself is a bit operation, so
// bits shifted out are dropped, as in every language — `1 << 63` is INT64_MIN,
// not an error. Left shift goes through uint64_t so a negative operand is
// well-defined (two's complement); right shift is arithmetic (sign-filling).
inline int64_t yeet_int_shl(int64_t a, int64_t n) {
    if (n < 0 || n > 63) {
        throw Exception("Shift count out of range in <<: " + ::std::to_string(n) + " (must be 0…63)");
    }
    return (int64_t)((uint64_t)a << n);
}
inline int64_t yeet_int_shr(int64_t a, int64_t n) {
    if (n < 0 || n > 63) {
        throw Exception("Shift count out of range in >>: " + ::std::to_string(n) + " (must be 0…63)");
    }
    return a >> n;
}

// `unchecked { }` (audit report §2 / SCALAR-REPRESENTATION
// design §4.3): the WRAPPING forms of the five operators whose checked forms throw on
// overflow or an out-of-range count. This is a semantic opt-out for code that is
// designed around two's-complement wrap-around — hashes, checksums, PRNGs, some crypto
// — not a performance mode: the checked form is one predictable branch. Arithmetic is
// done in uint64_t so the wrap is defined whatever -fwrapv says; a shift count is
// masked to 0…63 (Rust's wrapping_shl), never undefined. `/` and `%` have no wrapping
// form: their guards are for traps (zero, INT64_MIN / -1), not overflow, and stay.
__attribute__((always_inline)) inline int64_t yeet_int_add_wrapping(int64_t a, int64_t b) noexcept {
    return (int64_t)((uint64_t)a + (uint64_t)b);
}
__attribute__((always_inline)) inline int64_t yeet_int_sub_wrapping(int64_t a, int64_t b) noexcept {
    return (int64_t)((uint64_t)a - (uint64_t)b);
}
__attribute__((always_inline)) inline int64_t yeet_int_mul_wrapping(int64_t a, int64_t b) noexcept {
    return (int64_t)((uint64_t)a * (uint64_t)b);
}
__attribute__((always_inline)) inline int64_t yeet_int_negate_wrapping(int64_t a) noexcept {
    return (int64_t)(0u - (uint64_t)a);                          // -INT64_MIN == INT64_MIN
}
__attribute__((always_inline)) inline int64_t yeet_int_shl_wrapping(int64_t a, int64_t n) noexcept {
    return (int64_t)((uint64_t)a << ((uint64_t)n & 63u));
}
__attribute__((always_inline)) inline int64_t yeet_int_shr_wrapping(int64_t a, int64_t n) noexcept {
    return a >> ((uint64_t)n & 63u);                             // arithmetic, as `>>` is
}
// [x mod:n] — the wrap-around primitive: the result is always in 0…|n|-1, whatever
// the signs of x and n, so a negative counter or index wraps instead of going
// negative (`%` is the remainder of truncated division and takes the dividend's
// sign: -7 % 3 is -1; [-7 mod:3] is 2). : for a negative divisor this
// used to add `d` to a negative remainder and return a negative number, matching
// none of its three doc descriptions; now it is Euclidean, as the spec said.
/// The value wrapped into 0…|divisor|-1 (never negative, whatever the signs; -7 mod 3 is 2); raises on a zero divisor. For the signed remainder of truncated division use %.
inline int64_t yeet_int_mod(int64_t x, int64_t d) {
    if (d == 0) {
        throw Exception("Integer mod by zero");
    }
    if (d == -1 || d == 1) {
        return 0; // x % -1 is 0; computing it directly overflows for INT64_MIN
    }
    int64_t r = x % d;
    if (r < 0) {
        r += (d < 0 ? -d : d);
    }
    return r;
}
/// True when the value lies within [min, max], inclusive.
inline bool yeet_int_between_to(int64_t x, int64_t lo, int64_t hi) { return x >= lo && x <= hi; }
/// The integer as a hexadecimal string, zero-padded to the given width.
inline ::std::string yeet_int_toHex(int64_t x, int64_t w = 0) { ::std::ostringstream s; s << ::std::hex << x; ::std::string r = s.str();
    while ((int64_t)r.size() < w) {
        r = ::std::string("0") + r;
    }
    return r;
}
inline ::std::string yeet_int_toHex_pad(int64_t x, int64_t w) { return yeet_int_toHex(x, w); }

// Float methods
/// The number as a decimal string; a whole value keeps a trailing ".0".
inline ::std::string yeet_float_toString(double x) { return yeet_dtoa(x); }
/// The value truncated toward zero to an integer.
inline int64_t yeet_float_toInt(double x) { return yeet_double_to_int64(x); }
/// The value rounded to the nearest integer.
inline int64_t yeet_float_rounded(double x) { return yeet_double_to_int64(::std::round(x)); }
/// The smallest integer not less than this value.
inline int64_t yeet_float_ceiling(double x) { return yeet_double_to_int64(::std::ceil(x)); }
/// The largest integer not greater than this value.
inline int64_t yeet_float_floor(double x) { return yeet_double_to_int64(::std::floor(x)); }
// P2-14: inverted bounds (lo > hi) used to return lo silently, hiding the caller's bug.
/// The value limited to the range [min, max].
inline double yeet_float_clamp_max(double x, double lo, double hi) {
    if (lo > hi) {
        throw Exception("Float.clamp:max: bounds are inverted (min " + ::std::to_string(lo) + " > max " + ::std::to_string(hi) + ")");
    }
    return x < lo ? lo : (x > hi ? hi : x);
}
/// True when the value lies within [min, max], inclusive.
inline bool   yeet_float_between_to(double x, double lo, double hi) { return x >= lo && x <= hi; }
/// Absolute value.
inline double yeet_float_abs(double x)  { return ::std::abs(x); }
/// Square root.
inline double yeet_float_sqrt(double x) { return ::std::sqrt(x); }
/// This value raised to the given power.
inline double yeet_float_pow(double x, double e) { return ::std::pow(x, e); }
/// Sine of an angle given in radians.
inline double yeet_float_sin(double x)  { return ::std::sin(x); }
/// Cosine of an angle given in radians.
inline double yeet_float_cos(double x)  { return ::std::cos(x); }
/// Tangent of an angle given in radians.
inline double yeet_float_tan(double x)  { return ::std::tan(x); }
/// Arcsine, in radians.
inline double yeet_float_asin(double x) { return ::std::asin(x); }
/// Arccosine, in radians.
inline double yeet_float_acos(double x) { return ::std::acos(x); }
/// Arctangent, in radians.
inline double yeet_float_atan(double x) { return ::std::atan(x); }
/// Natural logarithm (base e).
inline double yeet_float_log(double x)   { return ::std::log(x); }
/// Base-10 logarithm.
inline double yeet_float_log10(double x) { return ::std::log10(x); }
/// e raised to this power.
inline double yeet_float_exp(double x)   { return ::std::exp(x); }


// ── Stream protocol ────────────────────────────────────────────────────────
// Abstract base class for all stream types. Concrete implementations live in
// yeet_foundation_stream.h (FileStream, BufferStream, etc.) and depend on this
// interface. ConsoleStream and _StreamExec live here so OS can use them
// without requiring import Stream.

class Bytes;   // defined below; needed by Stream::writeBytes (binary streaming write)

class Stream {
public:
    virtual ~Stream() = default;
    virtual void write(const YeetBytes& data) = 0;
    /// Writes a string to the stream.
    void writeText(const ::std::string& s) {
        YeetBytes b(s.begin(), s.end());
        write(b);
    }
    /// Writes raw bytes to the stream — the binary counterpart of writeText.
    /// Defined out of line (after Bytes) since Bytes is declared below. Dispatches
    /// to the concrete write(), so FileStream's per-write flush still applies.
    void writeBytes(const Bytes& b);
    virtual void writeLine(const ::std::string& s) {
        writeText(s); writeText("\n");
    }
    virtual void flush() {}
    virtual void close() {}
};

// console writes used to ignore the result of fwrite/fflush, so a
// broken pipe (`prog | head -1`) ran the program to the end instead of stopping, and a
// full or read-only destination (`prog > /dev/full`) failed silently and still exited 0.
// A write that fails is checked now: EPIPE ends the program quietly at status 141 — what
// a C program killed by SIGPIPE does, so a closed reader stops the producer promptly —
// and any other write error is reported once to stderr and exits non-zero, so a lost
// write is never mistaken for a successful run. (Defined ahead of the `/// @lane`
// directive below so that directive stays attached to ConsoleStream itself.)
[[noreturn]] inline void _yeet_console_io_fail(FILE* fp) {
    int _e = errno;
    int _fd = ::fileno(fp);
    ::clearerr(fp);
    if (_e == EPIPE) {
        ::_exit(141);
    }
    if (_fd != STDERR_FILENO) {
        const char* m1 = "\nyeet: error writing output: ";
        const char* m2 = ::strerror(_e);
        ::write(STDERR_FILENO, m1, ::strlen(m1));
        if (m2) {
            ::write(STDERR_FILENO, m2, ::strlen(m2));
        }
        ::write(STDERR_FILENO, "\n", 1);
    }
    ::_exit(1);
}

// ConsoleStream — stdout/stderr, always available regardless of import Stream
/// @lane service
class ConsoleStream : public Stream {
public:
    FILE* _fp;
    explicit ConsoleStream(FILE* fp) : _fp(fp) {}

    // Canonical singletons: one object per underlying handle, returned on every
    // call. All holders therefore share one stream, so the per-stream write lock
    // below actually serialises every writer to that handle — and a future
    // output redirect, once added, is seen by everyone rather than by whoever
    // happened to fetch the handle first. (Fresh-object-per-call would let those
    // copies diverge the moment the stream carries any state.)
    /// The shared stream writing to standard output. Output leaves a line at a time, on a terminal and also when redirected to a file or a pipe; flush pushes out a partial line.
    static ::std::shared_ptr<ConsoleStream> stdout_stream() {
        static ::std::shared_ptr<ConsoleStream> s = ::std::make_shared<ConsoleStream>(stdout);
        return s;
    }
    /// The shared stream writing to standard error.
    static ::std::shared_ptr<ConsoleStream> stderr_stream() {
        static ::std::shared_ptr<ConsoleStream> s = ::std::make_shared<ConsoleStream>(stderr);
        return s;
    }
    static ::std::shared_ptr<ConsoleStream> init() { return stdout_stream(); }
    // TERM-9: a stream writing to the controlling terminal (/dev/tty), even when stdout is
    // redirected. Cached; throws HandleClosedException when there is no controlling terminal.
    static ::std::shared_ptr<ConsoleStream> terminal_output_stream();

    // Each public writer takes the per-stream lock and delegates to an unlocked
    // primitive. The lock wraps the whole logical unit — writeLine emits text AND
    // newline under a single hold — so concurrent lines never interleave
    // mid-line (glibc locks each fwrite, but not the text+newline pair).
    // Contiguity across *separate* calls is intentionally not guaranteed; emit
    // multiple lines in one call when that is required.
    void write(const YeetBytes& data) override {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        _raw(data.data(), data.size());
    }
    /// Writes a string followed by a newline, as one atomic unit.
    void writeLine(const ::std::string& s) override {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        _raw(s.data(), s.size());
        _raw("\n", 1);
    }
    /// Flushes any buffered output to the underlying handle.
    void flush() override {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        errno = 0;
        if (::fflush(_fp) != 0 || ::ferror(_fp)) {
            _yeet_console_io_fail(_fp); // D7
        }
    }
    // Batch writers — the per-stream analogue of Console::printLines / printAll.
    // Take the lock ONCE and emit every element under a single hold, so the whole
    // batch is contiguous: no other writer to this handle can interleave between
    // elements. This is the intended way to guarantee contiguity across multiple
    // lines, which the single-line writers deliberately don't promise. (The
    // Console:: facade versions lock per element, not once for the batch.)
    // writeLines appends a newline after each element; writeAll appends none.
    /// Writes every string in an array, each followed by a newline, as one contiguous batch.
    void writeLines(const ::std::vector<::std::string>& lines) {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        for (const auto& s : lines) { _raw(s.data(), s.size()); _raw("\n", 1); }
    }
    /// Writes every string in an array with no separators, as one contiguous batch.
    void writeAll(const ::std::vector<::std::string>& parts) {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        for (const auto& s : parts) {
            _raw(s.data(), s.size());
        }
    }
    // An untyped Array (its elements are Values, Onevalue phase 2): each element as
    // interpolation prints it — the per-stream analogue of Console::printLines/printAll
    // on such an array. Defined in yeet_core.cpp, where Value is complete.
    void writeLines(const ::std::vector<Value>& lines);
    void writeAll(const ::std::vector<Value>& parts);

    // ── TERM-2: the terminal behind THIS stream ─────────────────
    // Every terminal fact is per file descriptor — stdout may be a pipe while stderr
    // is still the terminal — so the facts and the controls live on the stream, not
    // on Console. The alternate screen is the terminal emulator's second buffer (xterm
    // private mode 1049): a fixed-size scratch screen with no scrollback that vim, less
    // and htop draw on, swapped back out — the shell's screen intact — when they exit.
    /// True when this stream writes to a terminal (a TTY), false when it is a pipe or a file.
    YEET_API bool get_isTerminal() const { return ::isatty(::fileno(_fp)) == 1; }
    /// The terminal's width in columns, or 0 when this stream is not a terminal or the size is unknown.
    YEET_API int64_t get_width() const;
    /// The terminal's height in rows, or 0 when this stream is not a terminal or the size is unknown.
    YEET_API int64_t get_height() const;
    /// Switches this stream's terminal to its alternate screen and hides the cursor, for a HUD redrawn in place with drawFrame:. Returns false, and does nothing, when the stream is not a terminal. Left again by leaveAlternateScreen — or at exit and on a crash, so the terminal is never left switched.
    bool enterAlternateScreen();
    /// Shows the cursor and returns this stream's terminal to its normal screen, its previous contents intact. Harmless when the alternate screen was never entered.
    void leaveAlternateScreen();
    /// Draws one frame of a HUD in place: on a terminal, redraws `text` from the top-left, each line erased to its end and everything below the last line erased (no full clear, so no flicker); on a pipe or file, writes the text as it is. Flushes.
    void drawFrame(const ::std::string& text);
private:
    ::std::mutex _mtx;
    bool _altScreen = false;
    int  _tty = -1;            // -1 unknown, 0 no, 1 yes (isatty, cached)
    bool _touched = false;     // an escape sequence has gone down this terminal
    bool _isTty() {
        if (_tty < 0) {
            _tty = ::isatty(::fileno(_fp)) ? 1 : 0;
        }
        return _tty == 1;
    }
    // Every byte leaves through here. An ESC byte written to a terminal is a terminal change
    // (colour, cursor, screen): arm the restore so the terminal is put back however we end.
    void _raw(const void* p, ::std::size_t n) {
        if (!n) {
            return;
        }
        if (!_touched && ::memchr(p, 0x1b, n) != nullptr && _isTty()) { _touched = true; _yeet_terminal_touched(::fileno(_fp)); }
        errno = 0;
        if (::fwrite(p, 1, n, _fp) != n || ::ferror(_fp)) {
            _yeet_console_io_fail(_fp); // D7
        }
    }
};

// ConsoleInputStream — the process stdin as a readable handle, parallel to the
// writable ConsoleStream (stdout/stderr). A singleton, so every holder shares
// one input stream. Reads delegate to the Console statics, which already flush
// stdout before blocking (so prompts show) and read std::cin. stdin is
// read-only, so this is its own type rather than a subclass of the write-only
// Stream base — stdout/stderr write, stdin reads.
// @lane-ok: the process's stdin, read through std::cin — one reader at a time, but the descriptor is the process's (STDIN_FILENO), not a field of this singleton (HOMELANE-design §6.3)
/// @lane handle
class ConsoleInputStream : public ::Yeet::Core::rt::Homed {
public:
    /// The shared stream reading from standard input.
    static ::std::shared_ptr<ConsoleInputStream> stdin_stream() {
        static ::std::shared_ptr<ConsoleInputStream> s = ::std::make_shared<ConsoleInputStream>();
        return s;
    }
    // TERM-9: route the interactive key path to the controlling terminal (/dev/tty) so a program
    // whose stdin is a pipe (`find | picker`) can still read keys; returns the input stream.
    // Throws HandleClosedException when there is no controlling terminal. Defined in the .cpp.
    static ::std::shared_ptr<ConsoleInputStream> terminal_input_stream();
    // readLine returns a plain String (empty on EOF/no line), matching the
    // Socket/UnixSocket handle readers so `String line = [[Console stdin]
    // readLine]` works; use isEOF to distinguish EOF from a blank line. (The
    // static [Console readLine] keeps its existing optional form.)
    /// Reads one line from standard input, or an empty string at end of input (use isEOF to tell them apart).
    ::std::string                  readLine()  { return Console::readLine().value_or(::std::string()); }
    /// Reads every remaining line from standard input.
    ::std::vector<::std::string>   readLines() { return Console::readLines(); }
    /// True when standard input has reached end of input.
    bool                           isEOF()     { return Console::isEOF(); }

    // TERM-2: the terminal behind stdin. Raw mode is a termios setting on
    // THIS file descriptor, so it is this stream's, not Console's.
    /// True when standard input is a terminal (a TTY), false when it is a pipe or a file.
    YEET_API bool get_isTerminal() const { return ::isatty(STDIN_FILENO) == 1; }
    /// Puts this terminal into raw mode (no echo or line buffering) so keypresses arrive immediately via readKey; returns false when standard input is not a terminal. Safe to call repeatedly; restored by disableRawMode or at exit.
    bool enableRawMode()  { return Console::enableRawMode(); }
    /// Restores the terminal settings saved by enableRawMode.
    void disableRawMode() { Console::disableRawMode(); }

    // Byte + interactive readers on the stdin handle. readAllBytesRaw /
    // readBytesRaw read std::cin directly and return raw YeetBytes (wrapped in
    // a Bytes at the call site: [[Console stdin] readAllBytes]);
    // prompt / readPassword / readKey delegate to the Console raw-mode helpers.
    // These replace the former static [Console readAllBytes]/[Console prompt:]
    // etc., so the byte + interactive I/O lives on the [Console stdin] handle.
    YeetBytes readAllBytesRaw() {
        YeetBytes v; char ch;
        while (::std::cin.get(ch)) {
            v.push_back(static_cast<uint8_t>(ch));
        }
        return v;
    }
    YeetBytes readBytesRaw(int64_t n) {
        YeetBytes v(static_cast<size_t>(n), 0);
        ::std::cin.read(reinterpret_cast<char*>(v.data()), n);
        v.resize(static_cast<size_t>(::std::cin.gcount()));
        return v;
    }
    /// Reads a single byte with a timeout. Returns 0..255 for a byte, -1 on
    /// timeout (no byte within `ms` ms), or -2 on EOF/error. `ms` < 0 blocks
    /// indefinitely. Reads fd 0 directly (not std::cin) so it honours raw mode
    /// and never buffers ahead; do not interleave with readBytes:/readAllBytes
    /// during an interactive input loop (bytes buffered in std::cin are invisible
    /// to select on fd 0). Lets a TUI tell a bare Esc from the start of an escape
    /// sequence (an ESCDELAY).
    int64_t readByteTimeout(int64_t ms) {
        // HL-1: an unbounded wait (ms < 0) must not park a worker on a raw blocking
        // select — route it through the cooperative lane wait, like readKey. The bounded
        // ms >= 0 case below is a pump step (§6.4) and stays a plain, time-limited select.
        if (ms < 0) {
            return Console::readByteBlockingViaLane();
        }
        for (;;) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(STDIN_FILENO, &rfds);
            struct timeval tv;
            struct timeval* ptv = nullptr;
            if (ms >= 0) {
                tv.tv_sec  = static_cast<time_t>(ms / 1000);
                tv.tv_usec = static_cast<suseconds_t>((ms % 1000) * 1000);
                ptv = &tv;
            }
            int r = ::select(STDIN_FILENO + 1, &rfds, nullptr, nullptr, ptv);
            if (r < 0) {
                if (errno == EINTR) {
                    continue; // e.g. SIGWINCH — retry
                }
                return -2;
            }
            if (r == 0) {
                return -1; // timeout
            }
            unsigned char b;
            ssize_t n = ::read(STDIN_FILENO, &b, 1);
            if (n == 1) {
                return static_cast<int64_t>(b);
            }
            if (n == 0) {
                return -2; // EOF
            }
            if (errno == EINTR) {
                continue;
            }
            return -2;                          // read error
        }
    }
    // prompt/readPassword return a plain String (empty on EOF/cancel), matching
    // the handle readLine above; the removed static [Console prompt:] kept the
    // optional form, but the handle form favours the plain-String convention.
    /// Prints a message, then reads and returns one line; an empty string at end of input.
    ::std::string prompt(const ::std::string& msg)       { return Console::prompt(msg).value_or(::std::string()); }
    /// Prints a message, then reads one line with terminal echo disabled; an empty string at end of input.
    ::std::string readPassword(const ::std::string& msg) { return Console::readPassword(msg).value_or(::std::string()); }
    /// Reads a single keypress in raw mode and returns a semantic token (e.g. "UP", "ENTER", "CTRL_C") or the character(s) typed.
    ::std::string readKey()                              { return Console::readKey(); }
    /// Reads one keypress with a timeout; returns a key token, or "NONE" if nothing arrives within ms milliseconds (ms < 0 waits indefinitely, like readKey).
    ::std::string readKeyTimeout(int64_t ms)             { return Console::readKeyTimeout(ms); }
    /// Sets the escape delay in milliseconds — how long to wait for more bytes before treating a lone Esc as the Esc key rather than the start of a sequence. Default 50.
    void setEscapeDelay(int64_t ms)                      { Console::setEscapeDelay(ms); }
    /// Suspends the program like a shell's Ctrl-Z: restores the terminal, stops the process (SIGTSTP), and on resume re-applies raw mode and the alternate screen. Returns false (no-op) when input is not a terminal; afterwards the next readKey yields one RESIZE token.
    bool suspend()                                       { return Console::suspend(); }
    /// Turns on bracketed-paste mode: a paste arrives as one PASTE token (its text via pastedText) instead of its characters being run as keys. Disabled automatically when the terminal is restored.
    void enableBracketedPaste()  { Console::enableBracketedPaste(); }
    /// Turns off bracketed-paste mode.
    void disableBracketedPaste() { Console::disableBracketedPaste(); }
    /// Turns on mouse reporting (press, release, drag and wheel): events arrive as MOUSE tokens, the detail via lastMouse. Disabled automatically when the terminal is restored.
    void enableMouse()           { Console::enableMouse(); }
    /// Turns off mouse reporting.
    void disableMouse()          { Console::disableMouse(); }
    /// Turns on focus reporting: FOCUS_IN and FOCUS_OUT tokens when the terminal window gains or loses focus. Disabled automatically when the terminal is restored.
    void enableFocusEvents()     { Console::enableFocusEvents(); }
    /// Turns off focus reporting.
    void disableFocusEvents()    { Console::disableFocusEvents(); }
    /// The text of the most recent PASTE token (empty before any paste).
    ::std::string pastedText()   { return Console::pastedText(); }
    /// The most recent MOUSE event (a default MouseEvent before any mouse input).
    MouseEvent lastMouse()       { return Console::lastMouse(); }
    /// Decodes a buffer of terminal input bytes into key tokens, by the same rule readKey uses — for tests and for replaying recorded input. Does no I/O.
    static ::std::vector<::std::string> decodeKeys(const ::Yeet::Core::Bytes& bytes);
};

// Bytes — a growable binary buffer, a value type. Core's since imports step
// 3-8a (it was the module Yeet.Foundation.Bytes): the stream readers above and
// most modules deal in bytes, and Core can name only its own types (native wad
// contract R4, N12).
/// A sequence of raw bytes: a value type that grows as bytes are appended.
class Bytes {
public:
    ::std::vector<uint8_t> _buf;

    Bytes() = default;
    explicit Bytes(size_t n) : _buf(n, 0) {}
    // fromString: — copies all bytes including embedded null bytes.
    // std::string already preserves nulls; we iterate begin()..end() to be explicit.
    explicit Bytes(const ::std::string& s) : _buf(s.begin(), s.end()) {}
    // fromData: — explicit pointer+length form avoids C-string truncation at null.
    // Use this (or Bytes(std::string)) when data may contain null bytes.
    Bytes(const char* data, size_t len) : _buf(data, data + len) {}
    // (`[Bytes withLength:n]` / `[Bytes fromString:s]` route through the two named
    // helpers after the class — with a Value argument (phase 5) `Bytes(v)` would be
    // ambiguous between the size_t and the std::string constructor.)
    // Wrap a raw byte vector (e.g. ConsoleInputStream::readAllBytesRaw() from
    // [[Console stdin] readAllBytes]) as a Bytes, taking ownership by move.
    Bytes(::std::vector<uint8_t> v) : _buf(::std::move(v)) {}

    /// The number of bytes in the buffer.
    int64_t count()   const { return static_cast<int64_t>(_buf.size()); }
    /// True when the buffer has no bytes.
    bool    isEmpty() const { return _buf.empty(); }
    // not Yeet surface — a Bytes size is `count` ([b count]), as for an Array.
    int64_t get_length() const { return static_cast<int64_t>(_buf.size()); }

    // ADV-§1 Med: these accessors used ::std::vector::at, which throws
    // ::std::out_of_range — a std::exception that Yeet `catch:(Exception)` could
    // not catch, so a bad offset aborted the process. Route every bound through a
    // Yeet IndexOutOfBoundsException (catchable). Written to avoid i+n overflow.
    void _checkRange(int64_t i, int64_t n) const {
        if (i < 0 || n < 0 || i > static_cast<int64_t>(_buf.size()) - n) {
            throw IndexOutOfBoundsException(i, static_cast<int64_t>(_buf.size()));
        }
    }

    // P2-14: a byte buffer holds unsigned bytes. A value outside 0..255 used to be
    // silently truncated to its low 8 bits, hiding the bug; it is now a catchable
    // Exception (mask explicitly — `[b appendByte:(v & 0xFF)]` — if wrapping is wanted).
    static void _checkByteValue(int64_t v, const char* what) {
        if (v < 0 || v > 255) {
            throw Exception(::std::string(what) + ": value " + ::std::to_string(v) + " out of range 0..255");
        }
    }

    /// The unsigned byte at the given offset (bounds-checked).
    int64_t byteAt(int64_t i) const { _checkRange(i, 1); return static_cast<int64_t>(_buf[(size_t)i]); }
    /// Writes a byte (0..255) at the given offset (bounds- and value-checked).
    void setByte(int64_t v, int64_t i) { _checkRange(i, 1); _checkByteValue(v, "Bytes.setByte"); _buf[(size_t)i] = static_cast<uint8_t>(v); }

    /// Reads a little-endian 16-bit integer at the given offset.
    int64_t int16At(int64_t i) const {
        _checkRange(i, 2);
        return static_cast<int64_t>(_buf[(size_t)i]) | (static_cast<int64_t>(_buf[(size_t)i+1]) << 8);
    }
    /// Reads a little-endian signed 16-bit integer at the given offset (sign-extended to -32768..32767). For S16 PCM samples.
    int64_t sInt16At(int64_t i) const {
        _checkRange(i, 2);
        uint16_t u = static_cast<uint16_t>(_buf[(size_t)i]) | (static_cast<uint16_t>(_buf[(size_t)i+1]) << 8);
        return static_cast<int64_t>(static_cast<int16_t>(u));
    }
    /// Reads a little-endian 24-bit integer at the given offset.
    int64_t int24At(int64_t i) const {
        _checkRange(i, 3);
        return static_cast<int64_t>(_buf[(size_t)i]) | (static_cast<int64_t>(_buf[(size_t)i+1]) << 8) | (static_cast<int64_t>(_buf[(size_t)i+2]) << 16);
    }
    /// Reads a little-endian 32-bit integer at the given offset.
    int64_t int32At(int64_t i) const {
        _checkRange(i, 4);
        return static_cast<int64_t>(_buf[(size_t)i]) | (static_cast<int64_t>(_buf[(size_t)i+1]) << 8) | (static_cast<int64_t>(_buf[(size_t)i+2]) << 16) | (static_cast<int64_t>(_buf[(size_t)i+3]) << 24);
    }
    /// Reads a little-endian 64-bit integer at the given offset.
    int64_t int64At(int64_t i) const;

    /// Writes a little-endian 16-bit integer at the given offset.
    void setInt16(int64_t v, int64_t i) { _checkRange(i, 2); _buf[(size_t)i]=(uint8_t)(v); _buf[(size_t)i+1]=(uint8_t)(v>>8); }
    /// Writes a little-endian 24-bit integer at the given offset.
    void setInt24(int64_t v, int64_t i) { _checkRange(i, 3); _buf[(size_t)i]=(uint8_t)(v); _buf[(size_t)i+1]=(uint8_t)(v>>8); _buf[(size_t)i+2]=(uint8_t)(v>>16); }
    /// Writes a little-endian 32-bit integer at the given offset.
    void setInt32(int64_t v, int64_t i) { _checkRange(i, 4); _buf[(size_t)i]=(uint8_t)(v); _buf[(size_t)i+1]=(uint8_t)(v>>8); _buf[(size_t)i+2]=(uint8_t)(v>>16); _buf[(size_t)i+3]=(uint8_t)(v>>24); }

    /// Reads a NUL-terminated string starting at the given offset.
    ::std::string cStringAt(int64_t i) const;

    /// A new buffer of n bytes starting at an offset; raises if the range is out of bounds.
    Bytes slice(int64_t start, int64_t n) const;

    ::std::string toString() const { return ::std::string(_buf.begin(), _buf.end()); }

    /// Appends a single byte (0..255; out of range raises).
    void appendByte(int64_t v)   { _checkByteValue(v, "Bytes.appendByte"); _buf.push_back(static_cast<uint8_t>(v)); }
    /// Appends a little-endian 16-bit integer (0..65535; out of range raises).
    void appendInt16(int64_t v)  {
        if (v < 0 || v > 65535) {
            throw Exception("Bytes.appendInt16: value " + ::std::to_string(v) + " out of range 0..65535");
        }
        _buf.push_back((uint8_t)(v)); _buf.push_back((uint8_t)(v>>8));
    }
    /// Appends a little-endian signed 16-bit integer (-32768..32767; out of range raises). For S16 PCM samples.
    void appendSInt16(int64_t v) {
        if (v < -32768 || v > 32767) {
            throw Exception("Bytes.appendSInt16: value " + ::std::to_string(v) + " out of range -32768..32767");
        }
        uint16_t u = (uint16_t)(int16_t)v; _buf.push_back((uint8_t)(u)); _buf.push_back((uint8_t)(u >> 8));
    }
    /// Appends a little-endian 24-bit integer.
    void appendInt24(int64_t v)  { _buf.push_back((uint8_t)(v)); _buf.push_back((uint8_t)(v>>8)); _buf.push_back((uint8_t)(v>>16)); }
    /// Appends a little-endian 32-bit integer.
    void appendInt32(int64_t v)  { _buf.push_back((uint8_t)(v)); _buf.push_back((uint8_t)(v>>8)); _buf.push_back((uint8_t)(v>>16)); _buf.push_back((uint8_t)(v>>24)); }
    /// Appends the bytes of a string, with no NUL terminator.
    void appendString(const ::std::string& s) { _buf.insert(_buf.end(), s.begin(), s.end()); }
    /// Appends the bytes of a string followed by a NUL terminator.
    void appendCString(const ::std::string& s) { _buf.insert(_buf.end(), s.begin(), s.end()); _buf.push_back(0); }
    /// Appends the bytes of another buffer, or each value of an Int array as one byte.
    void appendBytes(const Bytes& other) { _buf.insert(_buf.end(), other._buf.begin(), other._buf.end()); }
    // appendBytes:(array of values) — append each value as a single byte.
    // Distinct C++ type from the Bytes overload above, so overload resolution
    // selects this when the Yeet argument is an Int array (-> std::vector<int64_t>).
    void appendBytes(const ::std::vector<int64_t>& vals) { _buf.reserve(_buf.size() + vals.size());
        for (int64_t v : vals) {
            _buf.push_back(static_cast<uint8_t>(v));
        }
    }
    /// Appends an integer in MySQL length-encoded form (1, 3, 4, or 9 bytes by magnitude).
    void appendLenenc(int64_t v);

    /// A new buffer of this buffer XORed byte-for-byte with another, truncated to the shorter length.
    Bytes xorWith(const Bytes& other) const;

    // ---- Encodings (pure byte<->string transforms; no crypto) -----------------
    // Base64/Base32/Hex live here, on Bytes, because they are byte<->string
    // encodings, not cryptography — the sibling of String's urlEncoded/hexValue
    // family. Encode reads these bytes to a String; the static from* decode a
    // String back to Bytes (parallel to fromString:). Base64 was historically in
    // Yeet.Foundation.Crypto; Crypto.Base64 now forwards here (legacy shim).
    /// Base64 (RFC 4648, standard alphabet, padded) of these bytes.
    ::std::string base64() const;
    /// Base32 (RFC 4648, standard alphabet, uppercase, padded) of these bytes.
    ::std::string base32() const;
    /// Lowercase hexadecimal of these bytes (two chars per byte).
    ::std::string hex() const;
    /// Bytes decoded from a Base64 (RFC 4648) string; throws on invalid input.
    static Bytes fromBase64(const ::std::string& s);
    /// Bytes decoded from a Base32 (RFC 4648) string; throws on invalid input.
    static Bytes fromBase32(const ::std::string& s);
    /// Bytes decoded from a hexadecimal string; throws on odd length or a non-hex digit.
    static Bytes fromHex(const ::std::string& s);

    // Raw-byte write to a console stream handle ([[Console stdout]/[Console
    // stderr] writeBytes:]). Null-guarded (ptr convention); routes b's bytes to
    // the stream's own handle through write(YeetBytes).
    /// Writes the bytes to a console stream handle.
    static void writeToStream(const ::std::shared_ptr<ConsoleStream>& s, const Bytes& b) {
        if (s) {
            s->write(b._buf);
        }
    }
};
/// A zero-filled byte sequence of the given length.
inline Bytes yeet_bytes_withLength(size_t n) { return Bytes(n); }
/// The bytes of a String, as they are.
inline Bytes yeet_bytes_fromString(const ::std::string& str) { return Bytes(str); }

// Binary streaming write (Stream::writeBytes) — defined here, now that Bytes is
// complete. Forwards to the concrete write(const YeetBytes&), so every stream
// (FileStream, BufferStream, NetworkStream, …) gains a Bytes entry point and
// keeps its own write() semantics (e.g. FileStream flushes per write).
inline void Stream::writeBytes(const Bytes& b) { write(b._buf); }

// _StreamExec — subprocess execution with streamed stdout/stderr
// Used by [OS exec:args stdout:out stderr:err]. Lives in core so OS
// does not require import Stream.
namespace _StreamExec {
    static int64_t run(const ::std::vector<::std::string>& args,
                       ::std::shared_ptr<Stream> out_stream,
                       ::std::shared_ptr<Stream> err_stream) {
        if (args.empty()) {
            return -1;
        }
        ::std::vector<const char*> argv;
        for (auto& a : args) {
            argv.push_back(a.c_str());
        }
        argv.push_back(nullptr);
        int out_pipe[2] = {-1,-1}, err_pipe[2] = {-1,-1};
        if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
            return -1;
        }
        pid_t pid = ::fork();
        if (pid < 0) {
            return -1;
        }
        if (pid == 0) {
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::dup2(err_pipe[1], STDERR_FILENO);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            ::close(err_pipe[0]); ::close(err_pipe[1]);
            ::execvp(argv[0], const_cast<char* const*>(argv.data()));
            ::_exit(127);
        }
        ::close(out_pipe[1]); ::close(err_pipe[1]);
        YeetBytes buf(4096);
        while (true) {
            struct pollfd fds[2];
            fds[0] = {out_pipe[0], POLLIN, 0};
            fds[1] = {err_pipe[0], POLLIN, 0};
            if (out_pipe[0] < 0) {
                fds[0].fd = -1;
            }
            if (err_pipe[0] < 0) {
                fds[1].fd = -1;
            }
            int active = (out_pipe[0] >= 0 ? 1 : 0) + (err_pipe[0] >= 0 ? 1 : 0);
            if (active == 0) {
                break;
            }
            if (poll(fds, 2, -1) <= 0) {
                break;
            }
            for (int i = 0; i < 2; ++i) {
                if (!(fds[i].revents & (POLLIN | POLLHUP))) {
                    continue;
                }
                int& fd = (i == 0) ? out_pipe[0] : err_pipe[0];
                auto& stream = (i == 0) ? out_stream : err_stream;
                ssize_t n = ::read(fd, buf.data(), buf.size());
                if (n > 0) {
                    if (stream) {
                        stream->write(YeetBytes(buf.begin(), buf.begin() + n));
                    }
                } else {
                    ::close(fd); fd = -1;
                }
            }
        }
        int status = 0;
        ::waitpid(pid, &status, 0);
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
}


// ---- Text (folded into Core) ----
// Formerly the separate Text module (yeet_stdlib_text.h). String's methods, the
// regex helper behind [String matches:], Match/MatchResult and StringBuilder all
// live in Core now, so they are always available without an import.
// (The engine itself is yeet_core_regex.h, included at the top of this header.)

struct Match {
    /// The matched substring.
    YEET_PROP ::std::string value;
    /// The index where the match begins.
    YEET_PROP int64_t start;
    /// The index just past the end of the match.
    YEET_PROP int64_t end;
    /// The captured groups, in order (the whole-match group 0 excluded).
    YEET_PROP ::std::vector<::std::string> groups;

    ::std::string describe() const;
};

struct MatchResult {
    /// The number of matches found.
    YEET_PROP int64_t count;
    /// True when at least one match was found.
    YEET_PROP bool isMatch;
    /// The matches found, in order.
    YEET_PROP ::std::vector<Match> matches;

    ::std::string describe() const;
};

// Project "Sieve": [String matches:] runs on Yeet's own
// linear-time engine (yeet_core_regex.h, a Pike VM), so no pattern on any input can
// take more than O(|pattern| × |input|) time PER MATCH FOUND or overflow the stack
// (all matches together can reach O(|pattern| × |input|²): see K-2 in yeet_core_regex.h). The two caps
// the backtracker needed (64 KiB of input, 4 KiB of pattern) are gone with it;
// the one bound left is YEET_CORE_REGEX_MAX_PROGRAM on the compiled program
// (yeet_core_regex.h). Backreferences and lookaround are refused at pattern compile
// time with a message that names the construct — never a different result.

// The compiled form of a pattern, from a small per-thread cache (Scorecard,
// the regex engine). [String matches:] takes its pattern as a string, so every call used to
// parse and compile it again: 2,400 to 15,600 instructions for an ordinary pattern, a third
// to a half of a call on a line of text — and the usual shape is one pattern applied to many
// short strings. The cache is keyed by the pattern exactly as written (flags included, so
// "/a/i" and "/a/" are different entries), holds the YEET_CORE_REGEX_CACHE most recently
// used programs of this thread, most recent first, and is per thread so that it needs no
// lock and a lane never waits on another. A program is immutable once compiled. Not cached:
// a pattern that does not compile (it throws, every time, the same message), and one whose
// text or program is large (bounded below), so the cache's memory is bounded per thread:
// at most 8 × (4 KiB of text + 2,000 instructions) — about 300 KiB if every entry is at its cap.
// YEET_CORE_REGEX_CACHE=0 at compile time removes the cache.
#ifndef YEET_CORE_REGEX_CACHE
#define YEET_CORE_REGEX_CACHE 8
#endif
inline ::std::shared_ptr<const regex::Program> yeet_regex_compiled(const ::std::string& pattern_str) {
    // the delimited form is recognised only when it is unambiguously
    // one (a leading '/', a closing '/', and nothing but i/m after it); any
    // other pattern is used verbatim. The parse lives in yeet_core_regex.h.
#if YEET_CORE_REGEX_CACHE > 0
    struct Entry { ::std::string key; ::std::shared_ptr<const regex::Program> prog; };
    thread_local ::std::vector<Entry> cache;
    for (::std::size_t i = 0; i < cache.size(); i++) {
        if (cache[i].key == pattern_str) {
            if (i != 0) {
                ::std::rotate(cache.begin(), cache.begin() + (::std::ptrdiff_t)i, cache.begin() + (::std::ptrdiff_t)i + 1);
            }
            return cache.front().prog;
        }
    }
#endif
    regex::Delimited d = regex::split_delimited(pattern_str);
    auto prog = ::std::make_shared<const regex::Program>(regex::compile(d.pattern, d.flags));
#if YEET_CORE_REGEX_CACHE > 0
    if (pattern_str.size() <= 4096 && prog->insts.size() <= 2000) {
        if (cache.size() >= (::std::size_t)YEET_CORE_REGEX_CACHE) {
            cache.pop_back();
        }
        cache.insert(cache.begin(), Entry{pattern_str, prog});
    }
#endif
    return prog;
}

// Private helper behind [String matches:] — not a Yeet-visible name.
/// Every match of the ECMAScript regular expression in the string (accepts /pattern/flags with i and m); raises on an invalid pattern.
inline MatchResult yeet_string_matches(const ::std::string& s, const ::std::string& pattern_str) {
    try {
        // the compiled program comes from a small per-thread cache
        // (yeet_regex_compiled above). `held` keeps it alive for this call whatever the
        // cache does meanwhile.
        const ::std::shared_ptr<const regex::Program> held = yeet_regex_compiled(pattern_str);
        const regex::Program& prog = *held;
        // All non-overlapping matches, left to right, with std::regex_iterator's
        // stepping rule (an empty match first retries non-empty at the same
        // position, then advances one byte) — the behaviour callers have had.
        //
        // two passes. The spans are collected flat first (16 bytes a group),
        // then the Match objects are built into a vector reserved at its final size. Built
        // directly, the vector of Matches regrew as it filled — every Match moved again at
        // each doubling — and the result was then COPIED into the MatchResult; for a
        // pattern that matches at every position of a few MiB that is millions of objects.
        ::std::vector<regex::Span> flat;
        ::std::size_t width = 0;                       // spans per match: the groups + 1
        regex::for_each_match(prog, s, [&](const ::std::vector<regex::Span>& spans) {
            width = spans.size();
            flat.insert(flat.end(), spans.begin(), spans.end());
        });
        ::std::vector<Match> found;
        const ::std::size_t total = width ? flat.size() / width : 0;
        found.reserve(total);
        for (::std::size_t k = 0; k < total; k++) {
            const regex::Span* spans = flat.data() + k * width;
            found.emplace_back();
            Match& match = found.back();
            match.start = spans[0].start;
            match.end = spans[0].end;
            match.value.assign(s, (size_t)match.start, (size_t)(match.end - match.start));
            // capture groups (group 0, the whole match, excluded); a group that did
            // not participate is "" here, as std::sub_match::str() gave before
            match.groups.reserve(width - 1);
            for (size_t i = 1; i < width; i++) {
                match.groups.push_back(spans[i].matched()
                    ? s.substr((size_t)spans[i].start, (size_t)(spans[i].end - spans[i].start))
                    : ::std::string());
            }
        }
        int64_t cnt = static_cast<int64_t>(found.size());
        return MatchResult{ cnt, cnt > 0, ::std::move(found) };
    } catch (const regex::Error& e) {
        // "Regex error: …" for a malformed pattern, "matches: …" for a refused
        // construct or an oversized program — the engine writes the full text.
        throw Exception(e.what());
    }
}

/// A mutable buffer for assembling a string efficiently.
class StringBuilder {
public:
    ::std::string _buf;

    StringBuilder() = default;

    /// Appends the value to the builder.
    void append(const ::std::string& s) { _buf += s; }
    void append(const Value& v);                        // a String Value's bytes, no std::string made (yeet_core_value.h)
    void append(int64_t v)            { _buf += ::std::to_string(v); }
    void append(double v)             { _buf += yeet_float_toString(v); }
    void append(bool v)               { _buf += (v ? "true" : "false"); }

    /// Appends every string in an array.
    void appendAll(const ::std::vector<::std::string>& lines) {
        for (const auto& s : lines) {
            _buf += s;
        }
    }
    /// Appends every string in an array, each followed by a newline.
    void appendLines(const ::std::vector<::std::string>& lines) { for (const auto& s : lines) { _buf += s; _buf += '\n'; } }

    /// Appends a string followed by a newline.
    void appendLine(const ::std::string& s) { _buf += s; _buf += '\n'; }
    void appendLine(const Value& v);
    void appendLine(int64_t v)            { _buf += ::std::to_string(v); _buf += '\n'; }
    void appendLine(double v)             { _buf += yeet_float_toString(v); _buf += '\n'; }
    void appendLine(bool v)               { _buf += (v ? "true" : "false"); _buf += '\n'; }

    /// Empties the builder.
    void clear() { _buf.clear(); }
    /// The builder's accumulated text.
    ::std::string toString() const { return _buf; }
    /// The number of characters accumulated.
    YEET_API int64_t get_length() const { return static_cast<int64_t>(_buf.size()); }
    /// True when nothing has been appended.
    YEET_API bool get_isEmpty() const { return _buf.empty(); }
};

// ── Invocation: the owner of a closure that has no other owner ─────────────────
//
//
// Every closure body belongs to an object, and `self` inside the body IS that
// object. Where the API that takes the closure has a natural object of its own,
// that object is the owner (a `subscribe:` body's `self` is its Subscription).
// Where it has none — a bare `Do` block value, `[OS after:do:]`, `[ControlBus
// offload:do:]`, a Broker's construction-time fault handler — the owner is an
// Invocation: codegen lowers the closure to a local subclass of this class whose
// fields are the captures, whose operator() is the body, and whose `self` is the
// object itself. A body that never names `self` still lowers to a plain lambda
// (an optimisation, not a semantic case). Phase 1 ships the type and the rule
// that a bare `self` in a closure is NEVER a raw `this`; the value-owner slots
// (the Array HOFs, the Broker cells, DataTree traverse) and the reference-owner
// slots (widgets, sockets, windows) declare their owner as pending in their
// manifests and refuse a bare `self` until their phase lands.
//
// Surface: `label` (a name for the body, defaulting to "<Class>::<method> closure";
// set it to name the work), `isCancelled` (an advisory flag an owner — the
// Coordinator — raises; a cooperative body checks it at its own checkpoints).
// `run` is the hook a subclass built as a one-shot unit of work (the Coordinator's
// unit, COORDINATOR-design §3) overrides; a
// closure-owner object leaves it alone. An Invocation written inline for a
// Coordinator (`[c register:"east" usingInvocation:@with:<…> do:{ return …; }]`)
// is lowered to a local subclass whose `run` IS the body (callback_class path).
//
// Claiming: a Coordinator CLAIMS a unit when it is registered (a CAS on
// _claimed) and refuses one already claimed, until the claiming group has reached
// its join, which releases every claim (round-based programs re-register their
// agents). The same claim resets the cancel flag, so a unit reused after a
// cancelled round starts clean. _claim/_release are unmarked C++ plumbing.
// @lane-ok: the closure body object itself — it IS what moves to the Coordinator's thread; it owns no descriptor (HOMELANE-design §6.3, found by the dry-run over the ControlBus and Coordinator suites)
/// @lane handle
class Invocation : public ::std::enable_shared_from_this<Invocation>, public ::Yeet::Core::rt::Homed {
public:
    virtual ~Invocation() = default;
    /// The label of this invocation: a name for the closure's work, for logs and faults. Defaults to the enclosing method's name plus " closure".
    ::std::string label() const { return _label; }
    /// Name this invocation's work.
    void setLabel(const ::std::string& l) { _label = l; }
    /// True once an owner has cancelled this invocation (advisory: a cooperative body checks it at its own checkpoints and returns early).
    /// @lane service
    bool isCancelled() const { return _cancelled.load(::std::memory_order_relaxed); }
    // Raised by an owner (internal: no Yeet surface; the Coordinator's cancel). @lane service: atomic.
    void cancel() { _cancelled.store(true, ::std::memory_order_relaxed); }
    // The one-shot unit hook (the Coordinator's unit overrides it; the base returns
    // the empty string). A closure-owner object never calls it. Runs on a worker-pool
    // thread when a Coordinator executes it, so a subclass's `run` is compiled as a
    // cross-lane body (COORDINATOR-design v3 §4.8).
    /// The unit of work a subclass performs; its String result is the unit's value in a Coordinator's result set. The base returns the empty string.
    virtual ::std::string run() { return {}; }
    // Claim this unit for a Coordinator group: true if it was free (and now claimed,
    // its cancel flag cleared), false if another group holds it. Internal.
    bool _claim() {
        if (_claimed.exchange(true, ::std::memory_order_acq_rel)) {
            return false;
        }
        _cancelled.store(false, ::std::memory_order_relaxed);
        return true;
    }
    // Release the claim (at the claiming group's join). Internal.
    void _release() { _claimed.store(false, ::std::memory_order_release); }
private:
    ::std::string _label;
    ::std::atomic<bool> _cancelled{false};
    ::std::atomic<bool> _claimed{false};
};

// ── InvocationResult / InvocationResultSet: what a Coordinator's join delivers ──
// Both are VALUES (copied in and
// out), living here next to Invocation because they are the result of an
// Invocation's `run`, not of a Coordinator: a later consumer needs no Coordinator
// import, and the Coordinator module exports one name.
//
// InvocationResult: one unit's outcome. `ok` with its `value` (what `run` returned);
// or `error` (the exception's message); or `dropped` (it never ran: cancelled
// before it started, or the pool refused it — error is "dropped"). A unit that
// FINISHED before or after a cancel keeps its outcome; dropped is only for one that
// never ran. Before the join a snapshot may show a unit still pending: ok == false,
// dropped == false, error == "".
/// One unit's outcome in a Coordinator's result set: its label and index, whether it succeeded, its value or its error, or that it never ran.
struct InvocationResult {
    /// The unit's label (the name it was registered under).
    YEET_PROP ::std::string label;
    /// The unit's position in registration order.
    YEET_PROP int64_t index = 0;
    /// True when the unit's run returned normally; its value is then meaningful.
    YEET_PROP bool ok = false;
    /// True when the unit never ran: cancelled before it started, or refused by the pool.
    YEET_PROP bool dropped = false;
    /// What the unit's run returned (empty unless ok).
    YEET_PROP ::std::string value;
    /// The exception message of a failed unit, "dropped" for one that never ran, or empty when ok.
    YEET_PROP ::std::string error;
};

// InvocationResultSet: the aggregate — every unit's InvocationResult in registration
// order, indexed by label, with the counts and the group's flags. A Coordinator hands
// it to the continuation by value (complete) and returns it from `resultSet` (a
// snapshot before the join, complete after). Lookups are STRICT: an unknown label or
// an out-of-range index throws — emptiness is never a signal; test `ok`.
/// The outcome of a Coordinator group: one InvocationResult per unit, by index and by label, with the counts.
class InvocationResultSet {
public:
    InvocationResultSet() = default;
    // Built by the Coordinator (internal): the results in registration order; a
    // label that is non-empty is indexed.
    InvocationResultSet(::std::vector<InvocationResult> results, bool cancelled, bool complete, bool timedOut = false)
        : _results(::std::move(results)), _cancelled(cancelled), _complete(complete), _timedOut(timedOut) {
        for (::std::size_t i = 0; i < _results.size(); ++i) {
            if (!_results[i].label.empty()) {
                _byLabel.emplace(_results[i].label, i);
            }
            if (_results[i].dropped) {
                ++_dropped;
            } else if (_results[i].ok) {
                ++_succeeded;
            } else if (!_results[i].error.empty()) {
                ++_failed;
            }
        }
    }
    /// How many units the group holds.
    YEET_API int64_t get_count() const { return static_cast<int64_t>(_results.size()); }
    /// How many units ran to completion and returned a value.
    YEET_API int64_t get_succeeded() const { return _succeeded; }
    /// How many units threw.
    YEET_API int64_t get_failed() const { return _failed; }
    /// How many units never ran (cancelled before they started, or refused by the pool).
    YEET_API int64_t get_dropped() const { return _dropped; }
    /// True when the group was cancelled (some units may still have finished and kept their outcome).
    YEET_API bool get_cancelled() const { return _cancelled; }
    /// True once the group has reached its join: every unit is accounted for. False on a snapshot read mid-run.
    YEET_API bool get_complete() const { return _complete; }
    /// True when the group was cancelled by its deadline (executeWithTimeout:); then cancelled is true too. False for a cancel the program made itself.
    YEET_API bool get_timedOut() const { return _timedOut; }
    /// The result of the unit at this index (registration order). Throws when out of range.
    YEET_API_AS("resultAt:") InvocationResult resultAt(int64_t i) const {
        if (i < 0 || static_cast<::std::size_t>(i) >= _results.size()) {
            throw ::Yeet::Core::IndexOutOfBoundsException(i, static_cast<int64_t>(_results.size()));
        }
        return _results[static_cast<::std::size_t>(i)];
    }
    /// The result of the unit registered under this label. Throws when no unit has that label.
    YEET_API_AS("resultNamed:") InvocationResult resultNamed(const ::std::string& label) const {
        auto it = _byLabel.find(label);
        if (it == _byLabel.end()) {
            throw ::Yeet::Core::Exception("InvocationResultSet resultNamed: no unit is labelled \"" + label + "\"");
        }
        return _results[it->second];
    }
    /// The value the unit at this index returned (empty unless it succeeded). Throws when out of range.
    YEET_API_AS("valueAt:") ::std::string valueAt(int64_t i) const { return resultAt(i).value; }
    /// The value the unit with this label returned (empty unless it succeeded). Throws when no unit has that label.
    YEET_API_AS("valueNamed:") ::std::string valueNamed(const ::std::string& label) const { return resultNamed(label).value; }
    /// True when the unit at this index succeeded. Throws when out of range.
    YEET_API_AS("okAt:") bool okAt(int64_t i) const { return resultAt(i).ok; }
    /// True when the unit with this label succeeded. Throws when no unit has that label.
    YEET_API_AS("okNamed:") bool okNamed(const ::std::string& label) const { return resultNamed(label).ok; }
    /// Every unit's label, in registration order (an Array#String).
    YEET_API ::std::vector<::std::string> get_labels() const {
        ::std::vector<::std::string> out;
        out.reserve(_results.size());
        for (const auto& r : _results) {
            out.push_back(r.label);
        }
        return out;
    }
    /// Every unit's result, in registration order (an Array#InvocationResult).
    YEET_API ::std::vector<InvocationResult> get_results() const { return _results; }
private:
    ::std::vector<InvocationResult> _results;
    ::std::unordered_map<::std::string, ::std::size_t> _byLabel;
    int64_t _succeeded = 0, _failed = 0, _dropped = 0;
    bool _cancelled = false, _complete = false, _timedOut = false;
};

// The callable a std::function / template slot receives for an Invocation-owned
// closure: holds the owner object alive and forwards every call to its operator()
// (codegen emits `yeet_owned_call(::std::make_shared<__YeetCb_N>(captures...))`).
template<typename Obj>
inline auto yeet_owned_call(::std::shared_ptr<Obj> o) {
    return [o](auto&&... a) -> decltype(auto) { return (*o)(::std::forward<decltype(a)>(a)...); };
}

// ── Lane: a thread identity + a mailbox + an injectable wake ─────────────────
// Internal runtime facility (no Yeet surface — unmarked, so it is never harvested
// into the module manifest). A Lane names ONE thread, holds a FIFO of closures to
// run ON that thread, and a wake hook the owning pump installs so a cross-thread
// post() can rouse it. It is the single authoritative answer to "am I on thread
// X?" that the lane model uses in place of ControlBus's _main_thread_id, the UI's
// _ui_thread, and the EventLoop's (absent) thread notion (L0.1).
//
// Identity is EXACT — a thread_local pointer, never a lossy hash of the thread id.
// A false positive would run a handler inline on the wrong thread, which is the
// very race the lane model exists to prevent.
namespace rt {

inline void report_dispatch_exception(const char* site) noexcept;   // defined below; Lane::drain uses it

// "now + milliseconds(ms)" overflows the clock's 64-bit
// nanosecond count once ms passes about 9.2e12 (292 years), and the deadline lands in the
// past: [OS sleepMs:] / [ControlBus pumpMainLaneMs:] / a timed wait given a "forever"
// number such as Int.max returned AT ONCE, turning a sleep loop into a busy loop. Every
// deadline built from a caller's millisecond count goes through here: negative counts as
// zero, and anything past a century is a century.
inline ::std::chrono::steady_clock::time_point yeet_deadline_after_ms(int64_t ms) noexcept {
    constexpr int64_t kCenturyMs = 100LL * 366 * 24 * 3600 * 1000;   // 3.16e12 ms = 3.16e18 ns
    if (ms < 0) {
        ms = 0;
    }
    if (ms > kCenturyMs) {
        ms = kCenturyMs;
    }
    return ::std::chrono::steady_clock::now() + ::std::chrono::milliseconds(ms);
}

// ── Broker cell lock guard (BROKER-design §4 rule 2 / §9.4) ──────────────────
// A Broker cell's `update:do:` body runs UNDER THE CELL'S LOCK on the caller's
// thread and may touch only the cell's value and other values — never send. This
// thread-local depth is > 0 while such a body runs; a send attempted meanwhile
// (Lane::post below, the bus's publish, a Broker's publish, or another cell
// operation) throws a Yeet Exception to the caller — the one deadlock-shaped edge
// in the Broker design, caught at runtime at the exact line. Runtime guard first,
// per §9.4; the compile-time check is a scoped follow-on:
// TODO(broker): compile-time restricted-closure check for update:do: (§9.4 breadcrumb).
inline int& cell_lock_depth() { static thread_local int d = 0; return d; }
inline void guard_no_cell_lock(const char* what) {
    if (cell_lock_depth() > 0) {
        throw ::Yeet::Core::Exception(::std::string(what) +
                                      " is not allowed inside a Broker cell's update:do: body — the body runs under the "
                                      "cell's lock and may touch only values (BROKER-design §9.4)");
    }
}
// RAII: marks the calling thread as inside an update:do: body for the scope.
struct CellLockScope {
    CellLockScope() { ++cell_lock_depth(); }
    ~CellLockScope() { --cell_lock_depth(); }
    CellLockScope(const CellLockScope&) = delete;
    CellLockScope& operator=(const CellLockScope&) = delete;
};

class Lane {
public:
    // Record the CALLING thread as this lane's thread. Call once, from that
    // thread, at startup (the generated main registers the main lane before
    // App::main()).
    void bind_current_thread() {
        _slot() = this;
        _bound.store(true, ::std::memory_order_release);
    }
    // True iff the calling thread is this lane's thread.
    bool is_current() const { return _slot() == this; }
    // True once some thread has been bound to this lane.
    bool has_thread() const { return _bound.load(::std::memory_order_acquire); }

    // The lane bound to the CALLING thread, or nullptr when this thread is unbound
    // (startup before any lane is running; a one-off embedding). The thread_local
    // slot is the single source of truth for the thread->lane binding;
    // LaneRegistry::current() layers the "else lane 0" fallback on top (C1.1).
    static Lane* current() { return _slot(); }

    // Enqueue a closure to run on this lane's thread, then wake the pump. Safe to
    // call from any thread. The wake is copied under the lock and invoked outside
    // it (a wake that re-enters post() must not deadlock).
    void post(::std::function<void()> fn) {
        guard_no_cell_lock("a cross-lane send");   // BROKER-design §9.4 (see cell_lock_depth)
        ::std::function<void()> wake;
        {
            ::std::lock_guard<::std::mutex> lk(_m);
            _q.push(::std::move(fn));
            wake = _wake;
        }
        _cv.notify_all();                          // a thread parked in pump_until sees the arrival
        if (wake) {
            wake();
        }
    }

    // a synchronous cross-lane CALL arriving for
    // this lane (rt::yeet_run_on_home): a second queue beside the messages, so a thread parked in
    // pump_until can serve calls without serving messages. Same wake, same cv.
    void post_call(::std::function<void()> fn) {
        guard_no_cell_lock("a cross-lane call");
        ::std::function<void()> wake;
        {
            ::std::lock_guard<::std::mutex> lk(_m);
            _calls.push(::std::move(fn));
            _calls_pending.fetch_add(1, ::std::memory_order_relaxed);   // the spin's lockless peek
            wake = _wake;
        }
        _cv.notify_all();
        if (wake) {
            wake();
        }
        // the lane's thread may be inside a multiplexed blocking wait (sleepMs:, a
        // console read): poke its wake fd so the wait serves this call now. Only while it is —
        // the hot path pays nothing.
        if (_blocking_waiters.load(::std::memory_order_acquire) > 0) {
            int fd = _wakefd.load(::std::memory_order_acquire);
            if (fd >= 0) { uint64_t one = 1; (void)!::write(fd, &one, sizeof one); }
        }
    }

    // the PARK of a synchronous cross-lane call
    // made FROM this lane's thread: wait for `done`, and while waiting keep serving the
    // synchronous CALLS that arrive for this lane — but not its MESSAGES (packet deliveries,
    // posted continuations, UI events), which wait until the park ends.
    //
    // Serving calls is what makes waiting safe without forbidding it: a cycle (main calls a
    // reactor's object, whose method calls back into main) completes like recursion, and any
    // ring of lanes each waiting on the next makes progress, because every waiter is also a
    // server of calls. Not serving messages is what keeps the stack bounded and the illusion
    // intact: a lane parked under a 200 000-packet backlog must not nest one handler inside the
    // previous handler's wait (it did, in the first cut of this — a stack overflow); and a
    // handler that parks sees no OTHER handler run in the gap, only calls made to its objects.
    // Nesting depth is therefore bounded by the number of threads that can be parked on this
    // lane at once, not by queue length. The consequence to teach is re-entrancy on CALLS: a
    // method parked on a cross-lane call may see another thread's call run on its object
    // before it resumes (amendment §3, cost 2).
    //
    // `done` must be callable from this thread and become true from any thread (an atomic).
    // Nested parks compose: a call served here may itself park, and that inner pump serves too.
    template <class Pred>
    void pump_until(Pred&& done) { pump_until(::std::forward<Pred>(done), [] {}); }
    // How long a waiter goes without progress before `on_stall` / the stall note: 5 s (tests lower it).
    static ::std::atomic<int64_t>& stall_ms() { static ::std::atomic<int64_t> v{5000}; return v; }
    // `on_stall` runs each time 5 s pass with neither `done` nor a call to serve (the caller's
    // "nobody is pumping the lane I am waiting on" diagnostic).
    // The adaptive-spin window in microseconds. A settable atomic (like stall_ms):
    // initialised once from YEET_SPIN_US, overridable at runtime (tests force it on). DEFAULT 0 —
    // OFF, exact pre-7 behaviour. It is off by default on purpose: the spin wins a tight mutual-call
    // microbench but is a NET LOSS on the real ping-pong demo on a core-saturated box, where the
    // waiter's spin steals the core the target needs to wake on. It
    // can still pay on a box with cores to spare; set YEET_SPIN_US=20..50 per run to measure. A
    // value <= 0, or none, leaves it off.
    static ::std::atomic<int64_t>& spin_us() {
        static ::std::atomic<int64_t> v{[] {
            const char* e = ::std::getenv("YEET_SPIN_US");
            if (e && *e) { char* end = nullptr; long n = ::std::strtol(e, &end, 10);
                if (end != e && *end == '\0' && n >= 0) {
                    return (int64_t)n;
                }
            }
            return (int64_t)0;
        }()};
        return v;
    }
    template <class Pred, class Stall>
    void pump_until(Pred&& done, Stall&& on_stall) {
        for (;;) {
            if (done()) {
                return;
            }
            drain_calls();
            // Adaptive spin before a kernel sleep: a lane blocked on a
            // cross-lane reply re-checks locklessly for a few µs before parking, so a back-to-back
            // exchange whose partner answers within the window skips the futex wake. OFF by default
            // (spin_us() == 0): measured a net loss on a core-saturated box (the waiter spins on the
            // core the sleeping target needs to wake on), a win only where cores are spare. No
            // lost-wakeup risk whether on or off: the poster always notifies, and a window that
            // nothing satisfies falls through to the cv below (its predicate re-checks under _m).
            // Only here — not pump_for_ms (the idle loop) or the reactor's epoll.
            const int64_t sw = spin_us().load(::std::memory_order_relaxed);
            if (sw > 0) {
                const auto spin_end = ::std::chrono::steady_clock::now() + ::std::chrono::microseconds(sw);
                do {
                    if (done()) {
                        return;
                    }
                    if (_calls_pending.load(::std::memory_order_acquire) != 0) {
                        break;
                    }
#if defined(__x86_64__) || defined(__i386__)
                    __builtin_ia32_pause();
#elif defined(__aarch64__)
                    __asm__ __volatile__("yield");
#endif
                } while (::std::chrono::steady_clock::now() < spin_end);
                if (_calls_pending.load(::std::memory_order_acquire) != 0) { drain_calls(); continue; }
            }
            ::std::unique_lock<::std::mutex> lk(_m);
            if (!_cv.wait_for(lk, ::std::chrono::milliseconds(stall_ms().load()), [&] { return done() || !_calls.empty(); })) {
                lk.unlock();
                on_stall();
            }
        }
    }
    // ── the multiplexed blocking wait ───────────────────────────────
    // A `@blocking` primitive on a lane (sleepMs:, a console read) used to block in its own
    // syscall, deaf to the lane: a worker's call into one of this lane's objects then waited for
    // the sleep to end — or forever (the sleep-then-drain hang). Here the primitive waits on
    // {its fd, this lane's wake eventfd} instead, serving the CALLS that arrive (never the
    // messages — the same rule as pump_until) and going back to waiting for its own thing.
    // The sleep still lasts its time; the read still returns the next line; the counter is
    // never unattended. Returns 1 when `fd` is ready, 0 on timeout, -1 on error (errno set).
    // `fd` < 0 means "no fd, just the timeout" (a sleep); `timeout_ms` < 0 means no timeout.
    int blocking_wait(int fd, short events, int64_t timeout_ms) {
        const bool timed = timeout_ms >= 0;
        const auto deadline = yeet_deadline_after_ms(timed ? timeout_ms : 0);
        int wfd = wakefd();
        _blocking_waiters.fetch_add(1, ::std::memory_order_acq_rel);
        struct Guard { ::std::atomic<int>& c; ~Guard() { c.fetch_sub(1, ::std::memory_order_acq_rel); } } guard{_blocking_waiters};
        for (;;) {
            drain_calls();                                   // calls that arrived before we started waiting
            struct pollfd pfds[2];
            int n = 0;
            if (fd >= 0) { pfds[n].fd = fd; pfds[n].events = events; pfds[n].revents = 0; ++n; }
            int wake_idx = -1;
            if (wfd >= 0) { pfds[n].fd = wfd; pfds[n].events = POLLIN; pfds[n].revents = 0; wake_idx = n; ++n; }
            int to = -1;
            if (timed) {
                // ceil, not duration_cast: a cast truncates, so a 1 ms wait computed a microsecond
                // after its deadline was set came out as 0 and returned at once (fix:
                // `sleepMs:1` was a no-op and every `until … sleepMs:1` poll loop a busy spin)
                auto left = ::std::chrono::ceil<::std::chrono::milliseconds>(deadline - ::std::chrono::steady_clock::now()).count();
                if (left <= 0) {
                    return 0;
                }
                to = static_cast<int>(left > 0x7fffffff ? 0x7fffffff : left);
            }
            int r = ::poll(pfds, static_cast<nfds_t>(n), to);
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return -1;
            }
            if (r == 0) {
                return 0;
            }
            if (wake_idx >= 0 && (pfds[wake_idx].revents & POLLIN)) {
                uint64_t cnt; (void)!::read(wfd, &cnt, sizeof cnt);   // clear the latch
                drain_calls();                               // serve, then back to waiting for our own thing
            }
            if (fd >= 0 && pfds[0].revents) {
                return 1;
            }
        }
    }
    // Like blocking_wait, but waits on a SECOND fd too (TERM-6: the terminal signal self-pipe,
    // so a SIGWINCH/SIGCONT wake interrupts readKey's wait without parking the lane). Still
    // serves the lane's own calls via the wake eventfd. Returns 0 on timeout, or a bitmask
    // 1 = fd ready, 2 = fd2 ready (3 = both); -1 on error. A wake-only poll loops and serves.
    int blocking_wait2(int fd, short events, int fd2, short events2, int64_t timeout_ms) {
        const bool timed = timeout_ms >= 0;
        const auto deadline = yeet_deadline_after_ms(timed ? timeout_ms : 0);
        int wfd = wakefd();
        _blocking_waiters.fetch_add(1, ::std::memory_order_acq_rel);
        struct Guard { ::std::atomic<int>& c; ~Guard() { c.fetch_sub(1, ::std::memory_order_acq_rel); } } guard{_blocking_waiters};
        for (;;) {
            drain_calls();
            struct pollfd pfds[3];
            int n = 0, i_fd = -1, i_fd2 = -1, i_wake = -1;
            if (fd  >= 0) { pfds[n].fd = fd;  pfds[n].events = events;  pfds[n].revents = 0; i_fd  = n; ++n; }
            if (fd2 >= 0) { pfds[n].fd = fd2; pfds[n].events = events2; pfds[n].revents = 0; i_fd2 = n; ++n; }
            if (wfd >= 0) { pfds[n].fd = wfd; pfds[n].events = POLLIN;  pfds[n].revents = 0; i_wake = n; ++n; }
            int to = -1;
            if (timed) {
                auto left = ::std::chrono::ceil<::std::chrono::milliseconds>(deadline - ::std::chrono::steady_clock::now()).count();
                if (left <= 0) {
                    return 0;
                }
                to = static_cast<int>(left > 0x7fffffff ? 0x7fffffff : left);
            }
            int r = ::poll(pfds, static_cast<nfds_t>(n), to);
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return -1;
            }
            if (r == 0) {
                return 0;
            }
            if (i_wake >= 0 && (pfds[i_wake].revents & POLLIN)) {
                uint64_t cnt; (void)!::read(wfd, &cnt, sizeof cnt);   // clear the latch
                drain_calls();
            }
            int res = 0;
            if (i_fd >= 0 && pfds[i_fd].revents) {
                res |= 1;
            }
            if (i_fd2 >= 0 && pfds[i_fd2].revents) {
                res |= 2;
            }
            if (res) {
                return res;
            }
        }
    }
    // Milliseconds since this lane last served anything (calls or messages); huge when never.
    int64_t idle_ms() const {
        auto t = _last_served.load(::std::memory_order_acquire);
        if (t == 0) {
            return ::std::numeric_limits<int64_t>::max();
        }
        auto now = ::std::chrono::duration_cast<::std::chrono::milliseconds>(::std::chrono::steady_clock::now().time_since_epoch()).count();
        return now - t;
    }
    // Run this lane for a while: drain calls AND messages as they arrive, sleeping on the cv
    // between arrivals, until `ms` have passed. The loopless program's and the test's way to let
    // workers call its objects — the
    // shape a program's event loop has by itself. Returns how many actions ran. Must be called on
    // the lane's own thread.
    ::std::size_t pump_for_ms(int64_t ms) {
        const auto deadline = yeet_deadline_after_ms(ms);
        ::std::size_t n = 0;
        for (;;) {
            n += drain();
            ::std::unique_lock<::std::mutex> lk(_m);
            if (_cv.wait_until(lk, deadline, [&] { return !_calls.empty() || !_q.empty(); })) {
                continue;
            }
            if (::std::chrono::steady_clock::now() >= deadline) { lk.unlock(); n += drain(); return n; }
        }
    }
    // Wake a pump_until on this lane's thread (a cross-lane call it made has completed).
    void notify() {
        { ::std::lock_guard<::std::mutex> lk(_m); }    // pair with the waiter's predicate check
        _cv.notify_all();
    }
    // Run the queued synchronous calls (only), FIFO, swap-then-run. Returns how many ran.
    ::std::size_t drain_calls() {
        ::std::queue<::std::function<void()>> local;
        { ::std::lock_guard<::std::mutex> lk(_m); ::std::swap(local, _calls);
          _calls_pending.fetch_sub(local.size(), ::std::memory_order_relaxed); }   //
        ::std::size_t n = 0;
        _stamp_served();
        while (!local.empty()) {
            auto f = ::std::move(local.front());
            local.pop();
            if (f) {
                try { f(); }
                catch (...) { report_dispatch_exception("lane call"); }
            }
            ++n;
        }
        return n;
    }

    // Run every queued closure on the CALLING thread (which must be this lane's
    // thread), in FIFO order. Swap-then-run (like UIQueue) so a closure may post()
    // more work without deadlocking or spinning inside one drain; the freshly
    // posted work runs on the next drain. Returns how many closures ran.
    // A closure that throws is reported (A.5 / L1.1: log and continue) and the REST of the
    // batch still runs: before the exception left drain with the swapped-out
    // remainder still in `local`, so one throwing send silently dropped its siblings. The
    // first such throw was the ruled "message sent to null" for a send whose serialized
    // receiver was released (NullReferenceException from the trampolines / marshal).
    ::std::size_t drain() {
        ::std::size_t n = drain_calls();                   // calls first: someone is parked on each
        ::std::queue<::std::function<void()>> local;
        { ::std::lock_guard<::std::mutex> lk(_m); ::std::swap(local, _q); }
        while (!local.empty()) {
            auto f = ::std::move(local.front());
            local.pop();
            if (f) {
                try { f(); }
                catch (...) { report_dispatch_exception("lane drain"); }
            }
            ++n;
        }
        return n;
    }

    // Install the wake hook (the owning pump: the EventLoop's post-to-loop in a
    // driven program, or a headless end-of-main drainer). Replaces any prior hook.
    void set_wake(::std::function<void()> w) {
        ::std::lock_guard<::std::mutex> lk(_m);
        _wake = ::std::move(w);
    }
    void clear_wake() {
        ::std::lock_guard<::std::mutex> lk(_m);
        _wake = nullptr;
    }

    ::std::size_t pending() const {
        ::std::lock_guard<::std::mutex> lk(_m);
        return _q.size() + _calls.size();
    }

    // an UNHOMED object — a native `data`
    // type created on the pool inside an `offload:` body, whose home word is nullptr — takes
    // as its home the lane that receives it: the lane a tell or an ask delivered it to as an
    // argument. A homed object is left alone (one owner, created-on, H1); so is a null one.
    // `home` may itself be nullptr (the receiver ran on the pool): the object stays unhomed,
    // still single-owned by whoever holds it. Codegen emits the adoption on the receiving
    // side of every tell and ask whose argument type is a `data` native (rt::yeet_adopt_data).
    template <class T>
    static void adopt(const ::std::shared_ptr<T>& o, Lane* home) noexcept {
        if (o && o->_yeet_home_lane == nullptr) {
            o->_yeet_home_lane = home;
        }
    }

private:
    // Function-local static thread_local: one slot per thread, ODR-safe in a header.
    static Lane*& _slot() { static thread_local Lane* p = nullptr; return p; }

    mutable ::std::mutex _m;
    ::std::condition_variable _cv;        // pump_until waits here; post/notify signal it
    ::std::queue<::std::function<void()>> _q;        // messages: post()
    ::std::queue<::std::function<void()>> _calls;    // synchronous calls: post_call()
    // an approximate count of queued calls, so pump_until's adaptive spin can peek for
    // arriving work without taking _m each iteration. Maintained under _m beside _calls; read
    // locklessly in the spin, where a stale value only costs a little latency, never correctness
    // (the cv.wait predicate under _m is the backstop).
    ::std::atomic<::std::size_t> _calls_pending{0};
    ::std::function<void()> _wake;        // guarded by _m
    ::std::atomic<bool> _bound{false};
    // the wake eventfd a multiplexed blocking wait polls beside its own fd; created
    // on first use, never closed (lanes live for the process). _blocking_waiters > 0 while a
    // thread is inside blocking_wait, so post_call knows to poke it.
    ::std::atomic<int> _wakefd{-1};
    ::std::atomic<int> _blocking_waiters{0};
    ::std::atomic<int64_t> _last_served{0};          // steady-clock ms of the last drain (idle_ms)
    int wakefd() {
        int fd = _wakefd.load(::std::memory_order_acquire);
        if (fd >= 0) {
            return fd;
        }
        int nf = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (nf < 0) {
            return -1;
        }
        int expected = -1;
        if (!_wakefd.compare_exchange_strong(expected, nf)) { ::close(nf); return expected; }
        return nf;
    }
    void _stamp_served() {
        _last_served.store(::std::chrono::duration_cast<::std::chrono::milliseconds>(
            ::std::chrono::steady_clock::now().time_since_epoch()).count(), ::std::memory_order_release);
    }
};

// The process-wide lane registry. Lane 0 is the main lane; C1.2 grows the inventory
// to N pointer-stable lanes (reactor-per-core). The threads and EventLoops that drive
// worker lanes live in a Foundation-level host (REACTOR-PER-CORE-C1.2-addendum §2) — the
// registry owns only the Lane objects, never a reactor or a thread, so Core stays clear
// of epoll and Foundation. At a lane count of 1 only lane 0 exists and nothing is
// spawned, so the runtime is byte-identical to pre-C1.2 (R4).
class LaneRegistry {
public:
    static LaneRegistry& instance() { static LaneRegistry r; return r; }

    // Lane 0 — the main lane (startup, App::main, UI). Its address is stable for the
    // life of the process.
    Lane& main() { return _lanes.front(); }

    // The lane bound to the calling thread (created-on, S1 / R2), or the main lane
    // (lane 0) when the thread is unbound. At a lane count of 1 this is always
    // &main() once the main thread is bound, so created-on homing is byte-identical
    // to pinning to main() (R4). The thread->lane binding itself stays owned by
    // Lane::_slot(), so marshal's is_current() fast path is untouched.
    Lane& current() {
        Lane* l = Lane::current();
        return l ? *l : _lanes.front();
    }

    // The number of lanes: 1 (lane 0) plus any worker lanes added at startup.
    ::std::size_t count() const { return _lanes.size(); }

    // The i-th lane (0 is main). The reference is stable for the life of the process.
    Lane& at(::std::size_t i) { return _lanes.at(i); }

    // Append a new, unbound worker lane and return it. The Foundation reactor host
    // (C1.2) calls this at startup to mint the YEET_LANES worker lanes, then binds each
    // to its own thread. STARTUP-ONLY and single-threaded: the inventory must not grow
    // once any lane's thread is running and reading it — there is deliberately no lock
    // on the read path, so current()/main() stay as cheap as the single-lane original.
    // A std::deque keeps every existing Lane's address fixed across growth (Lane is
    // non-movable — it holds a mutex), so a home pointer captured by an earlier-created
    // object (R2) is never invalidated.
    Lane& add_lane() { _lanes.emplace_back(); return _lanes.back(); }

private:
    // Lane 0 is created here, so main()/current() have a lane from the first use —
    // exactly the single-lane behaviour before C1.2.
    LaneRegistry() { _lanes.emplace_back(); }
    LaneRegistry(const LaneRegistry&) = delete;
    LaneRegistry& operator=(const LaneRegistry&) = delete;

    // Stable-address inventory (see add_lane). A deque, not a vector: Lane is
    // non-movable and existing elements must never relocate on growth.
    ::std::deque<Lane> _lanes;
};

// ── Homed, the Lane-dependent half (declared with the struct above, after HandleClosedException) ──
inline Lane* yeet_current_lane() noexcept { return Lane::current(); }
inline bool Homed::yeet_on_home_lane() const noexcept {
    return _yeet_home_lane == nullptr || _yeet_home_lane->is_current();
}

// The name of a lane for a diagnostic: "main" for lane 0, "lane N" for a worker lane,
// "(not a lane: the pool)" for an unbound thread, "(unhomed)" for a handle nobody owns.
inline ::std::string yeet_lane_name(const Lane* l, bool as_home = false) {
    if (l == nullptr) {
        return as_home ? "(unhomed)" : "(not a lane: the pool)";
    }
    auto& reg = LaneRegistry::instance();
    for (::std::size_t i = 0; i < reg.count(); ++i) {
        if (&reg.at(i) == l) {
            return i == 0 ? "main" : "lane " + ::std::to_string(i);
        }
    }
    return "(a lane outside the registry)";
}

[[noreturn]] inline void yeet_lane_fault(const char* member, const char* type, const Lane* home, const Lane* here) {
    throw LaneException(::std::string(type) + " " + member, yeet_lane_name(home, true), yeet_lane_name(here));
}

// H11: the home check a non-`service` member call on a `handle` compiles to. A passthrough —
// codegen wraps the receiver: `yeet_home_check(sock, "readLine", "Socket")->readLine()`. One
// load (the home word), one compare (the thread-local slot), a predictable branch. `o` may be
// null: the member call then fails exactly as it always did.
//
// Bundle-1 scope of the fault:
// it faults when the CALLING thread is a bound lane and the handle's home is another bound
// lane. A call from an unbound thread (the pool) does not fault yet — without the capture-site
// re-home, a legal `offload:` move (main → pool) and spike case D (a worker reading a
// main-homed socket) look the same here; tells them apart by re-homing the former,
// and then yeet_home_check_strict becomes the emitted check. An unhomed handle (home ==
// nullptr) passes anywhere: nobody else can own it.
template <class T>
inline const ::std::shared_ptr<T>& yeet_home_check(const ::std::shared_ptr<T>& o, const char* member, const char* type) {
    if (o) {
        const Lane* home = o->_yeet_home_lane;
        const Lane* here = Lane::current();
        if (home != nullptr && here != nullptr && home != here) {
            yeet_lane_fault(member, type, home, here);
        }
    }
    return o;
}
// The end-state check (HOMELANE §13: spike cases C, D, E fault): off-home from ANY thread,
// the pool included. Becomes the emitted check when re-homes at the capture site.
template <class T>
inline const ::std::shared_ptr<T>& yeet_home_check_strict(const ::std::shared_ptr<T>& o, const char* member, const char* type) {
    if (o) {
        const Lane* home = o->_yeet_home_lane;
        if (home != nullptr && !home->is_current()) {
            yeet_lane_fault(member, type, home, Lane::current());
        }
    }
    return o;
}

// a `handle` captured into a cross-lane `background` body is adopted by the lane
// that runs the body, on entry — "the capture hands the handle to the other lane and it is gone
// from this one". On the pool that is unhomed (the H1 amendment); under C1.3 a subscribeAsync:
// body runs on a reactor lane, which the handle then belongs to. Idempotent, so a body that
// runs once per packet re-adopts to the same lane each time. Null-safe.
template <class T>
inline void yeet_adopt_handle(const ::std::shared_ptr<T>& o) noexcept {
    if (o) {
        o->yeet_adopt_here();
    }
}

// ── Serialized: a home-laned native object (Step C groundwork) ───────────────
// Internal runtime facility (no Yeet surface — unmarked, never harvested). The
// base a NATIVE registry type adopts to become a serialized object: it has a home
// lane (created-on; the main lane today) and marshals a VOID action onto that lane
// — inline when already on the home lane (one thread-id compare), otherwise queued
// FIFO with a weak self-ref so a dead object's queued work is dropped (S7).
//
// This is the same mechanism the compiler GENERATES as a trampoline for a Yeet
// `serialized class` (SERIALIZED-OBJECTS-design.md §6). A native type (a UI widget
// C.5; MutableString — C.6) cannot carry a generated Yeet trampoline, so it
// inherits this and wraps each public void mutator as
//     void mutate(Arg a) { marshal([a](Derived* self){ self->_mutate_impl(a); }); }
// with reads reached only on the home lane (the compiler rejects a cross-lane read,
// C.3). CRTP so weak_from_this() yields a weak_ptr<Derived>. No consumer adopts it
// yet; adoption (and the manifest `serialized` flag) lands with C.5/C.6.
template <class Fn>
inline auto yeet_run_on_home(Lane* home, const char* sel, const char* type, Fn&& fn) -> decltype(fn());

template <class Derived>
class Serialized : public ::std::enable_shared_from_this<Derived> {
public:
    // True iff the calling thread is this object's home lane.
    bool on_home_lane() const { return _yeet_home_lane->is_current(); }
    // This object's home lane (created-on; the main lane today).
    Lane& home_lane() const { return *_yeet_home_lane; }

    // Run a void action on the home lane: inline there, else queued (FIFO) holding
    // `this` weakly. `fn` takes Derived* and must touch only this object's own state
    // and values — never evaluate against another lane's state (S5).
    //
    // Unbound fallback: before any thread binds the home lane, run inline. Pre-bind
    // execution is single-threaded on the main thread (the generated main binds the
    // lane before App::main(), A.3) with no other lane to race, and unit tests /
    // embeddings may never bind at all. This mirrors UIQueue::on_ui_thread() so the
    // two funnels agree; once bound, this is exactly is_current().
    // the call WAITS: inline on the home lane, else queued there and
    // parked for — the caller does not proceed until it has run (rt::yeet_run_on_home, declared
    // below; found at instantiation). Same sequencing as single-threaded code, everywhere.
    template <class Fn>
    void marshal(Fn&& fn) {
        if (!_yeet_home_lane->has_thread() || _yeet_home_lane->is_current()) {
            fn(static_cast<Derived*>(this));
            return;
        }
        auto w = this->weak_from_this();
        yeet_run_on_home(_yeet_home_lane, "marshal", "Serialized",
            [w, fn = ::std::forward<Fn>(fn)]() mutable {
                auto s = w.lock();
                // the receiver was released before its queued send ran: a message sent to null
                // rethrown on the caller
                if (!s) {
                    throw NullReferenceException("a queued send to a released serialized object");
                }
                fn(s.get());
            });
    }

protected:
    Serialized() = default;
    // The home lane, captured once at construction and never changed (created-on,
    // S1 / R2): the lane bound to the CREATING thread via LaneRegistry::current(),
    // or lane 0 when that thread is unbound. At a lane count of 1 current() is
    // always the main lane, so this is byte-identical to pinning to main() (R4);
    // raising the lane count (C1.2) is what homes an object to a worker lane.
    Lane* _yeet_home_lane = &LaneRegistry::instance().current();
};

// ── Every cross-lane call is synchronous ──
//
// A method call is a method call. On the receiver's own lane it is a direct call; from any other
// thread the runtime queues it to the receiver's lane and WAITS for it to run — void or not —
// returning its value or rethrowing the exception it threw there. Nothing in Yeet source says or
// knows which case it is; code written single-threaded keeps working when threads are added,
// because every object's methods run only on the object's own lane.
//
//   • same lane, an unhomed object (created on the pool, nobody else can hold it), or a home lane
//     nobody has bound yet (unit tests, pre-bind setup): inline — one load, one compare.
//   • from another thread: post to the home lane, then park. A caller that is itself a LANE keeps
//     draining its own mailbox while it waits (Lane::pump_until) — the rule that makes waiting safe
//     without forbidding it: a cycle completes like recursion, crossing chains make progress, no
//     deadlock. A caller that is not a lane (the pool) simply waits.
//   • a receiver released before the queued call ran: NullReferenceException on the caller (D10,
//     the null-send ruling); a null receiver: the same, before anything is posted.
//
// Cost: a round trip, ~7 µs (the §12 Q2 spike), against ~1 ns inline. Correct by default, and slow
// in a way the source does not show — which is why `--explain-lanes` reports cross-lane call sites
// and YEET_LANE_STATS=1 counts them at exit (yeet_lane_stats, below), and why `offload:`, the
// Store and `copy` exist as levers (amendment §3.1).
//
// yeet_run_on_home is the mechanism (a home lane, a nullary body); the generated trampolines of a
// user class call it with their home word and a weak self. yeet_run_on wraps a RECEIVER whose home
// the runtime reads for it — a `data` native (rt::Homed; MutableString is one), a UI
// widget (UIQueue is lane 0's mailbox, so main) — at the call site:
//
//     yeet_run_on(tree, "setInt:to:", "DataTree", [=](const auto& __yeet_r) { __yeet_r->setInt(k, v); })
//     Int n = yeet_run_on(tree, "count", "DataTree", [=](const auto& __yeet_r) { return __yeet_r->count(); })

// ── hop statistics (YEET_LANE_STATS=1: one line per site at exit) ──
// ── Waiting for a lane thread ──────────────────────────────
// Every cross-lane call is synchronous (D18): a thread that is about to exit may be PARKED on a
// call into the lane of the very thread that is waiting for it to exit — a reactor's last
// onClose handler calling main's Hub while main sits in join(). A bare join deadlocks. So a
// thread that waits for a lane thread to finish keeps serving its own lane until the other side
// says it has left (`left()`), and only then joins. `yeet_pump_until` is the wait; `yeet_join_lane_thread`
// is the wait plus the join. Any `.join()` of a lane thread in a module goes through these (the
// contract gate's R8.join checks), or carries `// @join-ok: <why it cannot be waited on>`.
template <class Left>
inline void yeet_pump_until(Left&& left) {
    if (Lane* me = Lane::current()) {
        while (!left()) {
            if (me->drain() == 0) {
                ::std::this_thread::sleep_for(::std::chrono::microseconds(100));
            }
        }
    } else {
        while (!left()) {
            ::std::this_thread::sleep_for(::std::chrono::microseconds(100));
        }
    }
}
template <class Left>
inline void yeet_join_lane_thread(::std::thread& t, Left&& left) {
    yeet_pump_until(::std::forward<Left>(left));
    if (t.joinable()) {
        if (t.get_id() == ::std::this_thread::get_id()) { t.detach(); return; }   // a thread cannot join itself
        t.join();   // @join-ok: this IS the helper — the pump above ran until the thread had left its loop
    }
}

struct LaneStats {
    // Heap-allocated and never destroyed: the atexit printer registered in the constructor would
    // otherwise run after a function-local static's destructor (atexit handlers and static
    // destructors share one reverse-ordered list, and the handler is registered first).
    static LaneStats& instance() { static LaneStats* s = new LaneStats(); return *s; }
    bool enabled;
    ::std::atomic<unsigned long long> hops{0};
    ::std::mutex m;
    ::std::map<::std::string, unsigned long long> by_site;   // "Type sel" -> hops
    void hop(const char* sel, const char* type) {
        hops.fetch_add(1, ::std::memory_order_relaxed);
        if (!enabled) {
            return;
        }
        ::std::lock_guard<::std::mutex> lk(m);
        by_site[::std::string(type) + " " + sel] += 1;
    }
private:
    LaneStats() {
        const char* e = ::std::getenv("YEET_LANE_STATS");
        enabled = (e && *e && *e != '0');
        if (enabled) {
            ::std::atexit([] {
                auto& s = LaneStats::instance();
                ::std::lock_guard<::std::mutex> lk(s.m);
                ::std::cerr << "yeet lane stats: " << s.hops.load() << " cross-lane call(s) waited for\n";
                for (const auto& kv : s.by_site) {
                    ::std::cerr << "  " << kv.second << "  [" << kv.first << "]\n";
                }
            });
        }
    }
};

template <class R>
struct LaneCallSlot {
    ::std::mutex m;
    ::std::condition_variable cv;
    ::std::atomic<bool> done{false};
    Lane* waiter_lane = nullptr;                  // the caller, when it is a lane: woken through it
    Lane* home = nullptr;                         // the lane that must serve this call (the stall note)
    const char* sel = "";
    const char* type = "";
    bool stalled_once = false;
    ::std::optional<R> value;
    ::std::exception_ptr error;
    void complete() {
        { ::std::lock_guard<::std::mutex> lk(m); done.store(true, ::std::memory_order_release); }
        cv.notify_all();
        if (waiter_lane) {
            waiter_lane->notify();
        }
    }
    // the one silent failure left after D18: a caller waiting on a lane whose thread
    // is asleep or blocked and never pumps (`sleepMs:` on main in a test, a poll loop that never
    // drains). Every 5 s of waiting, if the home lane has served nothing in that time, say so —
    // once per call — and keep waiting. Nothing is changed; the hang is just no longer mute.
    void stall_note() {
        if (stalled_once || !home || home->idle_ms() < Lane::stall_ms().load()) {
            return;
        }
        stalled_once = true;
        stalls().fetch_add(1, ::std::memory_order_relaxed);
        ::std::fprintf(stderr, "note: HOMELANE — a call to [%s %s] has waited %.1f s for %s, which has served nothing in that "
                               "time. Its thread is asleep or blocked without pumping its lane (sleepMs:, a poll loop "
                               "that never drains, a join). Pump it — [ControlBus pumpMainLaneMs:], or let the event "
                               "loop run — or move the blocking work to an `offload:` body.\n",
                       type, sel, Lane::stall_ms().load() / 1000.0, yeet_lane_name(home, true).c_str());
    }
    static ::std::atomic<long>& stalls() { static ::std::atomic<long> n{0}; return n; }   // notes printed (tests)
    void wait() {
        if (waiter_lane) {
            waiter_lane->pump_until([this] { return done.load(::std::memory_order_acquire); }, [this] { stall_note(); });
            return;
        }
        ::std::unique_lock<::std::mutex> lk(m);
        while (!cv.wait_for(lk, ::std::chrono::milliseconds(Lane::stall_ms().load()), [this] { return done.load(::std::memory_order_acquire); })) {
            lk.unlock(); stall_note(); lk.lock();
        }
    }
};
struct LaneVoid {};

// ── the multiplexed blocking wait, free-function form ───────────────────────────
// Used by the `@blocking`-no-more primitives (OS sleepMs:, the console reads): on a lane, wait on
// {fd, the lane's wake fd} serving calls meanwhile (Lane::blocking_wait); on a thread that is
// not a lane, a plain poll. `fd` < 0 is "just the timeout"; `timeout_ms` < 0 is "no timeout".
// Returns 1 (fd ready), 0 (timeout), -1 (error, errno).
inline int yeet_blocking_wait(int fd, short events, int64_t timeout_ms) {
    if (Lane* me = Lane::current()) {
        return me->blocking_wait(fd, events, timeout_ms);
    }
    for (;;) {
        struct pollfd p; p.fd = fd; p.events = events; p.revents = 0;
        int to = timeout_ms < 0 ? -1 : static_cast<int>(timeout_ms > 0x7fffffff ? 0x7fffffff : timeout_ms);
        int r = ::poll(fd >= 0 ? &p : nullptr, fd >= 0 ? 1 : 0, to);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        return r == 0 ? 0 : 1;
    }
}
// TERM-6: cooperative wait on two fds (stdin + the terminal signal self-pipe). On a lane it
// serves the lane; off a lane it is a plain two-fd poll. Returns 0 = timeout, bitmask 1 = fd,
// 2 = fd2 (3 = both), -1 = error.
inline int yeet_blocking_wait2(int fd, short events, int fd2, short events2, int64_t timeout_ms) {
    if (Lane* me = Lane::current()) {
        return me->blocking_wait2(fd, events, fd2, events2, timeout_ms);
    }
    for (;;) {
        struct pollfd p[2]; int n = 0, i_fd = -1, i_fd2 = -1;
        if (fd  >= 0) { p[n].fd = fd;  p[n].events = events;  p[n].revents = 0; i_fd  = n; ++n; }
        if (fd2 >= 0) { p[n].fd = fd2; p[n].events = events2; p[n].revents = 0; i_fd2 = n; ++n; }
        int to = timeout_ms < 0 ? -1 : static_cast<int>(timeout_ms > 0x7fffffff ? 0x7fffffff : timeout_ms);
        int r = ::poll(n ? p : nullptr, static_cast<nfds_t>(n), to);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            return 0;
        }
        int res = 0;
        if (i_fd >= 0 && p[i_fd].revents) {
            res |= 1;
        }
        if (i_fd2 >= 0 && p[i_fd2].revents) {
            res |= 2;
        }
        return res;
    }
}
// A sleep that keeps serving the lane: the whole `ms`, whatever arrives meanwhile.
inline void yeet_sleep_ms(int64_t ms) {
    const auto deadline = yeet_deadline_after_ms(ms);
    for (;;) {
        // ceil: the time left rounded UP to the millisecond, so a sleep never ends early — a
        // duration_cast truncated 0.999 ms to 0 and `sleepMs:1` returned at once
        auto left = ::std::chrono::ceil<::std::chrono::milliseconds>(deadline - ::std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            return;
        }
        yeet_blocking_wait(-1, 0, left);
        if (Lane::current() == nullptr) {
            return; // a plain poll slept the whole time
        }
    }
}

// ── re-entry detector ──────────────────
// A lane that is parked on a cross-lane call keeps serving the calls that reach it. When one of
// those calls lands on an object whose own method is the one parked — or any object with a method
// frame live on this thread — that method sees another caller run on its object before it
// resumes: re-entrancy, COM's hazard. Not an error; the invariant to keep is "finish your update
// before a call that may cross a lane". The detector prints each (parked method, served call)
// pair once, so the pairs in a program are known. Default: ON in a debug build (the transpiler
// passes -DYEET_DEBUG_BUILD=1 for `yeet build`), OFF in release. YEET_LANE_REENTRY=1 / =0 in the
// environment overrides the default either way (adversarial : the detector
// existed but was opt-in, so the lost-update it catches went unseen in exactly the builds a
// developer runs). Off: one load of a static bool.
struct LaneReentry {
    static ::std::atomic<int>& _state() {            // -1 unread, 0 off, 1 on
        static ::std::atomic<int> st{-1};
        return st;
    }
    static constexpr bool default_on() {
#if defined(YEET_DEBUG_BUILD) && YEET_DEBUG_BUILD
        return true;
#else
        return false;
#endif
    }
    static bool enabled() {
        int v = _state().load(::std::memory_order_relaxed);
        if (v < 0) {
            const char* e = ::std::getenv("YEET_LANE_REENTRY");
            if (e && *e) {
                v = (*e != '0') ? 1 : 0; // set: the environment decides
            } else {
                v = default_on() ? 1 : 0; // unset: build mode decides
            }
            _state().store(v, ::std::memory_order_relaxed);
        }
        return v == 1;
    }
    static void set_enabled(bool on) { _state().store(on ? 1 : 0, ::std::memory_order_relaxed); }   // tests
    static ::std::atomic<long>& hits() { static ::std::atomic<long> n{0}; return n; }               // distinct pairs reported
    // Called on the SERVING thread, just before a queued call to `recv` runs: is `recv` the
    // receiver of a method frame that is live (parked) on this thread right now?
    static void check(const void* recv, const char* sel, const char* type) {
        if (!recv || !enabled()) {
            return;
        }
        for (auto it = _yeet_call_stack.rbegin(); it != _yeet_call_stack.rend(); ++it) {
            if (it->obj != recv) {
                continue;
            }
            static ::std::mutex m;
            static ::std::set<::std::pair<::std::string, ::std::string>> seen;
            ::std::lock_guard<::std::mutex> lk(m);
            if (!seen.emplace(it->method, ::std::string(type) + " " + sel).second) {
                return;
            }
            hits().fetch_add(1, ::std::memory_order_relaxed);
            ::std::fprintf(stderr, "note: HOMELANE re-entry — [%s %s] from another lane ran on an object whose %s "
                                   "was parked mid-method (waiting on a call that crossed a lane). The parked method "
                                   "resumes afterwards and may see state it did not change. Finish an update before a "
                                   "call that may cross a lane, or move the call (HOMELANE-design §14; YEET_LANE_REENTRY=1).\n",
                           type, sel, it->method);
            return;
        }
    }
};

// `after_post`: an optional hook run once the call is queued, before the park — the UI widgets
// pass their frame-loop wake (an eventfd write) so the home lane drains now. `recv`: the receiver
// object (identity only, never dereferenced) for the re-entry detector; nullptr when unknown.
template <class Fn>
inline auto yeet_run_on_home(Lane* home, const char* sel, const char* type, Fn&& fn,
                             const ::std::function<void()>& after_post, const void* recv = nullptr) -> decltype(fn()) {
    using Ret = decltype(fn());
    using R = ::std::conditional_t<::std::is_void<Ret>::value, LaneVoid, ::std::decay_t<Ret>>;
    if (home == nullptr || !home->has_thread() || home->is_current()) {
        return fn(); // inline
    }
    LaneStats::instance().hop(sel, type);
    auto slot = ::std::make_shared<LaneCallSlot<R>>();
    slot->waiter_lane = Lane::current();
    slot->home = home; slot->sel = sel; slot->type = type;
    home->post_call([slot, fn = ::std::forward<Fn>(fn), recv, sel, type]() mutable {
        LaneReentry::check(recv, sel, type);
        try {
            if constexpr (::std::is_void<Ret>::value) { fn(); slot->value.emplace();
            } else {
                slot->value.emplace(fn());
            }
        } catch (...) { slot->error = ::std::current_exception(); }
        slot->complete();
    });
    if (after_post) {
        after_post();
    }
    slot->wait();
    if (slot->error) {
        ::std::rethrow_exception(slot->error);
    }
    if constexpr (!::std::is_void<Ret>::value) {
        return ::std::move(*slot->value);
    }
}
template <class Fn>
inline auto yeet_run_on_home(Lane* home, const char* sel, const char* type, Fn&& fn) -> decltype(fn()) {
    return yeet_run_on_home(home, sel, type, ::std::forward<Fn>(fn), ::std::function<void()>());
}
// The generated trampolines' form: the receiver's identity rides along for the re-entry detector.
template <class Fn>
inline auto yeet_run_on_home(Lane* home, const char* sel, const char* type, const void* recv, Fn&& fn) -> decltype(fn()) {
    return yeet_run_on_home(home, sel, type, ::std::forward<Fn>(fn), ::std::function<void()>(), recv);
}

// Where a receiver lives, for the call-site form: a public home word (rt::Homed — the `data`
// natives, MutableString; a generated class), else a public home_lane() (rt::Serialized), else
// main (the UI widgets, whose _ui_post funnel IS lane 0's mailbox).
template <class T, class = void> struct yeet_has_home_word : ::std::false_type {};
template <class T> struct yeet_has_home_word<T, ::std::void_t<decltype(::std::declval<T&>()._yeet_home_lane)>> : ::std::true_type {};
template <class T, class = void> struct yeet_has_home_fn : ::std::false_type {};
template <class T> struct yeet_has_home_fn<T, ::std::void_t<decltype(::std::declval<T&>().home_lane())>> : ::std::true_type {};
template <class T>
inline Lane* yeet_home_lane_of(T* o) {
    if constexpr (yeet_has_home_word<T>::value) {
        return o->_yeet_home_lane;
    } else if constexpr (yeet_has_home_fn<T>::value) {
        return &o->home_lane();
    } else {
        return &LaneRegistry::instance().main();
    }
}

template <class T, class Fn>
inline auto yeet_run_on(const ::std::shared_ptr<T>& o, const char* sel, const char* type, Fn&& fn) -> decltype(fn(o)) {
    if (!o) {
        throw NullReferenceException(::std::string("[") + type + " " + sel + "] sent to null");
    }
    ::std::weak_ptr<T> w = o;
    return yeet_run_on_home(yeet_home_lane_of(o.get()), sel, type,
        [w, fn = ::std::forward<Fn>(fn), sel, type]() mutable -> decltype(fn(o)) {
            auto s = w.lock();
            if (!s) {
                throw NullReferenceException(::std::string("the queued call '[") + type + " " + sel +
                                             "]' found its receiver released");
            }
            return fn(s);
        });
}

// (Homelane H1 amendment, D19; bundles 3–4) adopt an unhomed `data` native into the CALLING
// thread's lane — the receiving side of a cross-lane call. See Lane::adopt. A native whose
// children are themselves Homed (DataTree) overrides yeet_adopt_children to take the graph.
template <class T, class = void> struct yeet_has_adopt_children : ::std::false_type {};
template <class T> struct yeet_has_adopt_children<T, ::std::void_t<decltype(::std::declval<T&>().yeet_adopt_children((Lane*)nullptr))>> : ::std::true_type {};
template <class T>
inline void yeet_adopt_to(const ::std::shared_ptr<T>& o, Lane* home) noexcept {
    if (!o) {
        return;
    }
    if (o->_yeet_home_lane == nullptr) {
        o->_yeet_home_lane = home;
        if constexpr (yeet_has_adopt_children<T>::value) {
            o->yeet_adopt_children(home);
        }
    }
}
template <class T>
inline void yeet_adopt_data(const ::std::shared_ptr<T>& o) noexcept {
    yeet_adopt_to(o, Lane::current());
}

// The same bound for the adoption walk. A generated
// yeet_adopt_children used to call its child's yeet_adopt_children directly, so adopting
// a long unhomed chain recursed once per node inside a noexcept function: 30,000 nodes
// handed from an offload to an object on main was a SIGSEGV in a debug build. The
// generated walk calls this instead: it descends in place while shallow, and past LIMIT
// parks (object, its walk, home) for the outermost descend on this thread to continue.
// The parked objects are owned by the graph being adopted, which the caller holds.
struct _YeetAdoptWalk {
    struct Item { void* o; void (*walk)(void*, Lane*); Lane* home; };
    static constexpr int LIMIT = 200;
    static int& depth() noexcept { static thread_local int d = 0; return d; }
    static ::std::vector<Item>*& parked() noexcept { static thread_local ::std::vector<Item>* q = nullptr; return q; }
};
template <class T>
inline void yeet_adopt_descend(T* o, Lane* home) noexcept {
    if (!o) {
        return;
    }
    void (*walk)(void*, Lane*) = [](void* p, Lane* h) { static_cast<T*>(p)->yeet_adopt_children(h); };
    int& d = _YeetAdoptWalk::depth();
    if (d >= _YeetAdoptWalk::LIMIT) {
        try {
            auto*& q = _YeetAdoptWalk::parked();
            if (!q) {
                q = new ::std::vector<_YeetAdoptWalk::Item>();
            }
            q->push_back(_YeetAdoptWalk::Item{o, walk, home});
            return;
        } catch (...) { /* no memory to park it: descend in place, as before */ }
    }
    ++d;
    o->yeet_adopt_children(home);
    --d;
    if (d == 0) {
        auto*& q = _YeetAdoptWalk::parked();
        if (q) {
            while (!q->empty()) {
                _YeetAdoptWalk::Item it = q->back();
                q->pop_back();
                ++d; it.walk(it.o, it.home); --d;
            }
            delete q; q = nullptr;
        }
    }
}

// Catch-and-log for a dispatch site (A.5 / L1.1). Call it from inside a catch(...):
// it rethrows the in-flight exception to classify it, logs one concise line, and
// returns so the caller keeps delivering. Policy (Step A, per decision): log and
// continue. Richer error routing (per-subscription handlers, backpressure) is a
// Broker concern and is deliberately NOT here. noexcept: a dispatch site must never
// be taken down by its own error reporting.
inline void report_dispatch_exception(const char* site) noexcept {
    try {
        throw;
    } catch (const ::Yeet::Core::Exception& e) {
        ::std::cerr << "Yeet: uncaught exception in " << site << ": " << e.message << " — continuing\n";
    } catch (const ::std::exception& e) {
        ::std::cerr << "Yeet: uncaught exception in " << site << ": " << e.what() << " — continuing\n";
    } catch (...) {
        ::std::cerr << "Yeet: uncaught non-exception throw in " << site << " — continuing\n";
    }
}

}  // namespace rt

// ── MutableString (a home-laned `data` native) ───────────────────────────────
// MutableString follows the same home rule as the other `data` natives and as user
// classes (rt::Homed, the H1 amendment):
//   • created on a lane, it is homed on that lane;
//   • created on a thread with no lane — the worker pool — it is UNHOMED: nobody else can
//     hold it yet, so its creator uses it in place, at the cost of an ordinary call;
//   • handed to a lane (captured into a cross-lane body, passed in a cross-lane call), it is
//     adopted by that lane, like a DataTree (rt::yeet_adopt_to / yeet_adopt_data, emitted by
//     the compiler for every `data` native), and from then on it lives there.
// Until it inherited rt::Serialized, whose home falls back to the MAIN lane on a
// thread with no lane. A worker-pool unit that built text in its own MutableString therefore
// paid a waited round trip to the main lane on every append (~10–30 µs against a few ns):
// the cost that halved the frame rate of a fractal demo.
//
// Its mutators are VOID and still route through marshal(), which is the backstop for a call
// the compiler did not see cross a lane (a method that a worker happens to call): inline when
// unhomed or on the home lane, otherwise queued to the home lane and waited for (D18) —
// never two threads in the buffer at once.
// The readers (toString / length / isEmpty) touch _buf directly. Inside a cross-lane body the
// compiler routes them through rt::yeet_run_on at the call site, like any `data` native.
//
// init/initWithString stay NonNull factories (a MutableString is always make_shared, so
// weak_from_this in marshal holds). The mutators do not return the receiver: a queued
// cross-lane send has no receiver to hand back.
/// @lane data
class MutableString : public ::Yeet::Core::rt::Homed, public ::std::enable_shared_from_this<MutableString> {
public:
    ::std::string _buf;

    MutableString() = default;
    explicit MutableString(const ::std::string& s) : _buf(s) {}

    /// A new, empty mutable string.
    static NonNull<MutableString> init() { return ::std::make_shared<MutableString>(); }
    /// A new mutable string holding the given text.
    static NonNull<MutableString> initWithString(const ::std::string& s) { return ::std::make_shared<MutableString>(s); }

    /// Appends the value to the end of the buffer.
    void append(const ::std::string& s) { marshal([s](MutableString* m){ m->_buf += s; }); }
    void append(const Value& v);                        // a String Value's bytes; on the home lane no std::string is made (yeet_core_value.h)
    void appendLine(const Value& v);
    void append(int64_t v)              { marshal([v](MutableString* m){ m->_buf += ::std::to_string(v); }); }
    void append(double v)               { marshal([v](MutableString* m){ m->_buf += yeet_float_toString(v); }); }
    /// Appends every string in an array to the buffer.
    void appendAll(const ::std::vector<::std::string>& lines) {
        marshal([lines](MutableString* m) { for (const auto& s : lines) { m->_buf += s; 
} });
    }
    /// Appends every string in an array, each followed by a newline.
    void appendLines(const ::std::vector<::std::string>& lines) { marshal([lines](MutableString* m){ for (const auto& s : lines) { m->_buf += s; m->_buf += '\n'; } }); }
    void append(bool v)                 { marshal([v](MutableString* m){ m->_buf += (v ? "true" : "false"); }); }
    /// Appends a string followed by a newline.
    void appendLine(const ::std::string& s) { marshal([s](MutableString* m){ m->_buf += s; m->_buf += '\n'; }); }

    /// Inserts a string at the front of the buffer.
    void prepend(const ::std::string& s) { marshal([s](MutableString* m){ m->_buf = s + m->_buf; }); }

    /// Replaces the buffer with the given string.
    void setTo(const ::std::string& s) { marshal([s](MutableString* m){ m->_buf = s; }); }

    /// Inserts a string at the given index; raises if the index is out of bounds (0..length inclusive).
    void insert(const ::std::string& s, int64_t at) {
        // an out-of-range index reached std::string::insert and surfaced
        // as a leaked `native error: basic_string::insert`. Check it as Bytes does,
        // on the calling lane, so the error names the Yeet operation and its bounds.
        // (A cross-lane send is checked against the length the caller can see.)
        int64_t sz = static_cast<int64_t>(_buf.size());
        if (at < 0 || at > sz) {
            throw IndexOutOfBoundsException(at, sz);
        }
        marshal([s, at](MutableString* m) {
            if (static_cast<size_t>(at) <= m->_buf.size()) {
                m->_buf.insert(static_cast<size_t>(at), s);
            } else {
                m->_buf += s; // the buffer shrank before a queued insert ran: append
            }
        });
    }

    /// Removes a run of the given length starting at an index; raises if the range is out of bounds.
    void deleteFrom(int64_t start, int64_t length) {
        int64_t sz = static_cast<int64_t>(_buf.size());
        if (start < 0 || start > sz) {
            throw IndexOutOfBoundsException(start, sz);
        }
        if (length < 0 || length > sz - start) { // P2-14: overflow-safe (no start+length wrap)
            throw Exception("MutableString.deleteFrom: length " + ::std::to_string(length) + " exceeds available characters from index " + ::std::to_string(start) + " (length=" + ::std::to_string(sz) + ")");
        }
        marshal([start, length](MutableString* m) {
            if (static_cast<size_t>(start) <= m->_buf.size()) {
                m->_buf.erase(static_cast<size_t>(start), static_cast<size_t>(length));
            }
        });
    }

    /// Empties the buffer.
    void clear() { marshal([](MutableString* m){ m->_buf.clear(); }); }

    /// The buffer's current contents as a string.
    ::std::string toString() const { return _buf; }
    /// The number of characters in the buffer.
    YEET_API int64_t get_length() const { return static_cast<int64_t>(_buf.size()); }
    /// True when the buffer is empty.
    YEET_API bool get_isEmpty() const { return _buf.empty(); }

private:
    // Run a void mutation on the home lane and wait for it (D18): inline when this object is
    // unhomed (created on the pool and not yet received by a lane — nobody else can hold it), when
    // the home lane has no thread yet, or when the caller is on the home lane; otherwise queued to
    // the home lane, holding `this` weakly, and waited for.
    template <class Fn>
    void marshal(Fn&& fn) {
        ::Yeet::Core::rt::Lane* home = _yeet_home_lane;
        if (home == nullptr || !home->has_thread() || home->is_current()) { fn(this); return; }
        auto w = this->weak_from_this();
        ::Yeet::Core::rt::yeet_run_on_home(home, "marshal", "MutableString",
            [w, fn = ::std::forward<Fn>(fn)]() mutable {
                auto s = w.lock();
                if (!s) {
                    throw NullReferenceException("a queued send to a released MutableString");
                }
                fn(s.get());
            });
    }
};

}  // namespace Yeet::Core

// Restore the includer's YEET_* macros (see the push_macro block above): nothing leaks, and a module's
// own define-before-include definitions survive unchanged.
#pragma pop_macro("YEET_PROP")
#pragma pop_macro("YEET_API_AS")
#pragma pop_macro("YEET_API")

// ── Value — the one runtime representation (Project Onevalue, phase 1) ───────────
// yeet_core_value.h builds on what this header defines (the exceptions, yeet_to_string,
// the B5 checked arithmetic, YTObject), so it is included last, at global scope, and
// reopens Yeet::Core itself. Nothing emitted today changes yet: the yeet_or ladder,
// yeet_find_result and the std::any paths above stay until codegen switches slot by
// slot (handoff §7 phases 2–6); tests/cpp/test_value.cpp holds the two to the same answers.
#include "yeet_core_value.h"
