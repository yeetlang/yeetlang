// yeet_foundation_store.h — Yeet Standard Library: Yeet.Foundation.Store
// Yeet usage: import Yeet.Foundation.Store: Store;
//
// The Store — Homelane's shared-state lever.
//
// Every Yeet object lives on the lane that created it; a call from another lane is carried
// to it and waited for (tens of microseconds). That is the right default and the wrong
// shape for state many threads READ: a snapshot every agent decides on, a quota every lane
// takes from, a phase flag. The Store holds such state as VALUES under string keys and is a
// `service`: any thread calls it directly, the C++ locks, no hop, no round trip.
//
//   Store s = [Store init];              a private store; share it by capture (`with:<s>`)
//   Store g = [Store named:"game"];      process-wide: the same name → the same store
//   [g setString:"snapshot" to:snap];    main writes once …
//   String snap = [g string:"snapshot" or:""];   … every unit reads on its own thread
//   Int now = [g add:"ticks" by:1];      the atomic members: add:by:, tryTake:by:,
//                                        compareAndSet:from:to:, setIfAbsent:to:
//
// Values only: Int, Float, Bool, String, Bytes, DataTree (deep-copied in and out — a tree
// handed in is not shared with the Store, a tree read out is the caller's own, unhomed).
// A key holds whatever type was last set; reading it as another type is nil.
//
// `get:` then `set:` is NOT a transaction: between a read and the write that depends on it
// another thread may have written. That is what the atomic members are for — they do the
// read and the write under the Store's lock. (The Broker's cells — counter:initial: etc. —
// are the Store's ancestors and remain the Broker-local rendezvous; the Store is the
// general lever.)
//
// Locking: one std::mutex per Store. Every member — a read included — takes it for the few
// dozen nanoseconds of a map lookup and a copy; nothing escapes by reference. Not a
// shared_mutex: glibc's rwlock prefers readers, and a reader polling in a tight loop (the
// `until … sleepMs:1` idiom, when the sleep was a no-op — found both) starved four
// writers to a crawl. A plain mutex hands out turns; the read is still the "~20 ns" one.
//
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"             // NonNull, Bytes, Exception
#include "yeet_foundation_data.h"  // DataTree
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h and
// yeet_foundation_data.h #undef YEET_API at their ends, so defining ours earlier would let
// that #undef remove it. No-ops in a normal build; the generator compiles with
// -DYEET_GENERATING to turn each into a [[clang::annotate(...)]] it reads from the Clang AST.
// Return nullability (null-safety, Option A): this module's stub sets "derive_ptr_nullability";
// a NonNull<Store> return is non-optional, an optional<T> / bare shared_ptr return is `T?`.
#if defined(YEET_GENERATING)
  #define YEET_API          [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)  [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Foundation::Store {

class Store;
using StorePtr = ::std::shared_ptr<Store>;

/// Shared state as typed values under string keys, readable from any thread without a hop (Homelane D20). `get` then `set` is not a transaction: use the atomic members (`add:by:`, `tryTake:by:`, `compareAndSet:from:to:`, `setIfAbsent:to:`) for a read that decides a write.
/// @lane service
class Store {
public:
    Store() = default;
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // ── construction ──
    /// A new, private store. Share it by capturing it into a cross-lane body; as a `service` it crosses freely.
    YEET_API static ::Yeet::Core::NonNull<Store> init();
    /// The process-wide store called `name`: the first ask creates it, every later ask by that name returns the SAME store — the cross-lane rendezvous that needs no handle passed.
    YEET_API_AS("named:") static ::Yeet::Core::NonNull<Store> named(const ::std::string& name);

    // ── typed reads: nil when the key is absent or holds another type ──
    /// The Int under `key`, or nil when absent or not an Int.
    YEET_API_AS("int:") ::std::optional<int64_t> int_(const ::std::string& key) const;
    /// The Int under `key`, or `fallback` when absent or not an Int.
    YEET_API_AS("int:or:") int64_t int_or(const ::std::string& key, int64_t fallback) const;
    /// The Float under `key`, or nil when absent or not a Float.
    YEET_API_AS("float:") ::std::optional<double> float_(const ::std::string& key) const;
    /// The Float under `key`, or `fallback` when absent or not a Float.
    YEET_API_AS("float:or:") double float_or(const ::std::string& key, double fallback) const;
    /// The Bool under `key`, or nil when absent or not a Bool.
    YEET_API_AS("bool:") ::std::optional<bool> bool_(const ::std::string& key) const;
    /// The Bool under `key`, or `fallback` when absent or not a Bool.
    YEET_API_AS("bool:or:") bool bool_or(const ::std::string& key, bool fallback) const;
    /// The String under `key`, or nil when absent or not a String.
    YEET_API_AS("string:") ::std::optional<::std::string> string_(const ::std::string& key) const;
    /// The String under `key`, or `fallback` when absent or not a String.
    YEET_API_AS("string:or:") ::std::string string_or(const ::std::string& key, const ::std::string& fallback) const;
    /// The Bytes under `key` (a copy), or nil when absent or not Bytes.
    YEET_API_AS("bytes:") ::std::optional<::Yeet::Core::Bytes> bytes_(const ::std::string& key) const;
    /// A deep copy of the DataTree under `key` — the caller's own tree, unhomed — or nil when absent or not a tree.
    YEET_API_AS("tree:") ::Yeet::Foundation::Data::DataTreePtr tree_(const ::std::string& key) const;

