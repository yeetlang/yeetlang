// yeet_foundation_crypto.h — Yeet Standard Library: Yeet.Foundation.Crypto
// Yeet usage: import Yeet.Foundation.Crypto: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.Crypto. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
// <argon2.h> is included by the .cpp, not here (CRYPTO-7), so this header parses
// alone. argon2 itself is a required system library of the module
// (build.system_libraries; module selection design §5).

// CRYPTO-4: OpenSSL X509 handle type, forward-declared at global scope (as net.h
// does for ssl_st) so this header does not drag <openssl/x509.h> into every
// program that imports Crypto. The definition lives only in crypto.cpp.
struct x509_st;
// CRYPTO-2: OpenSSL EVP_PKEY handle type, forward-declared at global scope (same
// arrangement as x509_st) so the asymmetric KeyPair API keeps <openssl/evp.h>
// out of this header. The definition lives only in crypto.cpp.
struct evp_pkey_st;

// System headers — included at global scope, never inside a namespace.
#include <cstdint>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). KeyPair's four factories and Certificate
// fromPEM:/fromDER: all throw on failure (NonNull); this module has no nullable pointer return.
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Foundation::Crypto {

// ---- Module: Crypto ----

// SHA-256 implementation (FIPS 180-4)
struct SHA256 {
    static ::std::string hash(const ::std::string& msg);
};

// MD5 implementation (RFC 1321)
struct MD5 {
    static ::std::string hash(const ::std::string& msg);
};

// HMAC-SHA256
struct HMAC {
    static ::std::string sha256(const ::std::string& msg, const ::std::string& key);
};

// Base64 encode/decode (RFC 4648)
struct Base64Impl {
    static ::std::string encode(const ::std::string& input);

    static ::std::string decode(const ::std::string& input);
};

/// Hash algorithm selector for the Bytes-based digest / HMAC API.
/// SHA-256/384/512 are the choices for new code; SHA-1 and MD5 are legacy, kept
/// only for interop (e.g. HOTP/TOTP authenticate with HMAC-SHA1) and must never
/// be used for new signatures or integrity where collision resistance matters.
enum class HashAlgorithm : int {
    /// SHA-256 (FIPS 180-4) — the default choice for new code.
    Sha256 = 0,
    /// SHA-384 (FIPS 180-4).
    Sha384 = 1,
    /// SHA-512 (FIPS 180-4).
    Sha512 = 2,
    /// SHA-1 — legacy, cryptographically weak; interop only (e.g. TOTP), never new work.
    Sha1 = 3,
    /// MD5 (RFC 1321) — legacy, cryptographically broken; non-security checksums / interop only.
    Md5 = 4
};

class Hash {
public:
/// The SHA-256 digest of the input (FIPS 180-4). Legacy hex-string form; prefer `digest:using:`.
YEET_API static ::std::string sha256(const ::std::string& input) { return SHA256::hash(input); }
/// The MD5 digest of the input (RFC 1321). Legacy hex-string form; prefer `digest:using:`.
YEET_API static ::std::string md5(const ::std::string& input) { return MD5::hash(input); }
/// The HMAC-SHA256 of the message under the key. Legacy hex-string form; prefer `hmac:key:using:`.
YEET_API static ::std::string hmacSha256(const ::std::string& msg, const ::std::string& key) { return HMAC::sha256(msg, key); }
/// Compares two strings (e.g. HMACs or tokens) in constant time — no early exit on the first differing byte, so it leaks no timing signal. Use this to compare secrets instead of ==, which short-circuits.
YEET_API_AS("equalsConstantTime:to:")
static bool equalsConstantTime(const ::std::string& a, const ::std::string& b);

/// The digest of the bytes under the given algorithm, as raw bytes (not hex).
YEET_API_AS("digest:using:")
static ::Yeet::Core::Bytes digest(const ::Yeet::Core::Bytes& data, HashAlgorithm algo);
/// The HMAC (RFC 2104) of the message under the key and algorithm, as raw bytes.
YEET_API_AS("hmac:key:using:")
static ::Yeet::Core::Bytes hmac(const ::Yeet::Core::Bytes& msg, const ::Yeet::Core::Bytes& key, HashAlgorithm algo);
/// The digest length in bytes for the algorithm (e.g. 32 for SHA-256, 64 for SHA-512).
YEET_API_AS("digestBytesFor:")
static int64_t digestBytesFor(HashAlgorithm algo);
/// The internal block size in bytes for the algorithm (64, or 128 for SHA-384/512).
YEET_API_AS("blockBytesFor:")
static int64_t blockBytesFor(HashAlgorithm algo);
};

// Legacy string<->string Base64 facade. Base64 is an encoding, not cryptography;
// the canonical home is now Bytes.base64 / Bytes.fromBase64: (Yeet.Core), alongside
// base32 and hex. These two remain for existing callers.
class Base64 {
public:
/// Base64-encode the input (RFC 4648). Legacy string form; prefer `[bytes base64]`.
YEET_API static ::std::string encode(const ::std::string& input) { return Base64Impl::encode(input); }
/// Base64-decode the input (RFC 4648). Legacy string form; prefer `[Bytes fromBase64:s]`. Malformed input returns "" — the same as empty input — so this form cannot tell you the input was bad.
YEET_API static ::std::string decode(const ::std::string& input) { return Base64Impl::decode(input); }
};

// ---- Two-way (reversible) encryption ----------------------------------------
// Added to support secret-at-rest use cases (e.g. a password vault).
// Implemented over OpenSSL (EVP / HMAC / PKCS5_PBKDF2_HMAC), like the rest of this
// module; the blob format below is this module's own. (These primitives were hand-rolled
// until C-1; the outputs are unchanged, so older blobs still open.)
//
//   AES-256 in CBC mode (FIPS-197), PKCS#7 padding.
//   Authenticated via Encrypt-then-MAC with HMAC-SHA256.
//   Keys derived from a passphrase with PBKDF2-HMAC-SHA256.
//   Salt / IV sourced from the system CSPRNG (/dev/urandom).

// Crypto — key derivation and secure randomness.
class Crypto {
public:
    /// n random bytes as a lowercase hex string (length 2n).
    YEET_API static ::std::string randomHex(int64_t n);

    /// PBKDF2-HMAC-SHA256. `salt` is hex-encoded; returns `length` derived bytes as a lowercase hex string. Throws on bad hex / params (iterations must be 1 to 100,000,000).
    YEET_API_AS("pbkdf2:salt:iterations:length:")
    static ::std::string pbkdf2(const ::std::string& password,
                                const ::std::string& saltHex,
                                int64_t iterations,
                                int64_t length);

    /// RSA-OAEP-encrypt a short blob with an RSA public key given in PEM form. The data must fit the key (for a 2048-bit key, at most ~190 bytes). Throws if the PEM cannot be parsed, the key is under 2048 bits, or the data is too large. Public-key encryption — only the matching private key can decrypt. (Used, for example, for MySQL caching_sha2_password full authentication over a channel without TLS.)
    YEET_API_AS("rsaEncryptOAEP:publicPEM:")
    static ::Yeet::Core::Bytes rsaEncryptOAEP(const ::Yeet::Core::Bytes& data,
                                              const ::std::string& publicKeyPEM);
};

// AES — passphrase-based authenticated encryption, and (CRYPTO-6) raw-key AEAD.
//
// encrypt:/decrypt: are the AT-REST pair: self-describing blob, PBKDF2 per call
// (deliberately expensive — ~seconds). aeadSeal:/aeadOpen: are the ON-THE-WIRE
// pair: AES-256-GCM over OpenSSL EVP under a caller-supplied raw 32-byte key,
// no KDF, microseconds per frame. Derive the session key ONCE with what's
// already here — Crypto.pbkdf2:salt:iterations:length: from a passcode, or
// KeyPair.sharedSecretWith: (ECDH) — then seal each frame with a fresh nonce.
// A (key, nonce) pair must never be reused: counter nonces or Random.secureBytes:12.
class AES {
public:
    /// Encrypt the plaintext under the password, returning a self-describing Base64 blob (version, KDF iterations, salt, IV, ciphertext, MAC). A fresh random salt + IV per call, so output differs every time. Throws on an empty password.
    YEET_API static ::std::string encrypt(const ::std::string& plaintext,
                                 const ::std::string& password);

    /// Decrypt a blob produced by encrypt:password:. Throws if the password is wrong or the blob was tampered with (indistinguishable by design); returns the recovered plaintext on success.
    YEET_API static ::std::string decrypt(const ::std::string& blob,
                                 const ::std::string& password);

    /// Seal plaintext with AES-256-GCM: key is 32 raw bytes, nonce 12 bytes (unique per key — never reuse a (key, nonce) pair), aad is authenticated-but-not-encrypted data (may be empty). Returns ciphertext with the 16-byte tag appended. No KDF — derive the key once (Crypto.pbkdf2 or KeyPair ECDH) and seal per frame cheaply.
    YEET_API_AS("aeadSeal:key:nonce:aad:")
    static ::Yeet::Core::Bytes aeadSeal(const ::Yeet::Core::Bytes& plaintext,
                                        const ::Yeet::Core::Bytes& key32,
                                        const ::Yeet::Core::Bytes& nonce12,
                                        const ::Yeet::Core::Bytes& aad);

    /// Open an aeadSeal: box (ciphertext with the 16-byte tag appended) under the same key, nonce and aad; returns the plaintext, and throws on authentication failure (wrong key, nonce or AAD, or tampered bytes).
    YEET_API_AS("aeadOpen:key:nonce:aad:")
    static ::Yeet::Core::Bytes aeadOpen(const ::Yeet::Core::Bytes& box,
                                        const ::Yeet::Core::Bytes& key32,
                                        const ::Yeet::Core::Bytes& nonce12,
                                        const ::Yeet::Core::Bytes& aad);

    // Default PBKDF2 work factor used by encrypt:.
    static const int64_t DEFAULT_ITERATIONS = 200000;
    // aeadSeal:/aeadOpen: sizes (AES-256-GCM).
    static const int64_t AEAD_KEY_BYTES   = 32;
    static const int64_t AEAD_NONCE_BYTES = 12;
    static const int64_t AEAD_TAG_BYTES   = 16;
};

// Random — cryptographically secure randomness, backed by getrandom(2) (the
// kernel CSPRNG). Deliberately kept distinct from any future fast/non-crypto
// RNG: the explicit `secure*` naming means callers can't reach for the wrong
// source. Never uses rand()/random()/std::mt19937. secureBytes: is the
// primitive; the rest are thin wrappers over it.
class Random {
public:
    /// n cryptographically secure bytes (getrandom(2)); n==0 → empty; throws for n<0 or n over 1 GiB.
    YEET_API static ::Yeet::Core::Bytes secureBytes(int64_t n);

    /// A full-range uniform secure 64-bit value.
    YEET_API static int64_t secureInt();

    /// An unbiased uniform integer in 0..bound-1 (rejection sampling); bound<=0 → throws.
    YEET_API static int64_t secureIntBelow(int64_t bound);

    /// nBytes secure bytes as a lowercase hex string (length 2·nBytes); nBytes<0 → throws.
    YEET_API static ::std::string hexToken(int64_t nBytes);

    /// An RFC-4122 version-4 UUID string (8-4-4-4-12 lowercase hex).
    YEET_API static ::std::string uuid4();
};

// Password — secure password hashing for storage. New hashes use argon2id
// (memory-hard, the current best-practice default, OWASP's first choice);
// verify: dispatches on the stored string's algorithm prefix, so existing
// PBKDF2-HMAC-SHA256 hashes keep verifying and can be transparently upgraded on
// next login. hashWithIterations: still produces PBKDF2 for callers who need it
// (e.g. FIPS contexts). verify: re-derives/checks in constant time and never
// throws on malformed input (returns false).
class Password {
public:
    /// Hash a password for storage with argon2id (the default, OWASP's first choice). Throws on an empty password.
    YEET_API static ::std::string hash(const ::std::string& password);
    /// Hash a password with PBKDF2-HMAC-SHA256 at the given iteration count, 1 to 100,000,000 (for callers who need PBKDF2, e.g. FIPS contexts). A low count is accepted as given; an empty password throws.
    YEET_API_AS("hash:iterations:")
    static ::std::string hashWithIterations(const ::std::string& password, int64_t iterations);
    /// Verify a password against a stored hash, dispatching on its algorithm prefix; constant-time, never throws on malformed input (returns false — as it does for a PBKDF2 hash shorter than 16 bytes). One thing throws, because it is not a mismatch: a stored hash that names more work than the ceiling allows — for argon2, over 1 GiB of memory, over 4 GiB-passes of memory times passes, or over 16 lanes (change these with setArgon2MaxMemoryKiB:maxWorkKiB:maxParallelism:); for PBKDF2, over 100,000,000 iterations or a hash longer than 64 bytes.
    YEET_API static bool verify(const ::std::string& password, const ::std::string& stored);
    /// Set, for the whole process, the most work verify: will do for a stored argon2 hash: the most memory in KiB, the most memory-times-passes in KiB, and the most lanes. The defaults are 1048576 (1 GiB), 4194304 (4 GiB-passes) and 16. Raise them to verify hashes imported from a system with stronger settings; lower them where a stored hash can come from someone you do not trust. Each must be at least 1; throws otherwise.
    YEET_API_AS("setArgon2MaxMemoryKiB:maxWorkKiB:maxParallelism:")
    static void setArgon2Limits(int64_t maxMemoryKiB, int64_t maxWorkKiB, int64_t maxParallelism);

    static const int64_t DEFAULT_ITERATIONS = 210000;   // PBKDF2-HMAC-SHA256 floor (hashWithIterations).
    static const int64_t SALT_BYTES = 16;
    static const int64_t HASH_BYTES = 32;

    // argon2id defaults — OWASP's first recommended configuration. Encoded into
    // the hash string, so they are self-describing and tunable per stored hash.
    static const uint32_t ARGON2_T_COST     = 2;       // iterations
    static const uint32_t ARGON2_M_COST_KIB = 19456;   // 19 MiB
    static const uint32_t ARGON2_PARALLELISM = 1;

    // The most work verify: will do for a stored argon2 hash (third,
    // T-6; : a ceiling, and exceeding it throws). A stored hash names its
    // own cost, and before this a hash string naming 2 GiB made one verify: allocate 2 GiB
    // and run for 20 s. The ceilings sit far above what hash: writes (19 MiB x 2 passes)
    // and just admit the strongest setting in common use — libsodium's "sensitive",
    // 1 GiB x 4 passes — so a hash brought in from another system still verifies.
    // These are the DEFAULTS: setArgon2MaxMemoryKiB:maxWorkKiB:maxParallelism: changes
    // them for the process.
    static const uint64_t ARGON2_MAX_M_COST_KIB  = 1048576;     // 1 GiB of memory
    static const uint64_t ARGON2_MAX_WORK_KIB    = 4194304;     // memory x passes: 4 GiB-passes (a few seconds)
    static const uint64_t ARGON2_MAX_PARALLELISM = 16;
};

// JWT — JSON Web Tokens. HS256 (HMAC-SHA256, symmetric) plus the asymmetric
// RS256 (RSA PKCS#1 v1.5 + SHA-256) and ES256 (ECDSA P-256 + SHA-256, JOSE raw
// r||s signature) families (CRYPTO-2). The caller supplies claims as a JSON
// string (build it with the JSON module); JWT handles JOSE base64url encoding +
// signing. The verify*: calls check the signature ONLY; the RS256/ES256 verifiers
// take the signer's PUBLIC key PEM. claimsOf: decodes the payload WITHOUT
// verifying — always verify separately before trusting claims.
//
// IMPORTANT: a successful verify* proves AUTHENTICITY, not
// freshness. It does not inspect `exp`/`nbf`, so a correctly-signed but EXPIRED
// (or not-yet-valid) token still returns true. Any caller that trusts a token for
// a session or for access control MUST also call claimsActive() on its claims and
// reject the token when that returns false. The two steps are deliberately
// separate; verifying without claimsActive() silently accepts expired tokens.
// Issuer/audience (`iss`/`aud`) are likewise the caller's to validate.
class JWT {
public:
    /// Sign the claims as an HS256 (HMAC-SHA256) JWT under the key. Throws on an empty key.
    YEET_API static ::std::string signHS256(const ::std::string& claimsJson, const ::std::string& key);
    /// Verify an HS256 token's SIGNATURE under the key. Does NOT check exp/nbf — pair with claimsActive() before trusting the token. Throws on an empty key (a secret that was never loaded is a configuration error, not a bad token).
    YEET_API static bool          verifyHS256(const ::std::string& token, const ::std::string& key);
    /// Sign the claims as an RS256 (RSA PKCS#1 v1.5 + SHA-256) JWT with the private-key PEM. Throws on an RSA key under 2048 bits.
    YEET_API_AS("signRS256:privatePEM:")
    static ::std::string signRS256(const ::std::string& claimsJson, const ::std::string& privateKeyPEM);
    /// Verify an RS256 token's SIGNATURE against the signer's public-key PEM. Does NOT check exp/nbf — pair with claimsActive() before trusting the token. Throws on an RSA key under 2048 bits (a key that weak is a configuration error, not a bad token).
    YEET_API_AS("verifyRS256:publicPEM:")
    static bool          verifyRS256(const ::std::string& token, const ::std::string& publicKeyPEM);
    /// Sign the claims as an ES256 (ECDSA P-256 + SHA-256, JOSE raw r||s) JWT with the private-key PEM.
    YEET_API_AS("signES256:privatePEM:")
    static ::std::string signES256(const ::std::string& claimsJson, const ::std::string& privateKeyPEM);
    /// Verify an ES256 token's SIGNATURE against the signer's public-key PEM. Does NOT check exp/nbf — pair with claimsActive() before trusting the token.
    YEET_API_AS("verifyES256:publicPEM:")
    static bool          verifyES256(const ::std::string& token, const ::std::string& publicKeyPEM);
    /// Decode a token's payload WITHOUT verifying; "" if malformed. Always verify separately before trusting claims.
    YEET_API static ::std::string claimsOf(const ::std::string& token);
    /// True if the claims JSON is currently time-valid: its `exp` (if present) is in the future and its `nbf` (if present) is in the past, each with 60s of clock-skew leeway. A signature check (verifyHS256/RS256/ES256) proves authenticity; this proves the token hasn't expired and has become active — call both. A token with neither claim is treated as active. Only top-level claims count; malformed JSON, or an `exp`/`nbf` that is duplicated or not a number, is not active.
    YEET_API_AS("claimsActive:")
    static bool claimsActive(const ::std::string& claimsJson);
};

// CRYPTO-4 — X.509 certificate inspection. Standalone parsing and verification
// of certificates, wrapping OpenSSL's X509 API. (TLS server-cert verification
// for HTTPS is already handled inside NET-5/libcurl; this is for inspecting a
// cert's fields, checking validity, and verifying a leaf against a CA out of
// band — e.g. cert pinning, a settings UI, or tooling.) Factories throw on a
// parse failure (with OpenSSL's reason); accessors never throw. OpenSSL types stay out of this header
// via the forward-declared x509_st above.
class KeyPair;   // declared below; Certificate::selfSignedWith: takes one

/// @lane record
class Certificate {
public:
    ::x509_st* _x = nullptr;     // owned X509*; freed in the destructor
    Certificate() = default;
    ~Certificate();
    Certificate(const Certificate&) = delete;
    Certificate& operator=(const Certificate&) = delete;

    /// Parse a certificate from a PEM string. Throws (a Core Exception with OpenSSL's reason) if the text is not a PEM X.509 certificate; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<Certificate> fromPEM(const ::std::string& pem);
    /// Parse a certificate from raw DER bytes. Throws (with OpenSSL's reason) for empty or undecodable bytes; the result is never null.
    YEET_API static ::Yeet::Core::NonNull<Certificate> fromDER(const ::Yeet::Core::Bytes& der);

    // CRYPTO-6 (TLS enablement): mint a self-signed certificate from an
    // in-process KeyPair — the SSH model's server half (self-signed cert,
    // clients pin its fingerprint on first use). Pairs with Sockets'
    // TLSContext serverWithCertificate:key:, so standing up a pinnable TLS
    // server needs no PEM files on disk and no external openssl call.
    /// Mint a self-signed X.509 v3 certificate (SHA-256, CA:FALSE, random serial) over the key pair, with subject and issuer CN set to `cn`, valid for `days` days from now (and from five minutes before now, so a peer with a slightly slow clock accepts it). When `cn` is a host name or an IP address it is also written as the certificate's subjectAltName, which is where clients look when they verify a host. The key pair must hold a private key; throws on a public-only pair, days < 1, or an OpenSSL failure. The result is never null.
    YEET_API_AS("selfSignedWith:subject:days:")
    static ::Yeet::Core::NonNull<Certificate> selfSignedWith(const ::std::shared_ptr<KeyPair>& key,
                                                             const ::std::string& cn,
                                                             int64_t days);

    /// This certificate as PEM text (the inverse of fromPEM:).
    YEET_API ::std::string get_pem() const;

    /// The subject distinguished name, one-line form (e.g. "/CN=localhost/O=Acme").
    YEET_API ::std::string get_subject() const;
    /// The issuer distinguished name, one-line form.
    YEET_API ::std::string get_issuer() const;
    /// The serial number, uppercase hex.
    YEET_API ::std::string get_serialNumber() const;
    /// The start of the validity window, human-readable UTC (e.g. "Jun 25 15:00:00 2026 GMT").
    YEET_API ::std::string get_notBefore() const;
    /// The end of the validity window, human-readable UTC.
    YEET_API ::std::string get_notAfter() const;
    /// The X.509 version (1/2/3).
    YEET_API int64_t       get_version() const;
    /// The signature algorithm (e.g. "sha256WithRSAEncryption").
    YEET_API ::std::string get_signatureAlgorithm() const;
    /// The public-key algorithm (e.g. "rsaEncryption").
    YEET_API ::std::string get_publicKeyAlgorithm() const;
    /// The public-key size in bits.
    YEET_API int64_t       get_publicKeyBits() const;
    /// The SHA-256 fingerprint, lowercase hex, no colons.
    YEET_API ::std::string get_fingerprintSHA256() const;
    /// The SHA-1 fingerprint, lowercase hex, no colons.
    YEET_API ::std::string get_fingerprintSHA1() const;
    /// Whether the basic-constraints CA flag is set.
    YEET_API bool          get_isCA() const;
    /// Whether the certificate is self-signed: its subject equals its issuer and its own key made its signature.
    YEET_API bool          get_isSelfSigned() const;
    /// Whether notBefore <= now <= notAfter.
    YEET_API bool          get_isValidNow() const;
    /// Whether now is past notAfter.
    YEET_API bool          get_isExpired() const;
    /// Days from now until notAfter (negative if past).
    YEET_API int64_t       get_daysUntilExpiry() const;

    /// The Subject Alternative Names as "DNS:host" / "IP:addr" strings (empty if none).
    YEET_API ::std::vector<::std::string> subjectAltNames() const;

    /// Whether this certificate is signed by `ca` (the sole trust anchor) and currently valid; false on any failure.
    YEET_API bool verifyAgainstCA(const ::std::shared_ptr<Certificate>& ca) const;
};
using CertificatePtr = ::std::shared_ptr<Certificate>;


// CRYPTO-2 — Asymmetric (public-key) cryptography over OpenSSL EVP_PKEY.
//
// A KeyPair holds an RSA or EC key. Generate a fresh one, or load from PEM. A
// pair loaded via fromPublicPEM: holds only the public half — it can verify and
// encrypt but not sign, decrypt, or derive a shared secret (those need the
// private key and raise an exception).
//
//   sign:/verify:signature:  RSA-PSS or ECDSA over SHA-256; signature is base64.
//   encrypt:/decrypt:        RSA-OAEP (RSA keys only). Asymmetric encryption is
//                            for small payloads — a 2048-bit RSA-OAEP block fits
//                            ~190 bytes; encrypt a random symmetric key, not bulk
//                            data. EC keys raise (use sharedSecretWith: instead).
//   sharedSecretWith:        ECDH (EC keys only) — returns the raw shared secret
//                            as hex; run it through a KDF before use as a key.
//
// PEM accessors live in `properties` (kp.publicPEM / kp.privatePEM); privatePEM
// raises on a public-only pair.
/// @lane record
class KeyPair {
public:
    ::evp_pkey_st* _pkey = nullptr;   // owned EVP_PKEY*; freed in the destructor
    bool           _hasPrivate = false;
    KeyPair() = default;
    ~KeyPair();
    KeyPair(const KeyPair&) = delete;
    KeyPair& operator=(const KeyPair&) = delete;

    /// Generate a fresh RSA key pair of the given bit size (2048 to 8192); throws on an invalid size or generation failure.
    YEET_API static ::Yeet::Core::NonNull<KeyPair> generateRSA(int64_t bits);
    /// Generate a fresh EC key pair on the named curve ("P-256", "P-384", or "P-521"); throws on an unsupported curve or generation failure.
    YEET_API static ::Yeet::Core::NonNull<KeyPair> generateEC(const ::std::string& curve);
    /// Load a key pair from a private-key PEM; throws if it is not a valid private key, or is an RSA key under 2048 bits.
    YEET_API static ::Yeet::Core::NonNull<KeyPair> fromPrivatePEM(const ::std::string& pem);
    /// Load a public-only key pair from a public-key PEM (can verify/encrypt, not sign/decrypt/derive); throws if it is not a valid public key, or is an RSA key under 2048 bits.
    YEET_API static ::Yeet::Core::NonNull<KeyPair> fromPublicPEM(const ::std::string& pem);

    /// Sign the message (RSA-PSS or ECDSA over SHA-256); returns the signature as unpadded base64url.
    YEET_API ::std::string sign(const ::std::string& message) const;
    /// Verify a signature over the message: what sign: returns (unpadded base64url), or standard base64 — one alphabet or the other, not a mix.
    YEET_API_AS("verify:signature:")
    bool          verify(const ::std::string& message, const ::std::string& signatureB64) const;
    /// Encrypt a small plaintext with RSA-OAEP (RSA keys only); returns unpadded base64url. EC keys raise.
    YEET_API ::std::string encrypt(const ::std::string& plaintext) const;
    /// Decrypt an RSA-OAEP blob — what encrypt: returns (unpadded base64url), or standard base64; returns the plaintext.
    YEET_API ::std::string decrypt(const ::std::string& blobB64) const;
    /// Derive an ECDH shared secret with the peer key (EC keys only), returned as hex.
    YEET_API ::std::string sharedSecretWith(const ::std::shared_ptr<KeyPair>& peer) const;

    // ADV-§4 Low: ECDH + full HKDF-SHA256 in one step, returning a uniformly random
    // 32-byte key (hex) safe to use directly as a symmetric key (AES-GCM, etc.).
    // Prefer this over sharedSecretWith:, whose raw ECDH coordinate is NOT uniformly
    // random and must be run through a KDF before use as a key.
    YEET_API_AS("deriveSharedKeyWith:")
    ::std::string deriveSharedKeyWith(const ::std::shared_ptr<KeyPair>& peer) const;

    /// The key algorithm: "RSA", "EC", or "".
    YEET_API ::std::string get_algorithm() const;
    /// The key size in bits.
    YEET_API int64_t       get_bits() const;
    /// Whether the pair holds a private key.
    YEET_API bool          get_hasPrivateKey() const;
    /// The public key as SubjectPublicKeyInfo PEM.
    /// @query
    YEET_API ::std::string publicPEM() const;
    /// The private key as PKCS#8 PEM (raises if public-only).
    /// @query
    YEET_API ::std::string privatePEM() const;
};
using KeyPairPtr = ::std::shared_ptr<KeyPair>;


}  // namespace Yeet::Foundation::Crypto

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
