// test_crypto_audit_20261203.cpp — regression tests for the audit findings in
// Yeet.Foundation.Crypto.
//
// C-1 moved SHA-256 / MD5 / HMAC / PBKDF2 / AES-CBC from hand-written code onto OpenSSL.
// The first group pins that the move changed no output: independent known answers, and a
// blob and a password hash produced by the hand-written code before the change.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_crypto.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Crypto;

namespace {
std::string from_hex(const std::string& h) {
    std::string o;
    for (size_t i = 0; i + 1 < h.size(); i += 2) o += (char)std::stoi(h.substr(i, 2), nullptr, 16);
    return o;
}
}  // namespace

// ── C-1: outputs are unchanged ────────────────────────────────────────────────

TEST_CASE("C-1 — digests and HMAC match published vectors", "[crypto][audit]") {
    REQUIRE(Hash::sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    REQUIRE(Hash::sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    REQUIRE(Hash::md5("abc") == "900150983cd24fb0d6963f7d28e17f72");
    // RFC 4231 test case 2. Argument order is (message, key).
    REQUIRE(Hash::hmacSha256("what do ya want for nothing?", "Jefe")
            == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    // An empty key and an empty message are both legal inputs.
    REQUIRE(Hash::hmacSha256("", "").size() == 64);
}

TEST_CASE("C-1 — PBKDF2 matches published vectors", "[crypto][audit]") {
    // RFC 7914 §11: PBKDF2-HMAC-SHA256, P="passwd", S="salt", c=1, dkLen=64.
    REQUIRE(Crypto::pbkdf2("passwd", "73616c74", 1, 64)
            == "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
               "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
    REQUIRE(Crypto::pbkdf2("pw", "00112233", 1000, 32)
            == "c498daac9b9fcbca170d79f25ff4c0bf6dc2640abe9ea8e8325334f56651f339");
    // Short salts, an empty salt and an empty password stay accepted, as before.
    REQUIRE(Crypto::pbkdf2("", "", 1, 16).size() == 32);
}

TEST_CASE("C-1 — a blob sealed by the hand-written AES still opens", "[crypto][audit]") {
    // Produced by AES::encrypt in the pre-change build (v2 blob, 200000 iterations).
    const std::string blob =
        "WUVBUwIAAw1ASMEHVYYaglsyArCPMCVLc5ZaZUPZ9XufV99VT+Tid+3tvhJPRRYxKGMpfdMZ6I9r+5Rw7njG"
        "OqqXxN4pKIM8RqTB9YYFxB+sNTQtDXajdBs7CAT6IGI58LHoDGpBHIc1";
    REQUIRE(AES::decrypt(blob, "pass-17") == from_hex("7b8df21899d900c4b46e7d65444d18e995"));
    REQUIRE_THROWS_AS(AES::decrypt(blob, "pass-18"), Exception);   // wrong password
    std::string tampered = blob;
    tampered[40] = (tampered[40] == 'A') ? 'B' : 'A';
    REQUIRE_THROWS_AS(AES::decrypt(tampered, "pass-17"), Exception);
}

TEST_CASE("C-1 — AES encrypt/decrypt round-trips at every padding boundary", "[crypto][audit]") {
    for (size_t n : {size_t(0), size_t(1), size_t(15), size_t(16), size_t(17), size_t(32), size_t(100)}) {
        std::string pt(n, '\0');
        for (size_t i = 0; i < n; ++i) pt[i] = (char)(i * 37 + n);
        REQUIRE(AES::decrypt(AES::encrypt(pt, "pw"), "pw") == pt);
    }
}

TEST_CASE("C-1 — a password hash stored by the hand-written PBKDF2 still verifies", "[crypto][audit]") {
    const std::string stored =
        "pbkdf2-sha256$1500$9d4ae89b5c9ce1ca80a15964dcf4debc$c35a7b7ec30b3e4d0af6da1efb4a982cd13a4be37f8d97d1eed9e8bcdeac9269";
    REQUIRE(Password::verify("hunter2", stored) == true);
    REQUIRE(Password::verify("hunter3", stored) == false);
}

// ── C-2: the OpenSSL error queue is left clean ─────────────────────────────────

TEST_CASE("C-2 — failed operations leave no OpenSSL errors queued", "[crypto][audit]") {
    ERR_clear_error();
    REQUIRE(JWT::verifyRS256("eyJhbGciOiJSUzI1NiJ9.e30.AAAA", "not a pem") == false);
    REQUIRE(ERR_peek_error() == 0);

    auto r1 = KeyPair::generateRSA(2048);
    auto r2 = KeyPair::generateRSA(2048);
    REQUIRE(JWT::verifyRS256(JWT::signRS256("{}", r2->privatePEM()), r1->publicPEM()) == false);
    REQUIRE(ERR_peek_error() == 0);
    REQUIRE(r1->verify("msg", r2->sign("msg")) == false);
    REQUIRE(ERR_peek_error() == 0);

    REQUIRE_THROWS_AS(KeyPair::fromPrivatePEM("garbage"), Exception);
    REQUIRE(ERR_peek_error() == 0);
    REQUIRE_THROWS_AS(KeyPair::fromPublicPEM("garbage"), Exception);
    REQUIRE(ERR_peek_error() == 0);
    REQUIRE_THROWS_AS(Certificate::fromPEM("garbage"), Exception);
    REQUIRE(ERR_peek_error() == 0);
}

// ── C-3: claimsActive fails closed ─────────────────────────────────────────────

TEST_CASE("C-3 — claimsActive: well-formed claims behave as documented", "[crypto][audit]") {
    REQUIRE(JWT::claimsActive("{}") == true);                       // neither claim: active
    REQUIRE(JWT::claimsActive(R"({"sub":"a"})") == true);
    REQUIRE(JWT::claimsActive(R"({"exp":9999999999})") == true);
    REQUIRE(JWT::claimsActive(R"({"exp":1})") == false);            // long expired
    REQUIRE(JWT::claimsActive(R"({"nbf":1})") == true);
    REQUIRE(JWT::claimsActive(R"({"nbf":9999999999})") == false);   // not yet valid
    REQUIRE(JWT::claimsActive(R"( { "exp" : 9999999999 , "nbf" : 1 } )") == true);
    REQUIRE(JWT::claimsActive(R"({"exp":9999999999.5})") == true);  // fractional seconds
    REQUIRE(JWT::claimsActive(R"({"exp":1e30})") == true);          // far future, no overflow
    REQUIRE(JWT::claimsActive(R"({"exp":9223372036854775807})") == true);   // used to wrap to "expired"
    REQUIRE(JWT::claimsActive(R"({"nbf":-9223372036854775808})") == true);
}

TEST_CASE("C-3 — claimsActive: a present-but-unusable exp/nbf is not active", "[crypto][audit]") {
    REQUIRE(JWT::claimsActive(R"({"exp":"9999999999"})") == false);   // a string
    REQUIRE(JWT::claimsActive(R"({"exp":null})") == false);
    REQUIRE(JWT::claimsActive(R"({"exp":true})") == false);
    REQUIRE(JWT::claimsActive(R"({"exp":[9999999999]})") == false);
    REQUIRE(JWT::claimsActive(R"({"nbf":"1"})") == false);
}

TEST_CASE("C-3 — claimsActive: only top-level claims count, and never twice", "[crypto][audit]") {
    // A nested exp no longer shadows the expired top-level one…
    REQUIRE(JWT::claimsActive(R"({"meta":{"exp":9999999999},"exp":1})") == false);
    REQUIRE(JWT::claimsActive(R"({"list":[{"exp":9999999999}],"exp":1})") == false);
    // …a string that merely contains the text is not a claim…
    REQUIRE(JWT::claimsActive(R"({"note":"\"exp\":9999999999","exp":1})") == false);
    // …a nested exp alone is not an expiry at all…
    REQUIRE(JWT::claimsActive(R"({"meta":{"exp":1}})") == true);
    // …and a duplicated key is refused outright, whichever order.
    REQUIRE(JWT::claimsActive(R"({"exp":9999999999,"exp":1})") == false);
    REQUIRE(JWT::claimsActive(R"({"exp":1,"exp":9999999999})") == false);
    REQUIRE(JWT::claimsActive("{\"\\u0065xp\":9999999999}") == false);   // an escaped key spelling "exp"
}

TEST_CASE("C-3 — claimsActive: malformed claims are not active", "[crypto][audit]") {
    REQUIRE(JWT::claimsActive("") == false);
    REQUIRE(JWT::claimsActive("not json") == false);
    REQUIRE(JWT::claimsActive("[]") == false);
    REQUIRE(JWT::claimsActive(R"({"exp":9999999999)") == false);       // unterminated
    REQUIRE(JWT::claimsActive(R"({"exp":9999999999} trailing)") == false);
    REQUIRE(JWT::claimsActive(R"({"exp":09})") == false);              // not a JSON number
    std::string deep = R"({"a":)" + std::string(200, '[') + std::string(200, ']') + "}";
    REQUIRE(JWT::claimsActive(deep) == false);                          // nesting limit, no crash
}

// ── C-4: iteration counts are not truncated ────────────────────────────────────

TEST_CASE("C-4 — an iteration count that cannot be honoured is refused", "[crypto][audit]") {
    // 2^32 + 1 used to run a single iteration.
    REQUIRE_THROWS_AS(Crypto::pbkdf2("pw", "00", 4294967297LL, 32), Exception);
    REQUIRE_THROWS_AS(Crypto::pbkdf2("pw", "00", 100000001LL, 32), Exception);
    REQUIRE_THROWS_AS(Password::hashWithIterations("pw", 4294967297LL), Exception);
    REQUIRE_THROWS_AS(Password::hashWithIterations("pw", 100000001LL), Exception);
    // A hash this module produces is one it will verify.
    std::string h = Password::hashWithIterations("pw", 1000);
    REQUIRE(Password::verify("pw", h) == true);
}

// ── C-5: one spelling per value ───────────────────────────────────────────────

TEST_CASE("C-5 — Base64.decode refuses data after padding", "[crypto][audit]") {
    REQUIRE(Base64::decode("QUJD") == "ABC");
    REQUIRE(Base64::decode("QUI=") == "AB");
    REQUIRE(Base64::decode("QQ==") == "A");
    REQUIRE(Base64::decode("QU\nJD") == "ABC");               // whitespace is still tolerated
    REQUIRE(Base64::decode("QUJD=!!garbage!!") == "");        // used to decode to "ABC"
    REQUIRE(Base64::decode("QQ==QQ==") == "");
}

TEST_CASE("C-5 — a JWT signature has exactly one accepted spelling", "[crypto][audit]") {
    auto ec = KeyPair::generateEC("P-256");
    std::string tok = JWT::signES256(R"({"sub":"a"})", ec->privatePEM());
    std::string pub = ec->publicPEM();
    REQUIRE(JWT::verifyES256(tok, pub) == true);
    REQUIRE(JWT::verifyES256(tok + "=junk", pub) == false);
    REQUIRE(JWT::verifyES256(tok + "=", pub) == false);        // JOSE segments are unpadded
    std::string ws = tok; ws.insert(ws.size() - 5, " \n");
    REQUIRE(JWT::verifyES256(ws, pub) == false);

    auto rsa = KeyPair::generateRSA(2048);
    std::string rtok = JWT::signRS256(R"({"sub":"a"})", rsa->privatePEM());
    REQUIRE(JWT::verifyRS256(rtok, rsa->publicPEM()) == true);
    REQUIRE(JWT::verifyRS256(rtok + "=junk", rsa->publicPEM()) == false);

    REQUIRE(JWT::claimsOf(tok) == R"({"sub":"a"})");
}

TEST_CASE("C-5 — KeyPair.verify takes base64url or padded base64, nothing looser", "[crypto][audit]") {
    auto kp = KeyPair::generateEC("P-256");
    std::string sig = kp->sign("message");                     // base64url, unpadded
    REQUIRE(kp->verify("message", sig) == true);

    std::string std64 = sig;                                    // the same bytes as padded standard base64
    for (char& c : std64) { if (c == '-') c = '+'; else if (c == '_') c = '/'; }
    while (std64.size() % 4) std64 += '=';
    REQUIRE(kp->verify("message", std64) == true);

    REQUIRE(kp->verify("message", sig + "=junk") == false);
    REQUIRE(kp->verify("message", sig + "\n") == false);
}

// ── C-6: smaller items ──────────────────────────────────────────────────────────

TEST_CASE("C-6 — selfSignedWith refuses a validity it cannot represent", "[crypto][audit]") {
    auto kp = KeyPair::generateEC("P-256");
    REQUIRE_THROWS_WITH(Certificate::selfSignedWith(kp, "x", 200000000000000LL),
                        Catch::Matchers::ContainsSubstring("days is too large"));
    auto c = Certificate::selfSignedWith(kp, "x", 365);
    REQUIRE(c->get_isValidNow() == true);
}

TEST_CASE("C-6 — randomHex and AES draw from the kernel CSPRNG", "[crypto][audit]") {
    REQUIRE(Crypto::randomHex(0) == "");
    std::string a = Crypto::randomHex(32), b = Crypto::randomHex(32);
    REQUIRE(a.size() == 64);
    REQUIRE(a != b);
    REQUIRE(AES::encrypt("same", "pw") != AES::encrypt("same", "pw"));   // fresh salt + IV per call
}

// ── Decided from the language design (fail loudly; do not make the caller repeat) ─────

TEST_CASE("HS256 refuses an empty key, signing and verifying", "[crypto][audit]") {
    REQUIRE_THROWS_WITH(JWT::signHS256(R"({"sub":"a"})", ""), Catch::Matchers::ContainsSubstring("key is empty"));
    std::string tok = JWT::signHS256(R"({"sub":"a"})", "k");
    REQUIRE(JWT::verifyHS256(tok, "k") == true);
    REQUIRE(JWT::verifyHS256(tok, "other") == false);       // a wrong key is still just `false`
    REQUIRE_THROWS_WITH(JWT::verifyHS256(tok, ""), Catch::Matchers::ContainsSubstring("key is empty"));
}

TEST_CASE("selfSignedWith writes the CN as a subjectAltName when it names a host", "[crypto][audit]") {
    auto kp = KeyPair::generateEC("P-256");
    using Names = std::vector<std::string>;

    auto host = Certificate::selfSignedWith(kp, "localhost", 1);
    REQUIRE(host->subjectAltNames() == Names{"DNS:localhost"});
    // What a verifying client does: match the host against the certificate.
    REQUIRE(X509_check_host(reinterpret_cast<X509*>(host->_x), "localhost", 0, 0, nullptr) == 1);
    REQUIRE(X509_check_host(reinterpret_cast<X509*>(host->_x), "elsewhere", 0, 0, nullptr) != 1);

    auto fqdn = Certificate::selfSignedWith(kp, "db-1.internal.example.com", 1);
    REQUIRE(fqdn->subjectAltNames() == Names{"DNS:db-1.internal.example.com"});

    auto wild = Certificate::selfSignedWith(kp, "*.example.com", 1);
    REQUIRE(wild->subjectAltNames() == Names{"DNS:*.example.com"});

    auto ip4 = Certificate::selfSignedWith(kp, "127.0.0.1", 1);
    REQUIRE(ip4->subjectAltNames() == Names{"IP:127.0.0.1"});
    REQUIRE(X509_check_ip_asc(reinterpret_cast<X509*>(ip4->_x), "127.0.0.1", 0) == 1);

    auto ip6 = Certificate::selfSignedWith(kp, "::1", 1);
    REQUIRE(ip6->subjectAltNames().size() == 1);
    REQUIRE(X509_check_ip_asc(reinterpret_cast<X509*>(ip6->_x), "::1", 0) == 1);
}

TEST_CASE("selfSignedWith adds no subjectAltName for a CN that names no host", "[crypto][audit]") {
    auto kp = KeyPair::generateEC("P-256");
    for (const char* cn : {"My Test Server", "-leading.example", "trailing-.example", "double..dot", "under_score", "a/b"}) {
        auto c = Certificate::selfSignedWith(kp, cn, 1);
        REQUIRE(c->subjectAltNames().empty());
        REQUIRE(c->get_subject().find("CN=") != std::string::npos);   // the certificate is still minted
    }
}

// ═══ Second review ═════════════════════════════════

TEST_CASE("R-6 — Password.verify refuses a stored hash too short to mean anything", "[crypto][audit]") {
    const std::string salt = "00112233445566778899aabbccddeeff";
    auto stored = [&](int bytes) { return "pbkdf2-sha256$1000$" + salt + "$" + Crypto::pbkdf2("correct horse", salt, 1000, bytes); };
    REQUIRE(Password::verify("correct horse", stored(32)) == true);
    REQUIRE(Password::verify("correct horse", stored(16)) == true);     // the floor
    REQUIRE(Password::verify("correct horse", stored(15)) == false);    // even with the RIGHT password
    REQUIRE(Password::verify("correct horse", stored(1)) == false);
    // The one-byte hash used to be matched by a wrong password within a few hundred guesses.
    bool any = false;
    for (int i = 0; i < 2000 && !any; ++i) any = Password::verify("guess" + std::to_string(i), stored(1));
    REQUIRE(any == false);
}

TEST_CASE("R-6 — a stored PBKDF2 hash has one spelling of its iteration count", "[crypto][audit]") {
    const std::string salt = "00112233445566778899aabbccddeeff";
    const std::string hash = Crypto::pbkdf2("pw", salt, 1000, 32);
    REQUIRE(Password::verify("pw", "pbkdf2-sha256$1000$" + salt + "$" + hash) == true);
    for (const char* count : {" 1000", "+1000", "1000abc", "1000 ", "0x3e8", "", "-1000"})
        REQUIRE(Password::verify("pw", std::string("pbkdf2-sha256$") + count + "$" + salt + "$" + hash) == false);
    REQUIRE(Password::verify("pw", "pbkdf2-sha256$1000$" + salt + "$" + hash + "0") == false);   // odd-length hex
}

TEST_CASE("A function that takes a password requires one", "[crypto][audit]") {
    REQUIRE_THROWS_WITH(Password::hashWithIterations("", 1000), Catch::Matchers::ContainsSubstring("password is empty"));
    REQUIRE_THROWS_WITH(AES::encrypt("data", ""), Catch::Matchers::ContainsSubstring("password is empty"));
    REQUIRE_THROWS_WITH(Password::hash(""), Catch::Matchers::ContainsSubstring("password is empty"));
    // Verifying an empty password is a login attempt, not a configuration error: just false.
    REQUIRE(Password::verify("", Password::hashWithIterations("pw", 1000)) == false);
    // Hashing an empty string is an ordinary operation and stays one.
    REQUIRE(Hash::sha256("").size() == 64);
    REQUIRE(Hash::hmacSha256("", "").size() == 64);
    REQUIRE(Crypto::pbkdf2("", "00", 1, 16).size() == 32);
}

TEST_CASE("AES.decrypt still opens a blob that was sealed under an empty password", "[crypto][audit]") {
    // Written by the pre-change build with password "". encrypt: now refuses to make
    // these; decrypt: must keep reading the ones that exist.
    const std::string blob =
        "WUVBUwIAAw1A1luTE4DDmGR+XpesJh4zlp545oOnPTmh0nKkJE91yT0CEvSFJCZAQqEoZ37Ng/HqC4hm4gqBS3q/BT2qiVwx9Qg5Y8Q6BFd1AN+WPG9TiKQ=";
    REQUIRE(AES::decrypt(blob, "") == "legacy data");
}

TEST_CASE("R-8 — a KeyPair signature uses one base64 alphabet, not a mix", "[crypto][audit]") {
    auto kp = KeyPair::generateEC("P-256");
    std::string sig;
    for (int i = 0; i < 400; ++i) {                 // a signature with at least two url-alphabet characters
        sig = kp->sign("m");
        if (std::count_if(sig.begin(), sig.end(), [](char c) { return c == '-' || c == '_'; }) >= 2) break;
    }
    REQUIRE(kp->verify("m", sig) == true);
    std::string std64 = sig;
    for (char& c : std64) { if (c == '-') c = '+'; else if (c == '_') c = '/'; }
    REQUIRE(kp->verify("m", std64) == true);        // wholly the other alphabet: fine
    std::string mixed = sig;
    size_t p = mixed.find_first_of("-_");
    REQUIRE(p != std::string::npos);
    mixed[p] = (mixed[p] == '-') ? '+' : '/';       // one character switched
    if (mixed.find_first_of("-_") != std::string::npos)
        REQUIRE(kp->verify("m", mixed) == false);
}

TEST_CASE("R-8 — an impossible count for random bytes is a Yeet Exception", "[crypto][audit]") {
    REQUIRE_THROWS_AS(Random::secureBytes((int64_t)1 << 46), Exception);
    REQUIRE_THROWS_AS(Random::hexToken((int64_t)1 << 46), Exception);
    REQUIRE_THROWS_AS(Crypto::randomHex((int64_t)1 << 46), Exception);
    REQUIRE(Random::secureBytes(32)._buf.size() == 32);
}

TEST_CASE("R-8 — a minted certificate is already valid for a peer whose clock runs behind", "[crypto][audit]") {
    auto kp = KeyPair::generateEC("P-256");
    auto c = Certificate::selfSignedWith(kp, "localhost", 1);
    REQUIRE(c->get_isValidNow() == true);
    std::time_t fourMinutesAgo = std::time(nullptr) - 240;
    // notBefore is earlier than four minutes ago (it is set five minutes back).
    REQUIRE(X509_cmp_time(X509_get0_notBefore(reinterpret_cast<X509*>(c->_x)), &fourMinutesAgo) < 0);
    REQUIRE(c->get_daysUntilExpiry() >= 0);
}

TEST_CASE("R-8 — deriveSharedKeyWith still agrees on both sides", "[crypto][audit]") {
    auto a = KeyPair::generateEC("P-256");
    auto b = KeyPair::generateEC("P-256");
    std::string k1 = a->deriveSharedKeyWith(b), k2 = b->deriveSharedKeyWith(a);
    REQUIRE(k1.size() == 64);
    REQUIRE(k1 == k2);
}

// ═══ Third review ═════════════════════════════════════════════════

namespace {
std::string b64url(const std::string& raw) {
    std::string s = Base64Impl::encode(raw);
    for (char& c : s) { if (c == '+') c = '-'; else if (c == '/') c = '_'; }
    while (!s.empty() && s.back() == '=') s.pop_back();
    return s;
}
// An HS256 token with the header exactly as given, correctly signed under `key`.
std::string hs256_with_header(const std::string& header, const std::string& claims, const std::string& key) {
    std::string input = b64url(header) + "." + b64url(claims);
    return input + "." + b64url(from_hex(Hash::hmacSha256(input, key)));
}
}  // namespace

TEST_CASE("Third review — the JWT header's alg is its TOP-LEVEL alg", "[crypto][audit]") {
    const std::string claims = "{\"sub\":\"a\"}", key = "secret";
    // control: the helper builds tokens the verifier accepts, key order and spacing aside
    REQUIRE(JWT::verifyHS256(hs256_with_header("{\"alg\":\"HS256\",\"typ\":\"JWT\"}", claims, key), key));
    REQUIRE(JWT::verifyHS256(hs256_with_header("{ \"typ\" : \"JWT\", \"alg\" : \"HS256\" }", claims, key), key));
    // a nested "alg" is not the header's alg — this one says "none"
    REQUIRE_FALSE(JWT::verifyHS256(hs256_with_header("{\"x\":{\"alg\":\"HS256\"},\"alg\":\"none\"}", claims, key), key));
    // two algs, an alg that is not a string, a header that is not an object, no alg
    REQUIRE_FALSE(JWT::verifyHS256(hs256_with_header("{\"alg\":\"HS256\",\"alg\":\"none\"}", claims, key), key));
    REQUIRE_FALSE(JWT::verifyHS256(hs256_with_header("{\"alg\":[\"HS256\"]}", claims, key), key));
    REQUIRE_FALSE(JWT::verifyHS256(hs256_with_header("garbage \"alg\":\"HS256\"", claims, key), key));
    REQUIRE_FALSE(JWT::verifyHS256(hs256_with_header("{\"typ\":\"JWT\"}", claims, key), key));
    // the other verifiers read the header the same way
    REQUIRE_FALSE(JWT::verifyHS256(JWT::signES256(claims, KeyPair::generateEC("P-256")->privatePEM()), key));
}

TEST_CASE("Third review — Password verify: bounds the work a stored PBKDF2 hash can ask for", "[crypto][audit]") {
    const std::string salt = "00112233445566778899aabbccddeeff";
    // 64 bytes of hash is the most that is accepted…
    std::string h64 = Crypto::pbkdf2("pw", salt, 1000, 64);
    REQUIRE(Password::verify("pw", "pbkdf2-sha256$1000$" + salt + "$" + h64));
    // …a longer one costs one more PBKDF2 pass per 32 bytes, and is refused — by throwing — even when it is right.
    std::string h96 = Crypto::pbkdf2("pw", salt, 1000, 96);
    REQUIRE_THROWS_AS(Password::verify("pw", "pbkdf2-sha256$1000$" + salt + "$" + h96), Exception);
}

TEST_CASE("Third review — a validity that cannot fit an X.509 date is refused in those words", "[crypto][audit]") {
    auto key = KeyPair::generateEC("P-256");
    try { Certificate::selfSignedWith(key, "localhost", 3650000); FAIL("expected a throw"); }
    catch (const Exception& e) { REQUIRE(std::string(e.what()).find("year 9999") != std::string::npos); }
    REQUIRE(Certificate::selfSignedWith(key, "localhost", 365)->get_isValidNow());
}

// ── T-6: the cost a stored argon2 hash may name ─────────────────────────────────

TEST_CASE("T-6 — Password verify: refuses, by throwing, an argon2 hash that names too much work", "[crypto][audit]") {
    const std::string real = Password::hash("pw");
    REQUIRE(Password::verify("pw", real));                       // what hash: writes is far under the ceiling
    REQUIRE_FALSE(Password::verify("other", real));

    const std::string tail = "$c29tZXNhbHRzb21lc2FsdA$RdescudvJCsgt3ub+b+dWRWJTmaaJObG";
    auto with = [&](const std::string& params) { return "$argon2id$v=19$" + params + tail; };
    // over each ceiling: 1 GiB of memory, 4 GiB-passes of work, 16 lanes
    REQUIRE_THROWS_AS(Password::verify("pw", with("m=2097152,t=1,p=1")), Exception);
    REQUIRE_THROWS_AS(Password::verify("pw", with("m=1048576,t=5,p=1")), Exception);
    REQUIRE_THROWS_AS(Password::verify("pw", with("m=19456,t=4000000000,p=1")), Exception);
    REQUIRE_THROWS_AS(Password::verify("pw", with("m=19456,t=2,p=17")), Exception);
    // the message says what was asked for and what the limits are
    try { Password::verify("pw", with("m=2097152,t=8,p=1")); FAIL("expected a throw"); }
    catch (const Exception& e) {
        REQUIRE(std::string(e.what()).find("m=2097152") != std::string::npos);
        REQUIRE(std::string(e.what()).find("1048576") != std::string::npos);
    }
    // under the ceilings, a hash that does not match is still just `false` (and cheap here)
    REQUIRE_FALSE(Password::verify("pw", with("m=1024,t=1,p=1")));
    // a parameter block that cannot be read is argon2's to refuse: false, no throw
    REQUIRE_FALSE(Password::verify("pw", "$argon2id$v=19$m=abc,t=2,p=1" + tail));
    REQUIRE_FALSE(Password::verify("pw", "$argon2id$garbage"));
}

// ── T-9: RSA keys under 2048 bits ────────────────────────────────────────────────

namespace {
// A fresh RSA key of `bits`, as (private PEM, public PEM), made with OpenSSL directly —
// KeyPair generateRSA: rightly refuses to make a small one.
std::pair<std::string, std::string> rsa_pems(int bits) {
    EVP_PKEY* k = EVP_RSA_gen((unsigned)bits);
    REQUIRE(k != nullptr);
    auto pem = [&](bool priv) {
        BIO* b = BIO_new(BIO_s_mem());
        if (priv) PEM_write_bio_PrivateKey(b, k, nullptr, nullptr, 0, nullptr, nullptr);
        else      PEM_write_bio_PUBKEY(b, k);
        char* data = nullptr; long n = BIO_get_mem_data(b, &data);
        std::string out(data, (size_t)n);
        BIO_free(b);
        return out;
    };
    auto r = std::make_pair(pem(true), pem(false));
    EVP_PKEY_free(k);
    ERR_clear_error();
    return r;
}
}  // namespace

TEST_CASE("T-9 — an RSA key under 2048 bits is refused wherever a key comes in", "[crypto][audit]") {
    auto small = rsa_pems(1024);
    REQUIRE_THROWS_AS(KeyPair::fromPrivatePEM(small.first), Exception);
    REQUIRE_THROWS_AS(KeyPair::fromPublicPEM(small.second), Exception);
    REQUIRE_THROWS_AS(JWT::signRS256("{}", small.first), Exception);
    // verifying a well-formed RS256 token against a small key throws — the key is the problem,
    // not the token. (A token that is not RS256 at all is `false` before any key is read.)
    std::string token = JWT::signRS256("{}", rsa_pems(2048).first);
    REQUIRE_THROWS_AS(JWT::verifyRS256(token, small.second), Exception);
    REQUIRE_FALSE(JWT::verifyRS256("e30.e30.AA", small.second));
    REQUIRE_THROWS_AS(Crypto::rsaEncryptOAEP(Bytes(std::string("x")), small.second), Exception);
    try { KeyPair::fromPublicPEM(small.second); FAIL("expected a throw"); }
    catch (const Exception& e) { REQUIRE(std::string(e.what()).find("1024 bits") != std::string::npos); }
    REQUIRE(ERR_peek_error() == 0);                              // and the error queue is left clean
}

TEST_CASE("T-9 — a 2048-bit RSA key made elsewhere works everywhere", "[crypto][audit]") {
    auto ok = rsa_pems(2048);
    auto priv = KeyPair::fromPrivatePEM(ok.first);
    auto pub  = KeyPair::fromPublicPEM(ok.second);
    REQUIRE(pub->verify("msg", priv->sign("msg")));
    REQUIRE(priv->decrypt(pub->encrypt("secret")) == "secret");
    std::string token = JWT::signRS256("{\"sub\":\"a\"}", ok.first);
    REQUIRE(JWT::verifyRS256(token, ok.second));
    REQUIRE(Crypto::rsaEncryptOAEP(Bytes(std::string("x")), ok.second).get_length() == 256);
    // EC keys are not RSA keys: no size rule applies to them here
    REQUIRE_NOTHROW(KeyPair::fromPublicPEM(KeyPair::generateEC("P-256")->publicPEM()));
}

// ═══ Fourth review: U-3 ═══════════════════════════════════════════

TEST_CASE("U-3 — self-signed means signed by its own key, not just named after itself", "[crypto][audit]") {
    // A certificate with subject == issuer, carrying one key, signed by ANOTHER.
    EVP_PKEY* own = EVP_EC_gen("P-256");
    EVP_PKEY* other = EVP_EC_gen("P-256");
    X509* x = X509_new();
    REQUIRE((own && other && x));
    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -60);
    X509_gmtime_adj(X509_getm_notAfter(x), 86400);
    X509_NAME* name = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)"example.com", -1, -1, 0);
    X509_set_issuer_name(x, name);
    X509_set_pubkey(x, own);
    REQUIRE(X509_sign(x, other, EVP_sha256()) > 0);
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(b, x);
    char* data = nullptr; long n = BIO_get_mem_data(b, &data);
    std::string pem(data, (size_t)n);
    BIO_free(b); X509_free(x); EVP_PKEY_free(own); EVP_PKEY_free(other);
    ERR_clear_error();

    auto forged = Certificate::fromPEM(pem);
    REQUIRE_FALSE(forged->get_isSelfSigned());
    REQUIRE_FALSE(forged->verifyAgainstCA(forged));      // trusting it "against itself" proved nothing before
    REQUIRE(ERR_peek_error() == 0);

    // The real thing is still what it says.
    auto real = Certificate::selfSignedWith(KeyPair::generateEC("P-256"), "example.com", 30);
    REQUIRE(real->get_isSelfSigned());
}

// ── Over the limit throws, for PBKDF2 as for argon2; and the argon2 limits have a lever ──

TEST_CASE("Password verify: throws when a stored PBKDF2 hash names more than the ceiling", "[crypto][audit]") {
    const std::string salt = "00112233445566778899aabbccddeeff", h = std::string(64, 'a');
    REQUIRE_THROWS_AS(Password::verify("pw", "pbkdf2-sha256$100000001$" + salt + "$" + h), Exception);
    REQUIRE_THROWS_AS(Password::verify("pw", "pbkdf2-sha256$4294967297$" + salt + "$" + h), Exception);        // 10 digits
    REQUIRE_THROWS_AS(Password::verify("pw", "pbkdf2-sha256$99999999999999999999999$" + salt + "$" + h), Exception);
    try { Password::verify("pw", "pbkdf2-sha256$100000001$" + salt + "$" + h); FAIL("expected a throw"); }
    catch (const Exception& e) { REQUIRE(std::string(e.what()).find("100000001 iterations") != std::string::npos); }
    // Malformed is still just `false`: not digits, too short a hash, bad hex, wrong shape.
    REQUIRE_FALSE(Password::verify("pw", "pbkdf2-sha256$10x0$" + salt + "$" + h));
    REQUIRE_FALSE(Password::verify("pw", "pbkdf2-sha256$1234567890x$" + salt + "$" + h));
    REQUIRE_FALSE(Password::verify("pw", "pbkdf2-sha256$1000$" + salt + "$abcd"));
    REQUIRE_FALSE(Password::verify("pw", "pbkdf2-sha256$1000$zz$" + h));
    REQUIRE_FALSE(Password::verify("pw", "not a hash"));
    // and a wrong password under the ceiling is `false`
    REQUIRE_FALSE(Password::verify("pw", "pbkdf2-sha256$1000$" + salt + "$" + h));
}

TEST_CASE("Password setArgon2Max…: moves the ceiling for the process", "[crypto][audit]") {
    const std::string real = Password::hash("pw");
    struct Restore { ~Restore() { Password::setArgon2Limits((int64_t)Password::ARGON2_MAX_M_COST_KIB, (int64_t)Password::ARGON2_MAX_WORK_KIB, (int64_t)Password::ARGON2_MAX_PARALLELISM); } } restore;

    REQUIRE(Password::verify("pw", real));
    // Lowered below what hash: writes (19456 KiB x 2 passes): the same hash is now over the limit.
    Password::setArgon2Limits(1024, 4194304, 16);
    REQUIRE_THROWS_AS(Password::verify("pw", real), Exception);
    Password::setArgon2Limits(1048576, 19456, 16);                 // memory fine, work (19456 x 2) over
    REQUIRE_THROWS_AS(Password::verify("pw", real), Exception);
    // Raised: a cost over the default ceiling is no longer refused up front. (Only the parse is
    // exercised: the lanes count is what is over, and the hash is too malformed to be run.)
    const std::string tail = "$c29tZXNhbHRzb21lc2FsdA$RdescudvJCsgt3ub+b+dWRWJTmaaJObG";
    REQUIRE_THROWS_AS(Password::verify("pw", "$argon2id$v=19$m=1024,t=1,p=32" + tail), Exception);
    Password::setArgon2Limits(1048576, 4194304, 64);
    REQUIRE_FALSE(Password::verify("pw", "$argon2id$v=19$m=1024,t=1,p=32" + tail));
    // Back at the defaults, the real hash verifies again.
    Password::setArgon2Limits(1048576, 4194304, 16);
    REQUIRE(Password::verify("pw", real));
    // A limit below 1 is refused.
    REQUIRE_THROWS_AS(Password::setArgon2Limits(0, 1, 1), Exception);
    REQUIRE_THROWS_AS(Password::setArgon2Limits(1, -5, 1), Exception);
}
