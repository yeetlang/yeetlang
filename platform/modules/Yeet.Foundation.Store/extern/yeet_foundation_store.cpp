// yeet_foundation_store.cpp — Yeet.Foundation.Store. See the header.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_store.h"

namespace Yeet::Foundation::Store {

using ::Yeet::Foundation::Data::DataTree;
using ::Yeet::Foundation::Data::DataTreePtr;

// ── the named registry ────────────────────────────────────────────────────────────────────
// Process-wide, under its own mutex; a store, once named, lives for the process (the handle
// a program keeps is a shared_ptr, so it also outlives a resetNamed()).
namespace {
    ::std::mutex& named_mutex() { static ::std::mutex m; return m; }
    ::std::unordered_map<::std::string, StorePtr>& named_map() {
        static ::std::unordered_map<::std::string, StorePtr> m; return m;
    }
}

::Yeet::Core::NonNull<Store> Store::init() {
    return ::std::make_shared<Store>();
}

::Yeet::Core::NonNull<Store> Store::named(const ::std::string& name) {
    ::std::lock_guard<::std::mutex> g(named_mutex());
    auto& m = named_map();
    auto it = m.find(name);
    if (it == m.end()) it = m.emplace(name, ::std::make_shared<Store>()).first;
    return it->second;
}

void Store::resetNamed() {
    ::std::lock_guard<::std::mutex> g(named_mutex());
    named_map().clear();
}

// ── kinds ─────────────────────────────────────────────────────────────────────────────────
const char* Store::kindName(Kind k) noexcept {
    switch (k) {
        case Kind::Int: return "Int";
        case Kind::Float: return "Float";
        case Kind::Bool: return "Bool";
        case Kind::String: return "String";
        case Kind::Bytes: return "Bytes";
        case Kind::Tree: return "DataTree";
    }
    return "?";
}

void Store::wrongKind(const ::std::string& key, const char* op, Kind have, Kind want) const {
    throw ::Yeet::Core::Exception(::std::string("Store ") + op + ": key \"" + key + "\" holds a "
                                  + kindName(have) + ", not " + (want == Kind::Int ? "an " : "a ")
                                  + kindName(want));
}

Store::Slot& Store::intSlotLocked(const ::std::string& key, const char* op) {
    auto it = _slots.find(key);
    if (it == _slots.end()) {
        Slot s; s.kind = Kind::Int; s.i = 0;
        it = _slots.emplace(key, ::std::move(s)).first;
    } else if (it->second.kind != Kind::Int) {
        wrongKind(key, op, it->second.kind, Kind::Int);
    }
    return it->second;
}

// ── typed reads (under the lock; the value is copied out under it) ────────────────────────
::std::optional<int64_t> Store::int_(const ::std::string& key) const {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end() || it->second.kind != Kind::Int) return ::std::nullopt;
    return it->second.i;
}
int64_t Store::int_or(const ::std::string& key, int64_t fallback) const {
    auto v = int_(key); return v ? *v : fallback;
}
::std::optional<double> Store::float_(const ::std::string& key) const {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end() || it->second.kind != Kind::Float) return ::std::nullopt;
    return it->second.f;
}
double Store::float_or(const ::std::string& key, double fallback) const {
    auto v = float_(key); return v ? *v : fallback;
}
::std::optional<bool> Store::bool_(const ::std::string& key) const {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end() || it->second.kind != Kind::Bool) return ::std::nullopt;
    return it->second.b;
}
bool Store::bool_or(const ::std::string& key, bool fallback) const {
    auto v = bool_(key); return v ? *v : fallback;
}
::std::optional<::std::string> Store::string_(const ::std::string& key) const {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end() || it->second.kind != Kind::String) return ::std::nullopt;
    return it->second.s;
}
::std::string Store::string_or(const ::std::string& key, const ::std::string& fallback) const {
    auto v = string_(key); return v ? *v : fallback;
}
::std::optional<::Yeet::Core::Bytes> Store::bytes_(const ::std::string& key) const {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end() || it->second.kind != Kind::Bytes) return ::std::nullopt;
    return it->second.bytes;
}
DataTreePtr Store::tree_(const ::std::string& key) const {
    // FIX: take a cheap shared_ptr snapshot under the lock, then deep-copy OUTSIDE it.
    // The stored tree is never mutated in place (setTree deep-copies in, tree_ deep-copies
    // out), so the snapshot is effectively immutable and safe to clone without the lock.
    DataTreePtr snapshot;
    {
        ::std::lock_guard<::std::mutex> g(_mu);
        auto it = _slots.find(key);
        if (it == _slots.end() || it->second.kind != Kind::Tree) return nullptr;
        snapshot = it->second.tree;        // ref-count bump only
    }
    return cloneTree(snapshot);            // large deep copy no longer serialized against other ops
}

