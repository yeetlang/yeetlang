// yeet_foundation_data.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_data.h"

namespace Yeet::Foundation::Data {

::Yeet::Core::NonNull<DataTree> DataTree::init() {   // null-safety A: always constructs
    auto dt = ::std::make_shared<DataTree>();
    dt->_type = NodeType::Branch;
    return dt;
}

// D-1: allocation-free check that `key` is the decimal form of `n`.
static bool _dec_is_index(const ::std::string& key, ::std::size_t n) {
    char buf[24]; int len = 0;
    if (n == 0) buf[len++] = '0';
    else { char tmp[24]; int t = 0; ::std::size_t v = n; while (v) { tmp[t++] = char('0' + v % 10); v /= 10; } while (t) buf[len++] = tmp[--t]; }
    return key.size() == (::std::size_t)len && ::std::memcmp(key.data(), buf, (::std::size_t)len) == 0;
}

DataTreePtr DataTree::_get_child(const ::std::string& key) const {
    if (_type != NodeType::Branch) return nullptr;
    auto it = _child_map.find(key);
    if (it != _child_map.end()) return it->second.ptr;
    // D-1: an array built via the map-free fast path keeps _child_map empty;
    // resolve a numeric key positionally against _children.
    if (_is_array_hint && _child_map.empty() && !_children.empty()) {
        if (!key.empty()) {
            bool digits = true; for (char c : key) if (c < '0' || c > '9') { digits = false; break; }
            if (digits && (key.size() == 1 || key[0] != '0')) {
                ::std::size_t idx = 0; bool ovf = false;
                for (char c : key) { idx = idx * 10 + (::std::size_t)(c - '0'); if (idx > _children.size()) { ovf = true; break; } }
                if (!ovf && idx < _children.size() && _children[idx].first == key) return _children[idx].second;
            }
        }
    }
    return nullptr;
}

void DataTree::_set_child(const ::std::string& key, DataTreePtr child) {
    _ensure_branch();
    // D-1: sequential array append without touching _child_map. The array decoders
    // (parse_array, dec_array, …) call us with keys "0","1","2",… in order; for an
    // array node whose map is still empty, a key equal to the current size is a pure
    // append — push to _children and skip the hash insert entirely.
    if (_is_array_hint && _child_map.empty()) {
        if (_dec_is_index(key, _children.size())) {
            if (detail::parse_depth() > 0
                    && _children.size() >= YEET_FOUNDATION_DATA_PARSE_MAX_CHILDREN) {
                throw ::Yeet::Core::ParseException(
                    "too many children in one container (max "
                    + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_CHILDREN) + ")");
            }
            _children.push_back({key, child});
            return;
        }
        // in-range positional update while still map-free
        if (!_children.empty() && !key.empty()) {
            bool digits = true; for (char c : key) if (c < '0' || c > '9') { digits = false; break; }
            if (digits && (key.size() == 1 || key[0] != '0')) {
                ::std::size_t idx = 0; bool ovf = false;
                for (char c : key) { idx = idx * 10 + (::std::size_t)(c - '0'); if (idx >= _children.size()) { ovf = (idx > _children.size()); break; } }
                if (!ovf && idx < _children.size() && _children[idx].first == key) { _children[idx].second = child; return; }
            }
        }
        // anything else (out-of-order, non-numeric, object key): materialize the map
        // from _children, then take the ordinary path below.
        _child_map.clear();
        for (::std::size_t m = 0; m < _children.size(); ++m)
            _child_map[_children[m].first] = ChildSlot{_children[m].second, m};
    }
    auto it = _child_map.find(key);
    if (it != _child_map.end()) {
        it->second.ptr = child;                       // ADV-§1: O(1) update via stored index
        _children[it->second.idx].second = child;
    } else {
        // ADV-§1: while a decoder is running (parse_depth > 0), cap the number of
        // siblings one container may accrue, so a single untrusted object/array
        // can't allocate an unbounded number of nodes. Programmatic construction
        // (parse_depth == 0) is deliberately left unbounded.
        if (detail::parse_depth() > 0
                && _children.size() >= YEET_FOUNDATION_DATA_PARSE_MAX_CHILDREN) {
            throw ::Yeet::Core::ParseException(
                "too many children in one container (max "
                + ::std::to_string(YEET_FOUNDATION_DATA_PARSE_MAX_CHILDREN) + ")");
        }
        _child_map[key] = ChildSlot{child, _children.size()};
        _children.push_back({key, child});
    }
}

