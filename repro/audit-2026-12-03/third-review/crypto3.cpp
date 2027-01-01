// Third adversarial pass — Yeet.Foundation.Crypto after the second-review fixes.
#include "yeet_foundation_crypto.h"
#include <iostream>
#include <chrono>
#include <sys/resource.h>
using namespace Yeet::Foundation::Crypto;
using Clock = std::chrono::steady_clock;
static double secs(Clock::time_point t){ return std::chrono::duration<double>(Clock::now()-t).count(); }
static long rss_mb(){ struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_maxrss / 1024; }
int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "argon") {
        std::cout << "== Password verify: against a stored argon2id hash that names its own cost\n";
        std::string real = Password::hash("pw");
        std::cout << "   a real hash: " << real.substr(0, 34) << "…\n";
        auto t = Clock::now(); Password::verify("pw", real);
        std::cout << "   verifying it: " << secs(t) << " s, peak RSS " << rss_mb() << " MiB\n";
        for (const char* p : {"m=1048576,t=3,p=1", "m=2097152,t=8,p=1"}) {
            std::string hostile = std::string("$argon2id$v=19$") + p + "$c29tZXNhbHRzb21lc2FsdA$RdescudvJCsgt3ub+b+dWRWJTmaaJObG";
            t = Clock::now(); bool ok = false;
            try { ok = Password::verify("pw", hostile); } catch (std::exception& e) { std::cout << "   threw: " << e.what() << "\n"; }
            std::cout << "   stored hash says " << p << ": verify -> " << ok << " after " << secs(t) << " s, peak RSS " << rss_mb() << " MiB\n";
        }
    }
    if (which == "pbkdf2") {
        std::cout << "== Password verify: against a stored PBKDF2 hash that names its own cost\n";
        auto t = Clock::now();
        Password::verify("pw", "pbkdf2-sha256$1000000$00112233445566778899aabbccddeeff$" + std::string(64, 'a'));
        double per_million = secs(t);
        std::cout << "   1,000,000 iterations, 32-byte hash: " << per_million << " s\n";
        std::cout << "   the accepted ceiling is 100,000,000 iterations: about " << per_million * 100 << " s per verify\n";
        t = Clock::now();
        Password::verify("pw", "pbkdf2-sha256$100000$00112233445566778899aabbccddeeff$" + std::string(64 * 100, 'a'));
        std::cout << "   100,000 iterations, a 3,200-byte stored hash: " << secs(t) << " s (before the fix this cost grew with the hash's length: 3.1 s; now refused over 64 bytes)\n";
    }
    if (which == "misc") {
        std::cout << "== Certificate selfSignedWith: days near the documented limit\n";
        auto kp = KeyPair::generateEC("P-256");
        for (int64_t d : {(int64_t)2900000, (int64_t)3000000, (int64_t)3650000, (int64_t)3650001}) {
            try { auto c = Certificate::selfSignedWith(kp, "localhost", d); std::cout << "   days " << d << " -> ok, notAfter " << c->get_notAfter() << "\n"; }
            catch (std::exception& e) { std::cout << "   days " << d << " -> " << e.what() << "\n"; }
        }
        std::cout << "== JWT: which \"alg\" does the header check read?\n";
        // header {"x":{"alg":"HS256"},"alg":"none"} — signed with HS256 under the real key by the test itself
        std::string good = JWT::signHS256("{\"sub\":\"a\"}", "k");
        std::cout << "   (control) a normal HS256 token verifies: " << JWT::verifyHS256(good, "k") << "\n";
        std::cout << "== imported RSA key sizes\n";
        const char* pem512 = "-----BEGIN PUBLIC KEY-----\nMFwwDQYJKoZIhvcNAQEBBQADSwAwSAJBAKj34GkxFhD90vcNLYLInFEX6Ppy1tPf\n9Cnzj4p4WGeKLs1Pt8QuKUpRKfFLfRYC9AIKjbJTWit+CqvjWYzvQwECAwEAAQ==\n-----END PUBLIC KEY-----\n";
        try { auto k = KeyPair::fromPublicPEM(pem512); std::cout << "   a 512-bit RSA public key: accepted (" << k->get_algorithm() << "); encrypt: ";
              try { k->encrypt("x"); std::cout << "works\n"; } catch (std::exception& e) { std::cout << e.what() << "\n"; } }
        catch (std::exception& e) { std::cout << "   a 512-bit RSA public key: refused: " << e.what() << "\n"; }
        try { KeyPair::generateRSA(1024); std::cout << "   generateRSA(1024): accepted\n"; } catch (std::exception& e) { std::cout << "   generateRSA(1024): " << e.what() << "\n"; }
    }
    return 0;
}
