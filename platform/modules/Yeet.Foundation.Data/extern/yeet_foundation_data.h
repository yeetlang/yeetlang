// yeet_foundation_data.h — Yeet Standard Library: Yeet.Foundation.Data
// Yeet usage: import Yeet.Foundation.Data: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.Data. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include <set>
#include <unordered_set>         // the deep copy's path set
#include <cstdio>                // snprintf  (float formatting)
#include <charconv>              // ADV-§2: std::to_chars — locale-independent shortest-round-trip doubles
#include <cmath>                 // ADV-§2: std::isfinite
#include <cstdlib>               // strtod / stoll
#include <cctype>                // isdigit / isalnum
#include <cstdint>
#include <cstring>               // memcpy  (IEEE-754 float punning)

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare DataTreePtr (::std::shared_ptr<DataTree>) return is nullable (Yeet
// sees `DataTree?`); a ::Yeet::Core::NonNull<DataTree> return is non-optional
// (`DataTree`). No YEET_NULLABLE here any more: bare IS the nullable signal. The parsers
// and decoders (JSON/XML/CSV/TOML parse, MessagePack/CBOR decode, DataTree init) always
// build a tree or throw (NonNull); at:/attribute:/tryParse: (and the childKey: sugar)
// hand back nil for "missing" (bare).
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Foundation::Data {

// ---- Module: Data ----

// ADV-§5 (parser DoS): every text/binary decoder here recurses once per level
// of nesting. Untrusted input with pathological nesting (200k '[' in JSON, a
// chain of 1-element MessagePack arrays, …) would otherwise recurse until the
// native stack overflows — a SIGSEGV that `tryParse:` cannot catch. This cap is
// enforced by an RAII guard at every recursion entry; the counter unwinds
// correctly whether the frame returns normally or throws ParseException, so the
// first top-level parse after one that threw still starts from depth 0.
#ifndef YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH
#define YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH 1000
#endif

// ADV-§1 (parser DoS, volume): the depth cap above bounds *nesting*, but nothing
// bounded the number of siblings a single container may hold, so one object or
// array in an untrusted body could allocate an unbounded number of nodes (a
// 128 MiB body is tens of millions of elements). This caps the children a single
// node accrues *while a decoder is running* (parse_depth > 0); the programmatic
// construction API is deliberately unbounded. It is a volume/memory backstop and
// defence-in-depth — the CPU cost of hash-key collisions under one object is a
// separate concern addressed by seeding the key hash. Enforced at the one
// chokepoint every decoder funnels through (DataTree::_set_child).
#ifndef YEET_FOUNDATION_DATA_PARSE_MAX_CHILDREN
#define YEET_FOUNDATION_DATA_PARSE_MAX_CHILDREN 10000000
#endif
namespace detail {
    inline int& parse_depth() { static thread_local int d = 0; return d; }
    struct ParseDepthGuard {
        explicit ParseDepthGuard(const char* what) {
            if (++parse_depth() > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) {
                --parse_depth();   // ctor threw → our dtor will NOT run; undo by hand
                throw ::Yeet::Core::ParseException(
                    ::std::string(what) + ": nesting too deep (max "
                    + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) + ")");
            }
        }
        ~ParseDepthGuard() { --parse_depth(); }
        ParseDepthGuard(const ParseDepthGuard&) = delete;
        ParseDepthGuard& operator=(const ParseDepthGuard&) = delete;
    };
    // Bytes left to read from position i; 0 if i is already past the end (so the
    // underflow of an unsigned b.size()-i can never masquerade as "plenty left").
    inline ::std::size_t bytes_remaining(const ::std::vector<uint8_t>& b, ::std::size_t i) {
        return (i <= b.size()) ? (b.size() - i) : 0u;
    }
}

// ADV-§2 (float serialization): one locale-independent double->string for the
// whole module. snprintf("%g") — formerly used by both _fmt_num and dt_dbl_str —
// truncates to 6 significant digits (lossy: 0.123456789012345 -> "0.123457"),
// honours LC_NUMERIC (so a comma-decimal locale emits "3,14", which is invalid
// JSON), and renders non-finite values as the bare tokens "inf"/"nan" (also
// invalid JSON, poisoning the whole document). std::to_chars is locale-
// independent and shortest-round-trip (it matches Core's yeet_dtoa). Non-finite
// collapses to "null", the only JSON-representable choice. `whole_keeps_dot`
// selects the whole-number form: "5.0" for a binary float leaf (keeps it a
// float), "5" for the JSON-number convention (setFloat/appendFloat/stringify).
inline ::std::string num_to_str(double d, bool whole_keeps_dot) {
    if (!::std::isfinite(d)) return "null";
    // Whole value in the exactly-representable integer range: render as an
    // integer. The range guard also avoids the UB of casting an out-of-range
    // double to int64_t (the former %g path had no such guard).
    if (d >= -9e15 && d <= 9e15
            && d == static_cast<double>(static_cast<int64_t>(d))) {
        ::std::string s = ::std::to_string(static_cast<int64_t>(d));
        if (whole_keeps_dot) s += ".0";
        return s;
    }
    char buf[32];
    auto res = ::std::to_chars(buf, buf + sizeof(buf), d);
    return ::std::string(buf, res.ptr);
}

// Serializable — the marker a class conforms to (`<Serializable>`) to get the
// toJSON and fromJSON: that codegen writes over its fields. Empty and never used
// polymorphically, so it costs nothing per instance (empty base). Data declares
// it; codegen emitted it into each program before imports step 3-6.
struct Serializable {};

class DataTree;
using DataTreePtr = ::std::shared_ptr<DataTree>;

/// @lane data
/// @copyable yeet_deep_copy
class DataTree : public ::std::enable_shared_from_this<DataTree>, public ::Yeet::Core::rt::Homed {
public:
enum class NodeType { Leaf, Branch, Null };
NodeType _type = NodeType::Null;
// A leaf carries its JSON kind so stringify emits the right type instead of
// guessing from the text. String leaves are always quoted, so "1"/"true"/"null"
// round-trip as strings rather than being reinterpreted as number/bool/null.
enum class LeafKind { String, Number, Bool };
LeafKind _leaf_kind = LeafKind::String;   // meaningful only when _type == Leaf
::std::string _leaf_value;
::std::vector<::std::pair<::std::string, DataTreePtr>> _children;
// ADV-§1: key -> {value, index into _children}. Carrying the index makes the
// duplicate-key update in _set_child O(1) rather than a linear scan of _children
// (which made a JSON object repeating many distinct keys O(n^2), independent of
// hashing). The hash is per-process seeded (YeetSeededHash) so untrusted object
// keys cannot be chosen to collide. _children stays the insertion-ordered source
// of all iteration and output.
struct ChildSlot { DataTreePtr ptr; ::std::size_t idx; };
::std::unordered_map<::std::string, ChildSlot, ::Yeet::Core::YeetSeededHash<::std::string>> _child_map;
// (Homelane D19) a tree changes home as a graph: when the root is adopted by a lane
// (rt::yeet_adopt_data, the receiving side of a cross-lane call), every unhomed node under it
// goes with it. A node already homed elsewhere is left alone (one owner, created-on).
// the walk is a loop, not a recursion — one stack frame per level
// of nesting ran out of stack on a deep tree (a few hundred thousand levels; fewer in a
// debug build). A node already homed is not entered, so a tree that contains itself ends.
void yeet_adopt_children(::Yeet::Core::rt::Lane* home) noexcept {
    ::std::vector<DataTree*> todo;
    try {
        todo.push_back(this);
        while (!todo.empty()) {
            DataTree* n = todo.back(); todo.pop_back();
            for (auto& kv : n->_children) {
                auto& c = kv.second;
                if (c && c->_yeet_home_lane == nullptr) { c->_yeet_home_lane = home; todo.push_back(c.get()); }
            }
        }
    } catch (...) { /* no memory for the worklist: the nodes not reached stay unhomed (adoptable later) */ }
}

// teardown is a loop too. Without this, releasing the root released
// its child inside its own destructor, and so on down: a tree nested deeper than the stack
// allows (200,000 levels did; 20,000 did not) ended the process when it was dropped — and one
// [tree set:path to:v] with a long dotted path builds exactly that. Each node this tree is
// the last owner of gives up its children to the worklist before it is destroyed, so no
// destructor ever finds children to recurse into. Nodes someone else still holds are left
// whole.
~DataTree() {
    if (_children.empty()) return;
    ::std::vector<DataTreePtr> todo;
    auto take = [&todo](DataTree& n) {
        n._child_map.clear();                       // the map holds a second reference to each child
        for (auto& kv : n._children) if (kv.second) todo.push_back(::std::move(kv.second));
        n._children.clear();
    };
    try {
        take(*this);
        while (!todo.empty()) {
            DataTreePtr n = ::std::move(todo.back()); todo.pop_back();
            if (n.use_count() == 1 && !n->_children.empty()) take(*n);
        }
    } catch (...) { /* no memory for the worklist: what is left is released the recursive way */ }
}
DataTree(const DataTree&) = default;
DataTree& operator=(const DataTree&) = default;
// (Homelane D21 — the `copy` capture) A deep, independent clone of this subtree: every node is new
// and UNHOMED, so the clone is adopted by whatever lane receives it and shares nothing with the
// original (children are cloned, not their shared_ptrs copied — the default copy would be shallow).
// Named by `/// @copyable` below; the `copy` capture lowers to a call here.
//
// a loop with its own worklist instead of one stack frame per
// level, so depth is bounded by memory, not by the stack; and a tree that contains itself
// (reachable with [t appendChild:t]) raises instead of recursing until the process dies.
// The Store's setTree:to: / tree: copy through here as well.
DataTreePtr yeet_deep_copy() const {
    auto shallow = [](const DataTree& src) {
        auto n = ::std::make_shared<DataTree>();
        n->_type = src._type;
        n->_leaf_kind = src._leaf_kind;
        n->_leaf_value = src._leaf_value;
        n->_is_array_hint = src._is_array_hint;
        n->_attributes = src._attributes;
        n->_children.reserve(src._children.size());
        return n;
    };
    struct Frame { const DataTree* src; DataTree* dst; ::std::size_t next; };
    DataTreePtr root = shallow(*this);
    ::std::vector<Frame> stack;
    ::std::unordered_set<const DataTree*> on_path;      // the nodes between the root and here
    stack.push_back(Frame{this, root.get(), 0});
    on_path.insert(this);
    while (!stack.empty()) {
        Frame& f = stack.back();
        if (f.next == f.src->_children.size()) { on_path.erase(f.src); stack.pop_back(); continue; }
        const auto& kv = f.src->_children[f.next++];
        const DataTree* csrc = kv.second.get();
        DataTree* dst = f.dst;                           // `f` dies at the push_back below
        DataTreePtr c;
        if (csrc) {
            if (!on_path.insert(csrc).second)
                throw ::Yeet::Core::Exception("DataTree: cannot copy a tree that contains itself (key \"" + kv.first + "\" leads back to a node above it)");
            c = shallow(*csrc);
        }
        dst->_children.emplace_back(kv.first, c);
        if (c) {
            dst->_child_map[kv.first] = ChildSlot{c, dst->_children.size() - 1};
            stack.push_back(Frame{csrc, c.get(), 0});
        }
    }
    return root;
}
// Set on a Branch that came from an array ('[...]' in JSON/TOML, or built with
// append*). An empty Branch carries no keys to tell an array from an object,
// so stringify uses this to write an empty array as [] rather than {}.
bool _is_array_hint = false;
// XML attributes (only populated by XML parser)
::std::unordered_map<::std::string, ::std::string, ::Yeet::Core::YeetSeededHash<::std::string>> _attributes;   // seeded

DataTree() : _type(NodeType::Null) {}
DataTree(const ::std::string& val) : _type(NodeType::Leaf), _leaf_value(val) {}

    /// A new, empty branch node.
    YEET_API
    static ::Yeet::Core::NonNull<DataTree> init();

void _ensure_branch() {
    if (_type == NodeType::Null) _type = NodeType::Branch;
}

    /// The direct child for a key, or nil when absent or this node is not a branch.
    DataTreePtr _get_child(const ::std::string& key) const;

    /// Sets or replaces the direct child for a key.
    void _set_child(const ::std::string& key, DataTreePtr child);

    /// Removes the direct child for a key.
    void _remove_child(const ::std::string& key);

    static ::std::vector<::std::string> _split_path(const ::std::string& path);

    /// The node at a dotted path, or nil when any segment is missing.
    YEET_API
    DataTreePtr at(const ::std::string& path) const;

    /// This leaf's text value, or nil when the node is not a leaf.
    YEET_API
    ::std::optional<::std::string> stringValue() const;

    /// This leaf parsed as an integer, or nil when the node is not a leaf or not a valid integer.
    YEET_API
    ::std::optional<int64_t> intValue() const;

    /// This leaf parsed as a floating-point number, or nil when the node is not a leaf or not valid.
    YEET_API
    ::std::optional<double> floatValue() const;

    /// This leaf as a boolean ("true"/"false"), or nil otherwise.
    YEET_API
    ::std::optional<bool> boolValue() const;

/// True when a node exists at the dotted path.
YEET_API
bool has(const ::std::string& path) const {
    return at(path) != nullptr;
}

    /// Sets a string leaf at a dotted path, creating intermediate branches as needed. A direct key equal to the whole path wins, as for at:. Raises when a segment of the path is already a value.
    YEET_API_AS("set:to:")
    void set_to(const ::std::string& path, const ::std::string& value);

    // ── Typed JSON construction ──────────────────────────────────────────────
    // Build correctly-typed JSON directly — no string-concatenation bandaid. Each
    // setter writes a leaf of a specific JSON kind at `path` (dotted paths auto-
    // vivify intermediate objects, exactly like set_to). set_to itself writes a
    // String leaf, so [d set:"k" to:"1"] is the string "1", not the number 1.
    /// Sets a string-typed leaf at a dotted path.
    YEET_API_AS("setString:to:")
    void setString(const ::std::string& path, const ::std::string& v) { _set_typed_leaf(path, v, LeafKind::String); }
    /// Sets an integer-typed leaf at a dotted path.
    YEET_API_AS("setInt:to:")
    void setInt(const ::std::string& path, int64_t v)  { _set_typed_leaf(path, ::std::to_string(v), LeafKind::Number); }
    /// Sets a number-typed leaf at a dotted path.
    YEET_API_AS("setFloat:to:")
    void setFloat(const ::std::string& path, double v) { _set_typed_leaf(path, _fmt_num(v), LeafKind::Number); }
    /// Sets a boolean-typed leaf at a dotted path.
    YEET_API_AS("setBool:to:")
    void setBool(const ::std::string& path, bool v)    { _set_typed_leaf(path, v ? "true" : "false", LeafKind::Bool); }
    /// Sets a null leaf at a dotted path.
    YEET_API
    void setNull(const ::std::string& path) {
        auto n = ::std::make_shared<DataTree>(); n->_type = NodeType::Null;
        ::std::string key; DataTree* parent = _parent_for(path, key, true);
        parent->_set_child(key, n);
    }

    // Append a typed element to an array node (sequential integer keys, so it
    // stringifies as a JSON array).
    /// Appends a child node to this list (an empty node becomes a list). Raises when this node is a value or a map with keys.
    YEET_API
    void appendChild(DataTreePtr child);
    /// Appends a string element to this array node.
    YEET_API
    void appendString(const ::std::string& v) { appendChild(_leaf(v, LeafKind::String)); }
    /// Appends an integer element to this array node.
    YEET_API
    void appendInt(int64_t v)  { appendChild(_leaf(::std::to_string(v), LeafKind::Number)); }
    /// Appends a number element to this array node.
    YEET_API
    void appendFloat(double v) { appendChild(_leaf(_fmt_num(v), LeafKind::Number)); }
    /// Appends a boolean element to this array node.
    YEET_API
    void appendBool(bool v)    { appendChild(_leaf(v ? "true" : "false", LeafKind::Bool)); }
    /// Appends a null element to this array node.
    YEET_API
    void appendNull() { auto n = ::std::make_shared<DataTree>(); n->_type = NodeType::Null; appendChild(n); }

private:
    // ADV-§2: JSON-number convention — whole floats render without a decimal
    // ("5"), fractional as shortest-round-trip, non-finite as null. Locale-safe.
    static ::std::string _fmt_num(double d) { return num_to_str(d, /*whole_keeps_dot=*/false); }
    static DataTreePtr _leaf(const ::std::string& v, LeafKind k) {
        auto n = ::std::make_shared<DataTree>(v); n->_leaf_kind = k; return n;
    }
    // Where a path's value goes: see the .cpp (third pass, P-1/P-4/P-5).
    DataTree* _parent_for(const ::std::string& path, ::std::string& lastKey, bool create);
    void _set_typed_leaf(const ::std::string& path, const ::std::string& v, LeafKind k) {
        ::std::string key; DataTree* parent = _parent_for(path, key, true);
        parent->_set_child(key, _leaf(v, k));
    }
public:

    /// Removes the node at a dotted path (nothing happens when it is absent). Removing an item from a list renumbers the items after it.
    YEET_API
    void remove(const ::std::string& path);

    /// The number of children of the node at a path (0 when it is missing or not a branch).
    YEET_API
    int64_t countAt(const ::std::string& path) const;

    /// The child keys of the node at a path.
    YEET_API
    ::std::vector<::std::string> keysAt(const ::std::string& path) const;

    /// The child nodes of the node at a path.
    YEET_API
    ::std::vector<DataTreePtr> childrenAt(const ::std::string& path) const;

    /// This node's child nodes.
    YEET_API
    ::std::vector<DataTreePtr> children() const;

    /// This node's child keys.
    YEET_API
    ::std::vector<::std::string> keys() const;

    /// The number of children of this node (0 when it is not a branch).
    YEET_API
    int64_t count() const;

    /// The value of an XML attribute as a leaf node, or nil when absent.
    YEET_API
    DataTreePtr attribute(const ::std::string& name) const;

/// True when this node is a leaf value.
YEET_API
bool get_isLeaf() const { return _type == NodeType::Leaf; }
/// True when this node is a branch (object or array).
YEET_API
bool get_isBranch() const { return _type == NodeType::Branch; }
/// True when this node is null.
YEET_API
bool get_isNull() const { return _type == NodeType::Null; }

    /// A short debug description of this node.
    YEET_API
    ::std::string describe() const;

friend ::std::ostream& operator<<(::std::ostream& os, const DataTree& dt) {
    os << dt.describe();
    return os;
}
friend ::std::ostream& operator<<(::std::ostream& os, const DataTreePtr& dt) {
    if (!dt) { os << "DataTree(null)"; return os; }
    os << dt->describe();
    return os;
}

// iterative, with an explicit worklist — the same shape
// the destructor / yeet_deep_copy / yeet_adopt_children use (T-5). The recursive form ran
// one native stack frame per level of nesting and overflowed the stack (an uncatchable
// SIGSEGV) on a deeply nested tree — e.g. one built by [tree set:path to:v] with a long
// dotted path, a depth the parsers' nesting cap does not bound. Pre-order visiting and the
// ancestors vector handed to the closure are unchanged: a node is pushed onto `ancestors`
// when it is entered as a descendable branch and popped once its children are done.
template<typename Fn>
void _traverse_impl(
    DataTreePtr self_ptr,
    ::std::vector<DataTreePtr> ancestors,
    Fn& fn) {
    struct Frame { DataTree* node; DataTreePtr node_ptr; ::std::size_t next; bool entered; };
    ::std::vector<Frame> stack;
    stack.push_back(Frame{this, ::std::move(self_ptr), 0, false});
    while (!stack.empty()) {
        Frame& f = stack.back();
        if (!f.entered) {
            f.entered = true;
            bool descend = fn(f.node_ptr, ancestors);
            if (!descend || f.node->_type != NodeType::Branch) { stack.pop_back(); continue; }
            ancestors.push_back(f.node_ptr);                 // an ancestor of its children
        }
        if (f.next < f.node->_children.size()) {
            DataTreePtr child = f.node->_children[f.next].second;   // copy: push may grow `stack`
            ++f.next;                                               // advance before `f` is invalidated
            stack.push_back(Frame{child.get(), ::std::move(child), 0, false});
            continue;
        }
        ancestors.pop_back();                                // children done: no longer an ancestor
        stack.pop_back();
    }
}

/// Visits this node and its descendants, calling the closure with each node and its ancestors; the closure returns whether to descend into that node's children.
template<typename Fn>
void traverse(Fn fn) {
    _traverse_impl(shared_from_this(), {}, fn);
}
};

// ADV-§5: forward-declared here (defined further below) so the JSON string parser
// can decode \uXXXX escapes to UTF-8.
inline ::std::string dt_utf8(uint32_t cp);
inline bool dt_valid_utf8(const ::std::string& s);   // defined with the shared helpers below

// D-2: allocation-free check that `key` is the decimal form of `n`
// (replaces `key != std::to_string(i)`, which allocated per child).
inline bool dt_key_is_index(const ::std::string& key, size_t n) {
    char buf[24]; int len = 0;
    if (n == 0) buf[len++] = '0';
    else { char tmp[24]; int t = 0; size_t v = n; while (v) { tmp[t++] = char('0' + v % 10); v /= 10; } while (t) buf[len++] = tmp[--t]; }
    return key.size() == static_cast<size_t>(len) && ::std::memcmp(key.data(), buf, static_cast<size_t>(len)) == 0;
}

// ---- JSON parser ----

class JSON {
public:
/// Parses a JSON string into a tree; raises ParseException on malformed input or trailing content.
YEET_API
static ::Yeet::Core::NonNull<DataTree> parse(const ::std::string& input) {
    size_t pos = 0;
    skip_ws(input, pos);
    if (pos >= input.size()) throw ::Yeet::Core::ParseException("Empty JSON input");
    auto result = parse_value(input, pos);
    skip_ws(input, pos);
    if (pos < input.size()) throw ::Yeet::Core::ParseException("Unexpected trailing content at position " + ::std::to_string(pos));
    return result;
}

// Non-throwing variant: returns null (nullptr) on any parse failure instead of
// throwing. Used to guard parsing of untrusted model output.
/// Parses a JSON string into a tree, or nil on any parse error (for untrusted input).
YEET_API
static DataTreePtr tryParse(const ::std::string& input) {
    try { return parse(input); }
    catch (...) { return nullptr; }
}

/// Serializes a tree to JSON text; a negative indent is compact, 0 or more pretty-prints with that indent width.
YEET_API
static ::std::string stringify(const DataTreePtr& node, int64_t indent = -1) {
    if (!node) return "null";
    ::std::string out;
    out.reserve(256);
    stringify_into(out, node, indent, 0);   // D-3: one accumulator, no per-subtree strings
    return out;
}

private:

static void skip_ws(const ::std::string& s, size_t& pos) {
    while (pos < s.size() && (s[pos]==' '||s[pos]=='\t'||s[pos]=='\n'||s[pos]=='\r')) pos++;
}

static DataTreePtr parse_value(const ::std::string& s, size_t& pos) {
    detail::ParseDepthGuard _dg("JSON");
    skip_ws(s, pos);
    if (pos >= s.size()) throw ::Yeet::Core::ParseException("Unexpected end of input");
    char c = s[pos];
    if (c == '{') return parse_object(s, pos);
    if (c == '[') return parse_array(s, pos);
    if (c == '\"') return parse_string_node(s, pos);
    if (c == 't' || c == 'f') return parse_bool(s, pos);
    if (c == 'n') return parse_null(s, pos);
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number(s, pos);
    throw ::Yeet::Core::ParseException(::std::string("Unexpected character: ") + c + " at position " + ::std::to_string(pos));
}

static DataTreePtr parse_object(const ::std::string& s, size_t& pos) {
    auto node = ::std::make_shared<DataTree>();
    node->_type = DataTree::NodeType::Branch;
    pos++; // skip {
    skip_ws(s, pos);
    if (pos < s.size() && s[pos] == '}') { pos++; return node; }
    while (true) {
        skip_ws(s, pos);
        if (pos >= s.size() || s[pos] != '\"') throw ::Yeet::Core::ParseException("Expected string key at position " + ::std::to_string(pos));
        auto key = parse_string_val(s, pos);
        skip_ws(s, pos);
        if (pos >= s.size() || s[pos] != ':') throw ::Yeet::Core::ParseException("Expected ':' at position " + ::std::to_string(pos));
        pos++;
        auto val = parse_value(s, pos);
        node->_set_child(key, val);
        skip_ws(s, pos);
        if (pos < s.size() && s[pos] == '}') { pos++; return node; }
        if (pos >= s.size() || s[pos] != ',') throw ::Yeet::Core::ParseException("Expected ',' or '}' at position " + ::std::to_string(pos));
        pos++;
    }
}

static DataTreePtr parse_array(const ::std::string& s, size_t& pos) {
    auto node = ::std::make_shared<DataTree>();
    node->_type = DataTree::NodeType::Branch;
    node->_is_array_hint = true;
    pos++; // skip [
    skip_ws(s, pos);
    if (pos < s.size() && s[pos] == ']') { pos++; return node; }
    int64_t idx = 0;
    while (true) {
        auto val = parse_value(s, pos);
        node->_set_child(::std::to_string(idx++), val);
        skip_ws(s, pos);
        if (pos < s.size() && s[pos] == ']') { pos++; return node; }
        if (pos >= s.size() || s[pos] != ',') throw ::Yeet::Core::ParseException("Expected ',' or ']' at position " + ::std::to_string(pos));
        pos++;
    }
}

// a string is read as RFC 8259 defines one. It used to accept
// what the format forbids and, worse, mis-read some of it: "\u12" lost its escape and
// kept "12"; "\uZZZZ" became a NUL character; an unknown escape "\q" became "q"; a lone
// surrogate became three bytes that are not UTF-8; raw control characters and invalid
// UTF-8 went straight through — and stringify then wrote text no JSON parser accepts.
static uint32_t parse_hex4(const ::std::string& s, size_t& pos) {
    if (pos + 4 > s.size()) throw ::Yeet::Core::ParseException("Truncated \\u escape at position " + ::std::to_string(pos));
    uint32_t v = 0;
    for (int k = 0; k < 4; ++k) {
        char h = s[pos + k]; v <<= 4;
        if (h >= '0' && h <= '9') v |= (uint32_t)(h - '0');
        else if (h >= 'a' && h <= 'f') v |= (uint32_t)(h - 'a' + 10);
        else if (h >= 'A' && h <= 'F') v |= (uint32_t)(h - 'A' + 10);
        else throw ::Yeet::Core::ParseException("Invalid \\u escape at position " + ::std::to_string(pos));
    }
    pos += 4;
    return v;
}
static ::std::string parse_string_val(const ::std::string& s, size_t& pos) {
    if (pos >= s.size() || s[pos] != '\"') throw ::Yeet::Core::ParseException("Expected '\"'");
    size_t start = pos;
    pos++;
    ::std::string result;
    while (pos < s.size()) {
        // D-4: bulk-append the run of ordinary characters (common case: no escapes)
        size_t run = pos;
        while (run < s.size()) {
            unsigned char uc = static_cast<unsigned char>(s[run]);
            if (uc == '\"' || uc == '\\' || uc < 0x20) break;
            ++run;
        }
        if (run > pos) { result.append(s.data() + pos, run - pos); pos = run; continue; }
        char c = s[pos++];
        if (c == '\"') {
            if (!dt_valid_utf8(result)) throw ::Yeet::Core::ParseException("String at position " + ::std::to_string(start) + " is not valid UTF-8");
            return result;
        }
        if (static_cast<unsigned char>(c) < 0x20)
            throw ::Yeet::Core::ParseException("Unescaped control character in a string at position " + ::std::to_string(pos - 1));
        if (c == '\\') {
            if (pos >= s.size()) break;
            char e = s[pos++];
            switch (e) {
                case '\"': result += '\"'; break;
                case '\\': result += '\\'; break;
                case '/': result += '/'; break;
                case 'b': result += '\b'; break;
                case 'f': result += '\f'; break;
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case 'u': {
                    uint32_t cp = parse_hex4(s, pos);
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        // a high surrogate must be followed by \uDC00–\uDFFF
                        if (pos + 2 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u')
                            throw ::Yeet::Core::ParseException("Unpaired surrogate in a \\u escape at position " + ::std::to_string(pos));
                        pos += 2;
                        uint32_t lo = parse_hex4(s, pos);
                        if (lo < 0xDC00 || lo > 0xDFFF)
                            throw ::Yeet::Core::ParseException("Unpaired surrogate in a \\u escape at position " + ::std::to_string(pos));
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        throw ::Yeet::Core::ParseException("Unpaired surrogate in a \\u escape at position " + ::std::to_string(pos));
                    }
                    result += dt_utf8(cp);
                    break;
                }
                default:
                    throw ::Yeet::Core::ParseException(::std::string("Invalid escape '\\") + e + "' at position " + ::std::to_string(pos - 2));
            }
        } else { result += c; }
    }
    throw ::Yeet::Core::ParseException("Unterminated string");
}

static DataTreePtr parse_string_node(const ::std::string& s, size_t& pos) {
    return ::std::make_shared<DataTree>(parse_string_val(s, pos));
}

// number = [ "-" ] int [ frac ] [ exp ]   (RFC 8259 §6). : "1e",
// "1.", "-.5" and "0123" were accepted and kept as written, so stringify emitted them
// again — text that is not JSON.
static DataTreePtr parse_number(const ::std::string& s, size_t& pos) {
    size_t start = pos;
    auto digit = [&](size_t p) { return p < s.size() && s[p] >= '0' && s[p] <= '9'; };
    auto bad = [&](const char* why) { return ::Yeet::Core::ParseException(::std::string("Invalid number at position ") + ::std::to_string(start) + " (" + why + ")"); };
    if (s[pos] == '-') pos++;
    if (!digit(pos)) throw bad("no digits");
    if (s[pos] == '0') { pos++; if (digit(pos)) throw bad("leading zero"); }
    else while (digit(pos)) pos++;
    if (pos < s.size() && s[pos] == '.') { pos++; if (!digit(pos)) throw bad("no digits after the decimal point"); while (digit(pos)) pos++; }
    if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
        pos++; if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) pos++;
        if (!digit(pos)) throw bad("no digits in the exponent");
        while (digit(pos)) pos++;
    }
    auto num = ::std::make_shared<DataTree>(s.substr(start, pos - start));
    num->_leaf_kind = DataTree::LeafKind::Number;
    return num;
}

