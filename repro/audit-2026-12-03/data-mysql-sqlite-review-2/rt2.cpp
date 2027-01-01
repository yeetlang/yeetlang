#include "yeet_foundation_data.h"
#include <cstdio>
#include <functional>
using namespace Yeet::Foundation::Data;
int main() {
    const char* docs[] = {
        "0","-0","1e3","1E-7","5e-324","1e308","1e999","1.0","100.0","-0.0","0e0","0.1","3.141592653589793","18446744073709551615","9223372036854775807","-9223372036854775808","123456789012345678901234567890","4294967296",
        "[]","{}","[[]]","[{}]","{\"a\":[]}","{\"a\":{}}","null","[null]","{\"a\":null}","[1,[2,3]]","[[1],[2]]","[{\"a\":1},{\"b\":[{\"c\":1}]}]","{\"a\":[[{}]]}","{\"a\":[{},1]}",
        "{\"\":1}","{\"a.b\":1}","{\"a b\":1}","{\"\\r\\n\":1}","{\"k\":\"line\\nbreak\"}","{\"k\":\"\\u0001\"}","{\"k\":\"\\u007f\"}","{\"0\":1}","{\"0\":1,\"1\":2}","{\"1\":1}","{\"k\":\"a\\\"b\\\\c\"}","{\"k\":\"'''\"}","{\"é\":\"😀\"}","{\"a\":{\"0\":\"x\"}}"};
    struct F { const char* name; std::function<std::string(DataTreePtr)> rt; };
    F fs[] = {
        {"MsgPack", [](DataTreePtr t) { return JSON::stringify(MessagePack::decode(MessagePack::encode(t))); }},
        {"CBOR", [](DataTreePtr t) { return JSON::stringify(CBOR::decode(CBOR::encode(t))); }},
        {"TOML", [](DataTreePtr t) { return JSON::stringify(TOML::parse(TOML::stringify(t))); }},
        {"JSON", [](DataTreePtr t) { return JSON::stringify(JSON::parse(JSON::stringify(t))); }}};
    for (auto d : docs) for (auto& f : fs) {
        bool tomlOk = d[0] == '{';
        if (std::string(f.name) == "TOML" && !tomlOk) continue;
        auto t = JSON::parse(d); std::string before = JSON::stringify(t), after;
        try { after = f.rt(t); } catch (const Yeet::Core::Exception& e) { after = std::string("THROWS ") + e.what(); }
        if (after != before) printf("%-8s %-34s -> %s\n", f.name, before.c_str(), after.substr(0, 110).c_str());
    }
    // what TOML text is written
    for (auto d : {"{\"a\":null}", "{\"a\":[1,[2,3]]}", "{\"a\":[{},1]}", "{\"a.b\":1,\"\":2}", "{\"k\":\"line\\nbreak\"}", "{\"a\":[[{}]]}", "{\"a\":{}}"}) {
        std::string o; try { o = TOML::stringify(JSON::parse(d)); } catch (const Yeet::Core::Exception& e) { o = std::string("THROWS ") + e.what(); }
        for (auto& c : o) if (c == '\n') c = '|';
        printf("TOML text of %-24s : %s\n", d, o.c_str());
    }
}
