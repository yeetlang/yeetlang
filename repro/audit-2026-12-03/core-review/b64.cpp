#include "yeet_core.h"
#include <cstdio>
#include <clocale>
using namespace Yeet::Core;
static std::string show(const Bytes& b) { std::string o = "\""; for (uint8_t c : b._buf) { if (c >= 32 && c < 127) o += (char)c; else { char t[8]; snprintf(t, 8, "\\x%02x", c); o += t; } } return o + "\""; }
int main() {
    printf("== base64 (\"QUJD\" is ABC, \"QQ==\" is A)\n");
    for (const char* s : { "QUJD", "QQ==", "QR==", "QQ=", "QQ", "Q", "QUJD=junk!!", "QQ==QUJD", "QUJD\nQUJD", "QUJ-", "====", "", "QUJDR" }) {
        std::string r; try { r = show(Bytes::fromBase64(s)); } catch (const Exception& e) { r = std::string("raises: ") + e.what(); }
        std::string shown = s; for (auto& c : shown) if (c == '\n') c = '~';
        printf("   %-14s -> %s\n", ("\"" + shown + "\"").c_str(), r.c_str());
    }
    printf("== base32 (\"IFBEG===\" is ABC, \"IE======\" is A)\n");
    for (const char* s : { "IFBEG===", "IE======", "IF======", "IE", "I", "IE=junk", "IE======IFBEG===", "ifbeg===", "IFB EG===", "IFBEG1==" }) {
        std::string r; try { r = show(Bytes::fromBase32(s)); } catch (const Exception& e) { r = std::string("raises: ") + e.what(); }
        printf("   %-20s -> %s\n", ("\"" + std::string(s) + "\"").c_str(), r.c_str());
    }
    printf("== case conversion of UTF-8 text under a Latin-1 locale (if the system has one)\n");
    const char* loc = setlocale(LC_ALL, "en_US.ISO-8859-1"); if (!loc) loc = setlocale(LC_ALL, "en_US.iso88591"); if (!loc) loc = setlocale(LC_ALL, "de_DE.ISO-8859-1");
    std::string cafe = "caf\xc3\xa9"; std::string up = yeet_string_uppercased(cafe);
    printf("   locale: %s; uppercased(\"café\") bytes:", loc ? loc : "(none available: C locale)"); for (unsigned char c : up) printf(" %02x", c); printf("   (CAF then c3 a9 is right)\n");
}