static DataTreePtr parse_bool(const ::std::string& s, size_t& pos) {
    if (s.substr(pos, 4) == "true") { pos += 4; auto b = ::std::make_shared<DataTree>("true"); b->_leaf_kind = DataTree::LeafKind::Bool; return b; }
    if (s.substr(pos, 5) == "false") { pos += 5; auto b = ::std::make_shared<DataTree>("false"); b->_leaf_kind = DataTree::LeafKind::Bool; return b; }
    throw ::Yeet::Core::ParseException("Invalid boolean at position " + ::std::to_string(pos));
}

static DataTreePtr parse_null(const ::std::string& s, size_t& pos) {
    if (s.substr(pos, 4) == "null") { pos += 4; auto n = ::std::make_shared<DataTree>(); n->_type = DataTree::NodeType::Null; return n; }
    throw ::Yeet::Core::ParseException("Invalid null at position " + ::std::to_string(pos));
}

// D-3: append into `out` rather than returning per-node strings (no O(size*depth)
// copying, no per-subtree temporaries). D-2: allocation-free array detection.
static void stringify_into(::std::string& out, const DataTreePtr& node, int64_t indent, int64_t depth) {
    if (depth > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH)
        throw ::Yeet::Core::ParseException("JSON.stringify: nesting too deep (" + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) + ") — a cyclic DataTree?");
    if (!node || node->_type == DataTree::NodeType::Null) { out += "null"; return; }
    if (node->_type == DataTree::NodeType::Leaf) {
        if (node->_leaf_kind == DataTree::LeafKind::Number) { out += node->_leaf_value; return; }
        if (node->_leaf_kind == DataTree::LeafKind::Bool)   { out += node->_leaf_value; return; }
        out += '\"'; json_escape_into(out, node->_leaf_value); out += '\"'; return;
    }
    bool is_array = node->_is_array_hint;
    if (is_array) {
        for (size_t i = 0; i < node->_children.size(); i++)
            if (!dt_key_is_index(node->_children[i].first, i)) { is_array = false; break; }
    }
    // Mirror the original byte-for-byte (including its empty-container whitespace);
    // the win is appending into `out` instead of building a string per subtree.
    const bool pretty = indent >= 0;
    const char* nl = pretty ? "\n" : "";
    const size_t child_indent = pretty ? static_cast<size_t>((depth + 1) * indent) : 0;
    const size_t close_indent  = pretty ? static_cast<size_t>(depth * indent) : 0;
    if (is_array) {
        out += '['; out += nl;
        for (size_t i = 0; i < node->_children.size(); i++) {
            if (i > 0) { out += ','; out += nl; }
            out.append(child_indent, ' ');
            stringify_into(out, node->_children[i].second, indent, depth + 1);
        }
        out += nl; out.append(close_indent, ' '); out += ']';
    } else {
        out += '{'; out += nl;
        for (size_t i = 0; i < node->_children.size(); i++) {
            if (i > 0) { out += ','; out += nl; }
            out.append(child_indent, ' ');
            out += '\"'; json_escape_into(out, node->_children[i].first); out += '\"'; out += ':';
            if (pretty) out += ' ';
            stringify_into(out, node->_children[i].second, indent, depth + 1);
        }
        out += nl; out.append(close_indent, ' '); out += '}';
    }
}