// ── typed writes ──────────────────────────────────────────────────────────────────────────
void Store::setInt(const ::std::string& key, int64_t v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot s; s.kind = Kind::Int; s.i = v; _slots[key] = ::std::move(s);
}
void Store::setFloat(const ::std::string& key, double v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot s; s.kind = Kind::Float; s.f = v; _slots[key] = ::std::move(s);
}
void Store::setBool(const ::std::string& key, bool v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot s; s.kind = Kind::Bool; s.b = v; _slots[key] = ::std::move(s);
}
void Store::setString(const ::std::string& key, const ::std::string& v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot s; s.kind = Kind::String; s.s = v; _slots[key] = ::std::move(s);
}
void Store::setBytes(const ::std::string& key, const ::Yeet::Core::Bytes& v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot s; s.kind = Kind::Bytes; s.bytes = v; _slots[key] = ::std::move(s);
}
void Store::setTree(const ::std::string& key, DataTreePtr tree) {
    // a nil tree was stored as a key that exists (has: true) and
    // reads nil as every type. Yeet's own type check does not let nil through; C++ callers
    // are told.
    if (!tree) throw ::Yeet::Core::Exception("Store setTree:to:: the tree is nil (key \"" + key + "\")");
    DataTreePtr copy = cloneTree(tree);    // copy OUTSIDE the lock: a tree may be large
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot s; s.kind = Kind::Tree; s.tree = ::std::move(copy); _slots[key] = ::std::move(s);
}

// ── keys ──────────────────────────────────────────────────────────────────────────────────
bool Store::has(const ::std::string& key) const {
    ::std::lock_guard<::std::mutex> g(_mu);
    return _slots.find(key) != _slots.end();
}
bool Store::remove(const ::std::string& key) {
    ::std::lock_guard<::std::mutex> g(_mu);
    return _slots.erase(key) > 0;
}
::std::vector<::std::string> Store::keys() const {
    ::std::lock_guard<::std::mutex> g(_mu);
    ::std::vector<::std::string> out; out.reserve(_slots.size());
    for (auto& kv : _slots) out.push_back(kv.first);
    return out;
}
int64_t Store::count() const {
    ::std::lock_guard<::std::mutex> g(_mu);
    return static_cast<int64_t>(_slots.size());
}
void Store::clear() {
    ::std::lock_guard<::std::mutex> g(_mu);
    _slots.clear();
}

// ── the atomic members (one lock across the read and the write) ───────────────────────────
// Int arithmetic in Yeet is checked; add:by: was plain C++ addition
// and wrapped (Int.max add 1 answered Int.min). It raises and changes nothing — not even
// creating the key.
int64_t Store::add(const ::std::string& key, int64_t n) {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it != _slots.end() && it->second.kind != Kind::Int) wrongKind(key, "add:by:", it->second.kind, Kind::Int);
    const int64_t have = it == _slots.end() ? 0 : it->second.i;
    int64_t next;
    if (__builtin_add_overflow(have, n, &next))
        throw ::Yeet::Core::Exception("Store add:by:: the result does not fit in an Int (key \"" + key + "\": "
                                      + ::std::to_string(have) + " + " + ::std::to_string(n) + ")");
    intSlotLocked(key, "add:by:").i = next;
    return next;
}
// T-2: tryTake:by: takes; a negative amount put that much IN (tryTake:"q" by:-5 on 10
// answered true and left 15). It raises: add:by: is the way to add.
// (An absent key is created at 0 even when the take fails; test_store.cpp pins that.)
bool Store::tryTake(const ::std::string& key, int64_t n) {
    if (n < 0)
        throw ::Yeet::Core::Exception("Store tryTake:by:: the amount is negative (key \"" + key + "\": "
                                      + ::std::to_string(n) + "); use add:by: to add");
    ::std::lock_guard<::std::mutex> g(_mu);
    Slot& s = intSlotLocked(key, "tryTake:by:");
    if (s.i < n) return false;
    s.i -= n;                                         // i >= n >= 0: cannot overflow
    return true;
}
bool Store::compareAndSet(const ::std::string& key, int64_t expected, int64_t v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end()) return false;                       // absent matches nothing
    if (it->second.kind != Kind::Int) wrongKind(key, "compareAndSet:from:to:", it->second.kind, Kind::Int);
    if (it->second.i != expected) return false;
    it->second.i = v;
    return true;
}
bool Store::compareAndSetString(const ::std::string& key, const ::std::string& expected, const ::std::string& v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    auto it = _slots.find(key);
    if (it == _slots.end()) return false;
    if (it->second.kind != Kind::String) wrongKind(key, "compareAndSetString:from:to:", it->second.kind, Kind::String);
    if (it->second.s != expected) return false;
    it->second.s = v;
    return true;
}
bool Store::setIfAbsent(const ::std::string& key, const ::std::string& v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    if (_slots.find(key) != _slots.end()) return false;
    Slot s; s.kind = Kind::String; s.s = v; _slots.emplace(key, ::std::move(s));
    return true;
}
bool Store::setIntIfAbsent(const ::std::string& key, int64_t v) {
    ::std::lock_guard<::std::mutex> g(_mu);
    if (_slots.find(key) != _slots.end()) return false;
    Slot s; s.kind = Kind::Int; s.i = v; _slots.emplace(key, ::std::move(s));
    return true;
}

// ── DataTree deep copy ────────────────────────────────────────────────────────────────────
// A fresh node per node, unhomed (its _yeet_home_lane is null until a lane adopts it): the
// copy belongs to whoever receives it, never to the thread that made the original.
// this was a second, recursive copy of DataTree's own deep
// copy; it is that one now (a loop — depth bounded by memory, not the stack — that raises
// on a tree that contains itself).
DataTreePtr Store::cloneTree(const DataTreePtr& t) {
    if (!t) return nullptr;
    return t->yeet_deep_copy();
}

}  // namespace Yeet::Foundation::Store
