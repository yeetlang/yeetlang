// Does a value keep its type when a tree is moved between formats?
#include "yeet_foundation_data.h"
#include <iostream>
using namespace Yeet::Foundation::Data;
int main() {
    const char* in = R"({"zip":"02134","flag":"true","nothing":"null","sci":"1e3","id":"9007199254740993","n":42,"ok":true})";
    auto t = JSON::parse(in);
    std::cout << "== strings that look like something else, sent through each binary format and back\n";
    std::cout << "   original JSON      : " << JSON::stringify(t.shared()) << "\n";
    std::cout << "   via MessagePack    : " << JSON::stringify(MessagePack::decode(MessagePack::encode(t.shared())).shared()) << "\n";
    std::cout << "   via CBOR           : " << JSON::stringify(CBOR::decode(CBOR::encode(t.shared())).shared()) << "\n";
    std::string toml = TOML::stringify(t.shared());
    std::cout << "   as TOML            : "; for (char c : toml) std::cout << (c == '\n' ? ';' : c); std::cout << "\n";
    std::cout << "   TOML read back     : " << JSON::stringify(TOML::parse(toml).shared()) << "\n";
    std::cout << "== TOML's own types\n";
    std::cout << "   a = \"true\" ; b = true ; c = \"42\" ; d = 42  ->  " << JSON::stringify(TOML::parse("a = \"true\"\nb = true\nc = \"42\"\nd = 42\n").shared()) << "\n";
    return 0;
}
