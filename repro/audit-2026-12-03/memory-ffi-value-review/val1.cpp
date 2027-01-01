// Value invariants over edge numbers and strings, under UBSan:
//   a == b  =>  hash(a) == hash(b);  == is transitive;  < is a strict order consistent with ==;
//   no operator has undefined behaviour (each either answers or raises).
#include "yeet_core.h"
#include <cstdio>
#include <cmath>
#include <climits>
#include <vector>
#include <map>
using namespace Yeet::Core;
int main() {
    std::vector<Value> vs;
    const int64_t ints[] = {0, 1, -1, 2, 63, 64, 65, -64, 255, 1LL << 31, 1LL << 32, (1LL << 53) - 1, 1LL << 53, (1LL << 53) + 1, (1LL << 53) + 2,
                            -(1LL << 53) - 1, 1LL << 62, INT64_MAX - 1, INT64_MAX, INT64_MIN, INT64_MIN + 1, 9223372036854774784LL, -9223372036854774784LL, 9200000000000000000LL};
    const double floats[] = {0.0, -0.0, 1.0, -1.0, 0.5, 1e300, -1e300, 9007199254740992.0, 9007199254740994.0, 9223372036854775807.0, -9223372036854775808.0,
                             1.8446744073709552e19, 9223372036854774784.0, -9223372036854774784.0, 9.2e18, 9007199254740993.5 - 0.5, 2.5, -2.5, INFINITY, -INFINITY, NAN, 5e-324, 2.0, 63.0, 64.0};
    for (auto i : ints) vs.push_back(Value(i));
    for (auto f : floats) vs.push_back(Value::from(f));
    vs.push_back(Value(true)); vs.push_back(Value(false)); vs.push_back(Value());
    for (const char* s : {"", "a", "ab", "fourteen bytes", "fifteen bytes!!", "a much longer string than the inline form holds"}) vs.push_back(Value::from(s));
    vs.push_back(Value::from(std::string("a\0b", 3))); vs.push_back(Value::from(std::string("a\0c", 3)));
    std::map<std::string, int> bad; std::map<std::string, std::string> first;
    auto note = [&](const char* what, const Value& a, const Value& b) { if (bad[what]++ == 0) first[what] = "(" + std::string(a.typeName()) + " " + a.toString() + ") vs (" + b.typeName() + " " + b.toString() + ")"; };
    auto lt = [](const Value& a, const Value& b, bool& ok) { try { ok = true; return a < b; } catch (const Exception&) { ok = false; return false; } };
    long ops = 0, raised = 0;
    for (auto& a : vs) for (auto& b : vs) {
        if (a == b && a.hash() != b.hash()) note("a == b but hash(a) != hash(b)", a, b);
        if ((a == b) != (b == a)) note("== is not symmetric", a, b);
        bool ok1, ok2; bool l = lt(a, b, ok1), g = lt(b, a, ok2);
        if (ok1 && ok2) { if (l && g) note("a < b and b < a", a, b); if (a == b && (l || g)) note("a == b and also a < b", a, b);
            if (a.isNumber() && b.isNumber() && !(a == b) && !l && !g && !std::isnan(a.asFloat()) && !std::isnan(b.asFloat())) note("numbers neither equal nor ordered", a, b); }
        for (auto& c : vs) if (a == b && b == c && !(a == c)) note("== is not transitive", a, c);
        // against exact arithmetic: both numbers as long double (64-bit mantissa: every Int and every double exactly)
        if (a.isNumber() && b.isNumber() && ok1) { long double x = a.tag == Value::Tag::Int ? (long double)a.asInt() : (long double)a.asFloat(), y = b.tag == Value::Tag::Int ? (long double)b.asInt() : (long double)b.asFloat();
            if ((a == b) != (x == y)) note("== differs from exact arithmetic", a, b); if (l != (x < y)) note("< differs from exact arithmetic", a, b);
            if ((a <= b) != (x <= y) || (a > b) != (x > y) || (a >= b) != (x >= y)) note("<= / > / >= differ from exact arithmetic", a, b); }
        for (int op = 0; op < 12; ++op) { ++ops; try { switch (op) {
            case 0: (void)(a + b); break; case 1: (void)(a - b); break; case 2: (void)(a * b); break; case 3: (void)(a / b); break; case 4: (void)(a % b); break;
            case 5: (void)(a << b); break; case 6: (void)(a >> b); break; case 7: (void)(a & b); break; case 8: (void)(-a); break; case 9: (void)(~a); break;
            case 10: (void)yeet_int_shl_wrapping(a, b); break; case 11: (void)yeet_int_shr_wrapping(a, b); break; } } catch (const Exception&) { ++raised; } }
    }
    printf("   %zu values, %ld operator applications (%ld raised a Yeet exception)\n", vs.size(), ops, raised);
    if (bad.empty()) printf("   every invariant held\n");
    for (auto& kv : bad) printf("   BROKEN: %-36s %4d pair(s); first: %s\n", kv.first.c_str(), kv.second, first[kv.first].c_str());
}
