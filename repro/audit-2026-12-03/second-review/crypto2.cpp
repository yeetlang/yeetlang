// Second adversarial pass — Yeet.Foundation.Crypto as it stands after the fixes.
#include "yeet_foundation_crypto.h"
#include <iostream>
#include <ctime>
using namespace Yeet::Foundation::Crypto;
using Yeet::Core::Bytes;
int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "shorthash") {
        std::cout << "== Password.verify against a stored hash that is only 1 byte long\n";
        std::string salt = "00112233445566778899aabbccddeeff";
        std::string one = Crypto::pbkdf2("correct horse", salt, 1000, 1);
        std::string stored = "pbkdf2-sha256$1000$" + salt + "$" + one;
        std::cout << "   stored = " << stored << "\n   right password verifies: " << Password::verify("correct horse", stored) << "\n";
        int tries = 0; bool found = false;
        for (int i = 0; i < 5000 && !found; ++i) { ++tries; std::string guess = "guess" + std::to_string(i);
            if (Password::verify(guess, stored)) { std::cout << "   WRONG password \"" << guess << "\" also verifies (found after " << tries << " guesses)\n"; found = true; } }
        if (!found) std::cout << "   no wrong password verified in " << tries << " guesses\n";
    }
    if (which == "misc") {
        std::cout << "== Base64 decode: malformed input vs empty input\n";
        std::cout << "   decode(\"\") = '" << Base64::decode("") << "'   decode(\"!!!not base64!!!\") = '" << Base64::decode("!!!not base64!!!") << "'   (indistinguishable)\n";
        std::cout << "== an oversized request for random bytes\n";
        try { Random::secureBytes((int64_t)1 << 46); std::cout << "   returned\n"; }
        catch (Yeet::Core::Exception& e) { std::cout << "   Yeet Exception: " << e.what() << "\n"; }
        catch (std::exception& e) { std::cout << "   NOT a Yeet Exception: " << e.what() << "\n"; }
        std::cout << "== HMAC with an empty key through the Bytes API\n";
        try { Bytes m("abc", 3), k; auto h = Hash::hmac(m, k, HashAlgorithm::Sha256); std::cout << "   " << h._buf.size() << " bytes; matches hmacSha256(\"abc\", \"\"): "
              << (Hash::hmacSha256("abc", "") .substr(0, 8)) << " vs first byte " << std::hex << (int)h._buf[0] << std::dec << "\n"; }
        catch (std::exception& e) { std::cout << "   threw " << e.what() << "\n"; }
        std::cout << "== empty secrets elsewhere (HS256 now refuses one)\n";
        try { std::string b = AES::encrypt("data", ""); std::cout << "   AES.encrypt with an empty password: accepted (" << AES::decrypt(b, "") << ")\n"; } catch (std::exception& e) { std::cout << "   AES.encrypt with an empty password: threw " << e.what() << "\n"; }
        try { std::cout << "   Password.hash:iterations: of an empty password: " << Password::hashWithIterations("", 1000).substr(0, 22) << "... accepted\n"; } catch (std::exception& e) { std::cout << "   Password.hash:iterations: of an empty password: threw " << e.what() << "\n"; }
        std::cout << "== KeyPair.verify: mixed base64 alphabets\n";
        auto kp = KeyPair::generateEC("P-256"); std::string sig;
        for (int i = 0; i < 200; ++i) { sig = kp->sign("m"); if (sig.find('-') != std::string::npos && sig.find('_') != std::string::npos) break; }
        std::string mixed = sig; size_t p = mixed.find('-'); if (p != std::string::npos) mixed[p] = '+';
        std::cout << "   original verifies: " << kp->verify("m", sig) << "; same bytes with one '-' written as '+': " << kp->verify("m", mixed) << (mixed != sig ? "  (a second spelling)" : "  (no '-' in this signature)") << "\n";
        std::cout << "== a freshly minted certificate's validity start\n";
        auto c = Certificate::selfSignedWith(kp, "localhost", 1);
        std::time_t now = std::time(nullptr); char buf[64]; std::strftime(buf, sizeof buf, "%b %e %H:%M:%S %Y GMT", std::gmtime(&now));
        std::cout << "   notBefore = " << c->get_notBefore() << "   now = " << buf << "\n";
        std::cout << "== weak keys accepted\n";
        std::cout << "   HS256 with a 1-byte key: " << JWT::verifyHS256(JWT::signHS256("{}", "k"), "k") << "\n";
    }
}
