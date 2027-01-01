// Round-trip property: for a random tree T, decode(encode(T)) must equal T (compared as JSON text).
#include "yeet_foundation_data.h"
#include <random>
#include <cstdio>
#include <map>
using namespace Yeet::Foundation::Data;
static std::mt19937_64 rng(12345);
static std::string rstr(bool key) {
    static const char* pool[] = {"", "a", "key", "0", "1", "01", "true", "null", "1e3", "-0", "x y", "a.b", "a\"b", "a\\b", "line\nbreak", "tab\t", "é", "😀", "#c", "=", "[x]", "'q'", " lead", "trail ", "\x01", "\x7f", "nan", "inf", "+1", "0x10", "1979-05-27", "a,b", "\r\n", "<x>", "&amp;", "]]>", "-", "_"};
    std::string s = pool[rng() % (sizeof pool / sizeof *pool)];
    if (key && s.empty() && rng() % 4) s = "k";
    if (rng() % 5 == 0) s += pool[rng() % (sizeof pool / sizeof *pool)];
    return s;
}
static std::string rnum() {
    static const char* pool[] = {"0", "-0", "1", "-1", "42", "255", "256", "65535", "65536", "4294967295", "4294967296", "9223372036854775807", "-9223372036854775808", "18446744073709551615", "123456789012345678901234567890", "1.5", "-2.25", "1e3", "1E-7", "0.1", "3.141592653589793", "1e308", "1e999", "5e-324", "1.0", "100.0", "-0.0", "0e0"};
    return pool[rng() % (sizeof pool / sizeof *pool)];
}
static DataTreePtr gen(int depth) {
    int k = rng() % (depth > 3 ? 4 : 6);
    auto n = std::make_shared<DataTree>();
    switch (k) {
        case 0: n->_type = DataTree::NodeType::Leaf; n->_leaf_value = rstr(false); n->_leaf_kind = DataTree::LeafKind::String; break;
        case 1: n->_type = DataTree::NodeType::Leaf; n->_leaf_value = rnum(); n->_leaf_kind = DataTree::LeafKind::Number; break;
        case 2: n->_type = DataTree::NodeType::Leaf; n->_leaf_value = (rng() & 1) ? "true" : "false"; n->_leaf_kind = DataTree::LeafKind::Bool; break;
        case 3: n->_type = DataTree::NodeType::Null; break;
        case 4: { n->_type = DataTree::NodeType::Branch; int c = rng() % 4; for (int i = 0; i < c; ++i) n->_set_child(rstr(true), gen(depth + 1)); break; }
        case 5: { n->_type = DataTree::NodeType::Branch; int c = rng() % 4; n->_is_array_hint = true; for (int i = 0; i < c; ++i) n->_set_child(std::to_string(i), gen(depth + 1)); break; }
    }
    return n;
}
// canonical text: keys sorted, numbers by value — so "1e3" == "1000.0" and key order is ignored
static std::string canon(const DataTreePtr& n) {
    if (!n || n->_type == DataTree::NodeType::Null) return "null";
    if (n->_type == DataTree::NodeType::Leaf) {
        if (n->_leaf_kind == DataTree::LeafKind::Number) { bool dig = true; for (char c : n->_leaf_value) if (!(isdigit((unsigned char)c) || c == '-')) dig = false;
            if (dig) return "#" + (n->_leaf_value == "-0" ? std::string("0") : n->_leaf_value);
            char b[64]; snprintf(b, sizeof b, "#%.17g", strtod(n->_leaf_value.c_str(), nullptr) + 0.0); return b; }
        return (n->_leaf_kind == DataTree::LeafKind::Bool ? "b:" : "s:") + n->_leaf_value;
    }
    if (dt_is_array(n)) { std::string o = "["; for (auto& kv : n->_children) o += canon(kv.second) + ","; return o + "]"; }
    std::map<std::string, std::string> m; for (auto& kv : n->_children) m[kv.first] = canon(kv.second);
    std::string o = "{"; for (auto& kv : m) o += kv.first + "\x1f=" + kv.second + ","; return o + "}";
}
int main(int argc, char** argv) {
    int N = argc > 1 ? atoi(argv[1]) : 20000;
    struct F { const char* name; std::function<std::string(DataTreePtr)> rt; bool rootTable; };
    std::vector<F> fs = {
        {"JSON", [](DataTreePtr t) { return canon(JSON::parse(JSON::stringify(t))); }, false},
        {"MessagePack", [](DataTreePtr t) { return canon(MessagePack::decode(MessagePack::encode(t))); }, false},
        {"CBOR", [](DataTreePtr t) { return canon(CBOR::decode(CBOR::encode(t))); }, false},
        {"TOML", [](DataTreePtr t) { return canon(TOML::parse(TOML::stringify(t))); }, true},
    };
    for (auto& f : fs) {
        long same = 0, differ = 0, threw = 0; std::map<std::string, std::pair<long, std::string>> why;
        for (int i = 0; i < N; ++i) {
            DataTreePtr t = gen(0);
            if (f.rootTable) { auto r = std::make_shared<DataTree>(); r->_type = DataTree::NodeType::Branch; int c = 1 + rng() % 3; for (int k = 0; k < c; ++k) r->_set_child(rstr(true), gen(1)); t = r; }
            std::string before;
            try { before = canon(t); } catch (...) { continue; }
            try {
                std::string after = f.rt(t);
                if (after == before) ++same; else { ++differ; auto& w = why["DIFFERS"]; if (w.first++ < 1 || before.size() < w.second.size()) w.second = before + "   ->   " + after; }
            } catch (const Yeet::Core::Exception& e) { ++threw; std::string m = e.what(); m = m.substr(0, 46); auto& w = why[m]; if (w.first++ < 1 || before.size() < w.second.size()) w.second = before; }
        }
        printf("== %-12s same %ld, differs %ld, threw %ld\n", f.name, same, differ, threw);
        for (auto& [m, w] : why) { std::string ex = w.second.substr(0, 230); for (auto& c : ex) if ((unsigned char)c < 0x20) c = '?'; printf("   %6ld  %-46s e.g. %s\n", w.first, m.c_str(), ex.c_str()); }
    }
}
