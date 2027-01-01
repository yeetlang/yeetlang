// test_password_jwt.cpp — CRYPTO-3: password hashing & HS256 JWT.
// Built on the (now RFC-4231-correct) HMAC + the existing PBKDF2.

#include <catch2/catch_all.hpp>
#include "yeet_foundation_crypto.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Crypto;

// ── Password ──────────────────────────────────────────────────────────────────
TEST_CASE("Password.hash is self-describing and verifies", "[crypto][password]") {
    auto stored = Password::hashWithIterations("hunter2", 1000);
    REQUIRE(stored.rfind("pbkdf2-sha256$1000$", 0) == 0);   // algo + cost prefix
    REQUIRE(Password::verify("hunter2", stored));
}

TEST_CASE("Password.verify rejects the wrong password", "[crypto][password]") {
    auto stored = Password::hashWithIterations("hunter2", 1000);
    REQUIRE_FALSE(Password::verify("hunter3", stored));
}

TEST_CASE("Password.hash uses a fresh salt each time", "[crypto][password]") {
    REQUIRE(Password::hashWithIterations("same", 500) != Password::hashWithIterations("same", 500));
}

TEST_CASE("Password.verify is total on malformed input", "[crypto][password]") {
    REQUIRE_FALSE(Password::verify("x", "not-a-hash"));
    REQUIRE_FALSE(Password::verify("x", ""));
    REQUIRE_FALSE(Password::verify("x", "pbkdf2-sha256$abc$dead$beef"));   // bad iter count
    REQUIRE_FALSE(Password::verify("x", "scrypt$1$00$00"));                // unknown algo
}

TEST_CASE("Password.verify rejects a tampered hash", "[crypto][password]") {
    auto stored = Password::hashWithIterations("hunter2", 1000);
    stored.back() = (stored.back() == 'a' ? 'b' : 'a');
    REQUIRE_FALSE(Password::verify("hunter2", stored));
}

// ── JWT (HS256) ─────────────────────────────────────────────────────────────────
TEST_CASE("JWT round-trips and rejects bad signatures", "[crypto][jwt]") {
    auto tok = JWT::signHS256("{\"u\":1}", "secret");
    REQUIRE(JWT::verifyHS256(tok, "secret"));
    REQUIRE_FALSE(JWT::verifyHS256(tok, "wrong-secret"));
    REQUIRE(JWT::claimsOf(tok) == "{\"u\":1}");

    auto tampered = tok;
    tampered.back() = (tampered.back() == 'A' ? 'B' : 'A');
    REQUIRE_FALSE(JWT::verifyHS256(tampered, "secret"));
}

TEST_CASE("JWT.verifyHS256 is total on malformed tokens", "[crypto][jwt]") {
    REQUIRE_FALSE(JWT::verifyHS256("", "k"));
    REQUIRE_FALSE(JWT::verifyHS256("onlyonepart", "k"));
    REQUIRE_FALSE(JWT::verifyHS256("a.b", "k"));            // only one dot
    REQUIRE_FALSE(JWT::verifyHS256("a.b.c.d", "k"));        // too many dots
}

TEST_CASE("JWT HS256 matches the canonical jwt.io vector (interop)", "[crypto][jwt]") {
    auto claims = "{\"sub\":\"1234567890\",\"name\":\"John Doe\",\"iat\":1516239022}";
    auto token  = JWT::signHS256(claims, "your-256-bit-secret");
    REQUIRE(token ==
        "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9"
        ".eyJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkpvaG4gRG9lIiwiaWF0IjoxNTE2MjM5MDIyfQ"
        ".SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c");
    REQUIRE(JWT::verifyHS256(token, "your-256-bit-secret"));
}

// ── CRYPTO-5: argon2id ────────────────────────────────────────────────────────
TEST_CASE("Password.hash now uses argon2id and round-trips", "[crypto][password][argon2]") {
    auto stored = Password::hash("correct horse battery staple");
    REQUIRE(stored.rfind("$argon2id$", 0) == 0);                 // memory-hard default
    REQUIRE(Password::verify("correct horse battery staple", stored));
    REQUIRE_FALSE(Password::verify("Tr0ub4dor&3", stored));
    REQUIRE(Password::hash("same") != Password::hash("same"));   // fresh salt each time
}

TEST_CASE("Password.verify accepts an externally-produced argon2id hash (interop)", "[crypto][password][argon2]") {
    // Known-answer vector: this encoded hash was produced by an independent
    // implementation (argon2-cffi / the reference library) for password
    // "oracle-pw", with different cost parameters (m=65536,t=3,p=4) than our
    // defaults — verify must read the parameters from the string itself.
    const char* external =
        "$argon2id$v=19$m=65536,t=3,p=4$ExipP87lbro2k/fabc3chg$Kx7hNvQPeAVTrK1mciUQ9QW5fkzRj0p+xS6IWPqWCk8";
    REQUIRE(Password::verify("oracle-pw", external));
    REQUIRE_FALSE(Password::verify("wrong-pw", external));
}

TEST_CASE("Password.verify still accepts legacy PBKDF2 hashes (backward compat)", "[crypto][password][argon2]") {
    auto legacy = Password::hashWithIterations("hunter2", 1000);
    REQUIRE(legacy.rfind("pbkdf2-sha256$", 0) == 0);
    REQUIRE(Password::verify("hunter2", legacy));
    REQUIRE_FALSE(Password::verify("hunter3", legacy));
}