static void json_escape_into(::std::string& result, const ::std::string& s) {
    for (char c : s) {
        switch (c) {
            case '\"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                // a raw control byte (U+0000–U+001F) is invalid in a
                // JSON string and, when logged, an ANSI/terminal escape — emit \u00XX.
                if (static_cast<unsigned char>(c) < 0x20) {
                    static const char* hex = "0123456789abcdef";
                    result += "\\u00";
                    result += hex[(static_cast<unsigned char>(c) >> 4) & 0xF];
                    result += hex[static_cast<unsigned char>(c) & 0xF];
                } else {
                    result += c;
                }
                break;
        }
    }
}
};

// ---- XML parser ----

class XML {
public:
/// Parses an XML document into a tree; raises ParseException when it is empty or not well-formed (one root element, every element closed by its own end tag, quoted attributes, defined entities). An element that repeats becomes a list.
YEET_API
static ::Yeet::Core::NonNull<DataTree> parse(const ::std::string& input) {
    // this parser took almost anything shaped like markup and
    // made a tree of it — an element never closed, a close tag for a different element,
    // two roots, text with no element at all — so a truncated or corrupted document read
    // as a smaller, different one. It now requires what makes XML well-formed: one root
    // element, every element closed by its own end tag, quoted and unrepeated attributes,
    // defined entities, terminated comments / CDATA / instructions, and UTF-8.
    if (!dt_valid_utf8(input)) throw ::Yeet::Core::ParseException("XML: the document is not valid UTF-8");
    size_t pos = 0;
    skip_ws(input, pos);
    // Skip XML declaration <?xml ... ?>
    if (pos + 5 <= input.size() && input.substr(pos, 5) == "<?xml") {
        while (pos + 1 < input.size() && !(input[pos] == '?' && input[pos+1] == '>')) pos++;
        if (pos + 1 < input.size()) pos += 2;
        else throw ::Yeet::Core::ParseException("XML: unterminated <?xml declaration");
        skip_ws(input, pos);
    }
    // Skip DOCTYPE
    if (pos + 9 <= input.size() && input.substr(pos, 9) == "<!DOCTYPE") {
        int depth = 0;
        while (pos < input.size()) {
            if (input[pos] == '[') depth++;
            else if (input[pos] == ']') depth--;
            else if (input[pos] == '>' && depth == 0) { pos++; break; }
            pos++;
        }
        skip_ws(input, pos);
    }
    if (pos >= input.size()) throw ::Yeet::Core::ParseException("Empty XML input");
    auto root = ::std::make_shared<DataTree>();
    root->_type = DataTree::NodeType::Branch;
    parse_children(input, pos, root);
    skip_ws(input, pos);
    if (pos < input.size())   // parse_children stops at an end tag: at the top level there is nothing for it to close
        throw ::Yeet::Core::ParseException("XML: an end tag with no element open, at position " + ::std::to_string(pos));
    if (root->_get_child("#text")) throw ::Yeet::Core::ParseException("XML: text outside the root element");
    if (root->_children.empty()) throw ::Yeet::Core::ParseException("XML: no root element");
    {
        auto only = root->_children.size() == 1 ? root->_children[0].second : nullptr;
        if (!only || (only->_is_array_hint && only->_children.size() > 1))
            throw ::Yeet::Core::ParseException("XML: more than one root element");
    }
    return root;
}

/// Serializes a tree to an XML document; the tree must have exactly one top-level key, which becomes the root element. A list is written as its element repeated. Raises ParseException for a key that is not an XML name or a list directly inside a list.
YEET_API
static ::std::string stringify(const DataTreePtr& node) {
    if (!node) return "";
    // Owner's decision : an XML document has exactly one outermost element, and
    // XML.parse: refuses anything else — so this refuses to write anything else. A tree
    // with two top-level keys ({"a":1,"b":2}) used to come out as <a>1</a><b>2</b>.
    {
        size_t roots = 0;
        if (node->_type == DataTree::NodeType::Branch) {
            for (auto& kv : node->_children) {
                auto& c = kv.second;
                bool list = c && c->_type == DataTree::NodeType::Branch && c->_is_array_hint;
                roots += list ? c->_children.size() : 1;
            }
        }
        if (roots != 1)
            throw ::Yeet::Core::ParseException(roots == 0
                ? "XML: nothing to write — an XML document needs one top-level element (a tree with one key)"
                : "XML: an XML document has one top-level element, and this tree has " + ::std::to_string(roots)
                  + "; put them under a single key");
    }
    ::std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    for (auto& kv : node->_children) {
        out += stringify_entry(kv.second, kv.first, 0);
    }
    return out;
}

private:

// an element or attribute name is emitted raw, so a key like
// `x><admin>true</admin><y` (or `""`, `1abc`, `a b`) injected elements or produced
// malformed XML. A name is valid XML only if it starts with a letter/_/: and contains
// only letters, digits, _ : - . (and, to keep non-ASCII keys, any byte >= 0x80 — the
// injection characters < > & " ' / space = are all ASCII). An invalid name throws rather
// than corrupting the document.
static bool is_valid_xml_name(const ::std::string& n) {
    if (n.empty()) return false;
    auto is_start = [](unsigned char c) { return ::std::isalpha(c) || c == '_' || c == ':' || c >= 0x80; };
    auto is_char  = [](unsigned char c) { return ::std::isalnum(c) || c == '_' || c == ':' || c == '-' || c == '.' || c >= 0x80; };
    if (!is_start(static_cast<unsigned char>(n[0]))) return false;
    for (char c : n) if (!is_char(static_cast<unsigned char>(c))) return false;
    return true;
}

static void skip_ws(const ::std::string& s, size_t& pos) {
    while (pos < s.size() && (s[pos]==' '||s[pos]=='\t'||s[pos]=='\n'||s[pos]=='\r')) pos++;
}

// The five predefined entities and numeric character references (&#65; &#x41;). Anything
// else — an entity this parser has no definition for (DTD entities are never expanded),
// a reference to something that is not a character, an '&' that starts nothing — is an
// error (D-5). Numeric references used to be left in the text undecoded.
static ::std::string decode_entities(const ::std::string& s) {
    ::std::string result;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] != '&') { result += s[i++]; continue; }
        size_t end = s.find(';', i);
        if (end == ::std::string::npos || end - i > 12)
            throw ::Yeet::Core::ParseException("XML: an '&' that does not start an entity (write &amp;)");
        ::std::string entity = s.substr(i + 1, end - i - 1);
        if (entity == "amp")       result += "&";
        else if (entity == "lt")   result += "<";
        else if (entity == "gt")   result += ">";
        else if (entity == "apos") result += "'";
        else if (entity == "quot") result += "\"";
        else if (entity.size() >= 2 && entity[0] == '#') {
            bool hex = (entity[1] == 'x');
            ::std::string digits = entity.substr(hex ? 2 : 1);
            uint32_t cp = 0; bool ok = !digits.empty() && digits.size() <= 8;
            for (char c : digits) {
                int v = (c >= '0' && c <= '9') ? c - '0' : (hex && c >= 'a' && c <= 'f') ? c - 'a' + 10 : (hex && c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                if (v < 0) { ok = false; break; }
                cp = cp * (hex ? 16u : 10u) + (uint32_t)v;
                if (cp > 0x10FFFF) { ok = false; break; }
            }
            // XML 1.0 Char: tab, LF, CR, and from U+0020 up, less the surrogates and U+FFFE/FFFF
            if (ok) ok = (cp == 0x9 || cp == 0xA || cp == 0xD || (cp >= 0x20 && cp <= 0xD7FF) || (cp >= 0xE000 && cp <= 0xFFFD) || cp >= 0x10000);
            if (!ok) throw ::Yeet::Core::ParseException("XML: the character reference &" + entity + "; names no XML character");
            result += dt_utf8(cp);
        }
        else throw ::Yeet::Core::ParseException("XML: undefined entity &" + entity + ";");
        i = end + 1;
    }
    return result;
}
// Text between tags: appended to the element's text, so the second run of text in
// mixed content no longer replaces the first.
static void add_text(const DataTreePtr& parent, const ::std::string& text) {
    if (parent->_type == DataTree::NodeType::Null) parent->_type = DataTree::NodeType::Branch;
    auto existing = parent->_child_map.find("#text");
    if (existing != parent->_child_map.end()) existing->second.ptr->_leaf_value += text;
    else parent->_set_child("#text", ::std::make_shared<DataTree>(text));
}
// An element name, as written in a start tag.
static void require_name(const ::std::string& name) {
    if (!is_valid_xml_name(name))
        throw ::Yeet::Core::ParseException("XML: '" + name.substr(0, 40) + "' is not a valid element name");
}
// An element's text is gathered in one buffer and entity-decoded at the end; text from a
// CDATA section is literal and must not be decoded. Its '&' travels as U+0001 (which
// cannot occur in XML text) and is put back after decoding.
static void cdata_buf_note(::std::string& buf, const ::std::string& cdata) {
    for (char c : cdata) buf += (c == '&') ? '\x01' : c;
}
static ::std::string decode_text(const ::std::string& buf) {
    ::std::string out = decode_entities(buf);
    for (char& c : out) if (c == '\x01') c = '&';
    return out;
}
// The end of a start tag: '>' (returns false) or '/>' (returns true).
static bool finish_start_tag(const ::std::string& s, size_t& pos, const ::std::string& name) {
    if (pos < s.size() && s[pos] == '/') {
        pos++;
        if (pos < s.size() && s[pos] == '>') { pos++; return true; }
        throw ::Yeet::Core::ParseException("XML: malformed tag <" + name + " …/ (expected '>')");
    }
    if (pos < s.size() && s[pos] == '>') { pos++; return false; }
    throw ::Yeet::Core::ParseException(pos >= s.size() ? "XML: the document ends inside the tag <" + name + ">"
                                                       : "XML: malformed tag <" + name + ">");
}
// The end tag that must follow an element's content: </name>.
static void expect_end_tag(const ::std::string& s, size_t& pos, const ::std::string& name) {
    if (!(pos + 1 < s.size() && s[pos] == '<' && s[pos + 1] == '/'))
        throw ::Yeet::Core::ParseException("XML: element <" + name + "> is never closed");
    pos += 2;
    ::std::string closing = parse_name(s, pos);
    skip_ws(s, pos);
    if (pos >= s.size() || s[pos] != '>') throw ::Yeet::Core::ParseException("XML: malformed end tag </" + closing + ">");
    pos++;
    if (closing != name)
        throw ::Yeet::Core::ParseException("XML: </" + closing + "> closes <" + name + ">");
}
// Skip to just past `terminator`; the document ending first is an error.
static void skip_past(const ::std::string& s, size_t& pos, const char* terminator, const char* what) {
    size_t at = s.find(terminator, pos);
    if (at == ::std::string::npos) throw ::Yeet::Core::ParseException(::std::string("XML: unterminated ") + what);
    pos = at + ::std::strlen(terminator);
}
static ::std::string encode_entities(const ::std::string& s) {
    ::std::string result;
    for (char c : s) {
        if      (c == '&')  result += "&amp;";
        else if (c == '<')  result += "&lt;";
        else if (c == '>')  result += "&gt;";
        else if (c == '"') result += "&quot;";
        else result += c;
    }
    return result;
}

