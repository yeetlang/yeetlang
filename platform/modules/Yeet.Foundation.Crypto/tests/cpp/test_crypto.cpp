// test_crypto.cpp — C++ unit tests for Hash and Base64 (yeet_foundation_crypto.h)
//
// SHA-256, MD5, and HMAC-SHA256 are fully self-contained implementations
// (no OpenSSL dependency). Known-good vectors verified against Python hashlib.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_crypto.h"

#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/evp.h>
#include <openssl/bio.h>
#include <openssl/rsa.h>
#include <string>
#include <vector>
#include <algorithm>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Crypto;

// ── CRYPTO-4 cert-gen helpers (OpenSSL API, no CLI dependency) ─────────────────
// Build a self-signed CA, and leaf certs signed by it, entirely in-process so the
// X.509 tests are hermetic. Mirrors the cert generation in test_tls.cpp.
namespace {
EVP_PKEY* gen_key() { return EVP_RSA_gen(2048); }

void set_cn(X509* x, const char* cn) {
    X509_NAME* nm = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>(cn), -1, -1, 0);
}

// Self-signed CA with basicConstraints CA:TRUE.
X509* make_ca(EVP_PKEY* key, const char* cn = "Yeet Test CA") {
    X509* x = X509_new();
    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), 0);
    X509_gmtime_adj(X509_getm_notAfter(x), 60L * 60 * 24 * 365);
    X509_set_pubkey(x, key);
    set_cn(x, cn);
    X509_set_issuer_name(x, X509_get_subject_name(x));   // self
    X509V3_CTX ctx; X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, x, x, nullptr, nullptr, 0);
    if (X509_EXTENSION* e = X509V3_EXT_conf_nid(nullptr, &ctx, NID_basic_constraints,
                                                const_cast<char*>("critical,CA:TRUE"))) {
        X509_add_ext(x, e, -1); X509_EXTENSION_free(e);
    }
    X509_sign(x, key, EVP_sha256());
    return x;
}

// Leaf signed by `ca`/`ca_key`. days<0 produces an already-expired cert. Adds a
// SAN of "DNS:<cn>,IP:10.0.0.1".
X509* make_leaf(X509* ca, EVP_PKEY* ca_key, EVP_PKEY* leaf_key,
                const char* cn, long days) {
    X509* x = X509_new();
    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 2);
    if (days >= 0) {
        X509_gmtime_adj(X509_getm_notBefore(x), 0);
        X509_gmtime_adj(X509_getm_notAfter(x), 60L * 60 * 24 * days);
    } else {
        X509_gmtime_adj(X509_getm_notBefore(x), 60L * 60 * 24 * (days - 1));  // started in the past
        X509_gmtime_adj(X509_getm_notAfter(x),  60L * 60 * 24 * days);        // ended in the past
    }
    X509_set_pubkey(x, leaf_key);
    set_cn(x, cn);
    X509_set_issuer_name(x, X509_get_subject_name(ca));
    X509V3_CTX ctx; X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, ca, x, nullptr, nullptr, 0);
    std::string san = std::string("DNS:") + cn + ",IP:10.0.0.1";
    if (X509_EXTENSION* e = X509V3_EXT_conf_nid(nullptr, &ctx, NID_subject_alt_name,
                                                const_cast<char*>(san.c_str()))) {
        X509_add_ext(x, e, -1); X509_EXTENSION_free(e);
    }
    X509_sign(x, ca_key, EVP_sha256());
    return x;
}

std::string to_pem(X509* x) {
    BIO* bio = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(bio, x);
    char* data = nullptr;
    long n = BIO_get_mem_data(bio, &data);
    std::string out(data, (size_t)n);
    BIO_free(bio);
    return out;
}

Bytes to_der(X509* x) {
    unsigned char* buf = nullptr;
    int n = i2d_X509(x, &buf);
    Bytes b((const char*)buf, n > 0 ? (size_t)n : 0);
    OPENSSL_free(buf);
    return b;
}
}  // namespace

// ── Hash::sha256 — known vectors ──────────────────────────────────────────────