void DataTree::_remove_child(const ::std::string& key) {
    // D-1: a fast-path array keeps _child_map empty; give it map semantics first.
    if (_is_array_hint && _child_map.empty() && !_children.empty())
        for (::std::size_t m = 0; m < _children.size(); ++m)
            _child_map[_children[m].first] = ChildSlot{_children[m].second, m};
    if (!_child_map.erase(key)) return;   // nothing removed → indices still valid
    _children.erase(::std::remove_if(_children.begin(), _children.end(),
        [&](const ::std::pair<::std::string, DataTreePtr>& p) { return p.first == key; }), _children.end());
    // ADV-§1: erasing shifts later positions — reindex the slot map. Removal is
    // off the decoder hot path (parsing only inserts), so this O(n) is fine.
    for (::std::size_t i = 0; i < _children.size(); ++i) _child_map[_children[i].first].idx = i;
}

::std::vector<::std::string> DataTree::_split_path(const ::std::string& path) {
    ::std::vector<::std::string> parts;
    ::std::string seg;
    for (char c : path) {
        if (c == '.') { if (!seg.empty()) { parts.push_back(seg); seg.clear(); } }
        else seg += c;
    }
    if (!seg.empty()) parts.push_back(seg);
    return parts;
}

DataTreePtr DataTree::at(const ::std::string& path) const {
    // ADV-§3: an exact literal child key wins over path interpretation. Without
    // this, `at:"a.b"` always navigated a->b and silently shadowed a genuine
    // top-level key "a.b" (reachable only via childKey:), which let an untrusted
    // document redirect a lookup. The exact key is tried first; only if there is
    // no such child do we fall back to splitting on '.' and navigating. The empty
    // string, previously unreachable via at:, now resolves to a literal "" key.
    if (_type == NodeType::Branch) {
        if (auto direct = _get_child(path)) return direct;
    }
    auto parts = _split_path(path);
    const DataTree* cur = this;
    for (size_t i = 0; i < parts.size(); i++) {
        if (cur->_type != NodeType::Branch) return nullptr;
        auto child = cur->_get_child(parts[i]);
        if (!child) return nullptr;
        if (i == parts.size() - 1) return child;
        cur = child.get();
    }
    return nullptr;
}

::std::optional<::std::string> DataTree::stringValue() const {
    if (_type != NodeType::Leaf) return ::std::nullopt;
    return _leaf_value;
}

::std::optional<int64_t> DataTree::intValue() const {
    if (_type != NodeType::Leaf) return ::std::nullopt;
    try { size_t pos; auto v = ::std::stoll(_leaf_value, &pos); if (pos == _leaf_value.size()) return v; } catch (...) {}
    return ::std::nullopt;
}

::std::optional<double> DataTree::floatValue() const {
    if (_type != NodeType::Leaf) return ::std::nullopt;
    try { size_t pos; auto v = ::std::stod(_leaf_value, &pos); if (pos == _leaf_value.size()) return v; } catch (...) {}
    return ::std::nullopt;
}

::std::optional<bool> DataTree::boolValue() const {
    if (_type != NodeType::Leaf) return ::std::nullopt;
    if (_leaf_value == "true") return true;
    if (_leaf_value == "false") return false;
    return ::std::nullopt;
}