static ::std::string parse_name(const ::std::string& s, size_t& pos) {
    size_t start = pos;
    while (pos < s.size() && s[pos] != '>' && s[pos] != '/' &&
           s[pos] != ' ' && s[pos] != '\t' && s[pos] != '\n' &&
           s[pos] != '\r' && s[pos] != '=' && s[pos] != '?') pos++;
    // Strip namespace prefix (e.g. soap:Envelope -> Envelope)
    ::std::string name = s.substr(start, pos - start);
    auto colon = name.find(':');
    if (colon != ::std::string::npos) name = name.substr(colon + 1);
    return name;
}

static void parse_attrs(const ::std::string& s, size_t& pos, DataTreePtr& node) {
    while (pos < s.size() && s[pos] != '>' && s[pos] != '/') {
        skip_ws(s, pos);
        if (pos >= s.size() || s[pos] == '>' || s[pos] == '/') break;
        ::std::string attr_name = parse_name(s, pos);
        if (!is_valid_xml_name(attr_name))
            throw ::Yeet::Core::ParseException("XML: '" + attr_name.substr(0, 40) + "' is not a valid attribute name");
        skip_ws(s, pos);
        // name="value" or name='value': the '=' and the quotes are required (D-5). An
        // attribute with neither, or an unquoted value, used to be dropped without a word.
        if (pos >= s.size() || s[pos] != '=') throw ::Yeet::Core::ParseException("XML: attribute '" + attr_name + "' has no value");
        pos++;
        skip_ws(s, pos);
        if (pos >= s.size() || (s[pos] != '"' && s[pos] != '\''))
            throw ::Yeet::Core::ParseException("XML: the value of attribute '" + attr_name + "' is not quoted");
        char quote = s[pos++];
        size_t val_start = pos;
        while (pos < s.size() && s[pos] != quote) {
            if (s[pos] == '<') throw ::Yeet::Core::ParseException("XML: '<' in the value of attribute '" + attr_name + "' (write &lt;)");
            pos++;
        }
        if (pos >= s.size()) throw ::Yeet::Core::ParseException("XML: the value of attribute '" + attr_name + "' is never closed");
        ::std::string attr_val = decode_entities(s.substr(val_start, pos - val_start));
        pos++; // closing quote
        if (node->_attributes.count(attr_name))
            throw ::Yeet::Core::ParseException("XML: attribute '" + attr_name + "' appears twice on one element");
        node->_attributes[attr_name] = attr_val;
    }
}
static void parse_children(const ::std::string& s, size_t& pos, DataTreePtr& parent) {
    detail::ParseDepthGuard _dg("XML");
    // Track counts for same-name siblings
    ::std::unordered_map<::std::string, int64_t, ::Yeet::Core::YeetSeededHash<::std::string>> sibling_count;   // seeded
    while (pos < s.size()) {
        skip_ws(s, pos);
        if (pos >= s.size()) break;
        // End tag — caller handles
        if (s[pos] == '<' && pos + 1 < s.size() && s[pos+1] == '/') break;
        // Comment <!-- ... -->
        if (pos + 3 < s.size() && s.substr(pos, 4) == "<!--") {
            pos += 4;
            skip_past(s, pos, "-->", "comment");
            continue;
        }
        // CDATA <![CDATA[ ... ]]>
        if (pos + 8 < s.size() && s.substr(pos, 9) == "<![CDATA[") {
            pos += 9;
            size_t cdata_start = pos;
            skip_past(s, pos, "]]>", "CDATA section");
            ::std::string cdata_text = s.substr(cdata_start, pos - 3 - cdata_start);
            if (!cdata_text.empty()) add_text(parent, cdata_text);
            continue;
        }
        // Processing instruction <? ... ?>  — skip
        if (pos + 1 < s.size() && s[pos] == '<' && s[pos+1] == '?') {
            skip_past(s, pos, "?>", "processing instruction");
            continue;
        }
        // Element start tag
        if (s[pos] == '<') {
            pos++; // skip <
            ::std::string elem_name = parse_name(s, pos);
            require_name(elem_name);
            auto child = ::std::make_shared<DataTree>();
            child->_type = DataTree::NodeType::Branch;
            skip_ws(s, pos);
            parse_attrs(s, pos, child);
            skip_ws(s, pos);
            if (!finish_start_tag(s, pos, elem_name)) {
                // Parse text content and child elements, then the element's own end tag
                parse_text_and_children(s, pos, child, elem_name);
                expect_end_tag(s, pos, elem_name);
            }
            // Register child — same-name sibling logic
            int64_t count = sibling_count[elem_name]++;
            if (count == 0) {
                // First occurrence — register under plain name
                parent->_set_child(elem_name, child);
            } else if (count == 1) {
                // Second occurrence — convert plain entry to a branch of numeric children
                auto first = parent->_child_map[elem_name].ptr;
                auto arr = ::std::make_shared<DataTree>();
                arr->_type = DataTree::NodeType::Branch;
                arr->_is_array_hint = true;   // repeated XML elements are an array
                arr->_set_child("0", first);
                arr->_set_child("1", child);
                // Replace the plain-name entry with the array branch (ADV-§1: go
                // through _remove_child so the slot-index map stays consistent).
                parent->_remove_child(elem_name);
                parent->_set_child(elem_name, arr);
            } else {
                // Third+ occurrence — append to existing array branch
                auto arr = parent->_child_map[elem_name].ptr;
                arr->_set_child(::std::to_string(count), child);
            }
        } else {
            // Text content between tags
            size_t text_start = pos;
            while (pos < s.size() && s[pos] != '<') pos++;
            ::std::string text = s.substr(text_start, pos - text_start);
            // Trim — discard whitespace-only text nodes
            ::std::string trimmed = text;
            trimmed.erase(0, trimmed.find_first_not_of(" \t\n\r"));
            trimmed.erase(trimmed.find_last_not_of(" \t\n\r") + 1);
            if (!trimmed.empty()) add_text(parent, decode_entities(text));
        }
    }
}

static void parse_text_and_children(const ::std::string& s, size_t& pos, DataTreePtr& node, const ::std::string& tag_name) {
    detail::ParseDepthGuard _dg("XML");
    ::std::string text_buf;
    ::std::unordered_map<::std::string, int64_t, ::Yeet::Core::YeetSeededHash<::std::string>> sibling_count;   // seeded
    while (pos < s.size()) {
        // End tag for our element
        if (s[pos] == '<' && pos+1 < s.size() && s[pos+1] == '/') break;
        if (s[pos] == '<') {
            // Flush text buffer first
            if (!text_buf.empty()) {
                ::std::string trimmed = text_buf;
                trimmed.erase(0, trimmed.find_first_not_of(" \t\n\r"));
                trimmed.erase(trimmed.find_last_not_of(" \t\n\r") + 1);
                if (!trimmed.empty()) add_text(node, decode_text(text_buf));
                text_buf.clear();
            }
            // Comment
            if (pos + 3 < s.size() && s.substr(pos, 4) == "<!--") {
                pos += 4;
                skip_past(s, pos, "-->", "comment");
                continue;
            }
            // CDATA
            if (pos + 8 < s.size() && s.substr(pos, 9) == "<![CDATA[") {
                pos += 9;
                size_t cs = pos;
                skip_past(s, pos, "]]>", "CDATA section");
                cdata_buf_note(text_buf, s.substr(cs, pos - 3 - cs));
                continue;
            }
            // PI — skip
            if (pos + 1 < s.size() && s[pos+1] == '?') {
                skip_past(s, pos, "?>", "processing instruction");
                continue;
            }
            // Child element
            pos++; // skip <
            ::std::string child_name = parse_name(s, pos);
            require_name(child_name);
            auto child = ::std::make_shared<DataTree>();
            child->_type = DataTree::NodeType::Branch;
            skip_ws(s, pos);
            parse_attrs(s, pos, child);
            skip_ws(s, pos);
            if (!finish_start_tag(s, pos, child_name)) {
                parse_text_and_children(s, pos, child, child_name);
                expect_end_tag(s, pos, child_name);
            }
            // Register child — same-name sibling logic
            int64_t cnt = sibling_count[child_name]++;
            if (cnt == 0) {
                node->_set_child(child_name, child);
            } else if (cnt == 1) {
                auto first = node->_child_map[child_name].ptr;
                auto arr = ::std::make_shared<DataTree>();
                arr->_type = DataTree::NodeType::Branch;
                arr->_is_array_hint = true;   // repeated XML elements are an array
                arr->_set_child("0", first);
                arr->_set_child("1", child);
                // ADV-§1: go through _remove_child so the slot-index map stays consistent.
                node->_remove_child(child_name);
                node->_set_child(child_name, arr);
            } else {
                auto arr = node->_child_map[child_name].ptr;
                arr->_set_child(::std::to_string(cnt), child);
            }
        } else {
            text_buf += s[pos++];
        }
    }
    // Flush remaining text
    if (!text_buf.empty()) {
        ::std::string trimmed = text_buf;
        trimmed.erase(0, trimmed.find_first_not_of(" \t\n\r"));
        trimmed.erase(trimmed.find_last_not_of(" \t\n\r") + 1);
        if (!trimmed.empty()) {
            // If this node has no children, store as leaf value directly
            if (node->_children.empty()) {
                node->_type = DataTree::NodeType::Leaf;
                node->_leaf_value = decode_text(text_buf);
            } else {
                add_text(node, decode_text(text_buf));
            }
        }
    }
}

// One entry of a branch. A list — what the parser builds for an element that repeats, and
// what a JSON array is — is written as that element repeated, once per item. It used to
// be written as an element holding children named 0, 1, 2…, which are not XML names, so
// XML.stringify threw on every tree with a list in it, including every tree XML.parse
// had built from a document with a repeated element.
static ::std::string stringify_entry(const DataTreePtr& node, const ::std::string& tag, int64_t depth, bool compact = false) {
    if (node && node->_type == DataTree::NodeType::Branch && node->_is_array_hint) {
        bool list = true;
        for (size_t k = 0; k < node->_children.size(); ++k)
            if (node->_children[k].first != ::std::to_string(k)) { list = false; break; }
        if (list) {
            // an empty list is no elements at all: XML has no way to say "none of these"
            ::std::string out;
            for (auto& item : node->_children) {
                auto& v = item.second;
                bool nested = v && v->_type == DataTree::NodeType::Branch && v->_is_array_hint;
                if (nested) throw ::Yeet::Core::ParseException("XML: a list directly inside a list ('" + tag + "') has no XML form; give the inner list a name");
                out += stringify_node(v, tag, depth, compact);
            }
            return out;
        }
    }
    return stringify_node(node, tag, depth, compact);
}
// An attribute value: as text, plus the white space a reader would otherwise fold into a
// plain space (XML attribute-value normalization).
static ::std::string encode_attr(const ::std::string& s) {
    ::std::string r;
    for (char c : s) {
        if      (c == '&')  r += "&amp;";
        else if (c == '<')  r += "&lt;";
        else if (c == '>')  r += "&gt;";
        else if (c == '"')  r += "&quot;";
        else if (c == '\n') r += "&#10;";
        else if (c == '\r') r += "&#13;";
        else if (c == '\t') r += "&#9;";
        else r += c;
    }
    return r;
}
// `compact`: write no indentation or line breaks. Third -12-05 (P-6): inside an
// element that has text of its own (mixed content) white space is part of that text, so
// the indentation this writer added came back from XML.parse: as extra text — and grew
// by another layer on every write/read cycle.
static ::std::string stringify_node(const DataTreePtr& node, const ::std::string& tag, int64_t depth, bool compact = false) {
    if (!node) return "";
    // cap depth so a cyclic DataTree throws instead of a SIGSEGV.
    if (depth > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH)
        throw ::Yeet::Core::ParseException("XML.stringify: nesting too deep (" + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) + ") — a cyclic DataTree?");
    // refuse a key that is not a valid XML element name, rather than
    // injecting elements or writing malformed XML.
    if (!is_valid_xml_name(tag))
        throw ::Yeet::Core::ParseException("XML: '" + tag + "' is not a valid XML element name");
    ::std::string pad(compact ? 0 : static_cast<size_t>(depth * 2), ' ');
    const ::std::string eol = compact ? "" : "\n";
    ::std::string result = pad + "<" + tag;
    // Emit attributes
    for (auto& kv : node->_attributes) {
        if (!is_valid_xml_name(kv.first))
            throw ::Yeet::Core::ParseException("XML: '" + kv.first + "' is not a valid XML attribute name");
        result += " " + kv.first + "=\"" + encode_attr(kv.second) + "\"";
    }
    if (node->_type == DataTree::NodeType::Leaf) {
        result += ">" + encode_entities(node->_leaf_value) + "</" + tag + ">" + eol;
    } else if (node->_children.empty()) {
        result += "/>" + eol;
    } else if (node->_get_child("#text")) {
        // mixed content: the element's own text, then its child elements, nothing between
        result += ">";
        for (auto& kv : node->_children) {
            if (kv.first == "#text") result += encode_entities(kv.second ? kv.second->_leaf_value : ::std::string());
            else result += stringify_entry(kv.second, kv.first, depth + 1, true);
        }
        result += "</" + tag + ">" + eol;
    } else {
        result += ">" + eol;
        for (auto& kv : node->_children) result += stringify_entry(kv.second, kv.first, depth + 1, compact);
        result += pad + "</" + tag + ">" + eol;
    }
    return result;
}
};


// ============================================================================
// FMT-1 / FMT-2 — shared helpers for the new formats below.
//
// They follow the conventions JSON/XML already use on DataTree:
//   * a Branch is an ARRAY iff its keys are exactly "0".."N-1" (else a map);
//   * scalars live as strings in _leaf_value, with type inferred on output.
// ============================================================================

// Is this branch a list? (The same rule as JSON's stringify_node.)
inline bool dt_is_array(const DataTreePtr& n) {
    // Second -12-05 (R-1): JSON asks the branch whether it IS a list (the hint
    // every list builder sets: append*, and each decoder), then checks the keys as a
    // backstop. This function — used by MessagePack, CBOR, TOML — only looked at the keys,
    // so the two disagreed: an empty list ([]) was written as an empty map, and a map whose
    // keys happen to be "0","1" ({"0":"a"}) as a list. One rule now, JSON's.
    if (!n || n->_type != DataTree::NodeType::Branch || !n->_is_array_hint) return false;
    for (size_t i = 0; i < n->_children.size(); ++i)
        if (n->_children[i].first != ::std::to_string(i)) return false;
    return true;
}

// Shortest decimal string that round-trips back to the same double (binary
// float leaves keep a trailing ".0" so the value stays a float on re-parse).
// ADV-§2: was snprintf("%.*g")/strtod — locale-sensitive and with no non-finite
// guard; now the module's one locale-independent, NaN/Inf-safe formatter.
inline ::std::string dt_dbl_str(double d) { return num_to_str(d, /*whole_keeps_dot=*/true); }