TEST_CASE("Hash::sha256 — empty string", "[crypto]") {
    // FIPS 180-4 / verified against Python hashlib.sha256
    REQUIRE(Hash::sha256("") ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE("Hash::sha256 — 'abc'", "[crypto]") {
    REQUIRE(Hash::sha256("abc") ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("Hash::sha256 — 'hello world'", "[crypto]") {
    REQUIRE(Hash::sha256("hello world") ==
        "b94d27b9934d3e08a52e52d7da7dabfac484efe37a5380ee9088f7ace2efcde9");
}

TEST_CASE("Hash::sha256 — output is always 64 lowercase hex characters", "[crypto]") {
    REQUIRE(Hash::sha256("").size()                    == 64);
    REQUIRE(Hash::sha256("a").size()                   == 64);
    REQUIRE(Hash::sha256("hello world").size()         == 64);
    REQUIRE(Hash::sha256(std::string(1000, 'x')).size() == 64);
}

TEST_CASE("Hash::sha256 — different inputs produce different hashes", "[crypto]") {
    REQUIRE(Hash::sha256("a")   != Hash::sha256("b"));
    REQUIRE(Hash::sha256("abc") != Hash::sha256("ABC"));
    REQUIRE(Hash::sha256("")    != Hash::sha256(" "));
}

TEST_CASE("Hash::sha256 — deterministic across multiple calls", "[crypto]") {
    REQUIRE(Hash::sha256("test input") == Hash::sha256("test input"));
}

// ── Hash::md5 — known vectors ─────────────────────────────────────────────────

TEST_CASE("Hash::md5 — empty string", "[crypto]") {
    // RFC 1321 test vector
    REQUIRE(Hash::md5("") == "d41d8cd98f00b204e9800998ecf8427e");
}

TEST_CASE("Hash::md5 — 'abc'", "[crypto]") {
    REQUIRE(Hash::md5("abc") == "900150983cd24fb0d6963f7d28e17f72");
}

TEST_CASE("Hash::md5 — 'hello world'", "[crypto]") {
    REQUIRE(Hash::md5("hello world") == "5eb63bbbe01eeed093cb22bb8f5acdc3");
}

TEST_CASE("Hash::md5 — output is always 32 lowercase hex characters", "[crypto]") {
    REQUIRE(Hash::md5("").size()                    == 32);
    REQUIRE(Hash::md5("any input").size()           == 32);
    REQUIRE(Hash::md5(std::string(500, 'z')).size() == 32);
}

TEST_CASE("Hash::md5 — deterministic", "[crypto]") {
    REQUIRE(Hash::md5("same") == Hash::md5("same"));
}

TEST_CASE("Hash::md5 — different inputs produce different hashes", "[crypto]") {
    REQUIRE(Hash::md5("a") != Hash::md5("b"));
    REQUIRE(Hash::md5("") != Hash::md5(" "));
}

// ── Base64::encode / decode ───────────────────────────────────────────────────

TEST_CASE("Base64::encode — RFC 4648 known vectors", "[crypto]") {
    REQUIRE(Base64::encode("")       == "");
    REQUIRE(Base64::encode("f")      == "Zg==");
    REQUIRE(Base64::encode("fo")     == "Zm8=");
    REQUIRE(Base64::encode("foo")    == "Zm9v");
    REQUIRE(Base64::encode("foob")   == "Zm9vYg==");
    REQUIRE(Base64::encode("fooba")  == "Zm9vYmE=");
    REQUIRE(Base64::encode("foobar") == "Zm9vYmFy");
}

TEST_CASE("Base64::encode — 'hello world'", "[crypto]") {
    REQUIRE(Base64::encode("hello world") == "aGVsbG8gd29ybGQ=");
}

TEST_CASE("Base64::decode — RFC 4648 known vectors", "[crypto]") {
    REQUIRE(Base64::decode("")         == "");
    REQUIRE(Base64::decode("Zg==")     == "f");
    REQUIRE(Base64::decode("Zm8=")     == "fo");
    REQUIRE(Base64::decode("Zm9v")     == "foo");
    REQUIRE(Base64::decode("Zm9vYmFy") == "foobar");
}

TEST_CASE("Base64 — encode/decode round-trip for arbitrary strings", "[crypto]") {
    auto check = [](const std::string& s) {
        REQUIRE(Base64::decode(Base64::encode(s)) == s);
    };
    check("");
    check("a");
    check("hello world");
    check("The quick brown fox jumps over the lazy dog");
    check(std::string(100, 'x'));
    check(std::string(99, 'y'));   // length not divisible by 3
}

TEST_CASE("Base64 — round-trip preserves all byte values 0-255", "[crypto]") {
    std::string binary;
    for (int i = 0; i < 256; ++i) binary += static_cast<char>(i);
    REQUIRE(Base64::decode(Base64::encode(binary)) == binary);
}

// ── Hash::hmacSha256 ──────────────────────────────────────────────────────────

TEST_CASE("Hash::hmacSha256 — RFC 4231 vectors", "[crypto]") {
    // RFC 4231 test case 2 (the authoritative HMAC-SHA256 vector).
    REQUIRE(Hash::hmacSha256("what do ya want for nothing?", "Jefe") ==
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    // RFC 4231 test case 1: key = 0x0b x20, msg = "Hi There".
    REQUIRE(Hash::hmacSha256("Hi There", std::string(20, (char)0x0b)) ==
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    // And a plain ASCII pair, matching standard HMAC-SHA256 (e.g. Python hmac).
    REQUIRE(Hash::hmacSha256("message", "key") ==
        "6e9ef29b75fffc5b7abae527d58fdadb2fe42e7219011976917343065f58ed4a");
}

TEST_CASE("Hash::hmacSha256 — output is 64 hex characters", "[crypto]") {
    REQUIRE(Hash::hmacSha256("msg", "k").size() == 64);
    REQUIRE(Hash::hmacSha256("", "").size()     == 64);
}

TEST_CASE("Hash::hmacSha256 — deterministic", "[crypto]") {
    REQUIRE(Hash::hmacSha256("msg", "key") == Hash::hmacSha256("msg", "key"));
}

TEST_CASE("Hash::hmacSha256 — key change alters output", "[crypto]") {
    REQUIRE(Hash::hmacSha256("msg", "key1") != Hash::hmacSha256("msg", "key2"));
}

TEST_CASE("Hash::hmacSha256 — message change alters output", "[crypto]") {
    REQUIRE(Hash::hmacSha256("msg1", "key") != Hash::hmacSha256("msg2", "key"));
}

// ── PBKDF2-HMAC-SHA256 — known vectors (verified vs Python hashlib) ───────────

TEST_CASE("Crypto::pbkdf2 — password/salt, 1 iteration", "[crypto]") {
    // hashlib.pbkdf2_hmac('sha256', b'password', b'salt', 1, 32).hex()
    // salt 'salt' = hex 73616c74
    REQUIRE(Crypto::pbkdf2("password", "73616c74", 1, 32) ==
        "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
}

TEST_CASE("Crypto::pbkdf2 — password/salt, 4096 iterations", "[crypto]") {
    REQUIRE(Crypto::pbkdf2("password", "73616c74", 4096, 32) ==
        "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
}

TEST_CASE("Crypto::pbkdf2 — output length tracks requested bytes", "[crypto]") {
    REQUIRE(Crypto::pbkdf2("pw", "00", 1, 16).size() == 32);  // 16 bytes => 32 hex
    REQUIRE(Crypto::pbkdf2("pw", "00", 1, 64).size() == 128);
}

TEST_CASE("Crypto::pbkdf2 — rejects bad parameters", "[crypto]") {
    REQUIRE_THROWS_AS(Crypto::pbkdf2("pw", "00", 0, 32),  Exception);  // iterations < 1
    REQUIRE_THROWS_AS(Crypto::pbkdf2("pw", "00", 1, 0),   Exception);  // length < 1
    REQUIRE_THROWS_AS(Crypto::pbkdf2("pw", "0",  1, 32),  Exception);  // odd-length hex salt
}

// ── Crypto::randomHex ─────────────────────────────────────────────────────────

TEST_CASE("Crypto::randomHex — length is 2*n", "[crypto]") {
    REQUIRE(Crypto::randomHex(0).size()  == 0);
    REQUIRE(Crypto::randomHex(16).size() == 32);
    REQUIRE(Crypto::randomHex(32).size() == 64);
}

TEST_CASE("Crypto::randomHex — successive calls differ", "[crypto]") {
    REQUIRE(Crypto::randomHex(32) != Crypto::randomHex(32));
}

TEST_CASE("Crypto::randomHex — rejects negative count", "[crypto]") {
    REQUIRE_THROWS_AS(Crypto::randomHex(-1), Exception);
}

// ── AES encrypt/decrypt — round-trips and authentication ──────────────────────

TEST_CASE("AES — round-trips a plaintext", "[crypto]") {
    std::string pt = "correct horse battery staple";
    std::string blob = AES::encrypt(pt, "master");
    REQUIRE(AES::decrypt(blob, "master") == pt);
}

TEST_CASE("AES — round-trips empty plaintext", "[crypto]") {
    std::string blob = AES::encrypt("", "pw");
    REQUIRE(AES::decrypt(blob, "pw").empty());
}

TEST_CASE("AES — round-trips binary and multi-block data", "[crypto]") {
    std::string pt; for (int i = 0; i < 500; ++i) pt += (char)(i & 0xff);
    std::string blob = AES::encrypt(pt, "k");
    REQUIRE(AES::decrypt(blob, "k") == pt);
}

TEST_CASE("AES — encryption is non-deterministic (fresh salt/IV)", "[crypto]") {
    REQUIRE(AES::encrypt("same", "pw") != AES::encrypt("same", "pw"));
}

TEST_CASE("AES — wrong password is rejected", "[crypto]") {
    std::string blob = AES::encrypt("secret", "right");
    REQUIRE_THROWS_AS(AES::decrypt(blob, "wrong"), Exception);
}

TEST_CASE("AES — tampered ciphertext is rejected (authentication)", "[crypto]") {
    std::string blob = AES::encrypt("secret data here", "pw");
    std::string raw  = Base64Impl::decode(blob);
    raw[raw.size() / 2] ^= 0x01;                 // flip a bit in the body
    std::string tampered = Base64Impl::encode(raw);
    REQUIRE_THROWS_AS(AES::decrypt(tampered, "pw"), Exception);
}

TEST_CASE("AES — truncated blob is rejected", "[crypto]") {
    REQUIRE_THROWS_AS(AES::decrypt("AAAA", "pw"), Exception);
    REQUIRE_THROWS_AS(AES::decrypt("", "pw"),     Exception);
}

// ── Random — CSPRNG (getrandom(2)-backed) ─────────────────────────────────────
// Per the handoff: assert only lengths, ranges, and char-sets — never specific
// random values. Statistical checks are deliberately coarse to stay non-flaky.

TEST_CASE("Random::secureBytes — returns exactly n bytes", "[crypto]") {
    REQUIRE(Random::secureBytes(32).count() == 32);
    REQUIRE(Random::secureBytes(1).count()  == 1);
    REQUIRE(Random::secureBytes(256).count() == 256);
}

TEST_CASE("Random::secureBytes — n==0 returns empty Bytes", "[crypto]") {
    REQUIRE(Random::secureBytes(0).count() == 0);
    REQUIRE(Random::secureBytes(0).isEmpty());
}

TEST_CASE("Random::secureBytes — successive draws differ (smoke)", "[crypto]") {
    // Collision on 32 bytes is astronomically unlikely; a fine smoke test.
    REQUIRE(Random::secureBytes(32).toString() != Random::secureBytes(32).toString());
}

TEST_CASE("Random::secureBytes — negative count throws", "[crypto]") {
    REQUIRE_THROWS_AS(Random::secureBytes(-1), Exception);
}

TEST_CASE("Random::secureIntBelow — results stay in 0..bound-1", "[crypto]") {
    for (int i = 0; i < 5000; ++i) {
        int64_t x = Random::secureIntBelow(6);
        REQUIRE(x >= 0);
        REQUIRE(x <  6);
    }
}

TEST_CASE("Random::secureIntBelow — coarse uniformity (every bucket hit)", "[crypto]") {
    bool seen[6] = { false, false, false, false, false, false };
    for (int i = 0; i < 20000; ++i) seen[Random::secureIntBelow(6)] = true;
    for (int b = 0; b < 6; ++b) REQUIRE(seen[b]);   // each bucket non-empty
}

TEST_CASE("Random::secureIntBelow — bound of 1 is always 0", "[crypto]") {
    for (int i = 0; i < 100; ++i) REQUIRE(Random::secureIntBelow(1) == 0);
}

TEST_CASE("Random::secureIntBelow — non-positive bound throws", "[crypto]") {
    REQUIRE_THROWS_AS(Random::secureIntBelow(0),  Exception);
    REQUIRE_THROWS_AS(Random::secureIntBelow(-5), Exception);
}

TEST_CASE("Random::hexToken — length is 2*nBytes, lowercase hex only", "[crypto]") {
    std::string t = Random::hexToken(16);
    REQUIRE(t.size() == 32);
    for (char c : t) {
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        REQUIRE(ok);
    }
    REQUIRE(Random::hexToken(0).empty());
}

TEST_CASE("Random::hexToken — negative count throws", "[crypto]") {
    REQUIRE_THROWS_AS(Random::hexToken(-1), Exception);
}

TEST_CASE("Random::uuid4 — RFC-4122 v4 shape", "[crypto]") {
    std::string u = Random::uuid4();
    REQUIRE(u.size() == 36);
    REQUIRE(u[8]  == '-');
    REQUIRE(u[13] == '-');
    REQUIRE(u[18] == '-');
    REQUIRE(u[23] == '-');
    REQUIRE(u[14] == '4');                          // version nibble
    char variant = u[19];                            // must be 8, 9, a, or b
    bool variant_ok = (variant == '8' || variant == '9' ||
                       variant == 'a' || variant == 'b');
    REQUIRE(variant_ok);
    for (size_t i = 0; i < u.size(); ++i) {
        if (i==8||i==13||i==18||i==23) continue;     // dash positions
        bool hex = (u[i] >= '0' && u[i] <= '9') || (u[i] >= 'a' && u[i] <= 'f');
        REQUIRE(hex);
    }
}

TEST_CASE("Random::uuid4 — successive UUIDs differ (smoke)", "[crypto]") {
    REQUIRE(Random::uuid4() != Random::uuid4());
}

// ── CRYPTO-4: X.509 Certificate inspection ────────────────────────────────────

TEST_CASE("Certificate parses fields from a CA-signed leaf", "[crypto][x509]") {
    EVP_PKEY* cak = gen_key(); X509* ca = make_ca(cak);
    EVP_PKEY* lk  = gen_key(); X509* leaf = make_leaf(ca, cak, lk, "leaf.example", 365);
    std::string pem = to_pem(leaf);

    auto c = Certificate::fromPEM(pem);
    REQUIRE(c != nullptr);
    REQUIRE(c->get_subject().find("CN=leaf.example") != std::string::npos);
    REQUIRE(c->get_issuer().find("CN=Yeet Test CA") != std::string::npos);
    REQUIRE(c->get_version() == 3);
    REQUIRE(c->get_publicKeyAlgorithm() == "rsaEncryption");
    REQUIRE(c->get_publicKeyBits() == 2048);
    REQUIRE(c->get_signatureAlgorithm() == "sha256WithRSAEncryption");
    REQUIRE(c->get_fingerprintSHA256().size() == 64);
    REQUIRE(c->get_fingerprintSHA1().size() == 40);
    REQUIRE(c->get_isCA() == false);
    REQUIRE(c->get_isSelfSigned() == false);
    REQUIRE(c->get_isValidNow() == true);
    REQUIRE(c->get_isExpired() == false);
    REQUIRE(c->get_daysUntilExpiry() > 360);
    REQUIRE(c->get_serialNumber().empty() == false);

    X509_free(leaf); X509_free(ca); EVP_PKEY_free(lk); EVP_PKEY_free(cak);
}

TEST_CASE("Certificate reports CA and self-signed for the CA cert", "[crypto][x509]") {
    EVP_PKEY* cak = gen_key(); X509* ca = make_ca(cak);
    auto c = Certificate::fromPEM(to_pem(ca));
    REQUIRE(c != nullptr);
    REQUIRE(c->get_isCA() == true);
    REQUIRE(c->get_isSelfSigned() == true);
    X509_free(ca); EVP_PKEY_free(cak);
}

TEST_CASE("Certificate subjectAltNames extracts DNS and IP entries", "[crypto][x509]") {
    EVP_PKEY* cak = gen_key(); X509* ca = make_ca(cak);
    EVP_PKEY* lk  = gen_key(); X509* leaf = make_leaf(ca, cak, lk, "san.example", 365);
    auto c = Certificate::fromPEM(to_pem(leaf));
    REQUIRE(c != nullptr);
    auto sans = c->subjectAltNames();
    REQUIRE(std::find(sans.begin(), sans.end(), "DNS:san.example") != sans.end());
    REQUIRE(std::find(sans.begin(), sans.end(), "IP:10.0.0.1") != sans.end());
    X509_free(leaf); X509_free(ca); EVP_PKEY_free(lk); EVP_PKEY_free(cak);
}

TEST_CASE("Certificate verifyAgainstCA accepts the signer and rejects a stranger", "[crypto][x509]") {
    EVP_PKEY* cak = gen_key(); X509* ca = make_ca(cak, "Real CA");
    EVP_PKEY* lk  = gen_key(); X509* leaf = make_leaf(ca, cak, lk, "leaf.example", 365);
    EVP_PKEY* ok2 = gen_key(); X509* other = make_ca(ok2, "Unrelated CA");

    auto leafC  = Certificate::fromPEM(to_pem(leaf));
    auto caC    = Certificate::fromPEM(to_pem(ca));
    auto otherC = Certificate::fromPEM(to_pem(other));
    REQUIRE(leafC != nullptr);
    REQUIRE(leafC->verifyAgainstCA(caC) == true);     // signed by this CA
    REQUIRE(leafC->verifyAgainstCA(otherC) == false); // not signed by this CA

    X509_free(leaf); X509_free(ca); X509_free(other);
    EVP_PKEY_free(lk); EVP_PKEY_free(cak); EVP_PKEY_free(ok2);
}

TEST_CASE("Certificate flags an expired cert", "[crypto][x509]") {
    EVP_PKEY* cak = gen_key(); X509* ca = make_ca(cak);
    EVP_PKEY* lk  = gen_key(); X509* leaf = make_leaf(ca, cak, lk, "old.example", -5);  // expired
    auto c = Certificate::fromPEM(to_pem(leaf));
    REQUIRE(c != nullptr);
    REQUIRE(c->get_isExpired() == true);
    REQUIRE(c->get_isValidNow() == false);
    REQUIRE(c->get_daysUntilExpiry() < 0);
    // and an expired leaf fails verification even against its real CA
    auto caC = Certificate::fromPEM(to_pem(ca));
    REQUIRE(c->verifyAgainstCA(caC) == false);
    X509_free(leaf); X509_free(ca); EVP_PKEY_free(lk); EVP_PKEY_free(cak);
}

TEST_CASE("Certificate DER round-trips to the same fingerprint", "[crypto][x509]") {
    EVP_PKEY* cak = gen_key(); X509* ca = make_ca(cak);
    EVP_PKEY* lk  = gen_key(); X509* leaf = make_leaf(ca, cak, lk, "der.example", 365);

    auto fromP = Certificate::fromPEM(to_pem(leaf));
    auto fromD = Certificate::fromDER(to_der(leaf));
    REQUIRE(fromP != nullptr);
    REQUIRE(fromD != nullptr);
    REQUIRE(fromP->get_fingerprintSHA256() == fromD->get_fingerprintSHA256());

    X509_free(leaf); X509_free(ca); EVP_PKEY_free(lk); EVP_PKEY_free(cak);
}

// Null-safety follow-up 5: the parsers are NonNull<Certificate> and THROW (with OpenSSL's
// reason) on malformed input instead of returning nullptr.
TEST_CASE("Certificate factories reject malformed input by throwing", "[crypto][x509]") {
    STATIC_REQUIRE(::std::is_same_v<decltype(Certificate::fromPEM("")), ::Yeet::Core::NonNull<Certificate>>);
    STATIC_REQUIRE(::std::is_same_v<decltype(Certificate::fromDER(Bytes())), ::Yeet::Core::NonNull<Certificate>>);
    REQUIRE_THROWS_WITH(Certificate::fromPEM("not a certificate"), Catch::Matchers::ContainsSubstring("Certificate.fromPEM"));
    REQUIRE_THROWS_AS(Certificate::fromPEM(""), ::Yeet::Core::Exception);
    REQUIRE_THROWS_WITH(Certificate::fromDER(Bytes()), Catch::Matchers::ContainsSubstring("the bytes are empty"));
    REQUIRE_THROWS_WITH(Certificate::fromDER(Bytes("\x01\x02\x03\x04", 4)), Catch::Matchers::ContainsSubstring("Certificate.fromDER"));
}

// P2-8: RSA-OAEP public-key encryption. Encrypt through the Crypto API, decrypt with the
// matching private key, and confirm the plaintext round-trips. (MySQL's caching_sha2
// full-auth relies on this; the primitive lives here so one module owns OpenSSL.)
TEST_CASE("Crypto.rsaEncryptOAEP round-trips through a real RSA key (P2-8)", "[crypto][rsa]") {
    EVP_PKEY* key = EVP_RSA_gen(2048);
    REQUIRE(key != nullptr);
    BIO* pub = BIO_new(BIO_s_mem());
    REQUIRE(PEM_write_bio_PUBKEY(pub, key) == 1);
    char* pd = nullptr; long pl = BIO_get_mem_data(pub, &pd);
    ::std::string pub_pem(pd, (size_t)pl);

    ::std::vector<uint8_t> msg;
    for (int i = 0; i < 40; ++i) msg.push_back((uint8_t)(i * 3 + 1));

    Bytes ct = Crypto::rsaEncryptOAEP(Bytes(msg), pub_pem);
    ::std::string cts = ct.toString();
    REQUIRE(cts.size() >= 256);                 // 2048-bit RSA block
    REQUIRE(cts != ::std::string(msg.begin(), msg.end()));   // actually encrypted

    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(key, nullptr);
    REQUIRE(ctx != nullptr);
    REQUIRE(EVP_PKEY_decrypt_init(ctx) > 0);
    REQUIRE(EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) > 0);
    ::std::vector<uint8_t> ctv(cts.begin(), cts.end());
    size_t outlen = 0;
    REQUIRE(EVP_PKEY_decrypt(ctx, nullptr, &outlen, ctv.data(), ctv.size()) > 0);
    ::std::vector<uint8_t> pt(outlen);
    REQUIRE(EVP_PKEY_decrypt(ctx, pt.data(), &outlen, ctv.data(), ctv.size()) > 0);
    pt.resize(outlen);
    REQUIRE(pt == msg);                         // recovered the plaintext

    REQUIRE_THROWS_AS(Crypto::rsaEncryptOAEP(Bytes(msg), "-----BEGIN nonsense-----"), Exception);

    EVP_PKEY_CTX_free(ctx);
    BIO_free(pub);
    EVP_PKEY_free(key);
}

// KeyPair::encrypt now defaults to OAEP-SHA-256, and decrypt accepts both
// SHA-256 and legacy SHA-1 ciphertexts. This proves (a) the new round-trip, (b) a SHA-1 blob
// still decrypts (the fallback for old data / SHA-1 peers), and (c) encrypt() really emits
// SHA-256 — a SHA-1-only raw decrypt of its output fails while a SHA-256 one succeeds.
TEST_CASE("KeyPair OAEP uses SHA-256 by default and falls back to SHA-1 (C-3)", "[crypto][rsa]") {
    auto kp = KeyPair::generateRSA(2048);
    const ::std::string msg = "C-3 OAEP hash migration payload";

    // (a) New default round-trips.
    REQUIRE(kp->decrypt(kp->encrypt(msg)) == msg);

    // Load the pair into raw OpenSSL from its PEMs for hash-specific checks.
    ::std::string pubPem = kp->publicPEM(), prvPem = kp->privatePEM();
    BIO* pubb = BIO_new_mem_buf(pubPem.data(), (int)pubPem.size());
    BIO* prvb = BIO_new_mem_buf(prvPem.data(), (int)prvPem.size());
    EVP_PKEY* pub = PEM_read_bio_PUBKEY(pubb, nullptr, nullptr, nullptr);
    EVP_PKEY* prv = PEM_read_bio_PrivateKey(prvb, nullptr, nullptr, nullptr);
    REQUIRE(pub != nullptr);
    REQUIRE(prv != nullptr);

    auto raw_oaep_encrypt = [&](const EVP_MD* md) -> ::std::string {
        EVP_PKEY_CTX* c = EVP_PKEY_CTX_new(pub, nullptr);
        REQUIRE(c != nullptr);
        REQUIRE(EVP_PKEY_encrypt_init(c) > 0);
        REQUIRE(EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_OAEP_PADDING) > 0);
        REQUIRE(EVP_PKEY_CTX_set_rsa_oaep_md(c, md) > 0);
        REQUIRE(EVP_PKEY_CTX_set_rsa_mgf1_md(c, md) > 0);
        const unsigned char* in = (const unsigned char*)msg.data();
        size_t n = 0;
        REQUIRE(EVP_PKEY_encrypt(c, nullptr, &n, in, msg.size()) > 0);
        ::std::string ct(n, '\0');
        REQUIRE(EVP_PKEY_encrypt(c, (unsigned char*)&ct[0], &n, in, msg.size()) > 0);
        ct.resize(n);
        EVP_PKEY_CTX_free(c);
        return ct;
    };
    auto raw_oaep_decrypt = [&](const EVP_MD* md, const ::std::string& ct, ::std::string& out) -> bool {
        EVP_PKEY_CTX* c = EVP_PKEY_CTX_new(prv, nullptr);
        if (!c || EVP_PKEY_decrypt_init(c) <= 0) { if (c) EVP_PKEY_CTX_free(c); return false; }
        bool setup = EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_OAEP_PADDING) > 0
                  && EVP_PKEY_CTX_set_rsa_oaep_md(c, md) > 0
                  && EVP_PKEY_CTX_set_rsa_mgf1_md(c, md) > 0;
        bool ok = false; size_t n = 0;
        const unsigned char* in = (const unsigned char*)ct.data();
        if (setup && EVP_PKEY_decrypt(c, nullptr, &n, in, ct.size()) > 0) {
            out.resize(n);
            if (EVP_PKEY_decrypt(c, (unsigned char*)&out[0], &n, in, ct.size()) > 0) { out.resize(n); ok = true; }
        }
        EVP_PKEY_CTX_free(c);
        return ok;
    };

    // (b) A legacy SHA-1 OAEP ciphertext still decrypts via the fallback.
    REQUIRE(kp->decrypt(Base64::encode(raw_oaep_encrypt(EVP_sha1()))) == msg);
    // and a SHA-256 ciphertext decrypts via the primary path.
    REQUIRE(kp->decrypt(Base64::encode(raw_oaep_encrypt(EVP_sha256()))) == msg);

    // (c) encrypt() emits SHA-256, not SHA-1. Decode its base64url output to bytes, then confirm
    //     a raw SHA-256 decrypt recovers it while a raw SHA-1 decrypt fails.
    auto b64url_to_bytes = [](::std::string s) {
        for (char& ch : s) { if (ch == '-') ch = '+'; else if (ch == '_') ch = '/'; }
        while (s.size() % 4) s += '=';
        return Base64::decode(s);
    };
    ::std::string blobBytes = b64url_to_bytes(kp->encrypt(msg));
    ::std::string got, ignored;
    REQUIRE(raw_oaep_decrypt(EVP_sha256(), blobBytes, got));
    REQUIRE(got == msg);
    REQUIRE_FALSE(raw_oaep_decrypt(EVP_sha1(), blobBytes, ignored));

    EVP_PKEY_free(prv);
    EVP_PKEY_free(pub);
    BIO_free(prvb);
    BIO_free(pubb);
}
