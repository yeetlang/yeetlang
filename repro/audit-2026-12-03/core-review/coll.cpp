// Model test: YeetMap and YeetSet against a plain reference (a vector in insertion order),
// random operations, under ASan/UBSan.
#include "yeet_core.h"
#include <random>
#include <cstdio>
#include <algorithm>
using namespace Yeet::Core;
int main(int argc, char** argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 2000;
    std::mt19937_64 rng(99);
    long ops = 0, bad = 0;
    for (long r = 0; r < rounds && !bad; ++r) {
        YeetMap<std::string, int64_t> m; std::vector<std::pair<std::string, int64_t>> ref;
        YeetSet<int64_t> s; std::vector<int64_t> sref;
        int keyspace = 1 + rng() % 40;
        for (int step = 0; step < 400 && !bad; ++step, ++ops) {
            std::string k = "k" + std::to_string(rng() % keyspace); int64_t v = (int64_t)(rng() % 1000); int64_t e = (int64_t)(rng() % keyspace);
            auto find = [&](const std::string& key) { return std::find_if(ref.begin(), ref.end(), [&](auto& p) { return p.first == key; }); };
            switch (rng() % 9) {
                case 0: case 1: case 2: { m.set_to(k, v); auto it = find(k); if (it == ref.end()) ref.push_back({k, v}); else it->second = v; break; }
                case 3: case 4: { auto got = m.remove(k); auto it = find(k); bool had = it != ref.end(); if (got.has_value() != had || (had && *got != it->second)) bad = 1; if (had) ref.erase(it); break; }
                case 5: { auto got = m.get(k); auto it = find(k); if (got.has_value() != (it != ref.end()) || (got && *got != it->second)) bad = 2; break; }
                case 6: { YeetMap<std::string, int64_t> o; int n = rng() % 5; for (int i = 0; i < n; ++i) { std::string ok = "k" + std::to_string(rng() % keyspace); int64_t ov = rng() % 1000; o.set_to(ok, ov); }
                          m.merge(o); for (auto& en : o.get_entries()) { auto it = find(en.key); if (it == ref.end()) ref.push_back({en.key, en.value}); else it->second = en.value; } break; }
                case 7: { if (rng() % 30 == 0) { m.removeAll(); ref.clear(); } else { YeetMap<std::string, int64_t> copy = m; m = copy; m.merge(m); } break; }
                case 8: { if (rng() & 1) { s.add(e); if (std::find(sref.begin(), sref.end(), e) == sref.end()) sref.push_back(e); }
                          else { bool got = s.remove(e); auto it = std::find(sref.begin(), sref.end(), e); if (got != (it != sref.end())) bad = 5; if (it != sref.end()) sref.erase(it); } break; }
            }
            auto keys = m.get_keys(); auto vals = m.get_values();
            if (keys.size() != ref.size() || vals.size() != ref.size() || (size_t)m.get_count() != ref.size() || m.get_isEmpty() != ref.empty()) bad = 3;
            for (size_t i = 0; !bad && i < ref.size(); ++i) if (keys[i] != ref[i].first || vals[i] != ref[i].second || !m.containsKey(ref[i].first)) bad = 4;
            auto arr = s.toArray();
            if (arr != sref || (size_t)s.get_count() != sref.size()) bad = 6;
            for (int64_t x : sref) if (!s.contains(x)) bad = 7;
        }
        if (bad) printf("MISMATCH kind %ld in round %ld\n", bad, r);
    }
    // set algebra against the obvious definitions
    for (int r = 0; r < 2000 && !bad; ++r) {
        YeetSet<int64_t> a, b; std::vector<int64_t> ra, rb;
        for (int i = 0, n = rng() % 12; i < n; ++i) { int64_t x = rng() % 15; a.add(x); if (std::find(ra.begin(), ra.end(), x) == ra.end()) ra.push_back(x); if (rng() % 4 == 0) { a.remove(x); ra.erase(std::find(ra.begin(), ra.end(), x)); } }
        for (int i = 0, n = rng() % 12; i < n; ++i) { int64_t x = rng() % 15; b.add(x); if (std::find(rb.begin(), rb.end(), x) == rb.end()) rb.push_back(x); }
        auto has = [](const std::vector<int64_t>& v, int64_t x) { return std::find(v.begin(), v.end(), x) != v.end(); };
        std::vector<int64_t> un = ra, in, df; for (auto x : rb) if (!has(un, x)) un.push_back(x);
        for (auto x : ra) { if (has(rb, x)) in.push_back(x); else df.push_back(x); }
        bool sub = std::all_of(ra.begin(), ra.end(), [&](int64_t x) { return has(rb, x); });
        if (a.union_op(b).toArray() != un || a.intersection(b).toArray() != in || a.difference(b).toArray() != df || a.isSubset(b) != sub || b.isSuperset(a) != sub) { bad = 8; printf("SET ALGEBRA MISMATCH round %d\n", r); }
    }
    printf("%ld operations over %ld maps and sets, then 2000 set-algebra cases: %s\n", ops, rounds, bad ? "MISMATCH" : "all agree with the reference");
    return bad ? 1 : 0;
}