// UTF-8 encode a BMP/Unicode code point (used by \u / \U escapes).
inline ::std::string dt_utf8(uint32_t cp) {
    ::std::string o;
    if (cp <= 0x7F) o += static_cast<char>(cp);
    else if (cp <= 0x7FF) { o += static_cast<char>(0xC0 | (cp >> 6)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp <= 0xFFFF) { o += static_cast<char>(0xE0 | (cp >> 12)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
    else { o += static_cast<char>(0xF0 | (cp >> 18)); o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); o += static_cast<char>(0x80 | (cp & 0x3F)); }
    return o;
}

// Well-formed UTF-8 (RFC 3629: no overlong forms, no surrogates, nothing above U+10FFFF).
inline bool dt_valid_utf8(const ::std::string& s) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    size_t n = s.size(), i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c < 0x80) { ++i; continue; }
        size_t len; uint32_t cp, min;
        if      ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; min = 0x10000; }
        else return false;
        if (i + len > n) return false;
        for (size_t k = 1; k < len; ++k) { if ((p[i + k] & 0xC0) != 0x80) return false; cp = (cp << 6) | (p[i + k] & 0x3F); }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}
// A leaf with its kind stated.
inline DataTreePtr dt_leaf(const ::std::string& text, DataTree::LeafKind kind) {
    auto n = ::std::make_shared<DataTree>(text);
    n->_leaf_kind = kind;
    return n;
}
// Scalar classification of a leaf for typed/binary encoders.
//
// this used to GUESS the type from the text — any leaf that
// read as a number was a number, "true" was a boolean, "null" was null — while JSON had
// moved to carrying the kind on the leaf. So a JSON string sent through MessagePack,
// CBOR or TOML changed type and sometimes value: "02134" came back as 2134, "1e3" as
// 1000.0, the string "null" as null; and since the decoders made every leaf a string,
// 42 and true came back as "42" and "true". The kind on the leaf now decides, and every
// decoder sets it.
enum class DtScalar { Null, Bool, Int, UInt, Float, Str };
// Second -12-05 (R-2). A number leaf is classified by what it can be stored as:
//   Int   — an integer that fits int64;            UInt — one above that, up to 2^64-1
//   Float — anything with a fraction or exponent that is a finite double
// and a number that is none of these — an integer past 64 bits, a float past the double
// range — raises: it used to come out as a *string* ("1e999"), or as a rounded double
// (18446744073709551615 -> 18446744073709551616). The smallest doubles (5e-324) were
// strings too: std::stod reports a denormal as out of range.
inline DtScalar dt_classify(const DataTreePtr& n, int64_t& iv, double& fv, bool& bv, uint64_t* uv = nullptr) {
    if (!n || n->_type == DataTree::NodeType::Null) return DtScalar::Null;
    const ::std::string& v = n->_leaf_value;
    if (n->_leaf_kind == DataTree::LeafKind::String) return DtScalar::Str;
    if (n->_leaf_kind == DataTree::LeafKind::Bool) {
        if (v == "true")  { bv = true;  return DtScalar::Bool; }
        if (v == "false") { bv = false; return DtScalar::Bool; }
        return DtScalar::Str;
    }
    // LeafKind::Number
    if (v.empty()) return DtScalar::Str;
    size_t i = (v[0] == '-' || v[0] == '+') ? 1 : 0;
    bool all_digits = i < v.size();
    for (size_t k = i; k < v.size(); ++k) if (!::std::isdigit((unsigned char)v[k])) { all_digits = false; break; }
    if (all_digits) {
        const char* first = v.data() + (v[0] == '+' ? 1 : 0);
        const char* last = v.data() + v.size();
        int64_t x = 0;
        auto r = ::std::from_chars(first, last, x);
        if (r.ec == ::std::errc() && r.ptr == last) { iv = x; return DtScalar::Int; }
        if (v[0] != '-') {
            uint64_t u = 0;
            auto ru = ::std::from_chars(first, last, u);
            if (ru.ec == ::std::errc() && ru.ptr == last) {
                if (uv) { *uv = u; return DtScalar::UInt; }
                throw ::Yeet::Core::ParseException("the integer " + v + " does not fit this format's 64-bit signed integer");
            }
        }
        throw ::Yeet::Core::ParseException("the integer " + v.substr(0, 40) + " does not fit in 64 bits");
    }
    {
        const char* first = v.data() + (v[0] == '+' ? 1 : 0);
        const char* last = v.data() + v.size();
        double x = 0;
        auto r = ::std::from_chars(first, last, x);
        if (r.ptr == last && r.ec == ::std::errc()) { fv = x; return DtScalar::Float; }
        if (r.ptr == last && r.ec == ::std::errc::result_out_of_range) {
            // from_chars reports both overflow and underflow this way; strtod tells them
            // apart (HUGE_VAL for the first, a denormal or zero for the second).
            double y = ::std::strtod(v.c_str(), nullptr);
            if (::std::isfinite(y)) { fv = y; return DtScalar::Float; }
            throw ::Yeet::Core::ParseException("the number " + v.substr(0, 40) + " is outside the range of a 64-bit float");
        }
    }
    return DtScalar::Str;   // a number leaf whose text is not a number ("null" from a non-finite setFloat:)
}

// ---- CSV (RFC 4180) ----
//
// parse: -> array of rows, each row an array of string fields.
// parseWithHeader: -> array of objects keyed by the first (header) row.
// stringify: array-of-arrays (rows of fields) -> CSV text (CRLF line endings).
class CSV {
public:
    /// Parses CSV text into a tree of rows, each row an array of field strings; raises ParseException for a quoted field that is never closed.
    YEET_API
    static ::Yeet::Core::NonNull<DataTree> parse(const ::std::string& s)           { return parse_impl(s, false); }
    /// Parses CSV text whose first row is a header into a tree of objects keyed by column name; raises ParseException when the header repeats a name or a row has more fields than the header.
    YEET_API
    static ::Yeet::Core::NonNull<DataTree> parseWithHeader(const ::std::string& s)  { return parse_impl(s, true);  }

    /// Serializes a tree of rows to CSV text.
    YEET_API
    static ::std::string stringify(const DataTreePtr& node) {
        ::std::string out;
        if (!node) return out;
        for (auto& [_, row] : node->_children) {
            ::std::string line;
            if (row && row->_type == DataTree::NodeType::Branch) {
                for (size_t c = 0; c < row->_children.size(); ++c) {
                    if (c) line += ",";
                    auto& cell = row->_children[c].second;
                    line += quote_field(cell ? cell->_leaf_value : "");
                }
            } else if (row) {
                line += quote_field(row->_leaf_value);
            }
            out += line + "\r\n";
        }
        return out;
    }

private:
    static ::std::vector<::std::vector<::std::string>> tokenize(const ::std::string& s) {
        ::std::vector<::std::vector<::std::string>> rows;
        ::std::vector<::std::string> row;
        ::std::string field;
        bool in_quotes = false, started = false;
        size_t i = 0, n = s.size();
        auto end_field = [&] { row.push_back(field); field.clear(); started = false; };
        auto end_row   = [&] { end_field(); rows.push_back(row); row.clear(); };
        while (i < n) {
            char c = s[i];
            if (in_quotes) {
                if (c == '"') {
                    if (i + 1 < n && s[i + 1] == '"') { field += '"'; i += 2; continue; }
                    in_quotes = false; i++; continue;
                }
                field += c; i++; continue;
            }
            if (c == '"')  { in_quotes = true; started = true; i++; continue; }
            if (c == ',')  { end_field(); started = true; i++; continue; }
            if (c == '\r') { if (i + 1 < n && s[i + 1] == '\n') i++; end_row(); i++; continue; }
            if (c == '\n') { end_row(); i++; continue; }
            field += c; started = true; i++;
        }
        // a quoted field that never closes is a file cut off in
        // the middle of a record. Everything to the end of input used to become one field.
        if (in_quotes) throw ::Yeet::Core::ParseException("CSV: a quoted field is never closed");
        if (started || !field.empty() || !row.empty()) end_row();
        return rows;
    }

    static DataTreePtr parse_impl(const ::std::string& s, bool header) {
        detail::ParseDepthGuard _dg("CSV");   // ADV-§1: brings CSV row/field building under the child-count cap
        auto rows = tokenize(s);
        auto root = ::std::make_shared<DataTree>();
        root->_type = DataTree::NodeType::Branch;
        root->_is_array_hint = true;   // CSV parses to an array of rows
        if (header) {
            if (rows.empty()) return root;
            auto& keys = rows[0];
            // D-7: two columns with one name cannot both be keys of a row; the second
            // used to overwrite the first in every row, without a word.
            {
                ::std::set<::std::string> seen;
                for (auto& k : keys)
                    if (!seen.insert(k).second)
                        throw ::Yeet::Core::ParseException("CSV: the header names column '" + k + "' twice");
            }
            for (size_t r = 1; r < rows.size(); ++r) {
                if (rows[r].size() > keys.size())
                    throw ::Yeet::Core::ParseException("CSV: row " + ::std::to_string(r + 1) + " has " + ::std::to_string(rows[r].size())
                                                       + " fields but the header names " + ::std::to_string(keys.size()));
                auto obj = ::std::make_shared<DataTree>();
                obj->_type = DataTree::NodeType::Branch;
                for (size_t c = 0; c < rows[r].size(); ++c) {
                    ::std::string key = (c < keys.size()) ? keys[c] : ::std::to_string(c);
                    obj->_set_child(key, ::std::make_shared<DataTree>(rows[r][c]));
                }
                root->_set_child(::std::to_string(r - 1), obj);
            }
        } else {
            for (size_t r = 0; r < rows.size(); ++r) {
                auto rowNode = ::std::make_shared<DataTree>();
                rowNode->_type = DataTree::NodeType::Branch;
                rowNode->_is_array_hint = true;   // each row is an array of fields
                for (size_t c = 0; c < rows[r].size(); ++c)
                    rowNode->_set_child(::std::to_string(c), ::std::make_shared<DataTree>(rows[r][c]));
                root->_set_child(::std::to_string(r), rowNode);
            }
        }
        return root;
    }

    static ::std::string quote_field(const ::std::string& f) {
        if (f.find_first_of(",\"\r\n") == ::std::string::npos) return f;
        ::std::string out = "\"";
        for (char c : f) { if (c == '"') out += "\"\""; else out += c; }
        return out + "\"";
    }
};

// ---- TOML ----
//
// parse: -> DataTree.  Supports tables, nested tables, arrays-of-tables,
// inline tables, arrays (multi-line), the basic/literal/multiline string forms,
// integers (dec/hex/oct/bin, underscores), floats (incl. inf/nan), booleans,
// comments. Datetimes are kept as opaque string leaves.
// stringify: -> TOML text.
class TOML {
public:
    /// Parses a TOML document into a tree; raises ParseException on malformed input, including a key or table defined twice. Strings, numbers and booleans keep their types; date-times are kept as text.
    YEET_API
    static ::Yeet::Core::NonNull<DataTree> parse(const ::std::string& s) {
        auto root = ::std::make_shared<DataTree>();
        root->_type = DataTree::NodeType::Branch;
        DataTreePtr cur = root;
        size_t i = 0, n = s.size();
        // A TOML document is UTF-8; a table is defined once; a
        // key is defined once; a value is one value and the rest of its line is blank or a
        // comment. Each of these used to be let through: "a = 1" then "a = 2" kept the
        // second, "a = 1 2" became the string "1 2", "a =" became an empty string.
        if (!dt_valid_utf8(s)) throw ::Yeet::Core::ParseException("TOML: the document is not valid UTF-8");
        ::std::set<::std::string> definedTables;
        auto end_of_statement = [&](const char* after) {
            skip_inline_ws(s, i);
            if (i < n && s[i] != '\n' && s[i] != '\r' && s[i] != '#')
                throw ::Yeet::Core::ParseException(::std::string("TOML: unexpected text after ") + after + ": '" + s.substr(i, 20) + "'");
        };
        while (i < n) {
            skip_ws_comments(s, i);
            if (i >= n) break;
            if (s[i] == '[') {
                bool aot = (i + 1 < n && s[i + 1] == '[');
                i += aot ? 2 : 1;
                auto path = parse_key_path(s, i);
                if (path.empty()) throw ::Yeet::Core::ParseException("TOML: empty table header");
                skip_inline_ws(s, i);
                // require the closing bracket(s) — a bare '[unclosed'
                // was silently accepted as a table.
                if (aot) {
                    if (i + 1 < n && s[i] == ']' && s[i + 1] == ']') i += 2;
                    else throw ::Yeet::Core::ParseException("TOML: unterminated array-of-tables header (missing ']]')");
                } else {
                    if (i < n && s[i] == ']') i += 1;
                    else throw ::Yeet::Core::ParseException("TOML: unterminated table header (missing ']')");
                }
                if (!aot) {
                    ::std::string id; for (auto& seg : path) { id += seg; id += '\x1f'; }
                    if (!definedTables.insert(id).second)
                        throw ::Yeet::Core::ParseException("TOML: table [" + join_path(path) + "] is defined more than once");
                }
                cur = aot ? navigate_aot(root, path) : navigate_table(root, path);
                end_of_statement("a table header");
            } else {
                auto path = parse_key_path(s, i);
                if (path.empty()) throw ::Yeet::Core::ParseException("TOML: expected a key");
                skip_inline_ws(s, i);
                // a key must be followed by '=' — 'this is not toml'
                // was silently stored as this = "is not toml".
                if (i < n && s[i] == '=') i++;
                else throw ::Yeet::Core::ParseException("TOML: expected '=' after key");
                skip_inline_ws(s, i);
                set_dotted(cur, path, parse_value(s, i));
                end_of_statement("a value");
            }
            skip_to_eol(s, i);
        }
        return root;
    }

