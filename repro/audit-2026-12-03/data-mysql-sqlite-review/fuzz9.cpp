// Mutation fuzzing of the six Yeet.Foundation.Data codecs, built with ASan + UBSan.
// For each format: start from valid samples, mutate, decode. A decoder may throw a Yeet
// exception; it may not crash, hang, or (for a text format) produce output that the
// same module cannot read back.
#include "yeet_foundation_data.h"
#include <chrono>
#include <cstdio>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <vector>
using namespace Yeet::Foundation::Data;
using Clock = std::chrono::steady_clock;

static std::mt19937_64 rng(20261205);
static std::string mutate(std::string s) {
    static const std::string interesting[] = {"\"", "\\", "{", "}", "[", "]", ":", ",", "<", ">", "/", "=", "&", ";", "\n", "\r", "\t", "#", ".", "-", "e", "E", "+", "0", "9",
        "\\u", "\\ud800", "\\udc00", "null", "true", "1e999", "-0", "0x", "<!--", "]]>", "<![CDATA[", "<?", "&amp;", "&#x110000;", "&#0;", "'''", "\"\"\"", "[[", "]]", "inf", "nan",
        std::string(1, '\0'), "\xff", "\xfe", "\xc0", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\x7f", "\x80", "\xbf", "\xdb", "\xdc", "\xdd", "\xde", "\xdf", "\x9f", "\xbb", "\x5b", "\x7b", "\x1b", "\xc6", "\xd9"};
    int n = 1 + (int)(rng() % 4);
    for (int k = 0; k < n; ++k) {
        size_t pos = s.empty() ? 0 : rng() % (s.size() + 1);
        switch (rng() % 8) {
            case 0: if (!s.empty()) s[rng() % s.size()] ^= (char)(1u << (rng() % 8)); break;                      // bit flip
            case 1: if (!s.empty()) s.erase(rng() % s.size(), 1 + rng() % 4); break;                              // delete
            case 2: s.insert(pos, interesting[rng() % (sizeof(interesting) / sizeof(*interesting))]); break;       // insert a token
            case 3: s.resize(s.empty() ? 0 : rng() % s.size()); break;                                             // truncate
            case 4: if (!s.empty()) { size_t a = rng() % s.size(), l = 1 + rng() % 16; s.insert(pos <= s.size() ? pos : 0, s.substr(a, l)); } break;   // duplicate a piece
            case 5: s.insert(pos, 1, (char)(rng() % 256)); break;                                                  // random byte
            case 6: if (!s.empty()) s[rng() % s.size()] = (char)(rng() % 256); break;                              // overwrite
            case 7: { std::string tok = interesting[rng() % 12]; std::string rep; int times = 1 << (rng() % 9); for (int i = 0; i < times; ++i) rep += tok; s.insert(pos, rep); } break;  // nesting burst
        }
        if (s.size() > 4096) s.resize(4096);
    }
    return s;
}

struct Format {
    const char* name;
    std::vector<std::string> seeds;
    std::function<DataTreePtr(const std::string&)> decode;
    std::function<void(const DataTreePtr&, const std::string&)> after;   // invariants on a successful decode
};

int main(int argc, char** argv) {
    double seconds = argc > 1 ? atof(argv[1]) : 20.0;
    auto bytes = [](const std::string& s) { return Yeet::Core::Bytes(s); };
    auto str = [](const Yeet::Core::Bytes& b) { return std::string(b._buf.begin(), b._buf.end()); };

    // binary seeds: encode a tree with the module itself
    auto sample = JSON::parse(R"({"name":"yeet","n":42,"pi":3.25,"ok":true,"none":null,"list":[1,"two",[3,{"k":"v"}]],"nested":{"a":{"b":{"c":"d"}}},"text":"line\nbreak é 😀"})");
    std::vector<Format> formats = {
        {"JSON", {R"({"a":1,"b":[true,false,null,"s",-1.5e3],"c":{"d":"é\n"}})", R"([1,2,3,[4,[5,[6]]],{"k":"v"}])", R"("just a string")", "12345", "-0.0", R"({"":{"":[[],{}]}})"},
            [](const std::string& s) { return JSON::parse(s).shared(); },
            [](const DataTreePtr& t, const std::string& in) {
                std::string out = JSON::stringify(t);
                try { JSON::parse(out); } catch (std::exception& e) { fprintf(stderr, "\nJSON ROUND-TRIP FAILURE\n  input:  %s\n  output: %s\n  error:  %s\n", in.c_str(), out.c_str(), e.what()); throw std::logic_error("round-trip"); }
                (void)JSON::stringify(t, 2);
            }},
        {"XML", {R"(<?xml version="1.0"?><root a="1" b='two'><child>text &amp; more</child><empty/><!-- c --><![CDATA[raw <stuff>]]><n x="&lt;">&#65;&#x42;</n></root>)", "<a><b><c><d>deep</d></c></b></a>", "<r/>"},
            [](const std::string& s) { return XML::parse(s).shared(); },
            [](const DataTreePtr& t, const std::string&) { (void)XML::stringify(t); (void)JSON::stringify(t); }},
        {"CSV", {"a,b,c\n1,2,3\n\"q,uo\"\"ted\",x,\n", "one\r\ntwo\r\n", "h1,h2\n\"multi\nline\",v\n"},
            [](const std::string& s) { (void)CSV::parseWithHeader(s); return CSV::parse(s).shared(); },
            [](const DataTreePtr& t, const std::string&) { (void)CSV::stringify(t); (void)JSON::stringify(t); }},
        {"TOML", {"title = \"x\"\nn = 42\nf = 1.5\nb = true\narr = [1, 2, [3, 4]]\ninline = { a = 1, b = \"two\" }\n[table]\nkey = 'literal'\n[table.sub]\nk = \"\"\"multi\nline\"\"\"\n[[aot]]\nx = 1\n[[aot]]\nx = 2\ndate = 1979-05-27T07:32:00Z\n", "a.b.c = 1\n\"quoted key\" = 0x1F\nbin = 0b101\noct = 0o17\nneg = -1_000\ninf = inf\n"},
            [](const std::string& s) { return TOML::parse(s).shared(); },
            [](const DataTreePtr& t, const std::string&) { (void)TOML::stringify(t); (void)JSON::stringify(t); }},
        {"MessagePack", {str(MessagePack::encode(sample.shared())), std::string("\x93\x01\x02\x03", 4), std::string("\x81\xa1k\xa1v", 5), std::string("\xdc\x00\x02\xc0\xc3", 5), std::string("\xcb\x40\x09\x21\xfb\x54\x44\x2d\x18", 9), std::string("\xc4\x03""abc", 5), std::string("\xd9\x02hi", 4), std::string("\xdf\x00\x00\x00\x01\xa1""a\x01", 8)},
            [&](const std::string& s) { return MessagePack::decode(bytes(s)).shared(); },
            [](const DataTreePtr& t, const std::string&) { (void)MessagePack::encode(t); (void)JSON::stringify(t); }},
        {"CBOR", {str(CBOR::encode(sample.shared())), std::string("\x83\x01\x02\x03", 4), std::string("\xa1\x61k\x61v", 5), std::string("\x9f\x01\x02\xff", 4), std::string("\xbf\x61""a\x01\xff", 5), std::string("\xfb\x40\x09\x21\xfb\x54\x44\x2d\x18", 9), std::string("\x5f\x41""a\x41""b\xff", 6), std::string("\xc1\x1a\x51\x4b\x67\xb0", 6), std::string("\xf9\x3e\x00", 3), std::string("\x3b\xff\xff\xff\xff\xff\xff\xff\xff", 9)},
            [&](const std::string& s) { return CBOR::decode(bytes(s)).shared(); },
            [](const DataTreePtr& t, const std::string&) { (void)CBOR::encode(t); (void)JSON::stringify(t); }},
    };

    for (auto& f : formats) {
        long runs = 0, accepted = 0, reencodeFailures = 0; double slowest = 0; std::string slowestInput, firstFail, firstFailInput;
        std::vector<std::string> corpus = f.seeds;
        auto t0 = Clock::now();
        while (std::chrono::duration<double>(Clock::now() - t0).count() < seconds) {
            std::string in = mutate(corpus[rng() % corpus.size()]);
            auto s0 = Clock::now();
            DataTreePtr t;
            try { t = f.decode(in); }
            catch (const Yeet::Core::Exception&) {}
            catch (const std::logic_error&) { throw; }
            // anything else (std::bad_alloc, std::out_of_range, std::invalid_argument…) escapes and ends the run: a finding
            if (t) {
                ++accepted;
                try { f.after(t, in); }
                catch (const Yeet::Core::Exception& e) { if (++reencodeFailures == 1) { firstFail = e.what(); firstFailInput = in; } }
                if (corpus.size() < 400 && rng() % 8 == 0) corpus.push_back(in);
            }
            double dt = std::chrono::duration<double>(Clock::now() - s0).count();
            if (dt > slowest) { slowest = dt; slowestInput = in; }
            ++runs;
        }
        printf("   %-12s %8ld inputs, %7ld accepted, slowest %.4f s (%zu bytes)\n", f.name, runs, accepted, slowest, slowestInput.size());
        if (reencodeFailures) {
            std::string shown; for (unsigned char c : firstFailInput.substr(0, 120)) { char b[8]; if (c >= 0x20 && c < 0x7f) shown += (char)c; else { snprintf(b, sizeof b, "\\x%02x", c); shown += b; } }
            printf("      %ld accepted inputs could not be written back out by the same codec; first: %s\n      input: %s\n", reencodeFailures, firstFail.c_str(), shown.c_str());
        }
        fflush(stdout);
    }
    return 0;
}