// Third -12-05 (P-1, P-4, P-5). Where a path's value goes — shared by set:to:,
// the typed setters, setNull: and remove:. Returns the node that holds the last key, and
// that key.
//   * A direct child whose key IS the whole path wins, as it does for at: (P-4). With a
//     document key "a.b", set:"a.b" used to create a -> b beside it while at:"a.b" went
//     on answering the old value.
//   * A path with no segments ("" or ".") names the literal key, as at: reads it (P-5);
//     it used to be dropped without a word.
//   * A segment that is already a value cannot be walked through (P-1): set a = "x", then
//     set a.b = "y" hung "y" on the value where nothing could reach it — at:"a.b" was nil
//     and JSON wrote {"a":"x"}. It raises now, naming the segment.
DataTree* DataTree::_parent_for(const ::std::string& path, ::std::string& lastKey, bool create) {
    if (_type == NodeType::Leaf)
        throw ::Yeet::Core::Exception("DataTree: this node is a value (\"" + _leaf_value.substr(0, 40) + "\"); it has no keys to set or remove");
    auto parts = _split_path(path);
    if (parts.size() <= 1 || (_type == NodeType::Branch && _get_child(path))) {
        lastKey = (parts.size() == 1 && !(_type == NodeType::Branch && _get_child(path))) ? parts[0] : path;
        if (create) _ensure_branch();
        return this;
    }
    if (create) _ensure_branch();
    DataTree* cur = this;
    for (size_t i = 0; i + 1 < parts.size(); i++) {
        auto child = cur->_get_child(parts[i]);
        if (!child) {
            if (!create) return nullptr;
            child = ::std::make_shared<DataTree>();
            child->_type = NodeType::Branch;
            cur->_set_child(parts[i], child);
        }
        if (child->_type == NodeType::Leaf) {
            if (!create) return nullptr;
            throw ::Yeet::Core::Exception("DataTree: cannot set '" + path + "': '" + parts[i] + "' is a value, not a branch");
        }
        cur = child.get();
        if (create) cur->_ensure_branch();
    }
    lastKey = parts.back();
    return cur;
}
void DataTree::set_to(const ::std::string& path, const ::std::string& value) {
    ::std::string key;
    DataTree* parent = _parent_for(path, key, true);
    parent->_set_child(key, ::std::make_shared<DataTree>(value));
}
void DataTree::remove(const ::std::string& path) {
    if (_type != NodeType::Branch) return;
    ::std::string key;
    DataTree* parent = _parent_for(path, key, false);
    if (!parent || parent->_type != NodeType::Branch) return;
    // P-2: taking an item out of a list closes the gap. It used to leave keys 0, 2 — which
    // made the list a map ({"0":…,"2":…}) — and the next append: then wrote key "2" again,
    // replacing the last item.
    const bool wasList = parent->_is_array_hint && parent->_get_child(key) != nullptr;
    parent->_remove_child(key);
    if (wasList) {
        bool numbered = true;
        for (auto& kv : parent->_children) { if (kv.first.empty() || kv.first.find_first_not_of("0123456789") != ::std::string::npos) { numbered = false; break; } }
        if (numbered) {
            auto items = parent->_children;
            parent->_children.clear(); parent->_child_map.clear();
            for (size_t i = 0; i < items.size(); ++i) {
                parent->_child_map[::std::to_string(i)] = ChildSlot{items[i].second, i};
                parent->_children.push_back({::std::to_string(i), items[i].second});
            }
        }
    }
}
// P-3: append… is for lists. On a value the item was hung where nothing could reach it;
// on a map with keys it became one more key, named after the count.
void DataTree::appendChild(DataTreePtr child) {
    if (_type == NodeType::Leaf)
        throw ::Yeet::Core::Exception("DataTree: cannot append to a value (\"" + _leaf_value.substr(0, 40) + "\"); append works on a list");
    _ensure_branch();
    if (_children.empty()) _is_array_hint = true;
    else if (!_is_array_hint)
        throw ::Yeet::Core::Exception("DataTree: cannot append to a map (it has keys); append works on a list");
    _set_child(::std::to_string(count()), child);
}
int64_t DataTree::countAt(const ::std::string& path) const {
    if (path.empty()) { return _type == NodeType::Branch ? static_cast<int64_t>(_children.size()) : 0; }
    auto node = at(path);
    if (!node || node->_type != NodeType::Branch) return 0;
    return static_cast<int64_t>(node->_children.size());
}

::std::vector<::std::string> DataTree::keysAt(const ::std::string& path) const {
    ::std::vector<::std::string> result;
    auto node = at(path);
    if (!node || node->_type != NodeType::Branch) return result;
    for (auto& p : node->_children) result.push_back(p.first);
    return result;
}

::std::vector<DataTreePtr> DataTree::childrenAt(const ::std::string& path) const {
    ::std::vector<DataTreePtr> result;
    auto node = at(path);
    if (!node || node->_type != NodeType::Branch) return result;
    for (auto& p : node->_children) result.push_back(p.second);
    return result;
}

::std::vector<DataTreePtr> DataTree::children() const {
    ::std::vector<DataTreePtr> result;
    if (_type != NodeType::Branch) return result;
    for (auto& p : _children) result.push_back(p.second);
    return result;
}

::std::vector<::std::string> DataTree::keys() const {
    ::std::vector<::std::string> result;
    if (_type != NodeType::Branch) return result;
    for (auto& p : _children) result.push_back(p.first);
    return result;
}

int64_t DataTree::count() const {
    if (_type != NodeType::Branch) return 0;
    return static_cast<int64_t>(_children.size());
}

DataTreePtr DataTree::attribute(const ::std::string& name) const {
    auto it = _attributes.find(name);
    if (it == _attributes.end()) return nullptr;
    return ::std::make_shared<DataTree>(it->second);
}

::std::string DataTree::describe() const {
    if (_type == NodeType::Leaf) return "DataTree(leaf: \"" + _leaf_value + "\")";
    if (_type == NodeType::Branch) return "DataTree(branch: " + ::std::to_string(_children.size()) + " children)";
    return "DataTree(null)";
}

}  // namespace Yeet::Foundation::Data
