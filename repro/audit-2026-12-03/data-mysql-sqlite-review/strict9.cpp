// What do the decoders accept that their formats forbid?
#include "yeet_foundation_data.h"
#include <iostream>
#include <string>
#include <vector>
using namespace Yeet::Foundation::Data;
static std::string show(const std::string& s) { std::string o; for (unsigned char c : s) { char b[8]; if (c >= 0x20 && c < 0x7f) o += (char)c; else { snprintf(b, sizeof b, "\\x%02x", c); o += b; } } return o; }
template <class F> static void probe(const char* fmt, const std::vector<std::pair<std::string, const char*>>& cases, F decode) {
    std::cout << "== " << fmt << ": inputs the format does not allow\n";
    for (auto& c : cases) {
        std::string out;
        try { auto t = decode(c.first); out = "ACCEPTED -> " + show(JSON::stringify(t).substr(0, 70)); }
        catch (std::exception& e) { out = "refused"; }
        printf("   %-34s %-44s %s\n", c.second, show(c.first).substr(0, 44).c_str(), out.c_str());
    }
}
int main() {
    auto B = [](const std::string& s) { return Yeet::Core::Bytes(s); };
    probe("JSON", {
        {"1e", "exponent with no digits"}, {"1.", "fraction with no digits"}, {"-.5", "no integer part"}, {"0123", "leading zero"}, {"-", "lone minus"},
        {"\"a\\qb\"", "unknown escape \\q"}, {"\"\\u12\"", "short \\u escape"}, {"\"\\uZZZZ\"", "non-hex \\u escape"}, {"\"\\ud800\"", "lone surrogate"},
        {std::string("\"a\nb\""), "raw newline in a string"}, {std::string("\"a\0b\"", 5), "raw NUL in a string"}, {"\"\xff\xfe\"", "invalid UTF-8 in a string"},
        {"[1,]", "trailing comma"}, {"{\"a\":1,\"a\":2}", "duplicate key"}, {"tru", "truncated literal"}, {"nullx", "junk after a literal"},
        {"1e999", "number out of double range"}, {"123456789012345678901234567890", "integer out of int64 range"},
    }, [](const std::string& s) { return JSON::parse(s).shared(); });
    probe("XML", {
        {"<a>", "unclosed element"}, {"<a></b>", "mismatched close tag"}, {"<a><b></a></b>", "crossed tags"}, {"<+/>", "invalid element name"},
        {"<a/><b/>", "two root elements"}, {"text only", "no element at all"}, {"<a x=1/>", "unquoted attribute"}, {"<a x=\"1\" x=\"2\"/>", "duplicate attribute"},
        {"<a>&bogus;</a>", "unknown entity"}, {"<a>&#x110000;</a>", "char ref beyond Unicode"}, {"<a>&#0;</a>", "char ref to NUL"}, {"<a><!-- -- --></a>", "'--' inside a comment"},
        {"<a>x</a>trailing", "text after the root"}, {"<!DOCTYPE a [<!ENTITY x \"y\">]><a>&x;</a>", "DTD with an entity"}, {"<a b=\"<\"/>", "'<' in an attribute"},
    }, [](const std::string& s) { return XML::parse(s).shared(); });
    probe("TOML", {
        {"a = 1\na = 2\n", "duplicate key"}, {"a = \n", "missing value"}, {"a = 1 2\n", "junk after a value"}, {"[t]\n[t]\n", "table defined twice"},
        {"a = \"unterminated\n", "unterminated string"}, {"a = [1, 2\n", "unterminated array"}, {"= 1\n", "empty bare key"}, {"a = 01\n", "leading zero"},
        {"a = 1__0\n", "double underscore"}, {"a.b = 1\na = 2\n", "key redefined as a value"}, {"a = { b = 1\n", "unterminated inline table"}, {"a = \"\\q\"\n", "unknown escape"},
        {"just some words\n", "no key = value at all"},
    }, [](const std::string& s) { return TOML::parse(s).shared(); });
    probe("MessagePack", {
        {std::string("\x93\x01\x02", 3), "array of 3 with 2 elements"}, {std::string("\xa5hi", 3), "string of 5 with 2 bytes"}, {std::string("\x01\x02\x03", 3), "trailing bytes after the value"},
        {std::string("", 0), "empty input"}, {std::string("\xc1", 1), "the never-used byte 0xc1"}, {std::string("\x81\x01", 2), "map with a key and no value"},
        {std::string("\xa2\xff\xfe", 3), "string that is not UTF-8"}, {std::string("\xdd\xff\xff\xff\xff", 5), "array claiming 4 billion elements"}, {std::string("\xcb\x7f\xf8\0\0\0\0\0\0", 9), "float NaN"},
    }, [&](const std::string& s) { return MessagePack::decode(B(s)).shared(); });
    probe("CBOR", {
        {std::string("\x83\x01\x02", 3), "array of 3 with 2 elements"}, {std::string("\x65hi", 3), "string of 5 with 2 bytes"}, {std::string("\x01\x02\x03", 3), "trailing bytes after the value"},
        {std::string("", 0), "empty input"}, {std::string("\x9f\x01\x02", 3), "indefinite array, no break"}, {std::string("\xff", 1), "a break with nothing open"},
        {std::string("\xa1\x01", 2), "map with a key and no value"}, {std::string("\x62\xff\xfe", 3), "text that is not UTF-8"}, {std::string("\x1c", 1), "reserved additional info 28"},
        {std::string("\x9b\xff\xff\xff\xff\xff\xff\xff\xff", 9), "array claiming 2^64 elements"}, {std::string("\x7f\x41""a\xff", 4), "byte chunk inside a text string"},
    }, [&](const std::string& s) { return CBOR::decode(B(s)).shared(); });
    return 0;
}