    /// Serializes a tree to TOML text. The tree's top must be a table. Raises ParseException for what TOML cannot say: a null, or an integer outside signed 64 bits.
    YEET_API
    static ::std::string stringify(const DataTreePtr& node) {
        ::std::string out;
        if (!node || node->_type == DataTree::NodeType::Null) return out;
        // R-3: a TOML document is a table. A list or a bare value at the top used to give "".
        if (!is_table(node)) throw ::Yeet::Core::ParseException("TOML: the top of a TOML document must be a table (keys and values), not a list or a single value");
        emit_table(node, "", out);
        // trim a leading blank line if present
        if (!out.empty() && out[0] == '\n') out.erase(0, 1);
        return out;
    }

private:
    // ---- whitespace / comments ----
    static void skip_inline_ws(const ::std::string& s, size_t& i) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
    }
    static void skip_ws_comments(const ::std::string& s, size_t& i) {
        while (i < s.size()) {
            char c = s[i];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { i++; continue; }
            if (c == '#') { while (i < s.size() && s[i] != '\n') i++; continue; }
            break;
        }
    }
    static void skip_to_eol(const ::std::string& s, size_t& i) {
        while (i < s.size() && s[i] != '\n') i++;
        if (i < s.size()) i++;
    }

    // ---- keys ----
    static ::std::vector<::std::string> parse_key_path(const ::std::string& s, size_t& i) {
        ::std::vector<::std::string> path;
        while (i < s.size()) {
            skip_inline_ws(s, i);
            ::std::string seg;
            if (i < s.size() && s[i] == '"')       seg = parse_basic_str(s, i);
            else if (i < s.size() && s[i] == '\'')  seg = parse_literal_str(s, i);
            else {
                size_t st = i; while (i < s.size() && (::std::isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '-')) i++; seg = s.substr(st, i - st);
                // an empty unquoted key segment ('= = =', '[]',
                // 'a..b') is malformed — reject rather than store under "".
                if (i == st) throw ::Yeet::Core::ParseException("TOML: empty or invalid key");
            }
            path.push_back(seg);
            skip_inline_ws(s, i);
            if (i < s.size() && s[i] == '.') { i++; continue; }
            break;
        }
        return path;
    }

    // ---- values ----
    static DataTreePtr parse_value(const ::std::string& s, size_t& i) {
        detail::ParseDepthGuard _dg("TOML");
        size_t n = s.size();
        if (i >= n) return ::std::make_shared<DataTree>();
        if (s.compare(i, 3, "\"\"\"") == 0) return ::std::make_shared<DataTree>(parse_ml_basic(s, i));
        if (s.compare(i, 3, "'''")     == 0) return ::std::make_shared<DataTree>(parse_ml_literal(s, i));
        char c = s[i];
        if (c == '"')  return ::std::make_shared<DataTree>(parse_basic_str(s, i));
        if (c == '\'') return ::std::make_shared<DataTree>(parse_literal_str(s, i));
        if (c == '[')  return parse_array(s, i);
        if (c == '{')  return parse_inline_table(s, i);
        size_t start = i;
        while (i < n && s[i] != ',' && s[i] != ']' && s[i] != '}' && s[i] != '\n' && s[i] != '#') i++;
        return bare_scalar(trim(s.substr(start, i - start)));
    }
    static ::std::string join_path(const ::std::vector<::std::string>& path) {
        ::std::string o; for (size_t k = 0; k < path.size(); ++k) { if (k) o += "."; o += path[k]; } return o;
    }
    // An unquoted value: a boolean, a number, a date-time, or inf/nan. Anything else is
    // not a TOML value (D-4): it used to be kept, verbatim, as a string. The leaf carries
    // its kind (D-1), so `a = 42` is a number and `a = "42"` is a string all the way out.
    static DataTreePtr bare_scalar(const ::std::string& tok) {
        if (tok.empty()) throw ::Yeet::Core::ParseException("TOML: a key has no value");
        if (tok == "true" || tok == "false") return dt_leaf(tok, DataTree::LeafKind::Bool);
        auto digit = [](char c) { return c >= '0' && c <= '9'; };
        ::std::string body = tok; ::std::string sign;
        if (body[0] == '+' || body[0] == '-') { if (body[0] == '-') sign = "-"; body = body.substr(1); }
        // inf / nan: real TOML values with no decimal text; kept as written, as strings.
        if (body == "inf" || body == "nan") return dt_leaf(tok, DataTree::LeafKind::String);
        auto bad = [&](const char* why) { return ::Yeet::Core::ParseException("TOML: invalid value '" + tok.substr(0, 40) + "' (" + why + ")"); };
        // an underscore must sit between two digits
        auto strip_us = [&](const ::std::string& x, bool hexDigits) {
            ::std::string o;
            auto isd = [&](char c) { return hexDigits ? ::std::isxdigit((unsigned char)c) != 0 : digit(c); };
            for (size_t k = 0; k < x.size(); ++k) {
                if (x[k] == '_') { if (k == 0 || k + 1 >= x.size() || !isd(x[k - 1]) || !isd(x[k + 1])) throw bad("an underscore must be between two digits"); continue; }
                o += x[k];
            }
            return o;
        };
        if (body.size() > 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'o' || body[1] == 'b')) {
            int base = body[1] == 'x' ? 16 : (body[1] == 'o' ? 8 : 2);
            ::std::string digits = strip_us(body.substr(2), base == 16);
            if (digits.empty()) throw bad("no digits");
            for (char c : digits) {
                int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 99;
                if (v >= base) throw bad("a digit that does not belong to the base");
            }
            try { size_t used = 0; long long v = ::std::stoll(digits, &used, base); if (used != digits.size()) throw bad("not a number"); return dt_leaf(sign + ::std::to_string(v), DataTree::LeafKind::Number); }
            catch (const ::Yeet::Core::ParseException&) { throw; }
            catch (...) { throw bad("out of range"); }
        }
        // decimal integer or float
        if (!body.empty() && digit(body[0])) {
            bool numberChars = true;
            for (char c : body) if (!(digit(c) || c == '_' || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')) { numberChars = false; break; }
            // a date or a time has a '-' or ':' where a number cannot: after the first digits
            bool dateLike = false;
            { size_t k = 0; while (k < body.size() && digit(body[k])) k++; if (k < body.size() && (body[k] == '-' || body[k] == ':')) dateLike = true; }
            if (dateLike) {
                for (char c : body) if (!(digit(c) || c == '-' || c == ':' || c == '.' || c == 'T' || c == 't' || c == 'Z' || c == 'z' || c == '+' || c == ' '))
                    throw bad("not a date-time");
                return dt_leaf(tok, DataTree::LeafKind::String);   // RFC 3339 text, kept as written
            }
            if (!numberChars) throw bad("not a number, a boolean or a date-time");
            ::std::string t = strip_us(body, false);
            size_t k = 0;
            auto digits = [&] { size_t st = k; while (k < t.size() && digit(t[k])) k++; return k - st; };
            size_t intLen = digits();
            if (intLen == 0) throw bad("not a number");
            if (intLen > 1 && t[0] == '0') throw bad("leading zero");
            if (k < t.size() && t[k] == '.') { k++; if (digits() == 0) throw bad("no digits after the decimal point"); }
            if (k < t.size() && (t[k] == 'e' || t[k] == 'E')) { k++; if (k < t.size() && (t[k] == '+' || t[k] == '-')) k++; if (digits() == 0) throw bad("no digits in the exponent"); }
            if (k != t.size()) throw bad("not a number");
            return dt_leaf(sign + t, DataTree::LeafKind::Number);
        }
        throw bad("not a number, a boolean or a date-time; a string needs quotes");
    }

    static DataTreePtr parse_array(const ::std::string& s, size_t& i) {
        auto arr = ::std::make_shared<DataTree>(); arr->_type = DataTree::NodeType::Branch; arr->_is_array_hint = true;
        i++; int64_t idx = 0;
        while (true) {
            skip_ws_comments(s, i);
            // a closer of the wrong kind ('a=[}') left this loop
            // making no progress forever. Guarantee termination: close, or throw.
            if (i >= s.size()) throw ::Yeet::Core::ParseException("TOML: unterminated array (missing ']')");
            if (s[i] == ']') { i++; break; }
            arr->_set_child(::std::to_string(idx++), parse_value(s, i));
            skip_ws_comments(s, i);
            if (i < s.size() && s[i] == ',') { i++; continue; }
            if (i < s.size() && s[i] == ']') { i++; break; }
            if (i >= s.size()) throw ::Yeet::Core::ParseException("TOML: unterminated array (missing ']')");
            throw ::Yeet::Core::ParseException(::std::string("TOML: expected ',' or ']' in array, found '") + s[i] + "'");
        }
        return arr;
    }

    static DataTreePtr parse_inline_table(const ::std::string& s, size_t& i) {
        auto t = ::std::make_shared<DataTree>(); t->_type = DataTree::NodeType::Branch;
        i++;
        while (true) {
            skip_inline_ws(s, i);
            // 'a={]' looped forever here — guarantee progress.
            if (i >= s.size()) throw ::Yeet::Core::ParseException("TOML: unterminated inline table (missing '}')");
            if (s[i] == '}') { i++; break; }
            auto path = parse_key_path(s, i);
            if (path.empty()) throw ::Yeet::Core::ParseException("TOML: expected a key in inline table");
            skip_inline_ws(s, i);
            if (i < s.size() && s[i] == '=') i++;
            else throw ::Yeet::Core::ParseException("TOML: expected '=' in inline table");
            skip_inline_ws(s, i);
            set_dotted(t, path, parse_value(s, i));
            skip_inline_ws(s, i);
            if (i < s.size() && s[i] == ',') { i++; continue; }
            if (i < s.size() && s[i] == '}') { i++; break; }
            if (i >= s.size()) throw ::Yeet::Core::ParseException("TOML: unterminated inline table (missing '}')");
            throw ::Yeet::Core::ParseException(::std::string("TOML: expected ',' or '}' in inline table, found '") + s[i] + "'");
        }
        return t;
    }

    static ::std::string parse_basic_str(const ::std::string& s, size_t& i) {
        ::std::string out; i++;
        bool closed = false;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') { closed = true; break; }
            if (c == '\\' && i < s.size()) {
                char e = s[i++];
                switch (e) {
                    case 'n': out += '\n'; break; case 't': out += '\t'; break;
                    case 'r': out += '\r'; break; case '"': out += '"';  break;
                    case '\\': out += '\\'; break; case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u': out += dt_utf8(unicode_escape(s, i, 4)); break;
                    case 'U': out += dt_utf8(unicode_escape(s, i, 8)); break;
                    // D-4: an escape TOML does not define used to drop its backslash ("\q" -> "q").
                    default: throw ::Yeet::Core::ParseException(::std::string("TOML: invalid escape '\\") + e + "' in a string");
                }
            } else if (c == '\n' || c == '\r') {
                throw ::Yeet::Core::ParseException("TOML: a line break inside a single-line string (use \"\"\" for multi-line)");
            } else out += c;
        }
        // an unterminated basic string ('x = "unterminated') was
        // returned as-is; it is malformed.
        if (!closed) throw ::Yeet::Core::ParseException("TOML: unterminated string");
        return out;
    }
    // \uXXXX / \UXXXXXXXX: exactly `width` hex digits naming a Unicode scalar value.
    static uint32_t unicode_escape(const ::std::string& s, size_t& i, int width) {
        if (i + (size_t)width > s.size()) throw ::Yeet::Core::ParseException("TOML: truncated unicode escape in a string");
        uint32_t v = 0;
        for (int k = 0; k < width; ++k) {
            char h = s[i + (size_t)k]; v <<= 4;
            if (h >= '0' && h <= '9') v |= (uint32_t)(h - '0');
            else if (h >= 'a' && h <= 'f') v |= (uint32_t)(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') v |= (uint32_t)(h - 'A' + 10);
            else throw ::Yeet::Core::ParseException("TOML: invalid unicode escape in a string");
        }
        if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) throw ::Yeet::Core::ParseException("TOML: a unicode escape names no character");
        i += (size_t)width;
        return v;
    }
    static ::std::string parse_literal_str(const ::std::string& s, size_t& i) {
        ::std::string out; i++;
        bool closed = false;
        while (i < s.size()) { if (s[i] == '\'') { closed = true; i++; break; } out += s[i++]; }
        if (!closed) throw ::Yeet::Core::ParseException("TOML: unterminated literal string");
        return out;
    }
    static ::std::string parse_ml_basic(const ::std::string& s, size_t& i) {
        i += 3;
        if (i < s.size() && s[i] == '\n') i++;
        else if (i + 1 < s.size() && s[i] == '\r' && s[i + 1] == '\n') i += 2;
        ::std::string out;
        bool closed = false;
        while (i < s.size()) {
            if (s.compare(i, 3, "\"\"\"") == 0) { i += 3; closed = true; break; }
            char c = s[i++];
            if (c == '\\') {
                size_t k = i; while (k < s.size() && (s[k] == ' ' || s[k] == '\t' || s[k] == '\r')) k++;
                if (k < s.size() && s[k] == '\n') { i = k + 1; while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++; continue; }
                if (i < s.size()) { char e = s[i++]; switch (e) { case 'n': out += '\n'; break; case 't': out += '\t'; break; case 'r': out += '\r'; break; case '"': out += '"'; break; case '\\': out += '\\'; break; default: out += e; break; } }
            } else out += c;
        }
        if (!closed) throw ::Yeet::Core::ParseException("TOML: unterminated multi-line string");
        return out;
    }
    static ::std::string parse_ml_literal(const ::std::string& s, size_t& i) {
        i += 3;
        if (i < s.size() && s[i] == '\n') i++;
        else if (i + 1 < s.size() && s[i] == '\r' && s[i + 1] == '\n') i += 2;
        ::std::string out;
        bool closed = false;
        while (i < s.size()) {
            if (s.compare(i, 3, "'''") == 0) { i += 3; closed = true; break; }
            out += s[i++];
        }
        if (!closed) throw ::Yeet::Core::ParseException("TOML: unterminated multi-line literal string");
        return out;
    }

    static ::std::string trim(const ::std::string& s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) b--;
        return s.substr(a, b - a);
    }

    // bare scalar -> canonical string leaf (ints/floats become decimal strings).
    static ::std::string normalize_scalar(const ::std::string& tok) {
        if (tok == "true" || tok == "false") return tok;
        if (tok.empty()) return tok;
        // prefixed integers
        auto strip_us = [](const ::std::string& x) { ::std::string o; for (char c : x) if (c != '_') o += c; return o; };
        ::std::string t = tok;
        ::std::string sign;
        size_t off = 0;
        if (t[0] == '+' || t[0] == '-') { sign = (t[0] == '-') ? "-" : ""; off = 1; }
        ::std::string body = t.substr(off);
        if (body.size() > 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'o' || body[1] == 'b')) {
            int base = body[1] == 'x' ? 16 : (body[1] == 'o' ? 8 : 2);
            ::std::string digits = strip_us(body.substr(2));
            try { long long v = ::std::stoll(digits, nullptr, base); return sign + ::std::to_string(v); } catch (...) { return tok; }
        }
        // plain integer / float with underscores -> strip underscores
        bool looks_num = true; bool has_dot_exp = false;
        for (char c : body) {
            if (c == '.' || c == 'e' || c == 'E') has_dot_exp = true;
            else if (!::std::isdigit((unsigned char)c) && c != '_' && c != '+' && c != '-') { looks_num = false; break; }
        }
        if (looks_num) return sign + strip_us(body);
        return tok;   // datetime / inf / nan / anything else: keep verbatim
    }

    // ---- table navigation ----
    static DataTreePtr navigate_table(DataTreePtr root, const ::std::vector<::std::string>& path) {
        DataTreePtr cur = root;
        for (auto& seg : path) {
            cur->_ensure_branch();
            auto child = cur->_get_child(seg);
            if (!child) { child = ::std::make_shared<DataTree>(); child->_type = DataTree::NodeType::Branch; cur->_set_child(seg, child); }
            else if (child->_type != DataTree::NodeType::Branch) throw ::Yeet::Core::ParseException("TOML: '" + seg + "' is already a value; it cannot also be a table");
            else if (dt_is_array(child)) child = child->_children.back().second;
            cur = child;
        }
        return cur;
    }
    static DataTreePtr navigate_aot(DataTreePtr root, const ::std::vector<::std::string>& path) {
        DataTreePtr cur = root;
        for (size_t k = 0; k + 1 < path.size(); ++k) {
            cur->_ensure_branch();
            auto child = cur->_get_child(path[k]);
            if (!child) { child = ::std::make_shared<DataTree>(); child->_type = DataTree::NodeType::Branch; cur->_set_child(path[k], child); }
            else if (dt_is_array(child)) child = child->_children.back().second;
            cur = child;
        }
        cur->_ensure_branch();
        auto arr = cur->_get_child(path.back());
        if (!arr) { arr = ::std::make_shared<DataTree>(); arr->_type = DataTree::NodeType::Branch; arr->_is_array_hint = true; cur->_set_child(path.back(), arr); }   // array-of-tables
        auto tbl = ::std::make_shared<DataTree>(); tbl->_type = DataTree::NodeType::Branch;
        arr->_set_child(::std::to_string(arr->_children.size()), tbl);
        return tbl;
    }
    static void set_dotted(DataTreePtr cur, const ::std::vector<::std::string>& path, DataTreePtr val) {
        if (path.empty()) return;
        for (size_t k = 0; k + 1 < path.size(); ++k) {
            cur->_ensure_branch();
            auto child = cur->_get_child(path[k]);
            if (!child) { child = ::std::make_shared<DataTree>(); child->_type = DataTree::NodeType::Branch; cur->_set_child(path[k], child); }
            else if (child->_type != DataTree::NodeType::Branch) throw ::Yeet::Core::ParseException("TOML: '" + path[k] + "' is already a value; it cannot also be a table");
            cur = child;
        }
        cur->_ensure_branch();
        if (cur->_get_child(path.back())) throw ::Yeet::Core::ParseException("TOML: key '" + join_path(path) + "' is defined more than once");
        cur->_set_child(path.back(), val);
    }

    // ---- stringify ----
    // Second -12-05 (R-3). The writer produced text that did not mean the tree:
    // a null became the string "", an empty list became an empty table, a list holding
    // both tables and values became a table with keys 0, 1, …, an empty table inside a
    // list became "", and a key or string with a control character was written raw — text
    // TOML.parse: itself refuses. Now: a list is always a TOML array; inside an array (or
    // an inline table) a table is an inline table; only a list made entirely of tables is
    // written as [[name]] sections; control characters are escaped; and a null, which
    // TOML cannot say, raises.
    static bool is_table(const DataTreePtr& c) { return c && c->_type == DataTree::NodeType::Branch && !dt_is_array(c); }
    static bool is_table_list(const DataTreePtr& c) {
        if (!c || c->_type != DataTree::NodeType::Branch || !dt_is_array(c) || c->_children.empty()) return false;
        for (auto& [_, e] : c->_children) if (!is_table(e)) return false;
        return true;
    }
    static bool is_inline_value(const DataTreePtr& c) { return !is_table(c) && !is_table_list(c); }
    static void escape_into(::std::string& o, const ::std::string& text) {
        for (char ch : text) {
            unsigned char u = (unsigned char)ch;
            switch (ch) {
                case '"': o += "\\\""; break; case '\\': o += "\\\\"; break;
                case '\n': o += "\\n"; break; case '\t': o += "\\t"; break; case '\r': o += "\\r"; break;
                case '\b': o += "\\b"; break; case '\f': o += "\\f"; break;
                default:
                    if (u < 0x20 || u == 0x7F) { char buf[8]; ::std::snprintf(buf, sizeof buf, "\\u%04X", (unsigned)u); o += buf; }
                    else o += ch;
            }
        }
    }
    static ::std::string encode_key(const ::std::string& k) {
        bool bare = !k.empty();
        for (char c : k) if (!(::std::isalnum((unsigned char)c) || c == '_' || c == '-')) { bare = false; break; }
        if (bare) return k;
        if (!dt_valid_utf8(k)) throw ::Yeet::Core::ParseException("TOML: a key is not valid UTF-8");
        ::std::string o = "\"";
        escape_into(o, k);
        return o + "\"";
    }
    static ::std::string encode_scalar(const DataTreePtr& c) {
        int64_t iv; double fv; bool bv;
        try {
            switch (dt_classify(c, iv, fv, bv)) {
                case DtScalar::Null:  throw ::Yeet::Core::ParseException("TOML: a null has no TOML form (remove the key, or give it a value)");
                case DtScalar::Bool:  return bv ? "true" : "false";
                case DtScalar::Int:   return ::std::to_string(iv);
                case DtScalar::Float: return dt_dbl_str(fv);
                default: break;
            }
        } catch (const ::Yeet::Core::ParseException& e) {
            if (e.message.rfind("TOML", 0) == 0) throw;
            throw ::Yeet::Core::ParseException("TOML: " + e.message);
        }
        if (!dt_valid_utf8(c->_leaf_value)) throw ::Yeet::Core::ParseException("TOML: a string is not valid UTF-8");
        ::std::string o = "\"";
        escape_into(o, c->_leaf_value);
        return o + "\"";
    }
    static ::std::string encode_value(const DataTreePtr& c, int depth = 0) {
        if (depth > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) throw ::Yeet::Core::ParseException("TOML.stringify: nesting too deep — a cyclic DataTree?");
        if (c && c->_type == DataTree::NodeType::Branch) {
            if (dt_is_array(c)) {
                ::std::string o = "[";
                for (size_t k = 0; k < c->_children.size(); ++k) { if (k) o += ", "; o += encode_value(c->_children[k].second, depth + 1); }
                return o + "]";
            }
            ::std::string o = "{";   // a table where only a value can go: an inline table
            bool first = true;
            for (auto& [key, child] : c->_children) { o += first ? " " : ", "; first = false; o += encode_key(key) + " = " + encode_value(child, depth + 1); }
            return o + (first ? "}" : " }");
        }
        return encode_scalar(c);
    }
    static void emit_table(const DataTreePtr& node, const ::std::string& prefix, ::std::string& out, int depth = 0) {
        if (!node || node->_type != DataTree::NodeType::Branch) return;
        if (depth > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) throw ::Yeet::Core::ParseException("TOML.stringify: nesting too deep — a cyclic DataTree?");
        for (auto& [key, child] : node->_children)
            if (is_inline_value(child)) out += encode_key(key) + " = " + encode_value(child) + "\n";
        for (auto& [key, child] : node->_children) {
            if (is_inline_value(child)) continue;
            ::std::string path = prefix.empty() ? encode_key(key) : prefix + "." + encode_key(key);
            if (is_table_list(child)) {
                for (auto& [_, elem] : child->_children) { out += "\n[[" + path + "]]\n"; emit_table(elem, path, out, depth + 1); }
            } else {
                out += "\n[" + path + "]\n"; emit_table(child, path, out, depth + 1);
            }
        }
    }
};