    // ── typed writes: replace whatever the key held, of any type ──
    /// Store an Int under `key`.
    YEET_API_AS("setInt:to:") void setInt(const ::std::string& key, int64_t v);
    /// Store a Float under `key`.
    YEET_API_AS("setFloat:to:") void setFloat(const ::std::string& key, double v);
    /// Store a Bool under `key`.
    YEET_API_AS("setBool:to:") void setBool(const ::std::string& key, bool v);
    /// Store a String under `key`.
    YEET_API_AS("setString:to:") void setString(const ::std::string& key, const ::std::string& v);
    /// Store a copy of `v` under `key`.
    YEET_API_AS("setBytes:to:") void setBytes(const ::std::string& key, const ::Yeet::Core::Bytes& v);
    /// Store a deep copy of `tree` under `key`; the caller's tree is not shared with the Store.
    YEET_API_AS("setTree:to:") void setTree(const ::std::string& key, ::Yeet::Foundation::Data::DataTreePtr tree);

    // ── keys ──
    /// True when `key` holds a value of any type.
    YEET_API_AS("has:") bool has(const ::std::string& key) const;
    /// Remove `key`; true when it held a value.
    YEET_API_AS("remove:") bool remove(const ::std::string& key);
    /// Every key, in no particular order (a snapshot).
    YEET_API ::std::vector<::std::string> keys() const;
    /// The number of keys.
    YEET_API int64_t count() const;
    /// Remove every key.
    YEET_API void clear();

    // ── the atomic members: a read and the write that depends on it, under one lock ──
    /// Add `n` (negative to subtract) to the Int under `key` atomically and return the NEW value; an absent key starts at 0. Throws when the key holds another type, or when the result does not fit in an Int (nothing is changed).
    YEET_API_AS("add:by:") int64_t add(const ::std::string& key, int64_t n);
    /// The quota primitive: if the Int under `key` is at least `n`, subtract `n` and return true; otherwise leave it and return false — atomically, so of many threads racing for the last slots exactly the right number succeed. An absent key is 0. Throws when the key holds another type. Throws when `n` is negative (use add:by: to add).
    YEET_API_AS("tryTake:by:") bool tryTake(const ::std::string& key, int64_t n);
    /// If the Int under `key` equals `expected`, store `v` and return true; otherwise leave it and return false — atomically. An absent key matches nothing. Throws when the key holds another type.
    YEET_API_AS("compareAndSet:from:to:") bool compareAndSet(const ::std::string& key, int64_t expected, int64_t v);
    /// If the String under `key` equals `expected`, store `v` and return true; otherwise false — atomically. An absent key matches nothing. Throws when the key holds another type.
    YEET_API_AS("compareAndSetString:from:to:") bool compareAndSetString(const ::std::string& key, const ::std::string& expected, const ::std::string& v);
    /// Store the String `v` under `key` only if the key is absent; true when this call stored it — of many threads racing to claim a key, exactly one sees true.
    YEET_API_AS("setIfAbsent:to:") bool setIfAbsent(const ::std::string& key, const ::std::string& v);
    /// Store the Int `v` under `key` only if the key is absent; true when this call stored it.
    YEET_API_AS("setIntIfAbsent:to:") bool setIntIfAbsent(const ::std::string& key, int64_t v);

    // ── C++-side helpers (no Yeet surface) ──
    // The deep copy `setTree:to:` / `tree:` make: a fresh, unhomed tree with the same shape and leaves.
    static ::Yeet::Foundation::Data::DataTreePtr cloneTree(const ::Yeet::Foundation::Data::DataTreePtr& t);
    // Forget every named store (tests; a program never needs it).
    static void resetNamed();

private:
    enum class Kind { Int, Float, Bool, String, Bytes, Tree };
    struct Slot {
        Kind kind = Kind::Int;
        int64_t i = 0;
        double f = 0.0;
        bool b = false;
        ::std::string s;
        ::Yeet::Core::Bytes bytes;
        ::Yeet::Foundation::Data::DataTreePtr tree;
    };
    static const char* kindName(Kind k) noexcept;
    // The Int slot for `key` under an EXCLUSIVE lock, created at 0 when absent; throws on another kind.
    Slot& intSlotLocked(const ::std::string& key, const char* op);
    [[noreturn]] void wrongKind(const ::std::string& key, const char* op, Kind have, Kind want) const;

    mutable ::std::mutex _mu;
    ::std::unordered_map<::std::string, Slot> _slots;
};

}  // namespace Yeet::Foundation::Store

// The breadcrumb macros are module-local scaffolding; undefine them so the header leaves no
// unprefixed macro behind (native wad contract R3).
#undef YEET_API
#undef YEET_API_AS