// ============================================================================
// FMT-2 — binary serialization. MessagePack and CBOR encode a DataTree to Bytes
// and decode Bytes back to a DataTree, using the same scalar-inference and
// array/map conventions as JSON above. Multi-byte fields are big-endian;
// integers are emitted in the smallest form that fits.
// ============================================================================

inline void dt_be_put(::std::vector<uint8_t>& b, uint64_t v, int n) {
    for (int k = n - 1; k >= 0; --k) b.push_back(static_cast<uint8_t>((v >> (8 * k)) & 0xFF));
}
// these two used to carry on past the end of the input — a
// length field cut short read as zeros, a string cut short came back as whatever was
// there — so truncated MessagePack or CBOR decoded, quietly, to different data. A
// decoder that runs out of input now says so.
inline uint64_t dt_be_get(const ::std::vector<uint8_t>& b, size_t& i, int n) {
    if (static_cast<size_t>(n) > detail::bytes_remaining(b, i))
        throw ::Yeet::Core::ParseException("unexpected end of input (a " + ::std::to_string(n) + "-byte field is cut short)");
    uint64_t v = 0;
    for (int k = 0; k < n; ++k) { v = (v << 8) | b[i]; i++; }
    return v;
}
inline void dt_put_f64(::std::vector<uint8_t>& b, double d) { uint64_t bits; ::std::memcpy(&bits, &d, 8); dt_be_put(b, bits, 8); }
inline double dt_get_f64(uint64_t bits) { double d; ::std::memcpy(&d, &bits, 8); return d; }
inline double dt_get_f32(uint32_t bits) { float f; ::std::memcpy(&f, &bits, 4); return static_cast<double>(f); }
inline double dt_get_f16(uint16_t h) {
    uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1F, man = h & 0x3FF, bits;
    if (exp == 0) {
        if (man == 0) bits = sign;
        else { exp = 127 - 15 + 1; while (!(man & 0x400)) { man <<= 1; exp--; } man &= 0x3FF; bits = sign | (exp << 23) | (man << 13); }
    } else if (exp == 0x1F) bits = sign | 0x7F800000u | (man << 13);
    else bits = sign | ((exp + (127 - 15)) << 23) | (man << 13);
    float f; ::std::memcpy(&f, &bits, 4); return static_cast<double>(f);
}
inline ::std::string dt_read_bytes(const ::std::vector<uint8_t>& b, size_t& i, size_t n) {
    if (n > detail::bytes_remaining(b, i))
        throw ::Yeet::Core::ParseException("unexpected end of input (a string of " + ::std::to_string(n) + " bytes is cut short)");
    ::std::string s(reinterpret_cast<const char*>(b.data()) + i, n);
    i += n;
    return s;
}
// A text string from a binary format: it must be UTF-8.
inline DataTreePtr dt_text_leaf(const ::std::string& s, const char* fmt) {
    if (!dt_valid_utf8(s)) throw ::Yeet::Core::ParseException(::std::string(fmt) + ": a text string is not valid UTF-8");
    return dt_leaf(s, DataTree::LeafKind::String);
}
// A decoded float: a number, or null when it is not finite (no text form holds NaN/Inf).
inline DataTreePtr dt_float_leaf(double d);
inline DataTreePtr dt_int_leaf(const ::std::string& digits) { return dt_leaf(digits, DataTree::LeafKind::Number); }
inline DataTreePtr dt_bool_leaf(bool v) { return dt_leaf(v ? "true" : "false", DataTree::LeafKind::Bool); }
inline ::std::string dt_key_str(const DataTreePtr& n) {
    return (n && n->_type == DataTree::NodeType::Leaf) ? n->_leaf_value : (n ? n->describe() : ::std::string());
}
inline DataTreePtr dt_null() { auto n = ::std::make_shared<DataTree>(); n->_type = DataTree::NodeType::Null; return n; }
inline DataTreePtr dt_float_leaf(double d) {
    if (!::std::isfinite(d)) return dt_null();
    return dt_leaf(dt_dbl_str(d), DataTree::LeafKind::Number);
}

// ---- MessagePack ----
class MessagePack {
public:
    /// Encodes a tree to MessagePack bytes. Raises ParseException for a number that fits neither 64 bits nor a 64-bit float.
    YEET_API
    static ::Yeet::Core::Bytes encode(const DataTreePtr& node) { ::Yeet::Core::Bytes out; enc(node, out._buf); return out; }
    /// Decodes one MessagePack value into a tree; raises ParseException when the bytes are truncated, malformed, hold an extension type, or continue past the value. A string stays a string and a number a number.
    YEET_API
    static ::Yeet::Core::NonNull<DataTree> decode(const ::Yeet::Core::Bytes& b) {
        size_t i = 0;
        try {
            auto t = dec(b._buf, i);
            // One value is the whole input (D-2): bytes after it were ignored.
            if (i != b._buf.size())
                throw ::Yeet::Core::ParseException(::std::to_string(b._buf.size() - i) + " byte(s) after the value");
            return t;
        } catch (const ::Yeet::Core::ParseException& e) {
            if (e.message.rfind("MessagePack", 0) == 0) throw;
            throw ::Yeet::Core::ParseException("MessagePack: " + e.message);
        }
    }
private:
    static void enc_str(::std::vector<uint8_t>& o, const ::std::string& s) {
        size_t n = s.size();
        if (n < 32) o.push_back(0xA0 | static_cast<uint8_t>(n));
        else if (n < 256) { o.push_back(0xD9); o.push_back(static_cast<uint8_t>(n)); }
        else if (n < 65536) { o.push_back(0xDA); dt_be_put(o, n, 2); }
        else { o.push_back(0xDB); dt_be_put(o, n, 4); }
        o.insert(o.end(), s.begin(), s.end());
    }
    // the text writers refuse nesting past the limit (which is also how
    // a tree that contains itself is reported); this encoder had no limit and recursed until
    // the process died.
    static void enc(const DataTreePtr& node, ::std::vector<uint8_t>& o, int depth = 0) {
        if (depth > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH)
            throw ::Yeet::Core::ParseException("MessagePack.encode: nesting too deep (" + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) + ") \xE2\x80\x94 a cyclic DataTree?");
        if (!node || node->_type == DataTree::NodeType::Null) { o.push_back(0xC0); return; }
        if (node->_type == DataTree::NodeType::Branch) {
            size_t n = node->_children.size();
            if (dt_is_array(node)) {
                if (n < 16) o.push_back(0x90 | static_cast<uint8_t>(n));
                else if (n < 65536) { o.push_back(0xDC); dt_be_put(o, n, 2); }
                else { o.push_back(0xDD); dt_be_put(o, n, 4); }
                for (auto& [_, c] : node->_children) enc(c, o, depth + 1);
            } else {
                if (n < 16) o.push_back(0x80 | static_cast<uint8_t>(n));
                else if (n < 65536) { o.push_back(0xDE); dt_be_put(o, n, 2); }
                else { o.push_back(0xDF); dt_be_put(o, n, 4); }
                for (auto& [k, c] : node->_children) { enc_str(o, k); enc(c, o, depth + 1); }
            }
            return;
        }
        int64_t iv; double fv; bool bv; uint64_t uv = 0;
        switch (dt_classify(node, iv, fv, bv, &uv)) {
            case DtScalar::Null: o.push_back(0xC0); return;
            case DtScalar::Bool: o.push_back(bv ? 0xC3 : 0xC2); return;
            case DtScalar::Int:
                if (iv >= 0 && iv <= 127) o.push_back(static_cast<uint8_t>(iv));
                else if (iv < 0 && iv >= -32) o.push_back(static_cast<uint8_t>(0xE0 | (iv & 0x1F)));
                else if (iv >= -128 && iv <= 127) { o.push_back(0xD0); o.push_back(static_cast<uint8_t>(static_cast<int8_t>(iv))); }
                else if (iv >= -32768 && iv <= 32767) { o.push_back(0xD1); dt_be_put(o, static_cast<uint16_t>(static_cast<int16_t>(iv)), 2); }
                else if (iv >= -2147483648LL && iv <= 2147483647LL) { o.push_back(0xD2); dt_be_put(o, static_cast<uint32_t>(static_cast<int32_t>(iv)), 4); }
                else { o.push_back(0xD3); dt_be_put(o, static_cast<uint64_t>(iv), 8); }
                return;
            case DtScalar::UInt: o.push_back(0xCF); dt_be_put(o, uv, 8); return;   // R-2: above int64, uint 64
            case DtScalar::Float: o.push_back(0xCB); dt_put_f64(o, fv); return;
            default: enc_str(o, node->_leaf_value); return;
        }
    }
    static DataTreePtr dec_array(const ::std::vector<uint8_t>& b, size_t& i, size_t n) {
        // ADV-§5: a declared element count larger than the bytes that remain is
        // impossible (each element is ≥1 byte). Refuse before allocating, so a
        // 5-byte "array of 4.29 billion" throws instead of exhausting memory.
        if (n > detail::bytes_remaining(b, i))
            throw ::Yeet::Core::ParseException("MessagePack: array length exceeds input");
        auto a = ::std::make_shared<DataTree>(); a->_type = DataTree::NodeType::Branch; a->_is_array_hint = true;   //
        for (size_t k = 0; k < n; ++k) a->_set_child(::std::to_string(k), dec(b, i));
        return a;
    }
    static DataTreePtr dec_map(const ::std::vector<uint8_t>& b, size_t& i, size_t n) {
        // Each entry is a key plus a value, so ≥2 bytes; n > remaining is surely bogus.
        if (n > detail::bytes_remaining(b, i))
            throw ::Yeet::Core::ParseException("MessagePack: map length exceeds input");
        auto m = ::std::make_shared<DataTree>(); m->_type = DataTree::NodeType::Branch;
        for (size_t k = 0; k < n; ++k) { auto key = dec(b, i); auto val = dec(b, i); m->_set_child(dt_key_str(key), val); }
        return m;
    }
    static DataTreePtr dec(const ::std::vector<uint8_t>& b, size_t& i) {
        detail::ParseDepthGuard _dg("MessagePack");
        if (i >= b.size()) throw ::Yeet::Core::ParseException("unexpected end of input (a value is missing)");
        uint8_t c = b[i++];
        if (c <= 0x7F) return dt_int_leaf(::std::to_string(static_cast<int>(c)));
        if (c >= 0xE0) return dt_int_leaf(::std::to_string(static_cast<int>(static_cast<int8_t>(c))));
        if ((c & 0xE0) == 0xA0) return dt_text_leaf(dt_read_bytes(b, i, c & 0x1F), "MessagePack");
        if ((c & 0xF0) == 0x90) return dec_array(b, i, c & 0x0F);
        if ((c & 0xF0) == 0x80) return dec_map(b, i, c & 0x0F);
        switch (c) {
            case 0xC0: return dt_null();
            case 0xC2: return dt_bool_leaf(false);
            case 0xC3: return dt_bool_leaf(true);
            case 0xCC: return dt_int_leaf(::std::to_string(dt_be_get(b, i, 1)));
            case 0xCD: return dt_int_leaf(::std::to_string(dt_be_get(b, i, 2)));
            case 0xCE: return dt_int_leaf(::std::to_string(dt_be_get(b, i, 4)));
            case 0xCF: return dt_int_leaf(::std::to_string(static_cast<uint64_t>(dt_be_get(b, i, 8))));
            case 0xD0: return dt_int_leaf(::std::to_string(static_cast<int>(static_cast<int8_t>(dt_be_get(b, i, 1)))));
            case 0xD1: return dt_int_leaf(::std::to_string(static_cast<int>(static_cast<int16_t>(dt_be_get(b, i, 2)))));
            case 0xD2: return dt_int_leaf(::std::to_string(static_cast<int32_t>(dt_be_get(b, i, 4))));
            case 0xD3: return dt_int_leaf(::std::to_string(static_cast<int64_t>(dt_be_get(b, i, 8))));
            case 0xCA: return dt_float_leaf(dt_get_f32(static_cast<uint32_t>(dt_be_get(b, i, 4))));
            case 0xCB: return dt_float_leaf(dt_get_f64(dt_be_get(b, i, 8)));
            case 0xD9: { size_t n = dt_be_get(b, i, 1); return dt_text_leaf(dt_read_bytes(b, i, n), "MessagePack"); }
            case 0xDA: { size_t n = dt_be_get(b, i, 2); return dt_text_leaf(dt_read_bytes(b, i, n), "MessagePack"); }
            case 0xDB: { size_t n = dt_be_get(b, i, 4); return dt_text_leaf(dt_read_bytes(b, i, n), "MessagePack"); }
            // bin 8/16/32: raw bytes, kept as they are in a string leaf (no UTF-8 requirement)
            case 0xC4: { size_t n = dt_be_get(b, i, 1); return dt_leaf(dt_read_bytes(b, i, n), DataTree::LeafKind::String); }
            case 0xC5: { size_t n = dt_be_get(b, i, 2); return dt_leaf(dt_read_bytes(b, i, n), DataTree::LeafKind::String); }
            case 0xC6: { size_t n = dt_be_get(b, i, 4); return dt_leaf(dt_read_bytes(b, i, n), DataTree::LeafKind::String); }
            case 0xDC: { size_t n = dt_be_get(b, i, 2); return dec_array(b, i, n); }
            case 0xDD: { size_t n = dt_be_get(b, i, 4); return dec_array(b, i, n); }
            case 0xDE: { size_t n = dt_be_get(b, i, 2); return dec_map(b, i, n); }
            case 0xDF: { size_t n = dt_be_get(b, i, 4); return dec_map(b, i, n); }
            // 0xC1 is never used by the format; 0xC7–0xC9 and 0xD4–0xD8 are extension types,
            // which a DataTree cannot hold. Both used to decode, silently, as null.
            default: {
                char hx[8]; ::std::snprintf(hx, sizeof hx, "0x%02X", c);
                throw ::Yeet::Core::ParseException(::std::string(c == 0xC1 ? "invalid type byte " : "unsupported extension type ") + hx);
            }
        }
    }
};

// ---- CBOR (RFC 8949) ----
class CBOR {
public:
    /// Encodes a tree to CBOR bytes. Raises ParseException for a number that fits neither 64 bits nor a 64-bit float.
    YEET_API
    static ::Yeet::Core::Bytes encode(const DataTreePtr& node) { ::Yeet::Core::Bytes out; enc(node, out._buf); return out; }
    /// Decodes one CBOR value into a tree; raises ParseException when the bytes are truncated, malformed, or continue past the value. A string stays a string and a number a number.
    YEET_API
    static ::Yeet::Core::NonNull<DataTree> decode(const ::Yeet::Core::Bytes& b) {
        size_t i = 0;
        try {
            auto t = dec(b._buf, i);
            if (i != b._buf.size())
                throw ::Yeet::Core::ParseException(::std::to_string(b._buf.size() - i) + " byte(s) after the value");
            return t;
        } catch (const ::Yeet::Core::ParseException& e) {
            if (e.message.rfind("CBOR", 0) == 0) throw;
            throw ::Yeet::Core::ParseException("CBOR: " + e.message);
        }
    }
private:
    static void head(::std::vector<uint8_t>& o, int major, uint64_t v) {
        uint8_t m = static_cast<uint8_t>(major << 5);
        if (v < 24) o.push_back(m | static_cast<uint8_t>(v));
        else if (v < 256) { o.push_back(m | 24); o.push_back(static_cast<uint8_t>(v)); }
        else if (v < 65536) { o.push_back(m | 25); dt_be_put(o, v, 2); }
        else if (v < 4294967296ULL) { o.push_back(m | 26); dt_be_put(o, v, 4); }
        else { o.push_back(m | 27); dt_be_put(o, v, 8); }
    }
    // the text writers refuse nesting past the limit (which is also how
    // a tree that contains itself is reported); this encoder had no limit and recursed until
    // the process died.
    static void enc(const DataTreePtr& node, ::std::vector<uint8_t>& o, int depth = 0) {
        if (depth > YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH)
            throw ::Yeet::Core::ParseException("CBOR.encode: nesting too deep (" + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_DEPTH) + ") \xE2\x80\x94 a cyclic DataTree?");
        if (!node || node->_type == DataTree::NodeType::Null) { o.push_back(0xF6); return; }
        if (node->_type == DataTree::NodeType::Branch) {
            if (dt_is_array(node)) { head(o, 4, node->_children.size()); for (auto& [_, c] : node->_children) enc(c, o, depth + 1); }
            else { head(o, 5, node->_children.size()); for (auto& [k, c] : node->_children) { head(o, 3, k.size()); o.insert(o.end(), k.begin(), k.end()); enc(c, o, depth + 1); } }
            return;
        }
        int64_t iv; double fv; bool bv; uint64_t uv = 0;
        switch (dt_classify(node, iv, fv, bv, &uv)) {
            case DtScalar::Null: o.push_back(0xF6); return;
            case DtScalar::Bool: o.push_back(bv ? 0xF5 : 0xF4); return;
            case DtScalar::Int:
                if (iv >= 0) head(o, 0, static_cast<uint64_t>(iv));
                else head(o, 1, static_cast<uint64_t>(-1 - iv));
                return;
            case DtScalar::UInt: head(o, 0, uv); return;   // R-2
            case DtScalar::Float: o.push_back(0xFB); dt_put_f64(o, fv); return;
            default: head(o, 3, node->_leaf_value.size()); o.insert(o.end(), node->_leaf_value.begin(), node->_leaf_value.end()); return;
        }
    }
    // The argument of an item head. `indefOk`: whether this major type may be
    // indefinite-length (info 31). Info 28–30 are reserved (RFC 8949 §3); they used to
    // read as zero.
    static uint64_t read_len(const ::std::vector<uint8_t>& b, size_t& i, uint8_t info, bool& indef, bool indefOk = true) {
        indef = false;
        if (info < 24) return info;
        if (info == 24) return dt_be_get(b, i, 1);
        if (info == 25) return dt_be_get(b, i, 2);
        if (info == 26) return dt_be_get(b, i, 4);
        if (info == 27) return dt_be_get(b, i, 8);
        if (info == 31 && indefOk) { indef = true; return 0; }
        throw ::Yeet::Core::ParseException(info == 31 ? ::std::string("an indefinite length where none is allowed")
                                                      : "reserved additional information " + ::std::to_string((int)info));
    }
    // At a break (0xFF) inside an indefinite item? Running out of input instead is an error.
    static bool at_break(const ::std::vector<uint8_t>& b, size_t& i) {
        if (i >= b.size()) throw ::Yeet::Core::ParseException("unexpected end of input (an indefinite-length item is never closed)");
        if (b[i] == 0xFF) { i++; return true; }
        return false;
    }
    static DataTreePtr dec(const ::std::vector<uint8_t>& b, size_t& i) {
        detail::ParseDepthGuard _dg("CBOR");
        if (i >= b.size()) throw ::Yeet::Core::ParseException("unexpected end of input (a value is missing)");
        uint8_t c = b[i++];
        int major = c >> 5; uint8_t info = c & 0x1F; bool indef = false;
        switch (major) {
            case 0: { uint64_t v = read_len(b, i, info, indef, false); return dt_int_leaf(::std::to_string(v)); }
            case 1: {
                uint64_t v = read_len(b, i, info, indef, false);
                // CBOR negative integer = -1 - v. ADV-§5: for v >= 2^63 the result is
                // below INT64_MIN and the int64 cast overflows; format the exact value
                // from the 128-bit magnitude (v + 1) instead of wrapping.
                if (v <= static_cast<uint64_t>(INT64_MAX))
                    return dt_int_leaf(::std::to_string(-1 - static_cast<int64_t>(v)));
                unsigned __int128 mag = static_cast<unsigned __int128>(v) + 1;
                char buf[40]; int p = 40;
                do { buf[--p] = static_cast<char>('0' + static_cast<int>(mag % 10)); mag /= 10; } while (mag > 0);
                return dt_int_leaf("-" + ::std::string(buf + p, buf + 40));
            }
            case 2:
            case 3: {
                ::std::string s;
                uint64_t n = read_len(b, i, info, indef);
                if (indef) {
                    // Chunks of an indefinite string are definite strings of the SAME type
                    // (RFC 8949 §3.2.3); anything else used to be read as if it were one.
                    while (!at_break(b, i)) {
                        uint8_t cc = b[i++];
                        if ((cc >> 5) != major) throw ::Yeet::Core::ParseException("a chunk of an indefinite-length string has the wrong type");
                        bool id2; uint64_t cn = read_len(b, i, cc & 0x1F, id2, false);
                        s += dt_read_bytes(b, i, cn);
                    }
                } else s = dt_read_bytes(b, i, n);
                return major == 3 ? dt_text_leaf(s, "CBOR") : dt_leaf(s, DataTree::LeafKind::String);   // byte strings are kept raw
            }
            case 4: {
                auto a = ::std::make_shared<DataTree>(); a->_type = DataTree::NodeType::Branch; a->_is_array_hint = true;   //
                uint64_t n = read_len(b, i, info, indef);
                if (indef) { size_t k = 0; while (!at_break(b, i)) a->_set_child(::std::to_string(k++), dec(b, i)); }
                else {
                    // ADV-§5: a definite array of n items needs ≥ n bytes left.
                    if (n > detail::bytes_remaining(b, i))
                        throw ::Yeet::Core::ParseException("CBOR: array length exceeds input");
                    for (uint64_t k = 0; k < n; ++k) a->_set_child(::std::to_string(k), dec(b, i));
                }
                return a;
            }
            case 5: {
                auto m = ::std::make_shared<DataTree>(); m->_type = DataTree::NodeType::Branch;
                uint64_t n = read_len(b, i, info, indef);
                if (indef) { while (!at_break(b, i)) { auto k = dec(b, i); auto v = dec(b, i); m->_set_child(dt_key_str(k), v); } }
                else {
                    if (n > detail::bytes_remaining(b, i))
                        throw ::Yeet::Core::ParseException("CBOR: map length exceeds input");
                    for (uint64_t k = 0; k < n; ++k) { auto kk = dec(b, i); auto vv = dec(b, i); m->_set_child(dt_key_str(kk), vv); }
                }
                return m;
            }
            case 6: { bool id2; read_len(b, i, info, id2, false); return dec(b, i); }   // tag: decode the tagged item
            default: {   // major 7: simple values and floats
                if (info == 20) return dt_bool_leaf(false);
                if (info == 21) return dt_bool_leaf(true);
                if (info == 22 || info == 23) return dt_null();          // null, undefined
                if (info == 25) return dt_float_leaf(dt_get_f16(static_cast<uint16_t>(dt_be_get(b, i, 2))));
                if (info == 26) return dt_float_leaf(dt_get_f32(static_cast<uint32_t>(dt_be_get(b, i, 4))));
                if (info == 27) return dt_float_leaf(dt_get_f64(dt_be_get(b, i, 8)));
                // A break with nothing open, an unassigned simple value, a reserved code:
                // each used to decode as null.
                if (info == 31) throw ::Yeet::Core::ParseException("a break (0xFF) with no indefinite-length item open");
                throw ::Yeet::Core::ParseException("unsupported simple value (additional information " + ::std::to_string((int)info) + ")");
            }
        }
    }
};

}  // namespace Yeet::Foundation::Data

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP

