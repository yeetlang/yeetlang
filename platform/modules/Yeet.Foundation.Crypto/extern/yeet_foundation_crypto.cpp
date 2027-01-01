// yeet_foundation_crypto.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_foundation_crypto.h"
#include <atomic>

// argon2 (Password.hash argon2id, CRYPTO-5) is a required system library of this
// module: a box
// without libargon2-dev cannot build Crypto, and the build says which package.
#include <argon2.h>

#include <fstream>
#include <ctime>          // ADV-§4: std::time for JWT exp/nbf checks
#include <climits>        // INT_MAX: OpenSSL's int-typed length parameters
#include <cstdlib>        // strtod: JWT numeric claims
#include <cmath>          // isfinite
#include <sys/random.h>   // getrandom(2) — kernel CSPRNG
#include <cerrno>
#include <cstring>        // memcpy
#include <arpa/inet.h>    // inet_pton: is a certificate's CN an IP address?

// CRYPTO-4: OpenSSL X509 inspection. Included after the module header so the
// X509 / BIO / EVP symbols resolve at global scope (same arrangement as net.cpp).
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>    // CRYPTO: one-shot HMAC() for Hash.hmac:key:using:
#include <openssl/crypto.h>  // ADV-§4 Low: OPENSSL_cleanse to wipe secret buffers
#include <openssl/asn1.h>
#include <openssl/bn.h>
#include <openssl/rsa.h>    // RSA_PKCS1_OAEP_PADDING for Crypto.rsaEncryptOAEP:publicPEM:
#include <openssl/rsa.h>      // CRYPTO-2: RSA padding constants (PSS / OAEP / PKCS1v15)
#include <openssl/ec.h>       // CRYPTO-2: EC key generation
#include <openssl/ecdsa.h>    // CRYPTO-2: ECDSA_SIG <-> JOSE raw r||s conversion (ES256)
#include <openssl/obj_mac.h>  // CRYPTO-2: NID_* curve identifiers
#include <openssl/core_names.h> // ADV-§4 Low: OSSL_PKEY_PARAM_GROUP_NAME (ES256 curve check)

namespace Yeet::Foundation::Crypto {

// C-1. SHA-256, MD5, HMAC, PBKDF2 and AES-CBC used to be implemented
// by hand in this file — a leftover from when the module had no dependencies. It has
// linked OpenSSL since CRYPTO-2, so the hand-written versions bought nothing and cost
// two things: PBKDF2 ran ten times slower than OpenSSL's for the same output (an
// attacker's implementation is not slow, so that was ten times less protection per
// millisecond), and the table-driven AES was not constant-time. Every primitive below
// now calls OpenSSL. Outputs are bit-for-bit what they were: existing AES blobs, stored
// password hashes and HS256 tokens keep working.
namespace {

// Clears OpenSSL's per-thread error queue when a public entry point returns or throws.
// a failed call here (a bad PEM, a signature that does not
// verify) used to leave its errors queued, and the next SSL_read on the thread then
// reported them as its own — a clean close became "TLS protocol error".
struct ErrQueueGuard {
    ErrQueueGuard() = default;
    ErrQueueGuard(const ErrQueueGuard&) = delete;
    ErrQueueGuard& operator=(const ErrQueueGuard&) = delete;
    ~ErrQueueGuard() { ERR_clear_error(); }
};

inline ::std::string to_hex_(const unsigned char* p, size_t n) {
    static const char* h = "0123456789abcdef";
    ::std::string o; o.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) { o += h[p[i] >> 4]; o += h[p[i] & 15]; }
    return o;
}

// One-shot digest of msg under md, as raw bytes.
inline ::std::string digest_raw_(const EVP_MD* md, const ::std::string& msg, const char* what) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (EVP_Digest(msg.data(), msg.size(), out, &n, md, nullptr) != 1)
        throw ::Yeet::Core::Exception(::std::string(what) + ": digest computation failed");
    return ::std::string(reinterpret_cast<const char*>(out), n);
}

}  // namespace

::std::string SHA256::hash(const ::std::string& msg) {
    ErrQueueGuard eq;
    ::std::string d = digest_raw_(EVP_sha256(), msg, "Hash.sha256");
    return to_hex_(reinterpret_cast<const unsigned char*>(d.data()), d.size());
}

::std::string MD5::hash(const ::std::string& msg) {
    ErrQueueGuard eq;
    ::std::string d = digest_raw_(EVP_md5(), msg, "Hash.md5");
    return to_hex_(reinterpret_cast<const unsigned char*>(d.data()), d.size());
}

namespace {
// HMAC-SHA256 -> 32 raw bytes (RFC 2104), over OpenSSL. `::HMAC` is OpenSSL's function;
// the unqualified name in this namespace is the HMAC struct below.
inline ::std::string hmac_raw_(const ::std::string& key, const ::std::string& msg) {
    if (key.size() > (size_t)INT_MAX)
        throw ::Yeet::Core::Exception("Hash.hmacSha256: key is too large");
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    static const unsigned char none = 0;   // a non-null pointer for an empty key / message
    const unsigned char* k = key.empty() ? &none : reinterpret_cast<const unsigned char*>(key.data());
    const unsigned char* m = msg.empty() ? &none : reinterpret_cast<const unsigned char*>(msg.data());
    if (::HMAC(EVP_sha256(), k, (int)key.size(), m, msg.size(), out, &n) == nullptr)
        throw ::Yeet::Core::Exception("Hash.hmacSha256: HMAC computation failed");
    return ::std::string(reinterpret_cast<const char*>(out), n);
}
}  // namespace

::std::string HMAC::sha256(const ::std::string& msg, const ::std::string& key) {
    // Standard HMAC-SHA256 (RFC 2104 / RFC 4231), returned as lowercase hex.
    ErrQueueGuard eq;
    ::std::string d = hmac_raw_(key, msg);
    return to_hex_(reinterpret_cast<const unsigned char*>(d.data()), d.size());
}

::std::string Base64Impl::encode(const ::std::string& input) {
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    ::std::string result;
    result.reserve(((input.size() + 2) / 3) * 4);   // exact encoded length — one allocation, no growth reallocs
    // ADV-§4 Low: `val` accumulates shifted bytes; a signed `int` left-shift
    // overflows (UB) after a few bytes. Use unsigned (defined wraparound) and mask
    // to the bits actually in flight — only the low bits are ever read.
    unsigned int val=0; int bits=-6;
    for (unsigned char c : input) {
        val = ((val<<8) | c) & 0xFFFFFFu; bits+=8;
        while (bits>=0) { result+=chars[(val>>bits)&0x3f]; bits-=6; }
    }
    if (bits>-6) result+=chars[((val<<8)>>(bits+8))&0x3f];
    while (result.size()%4) result+='=';
    return result;
}

::std::string Base64Impl::decode(const ::std::string& input) {
    static const int lookup[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    ::std::string result;
    result.reserve((input.size() / 4) * 3 + 3);   // upper bound on decoded length — one allocation
    // ADV-§4 Low: unsigned accumulator (signed left-shift was UB); and reject
    // invalid characters instead of silently stopping at the first one — the old
    // `break` truncated "QUJD!!!!" to "ABC", so several encodings of one JWT
    // signature decoded to the same bytes and verified. '=' ends the data
    // (padding); ASCII whitespace is tolerated; anything else is malformed.
    //  '=' used to END the scan, so anything at all could follow
    // the padding ("QUJD=!!garbage!!" decoded to "ABC"). After the first '=' only more
    // padding and whitespace are accepted.
    unsigned int val=0; int bits=-8;
    bool padded=false;
    for (unsigned char c : input) {
        if (c=='=') { padded=true; continue; }               // padding — end of data
        int d = lookup[c];
        if (d==-1) {
            if (c==' '||c=='\n'||c=='\r'||c=='\t') continue; // tolerate whitespace
            return ::std::string();                          // malformed — reject
        }
        if (padded) return ::std::string();                  // data after padding — reject
        val=((val<<6)|(unsigned)d)&0xFFFFFFu; bits+=6;
        if (bits>=0) { result+=(char)((val>>bits)&0xff); bits-=8; }
    }
    return result;
}

// ============================================================================
// Two-way encryption: AES-256-CBC + Encrypt-then-MAC (HMAC-SHA256) + PBKDF2, all three
// over OpenSSL's EVP (the hand-rolled primitives this section once held were replaced
// in the audit of ). Internal helpers live in this anonymous
// namespace; the public surface is Crypto:: and AES:: (declared in the header).
// ============================================================================
namespace {

inline ::std::string hex_to_bytes_(const ::std::string& s) {
    if (s.size() % 2) throw ::Yeet::Core::Exception("Crypto: odd-length hex string");
    auto v = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        throw ::Yeet::Core::Exception("Crypto: invalid hex digit");
    };
    ::std::string o; o.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2) o += (char)((v(s[i]) << 4) | v(s[i+1]));
    return o;
}
inline ::std::string bytes_to_hex_(const ::std::string& b) {
    return to_hex_(reinterpret_cast<const unsigned char*>(b.data()), b.size());
}

// Wipes a secret-bearing string when it goes out of scope (also on a throw).
struct Wipe {
    ::std::string& s;
    explicit Wipe(::std::string& str) : s(str) {}
    Wipe(const Wipe&) = delete;
    Wipe& operator=(const Wipe&) = delete;
    ~Wipe() { if (!s.empty()) OPENSSL_cleanse(&s[0], s.size()); }
};

// The most random bytes one call hands out. A request beyond what the machine can
// allocate used to surface as std::bad_alloc, which Yeet code cannot catch; a stated
// limit fails the same way on every machine, and a sanitized build does not abort.
const int64_t RANDOM_MAX_BYTES = (int64_t)1 << 30;

// The largest PBKDF2 iteration count this module will run, for hashing and verifying
// alike (Password.verify: has refused more since ADV-§4).
const int64_t PBKDF2_MAX_ITERATIONS = 100000000;

// PBKDF2-HMAC-SHA256 -> dkLen raw bytes (OpenSSL's PKCS5_PBKDF2_HMAC).
inline ::std::string pbkdf2_raw_(const ::std::string& pw, const ::std::string& salt,
                                 uint32_t iters, size_t dkLen) {
    if (iters == 0) throw ::Yeet::Core::Exception("Crypto.pbkdf2: iterations must be >= 1");
    if (iters > (uint32_t)INT_MAX || dkLen > (size_t)INT_MAX || pw.size() > (size_t)INT_MAX || salt.size() > (size_t)INT_MAX)
        throw ::Yeet::Core::Exception("Crypto.pbkdf2: parameter too large");
    ::std::string out(dkLen, '\0');
    if (dkLen == 0) return out;
    static const unsigned char none = 0;   // a non-null pointer for an empty salt
    const unsigned char* sp = salt.empty() ? &none : reinterpret_cast<const unsigned char*>(salt.data());
    if (PKCS5_PBKDF2_HMAC(pw.empty() ? "" : pw.data(), (int)pw.size(), sp, (int)salt.size(), (int)iters,
                          EVP_sha256(), (int)dkLen, reinterpret_cast<unsigned char*>(&out[0])) != 1)
        throw ::Yeet::Core::Exception("Crypto.pbkdf2: key derivation failed");
    return out;
}

// --- AES-256-CBC with PKCS#7 padding (FIPS-197 / SP 800-38A), over OpenSSL EVP ------
// key is 32 bytes and iv 16; both callers derive / slice them to exactly that.
struct CipherCtx {
    EVP_CIPHER_CTX* c;
    CipherCtx() : c(EVP_CIPHER_CTX_new()) {}
    CipherCtx(const CipherCtx&) = delete;
    CipherCtx& operator=(const CipherCtx&) = delete;
    ~CipherCtx() { if (c) EVP_CIPHER_CTX_free(c); }
};

::std::string cbc_encrypt_(const ::std::string& key, const ::std::string& iv, const ::std::string& pt) {
    if (key.size() != 32 || iv.size() != 16) throw ::Yeet::Core::Exception("AES.encrypt: internal key/IV size error");
    if (pt.size() > (size_t)INT_MAX - 32) throw ::Yeet::Core::Exception("AES.encrypt: plaintext is too large (limit 2 GiB)");
    CipherCtx ctx;
    if (!ctx.c) throw ::Yeet::Core::Exception("AES.encrypt: EVP_CIPHER_CTX_new failed");
    if (EVP_EncryptInit_ex(ctx.c, EVP_aes_256_cbc(), nullptr,
                           reinterpret_cast<const unsigned char*>(key.data()),
                           reinterpret_cast<const unsigned char*>(iv.data())) != 1)
        throw ::Yeet::Core::Exception("AES.encrypt: cipher init failed");
    ::std::string out(pt.size() + 16, '\0');           // room for the PKCS#7 padding block
    int n1 = 0, n2 = 0;
    if (!pt.empty() && EVP_EncryptUpdate(ctx.c, reinterpret_cast<unsigned char*>(&out[0]), &n1,
                                         reinterpret_cast<const unsigned char*>(pt.data()), (int)pt.size()) != 1)
        throw ::Yeet::Core::Exception("AES.encrypt: encryption failed");
    if (EVP_EncryptFinal_ex(ctx.c, reinterpret_cast<unsigned char*>(&out[0]) + n1, &n2) != 1)
        throw ::Yeet::Core::Exception("AES.encrypt: encryption failed");
    out.resize((size_t)(n1 + n2));
    return out;
}
::std::string cbc_decrypt_(const ::std::string& key, const ::std::string& iv, const ::std::string& ct) {
    if (ct.empty() || ct.size()%16!=0) throw ::Yeet::Core::Exception("AES.decrypt: ciphertext length invalid");
    if (key.size() != 32 || iv.size() != 16) throw ::Yeet::Core::Exception("AES.decrypt: internal key/IV size error");
    if (ct.size() > (size_t)INT_MAX - 32) throw ::Yeet::Core::Exception("AES.decrypt: ciphertext is too large (limit 2 GiB)");
    CipherCtx ctx;
    if (!ctx.c) throw ::Yeet::Core::Exception("AES.decrypt: EVP_CIPHER_CTX_new failed");
    if (EVP_DecryptInit_ex(ctx.c, EVP_aes_256_cbc(), nullptr,
                           reinterpret_cast<const unsigned char*>(key.data()),
                           reinterpret_cast<const unsigned char*>(iv.data())) != 1)
        throw ::Yeet::Core::Exception("AES.decrypt: cipher init failed");
    ::std::string out(ct.size() + 16, '\0');
    int n1 = 0, n2 = 0;
    if (EVP_DecryptUpdate(ctx.c, reinterpret_cast<unsigned char*>(&out[0]), &n1,
                          reinterpret_cast<const unsigned char*>(ct.data()), (int)ct.size()) != 1)
        throw ::Yeet::Core::Exception("AES.decrypt: decryption failed");
    // Only reached after the MAC over the ciphertext has verified, so a padding failure
    // here is corruption the MAC key holder produced, not an oracle for an attacker.
    if (EVP_DecryptFinal_ex(ctx.c, reinterpret_cast<unsigned char*>(&out[0]) + n1, &n2) != 1)
        throw ::Yeet::Core::Exception("AES.decrypt: corrupt padding");
    out.resize((size_t)(n1 + n2));
    return out;
}

// /dev/urandom reader — only the fallback for a kernel without getrandom(2).
::std::string urandom_file_(size_t n) {
    ::std::ifstream f("/dev/urandom", ::std::ios::binary);
    if (!f) throw ::Yeet::Core::Exception("Crypto: system CSPRNG (/dev/urandom) unavailable");
    ::std::string out(n,0); f.read(&out[0], (::std::streamsize)n);
    if ((size_t)f.gcount()!=n) throw ::Yeet::Core::Exception("Crypto: short read from CSPRNG");
    return out;
}

// Fill buf[0..n) from the kernel CSPRNG via getrandom(2). Blocking (flags 0):
// on a desktop the pool is already seeded, so we choose correctness over the
// tiny early-boot edge. Loops on EINTR and on short reads (getrandom may return
// fewer bytes than asked). Falls back to /dev/urandom on pre-3.17 kernels that
// lack the syscall (ENOSYS).
void secure_fill_(uint8_t* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = ::getrandom(buf + got, n - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;                 // interrupted — retry
            if (errno == ENOSYS) {                        // kernel < 3.17 — fall back
                ::std::string s = urandom_file_(n - got);
                ::std::memcpy(buf + got, s.data(), n - got);
                return;
            }
            throw ::Yeet::Core::Exception("Crypto.Random: getrandom(2) failed");
        }
        got += (size_t)r;                                 // handle short reads
    }
}

// n bytes from the kernel CSPRNG. One source for the whole module: this used to open
// /dev/urandom, which is not there in a chroot or a sandbox without /dev, while
// Random.* beside it used getrandom(2).
::std::string random_bytes_(size_t n) {
    ::std::string out(n, '\0');
    if (n) secure_fill_(reinterpret_cast<uint8_t*>(&out[0]), n);
    return out;
}

// Constant-time equality for MAC comparison.
bool ct_equal_(const ::std::string& a, const ::std::string& b) {
    if (a.size()!=b.size()) return false;
    unsigned char d=0; for (size_t i=0;i<a.size();++i) d |= (unsigned char)(a[i]^b[i]);
    return d==0;
}

// Blob layout (then Base64-encoded):
//   "YEAS"(4) | ver(1)=2 | iters(4 BE) | salt(16) | iv(16) | ciphertext(N) | tag(32)
const char     BLOB_MAGIC[4] = {'Y','E','A','S'};
const uint8_t  BLOB_VERSION    = 2;   // current: PBKDF2->32-byte master, HKDF-Expand -> enc+mac
const uint8_t  BLOB_VERSION_V1 = 1;   // legacy: PBKDF2->64 bytes split (decrypt-only, for migration)
const size_t   SALT_LEN = 16, IV_LEN = 16, TAG_LEN = 32, HEADER_LEN = 4+1+4+16+16;

} // anonymous namespace

// ---- Public: Crypto ---------------------------------------------------------
::std::string Crypto::randomHex(int64_t n) {
    if (n < 0) throw ::Yeet::Core::Exception("Crypto.randomHex: count must be >= 0");
    if (n > RANDOM_MAX_BYTES)
        throw ::Yeet::Core::Exception("Crypto.randomHex: count " + ::std::to_string(n) + " is too large (the limit is 1 GiB per call)");
    try {
        return bytes_to_hex_(random_bytes_((size_t)n));
    } catch (const ::std::bad_alloc&) {
        throw ::Yeet::Core::Exception("Crypto.randomHex: cannot allocate " + ::std::to_string(n) + " bytes");
    } catch (const ::std::length_error&) {
        throw ::Yeet::Core::Exception("Crypto.randomHex: cannot allocate " + ::std::to_string(n) + " bytes");
    }
}

::std::string Crypto::pbkdf2(const ::std::string& password, const ::std::string& saltHex,
                             int64_t iterations, int64_t length) {
    ErrQueueGuard eq;
    if (iterations < 1) throw ::Yeet::Core::Exception("Crypto.pbkdf2: iterations must be >= 1");
    // the count was cast straight to uint32_t, so 4294967297
    // (2^32 + 1) silently ran ONE iteration. Refuse what cannot be honoured.
    if (iterations > PBKDF2_MAX_ITERATIONS)
        throw ::Yeet::Core::Exception("Crypto.pbkdf2: iterations must be <= " + ::std::to_string(PBKDF2_MAX_ITERATIONS));
    if (length < 1)     throw ::Yeet::Core::Exception("Crypto.pbkdf2: length must be >= 1");
    // bound the output length. PBKDF2 runs one HMAC pass per digest-sized
    // block, so a huge length is a large allocation plus proportional work; cap it at the same
    // 1 GiB per-call ceiling the CSPRNG uses.
    if (length > RANDOM_MAX_BYTES)
        throw ::Yeet::Core::Exception("Crypto.pbkdf2: length " + ::std::to_string(length) + " is too large (the limit is 1 GiB per call)");
    ::std::string salt = hex_to_bytes_(saltHex);
    return bytes_to_hex_(pbkdf2_raw_(password, salt, (uint32_t)iterations, (size_t)length));
}

// HKDF-Expand (RFC 5869) over HMAC-SHA256. The PRK here is already uniformly
// random (PBKDF2 output), so HKDF-Extract is unnecessary — Expand alone is the
// correct, standard way to split one good key into several. Returns `len` bytes.
inline ::std::string hkdf_expand_(const ::std::string& prk, const ::std::string& info, size_t len) {
    // RFC 5869 caps HKDF-Expand output at 255 * HashLen; the block counter
    // is a single byte. Guard the length so it cannot wrap the counter and loop forever (every
    // current caller asks for 32 or 64 bytes, well within this).
    if (len > (size_t)255 * 32)
        throw ::Yeet::Core::Exception("Crypto: HKDF-Expand length exceeds 255 * HashLen");
    ::std::string okm, t;
    uint8_t counter = 1;
    while (okm.size() < len) {
        t = hmac_raw_(prk, t + info + ::std::string(1, (char)counter));
        okm += t;
        ++counter;
    }
    okm.resize(len);
    return okm;
}

// v2 key schedule: one PBKDF2 block -> a 32-byte master key (half the work of
// deriving 64 bytes), then HKDF-Expand the master into a 32-byte encryption key
// and a 32-byte MAC key. Same strength, half the unlock cost.
inline void derive_keys_v2_(const ::std::string& pw, const ::std::string& salt,
                            uint32_t iters, ::std::string& encKey, ::std::string& macKey) {
    ::std::string master = pbkdf2_raw_(pw, salt, iters, 32);
    ::std::string okm = hkdf_expand_(master, ::std::string("YEAS HKDF v2 enc+mac"), 64);
    encKey = okm.substr(0, 32);
    macKey = okm.substr(32, 32);
    // ADV-§4 Low: wipe the intermediate key material so it doesn't linger in freed
    // heap. (encKey/macKey are the caller's to use and then clear.)
    if (!master.empty()) OPENSSL_cleanse(&master[0], master.size());
    if (!okm.empty())    OPENSSL_cleanse(&okm[0], okm.size());
}

// ---- Public: AES ------------------------------------------------------------
::std::string AES::encrypt(const ::std::string& plaintext, const ::std::string& password) {
    ErrQueueGuard eq;
    // A function that takes a password requires one: an
    // empty password is what a secret that was never loaded looks like, and data sealed
    // under it is sealed under nothing. decrypt: stays willing, so a blob that was
    // written this way before can still be read.
    if (password.empty()) throw ::Yeet::Core::Exception("AES.encrypt: the password is empty");
    ::std::string salt = random_bytes_(SALT_LEN);
    ::std::string iv   = random_bytes_(IV_LEN);
    uint32_t iters = (uint32_t)DEFAULT_ITERATIONS;

    // v2 key schedule: PBKDF2 -> 32-byte master, then HKDF-Expand -> enc + mac.
    ::std::string encKey, macKey;
    Wipe wipeEnc(encKey), wipeMac(macKey);      // the derived keys do not outlive this call
    derive_keys_v2_(password, salt, iters, encKey, macKey);

    ::std::string ct = cbc_encrypt_(encKey, iv, plaintext);

    ::std::string header;
    header.append(BLOB_MAGIC, 4);
    header.push_back((char)BLOB_VERSION);
    header.push_back((char)((iters>>24)&0xff)); header.push_back((char)((iters>>16)&0xff));
    header.push_back((char)((iters>>8)&0xff));   header.push_back((char)(iters&0xff));
    header += salt; header += iv;

    ::std::string maced = header + ct;
    ::std::string tag   = hmac_raw_(macKey, maced);   // Encrypt-then-MAC

    return Base64Impl::encode(maced + tag);
}

::std::string AES::decrypt(const ::std::string& blob, const ::std::string& password) {
    ErrQueueGuard eq;
    ::std::string raw = Base64Impl::decode(blob);
    if (raw.size() < HEADER_LEN + TAG_LEN)
        throw ::Yeet::Core::Exception("AES.decrypt: blob too short or malformed");
    if (::std::string(raw.data(), 4) != ::std::string(BLOB_MAGIC, 4))
        throw ::Yeet::Core::Exception("AES.decrypt: bad magic — not an AES blob");
    uint8_t ver = (uint8_t)raw[4];
    if (ver != BLOB_VERSION && ver != BLOB_VERSION_V1)
        throw ::Yeet::Core::Exception("AES.decrypt: unsupported blob version");

    uint32_t iters = ((uint32_t)(uint8_t)raw[5]<<24)|((uint32_t)(uint8_t)raw[6]<<16)
                   | ((uint32_t)(uint8_t)raw[7]<<8) |((uint32_t)(uint8_t)raw[8]);
    // ADV-§4 Med: the iteration count is read from the (untrusted) blob BEFORE the
    // MAC is checked, so an attacker-chosen value like 0xFFFFFFFF would burn hours
    // of CPU per call. Bound it to a sane range around the default (legit blobs use
    // DEFAULT_ITERATIONS); anything else is refused up front.
    if (iters < 1 || iters > 10u * (uint32_t)DEFAULT_ITERATIONS)
        throw ::Yeet::Core::Exception("AES.decrypt: blob iteration count out of accepted range");
    ::std::string salt = raw.substr(9, SALT_LEN);
    ::std::string iv   = raw.substr(9+SALT_LEN, IV_LEN);
    ::std::string ct   = raw.substr(HEADER_LEN, raw.size()-HEADER_LEN-TAG_LEN);
    ::std::string tag  = raw.substr(raw.size()-TAG_LEN);

    ::std::string encKey, macKey;
    Wipe wipeEnc(encKey), wipeMac(macKey);      // the derived keys do not outlive this call
    if (ver == BLOB_VERSION_V1) {
        // legacy v1: PBKDF2 -> 64 bytes split into enc + mac (slow; migration only)
        ::std::string dk = pbkdf2_raw_(password, salt, iters, 64);
        Wipe wipeDk(dk);
        encKey = dk.substr(0, 32);
        macKey = dk.substr(32, 32);
    } else {
        derive_keys_v2_(password, salt, iters, encKey, macKey);
    }

    ::std::string maced = raw.substr(0, raw.size()-TAG_LEN);
    if (!ct_equal_(hmac_raw_(macKey, maced), tag))
        throw ::Yeet::Core::Exception("AES.decrypt: authentication failed (wrong password or tampered data)");

    return cbc_decrypt_(encKey, iv, ct);
}

// ---- Public: AES raw-key AEAD (CRYPTO-6) -------------------------------------
// AES-256-GCM over OpenSSL EVP. The passphrase pair above is the at-rest format
// (KDF per call, self-describing blob); this is the per-frame wire primitive:
// caller-supplied raw key, no KDF, ciphertext||tag out. One shared worker for
// seal/open keeps the EVP plumbing and the error paths in one place.

namespace {
[[noreturn]] void aead_fail_(EVP_CIPHER_CTX* c, const ::std::string& msg) {
    if (c) EVP_CIPHER_CTX_free(c);
    throw ::Yeet::Core::Exception(msg);
}
}  // namespace

::Yeet::Core::Bytes AES::aeadSeal(const ::Yeet::Core::Bytes& plaintext,
                                  const ::Yeet::Core::Bytes& key32,
                                  const ::Yeet::Core::Bytes& nonce12,
                                  const ::Yeet::Core::Bytes& aad) {
    if ((int64_t)key32._buf.size() != AEAD_KEY_BYTES)
        throw ::Yeet::Core::Exception("AES.aeadSeal: key must be exactly 32 bytes (got "
                                      + ::std::to_string(key32._buf.size()) + ") — derive one with Crypto.pbkdf2 or KeyPair ECDH");
    if ((int64_t)nonce12._buf.size() != AEAD_NONCE_BYTES)
        throw ::Yeet::Core::Exception("AES.aeadSeal: nonce must be exactly 12 bytes (got "
                                      + ::std::to_string(nonce12._buf.size()) + ")");
    // OpenSSL takes these lengths as int. Cast unchecked, a
    // plaintext over 4 GiB wrapped to a small number and came back as a validly tagged
    // ciphertext of its first few bytes.
    if (plaintext._buf.size() > (size_t)INT_MAX || aad._buf.size() > (size_t)INT_MAX)
        throw ::Yeet::Core::Exception("AES.aeadSeal: plaintext and AAD are limited to 2 GiB each — seal in frames");
    ErrQueueGuard eq;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    if (!c) throw ::Yeet::Core::Exception("AES.aeadSeal: EVP_CIPHER_CTX_new failed");
    if (EVP_EncryptInit_ex(c, EVP_aes_256_gcm(), nullptr, key32._buf.data(), nonce12._buf.data()) != 1)
        aead_fail_(c, "AES.aeadSeal: cipher init failed");
    int len = 0;
    if (!aad._buf.empty() && EVP_EncryptUpdate(c, nullptr, &len, aad._buf.data(), (int)aad._buf.size()) != 1)
        aead_fail_(c, "AES.aeadSeal: AAD processing failed");
    ::Yeet::Core::Bytes out(plaintext._buf.size() + (size_t)AEAD_TAG_BYTES);
    int ctLen = 0;
    if (!plaintext._buf.empty() &&
        EVP_EncryptUpdate(c, out._buf.data(), &ctLen, plaintext._buf.data(), (int)plaintext._buf.size()) != 1)
        aead_fail_(c, "AES.aeadSeal: encryption failed");
    int fin = 0;
    if (EVP_EncryptFinal_ex(c, out._buf.data() + ctLen, &fin) != 1)
        aead_fail_(c, "AES.aeadSeal: finalisation failed");
    ctLen += fin;
    if (EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, (int)AEAD_TAG_BYTES, out._buf.data() + ctLen) != 1)
        aead_fail_(c, "AES.aeadSeal: tag extraction failed");
    EVP_CIPHER_CTX_free(c);
    out._buf.resize((size_t)ctLen + (size_t)AEAD_TAG_BYTES);
    return out;
}

::Yeet::Core::Bytes AES::aeadOpen(const ::Yeet::Core::Bytes& box,
                                  const ::Yeet::Core::Bytes& key32,
                                  const ::Yeet::Core::Bytes& nonce12,
                                  const ::Yeet::Core::Bytes& aad) {
    if ((int64_t)key32._buf.size() != AEAD_KEY_BYTES)
        throw ::Yeet::Core::Exception("AES.aeadOpen: key must be exactly 32 bytes (got "
                                      + ::std::to_string(key32._buf.size()) + ")");
    if ((int64_t)nonce12._buf.size() != AEAD_NONCE_BYTES)
        throw ::Yeet::Core::Exception("AES.aeadOpen: nonce must be exactly 12 bytes (got "
                                      + ::std::to_string(nonce12._buf.size()) + ")");
    if ((int64_t)box._buf.size() < AEAD_TAG_BYTES)
        throw ::Yeet::Core::Exception("AES.aeadOpen: box too short — an aeadSeal: result is ciphertext plus a 16-byte tag");
    size_t ctLen = box._buf.size() - (size_t)AEAD_TAG_BYTES;
    if (ctLen > (size_t)INT_MAX || aad._buf.size() > (size_t)INT_MAX)
        throw ::Yeet::Core::Exception("AES.aeadOpen: box and AAD are limited to 2 GiB each");
    ErrQueueGuard eq;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    if (!c) throw ::Yeet::Core::Exception("AES.aeadOpen: EVP_CIPHER_CTX_new failed");
    if (EVP_DecryptInit_ex(c, EVP_aes_256_gcm(), nullptr, key32._buf.data(), nonce12._buf.data()) != 1)
        aead_fail_(c, "AES.aeadOpen: cipher init failed");
    int len = 0;
    if (!aad._buf.empty() && EVP_DecryptUpdate(c, nullptr, &len, aad._buf.data(), (int)aad._buf.size()) != 1)
        aead_fail_(c, "AES.aeadOpen: AAD processing failed");
    ::Yeet::Core::Bytes out(ctLen);
    int ptLen = 0;
    if (ctLen > 0 && EVP_DecryptUpdate(c, out._buf.data(), &ptLen, box._buf.data(), (int)ctLen) != 1)
        aead_fail_(c, "AES.aeadOpen: decryption failed");
    // The tag is the last 16 bytes of the box; a mutable copy because the ctrl API takes void*.
    unsigned char tag[16];
    ::std::memcpy(tag, box._buf.data() + ctLen, sizeof(tag));
    if (EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, (int)AEAD_TAG_BYTES, tag) != 1)
        aead_fail_(c, "AES.aeadOpen: tag set failed");
    int fin = 0;
    if (EVP_DecryptFinal_ex(c, out._buf.data() + ptLen, &fin) != 1)
        aead_fail_(c, "AES.aeadOpen: authentication failed (wrong key, nonce or AAD, or tampered box)");
    EVP_CIPHER_CTX_free(c);
    out._buf.resize((size_t)(ptLen + fin));
    return out;
}

// ---- Public: Hash — Bytes digest / HMAC over HashAlgorithm (CRYPTO) ---------
// Raw-bytes, algorithm-dispatched primitives backing [Hash digest:using:] and
// [Hash hmac:key:using:]. SHA-256/384/512 + SHA-1 + MD5 via OpenSSL EVP; the
// legacy hex-string sha256:/md5:/hmacSha256: wrappers above are unchanged.
static const EVP_MD* evp_for_(HashAlgorithm a) {
    switch (a) {
        case HashAlgorithm::Sha256: return EVP_sha256();
        case HashAlgorithm::Sha384: return EVP_sha384();
        case HashAlgorithm::Sha512: return EVP_sha512();
        case HashAlgorithm::Sha1:   return EVP_sha1();
        case HashAlgorithm::Md5:    return EVP_md5();
    }
    return EVP_sha256();   // unreachable (exhaustive enum); keeps the compiler happy
}

::Yeet::Core::Bytes Hash::digest(const ::Yeet::Core::Bytes& data, HashAlgorithm algo) {
    ErrQueueGuard eq;
    ::std::vector<uint8_t> out(EVP_MAX_MD_SIZE);
    unsigned int outLen = 0;
    if (EVP_Digest(data._buf.data(), data._buf.size(), out.data(), &outLen, evp_for_(algo), nullptr) != 1)
        throw ::Yeet::Core::Exception("Hash.digest: EVP_Digest failed");
    out.resize(outLen);
    return ::Yeet::Core::Bytes(::std::move(out));
}

::Yeet::Core::Bytes Hash::hmac(const ::Yeet::Core::Bytes& msg, const ::Yeet::Core::Bytes& key, HashAlgorithm algo) {
    if (key._buf.size() > (size_t)INT_MAX)
        throw ::Yeet::Core::Exception("Hash.hmac: key is too large");
    ErrQueueGuard eq;
    ::std::vector<uint8_t> out(EVP_MAX_MD_SIZE);
    unsigned int outLen = 0;
    if (::HMAC(evp_for_(algo), key._buf.data(), (int)key._buf.size(),
               msg._buf.data(), msg._buf.size(), out.data(), &outLen) == nullptr)
        throw ::Yeet::Core::Exception("Hash.hmac: HMAC computation failed");
    out.resize(outLen);
    return ::Yeet::Core::Bytes(::std::move(out));
}

int64_t Hash::digestBytesFor(HashAlgorithm algo) {
    switch (algo) {
        case HashAlgorithm::Sha256: return 32;
        case HashAlgorithm::Sha384: return 48;
        case HashAlgorithm::Sha512: return 64;
        case HashAlgorithm::Sha1:   return 20;
        case HashAlgorithm::Md5:    return 16;
    }
    return 32;
}

int64_t Hash::blockBytesFor(HashAlgorithm algo) {
    // SHA-384/512 use a 128-byte block; SHA-1/256 and MD5 use 64.
    switch (algo) {
        case HashAlgorithm::Sha384:
        case HashAlgorithm::Sha512: return 128;
        default:                    return 64;
    }
}

// ---- Public: Random (CSPRNG via getrandom(2)) -------------------------------
::Yeet::Core::Bytes Random::secureBytes(int64_t n) {
    if (n < 0) throw ::Yeet::Core::Exception("Crypto.Random.secureBytes: count must be >= 0");
    if (n > RANDOM_MAX_BYTES)
        throw ::Yeet::Core::Exception("Crypto.Random.secureBytes: count " + ::std::to_string(n) + " is too large (the limit is 1 GiB per call)");
    try {
        ::Yeet::Core::Bytes out((size_t)n);                   // zero-filled buffer of n bytes
        if (n > 0) secure_fill_(out._buf.data(), (size_t)n);
        return out;
    } catch (const ::std::bad_alloc&) {
        // A count no machine can serve is the caller's error, and Yeet code can only
        // catch a Yeet Exception — std::bad_alloc went straight past catch:(Exception).
        throw ::Yeet::Core::Exception("Crypto.Random.secureBytes: cannot allocate " + ::std::to_string(n) + " bytes");
    } catch (const ::std::length_error&) {
        throw ::Yeet::Core::Exception("Crypto.Random.secureBytes: cannot allocate " + ::std::to_string(n) + " bytes");
    }
}

int64_t Random::secureInt() {
    uint64_t v = 0;
    secure_fill_(reinterpret_cast<uint8_t*>(&v), sizeof(v));
    return (int64_t)v;
}

int64_t Random::secureIntBelow(int64_t bound) {
    if (bound <= 0) throw ::Yeet::Core::Exception("Crypto.Random.secureIntBelow: bound must be >= 1");
    uint64_t b = (uint64_t)bound;
    // Rejection sampling to avoid modulo bias: `reject` is the size of the low
    // partial bucket (== 2^64 mod b); draws landing in it are discarded so the
    // accepted range is an exact multiple of b. Computed without 2^64 overflow.
    uint64_t reject = (UINT64_MAX % b + 1) % b;
    uint64_t v;
    do {
        secure_fill_(reinterpret_cast<uint8_t*>(&v), sizeof(v));
    } while (v < reject);
    return (int64_t)(v % b);
}

::std::string Random::hexToken(int64_t nBytes) {
    if (nBytes < 0) throw ::Yeet::Core::Exception("Crypto.Random.hexToken: count must be >= 0");
    try {
        ::Yeet::Core::Bytes b = secureBytes(nBytes);
        return bytes_to_hex_(::std::string(b._buf.begin(), b._buf.end()));
    } catch (const ::std::bad_alloc&) {
        throw ::Yeet::Core::Exception("Crypto.Random.hexToken: cannot allocate " + ::std::to_string(nBytes) + " bytes");
    } catch (const ::std::length_error&) {
        throw ::Yeet::Core::Exception("Crypto.Random.hexToken: cannot allocate " + ::std::to_string(nBytes) + " bytes");
    }
}

::std::string Random::uuid4() {
    uint8_t b[16];
    secure_fill_(b, 16);
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);     // version 4
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);     // variant 10xx
    static const char* h = "0123456789abcdef";
    ::std::string s; s.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i==4 || i==6 || i==8 || i==10) s += '-';
        s += h[b[i] >> 4];
        s += h[b[i] & 15];
    }
    return s;
}

// ---- Public: Password hashing & JWT (HS256) ---------------------------------
namespace {
::std::string b64url_encode_(const ::std::string& in) {
    ::std::string s = Base64Impl::encode(in);
    for (char& c : s) { if (c == '+') c = '-'; else if (c == '/') c = '_'; }
    while (!s.empty() && s.back() == '=') s.pop_back();      // strip padding
    return s;
}
// C-5. One encoding per value: a signature or token segment that
// decodes must be the ONLY spelling of those bytes, or a token can be re-spelled past
// anything that identifies it by its text (a revocation list, a replay cache). So:
// no whitespace, nothing after the padding, padding either absent or exactly right,
// and the unused low bits of the last character zero (RFC 4648 §3.5).
//   allow_std     also accept the standard alphabet's '+' and '/' (never mixed in by JOSE)
//   allow_padding accept correct '=' padding (JOSE forbids it: RFC 7515 §2)
// Returns false for anything else; `out` is then unspecified.
bool b64_decode_strict_(const ::std::string& in, bool allow_std, bool allow_padding, ::std::string& out) {
    // Where both alphabets are allowed, a value still uses ONE of them: "-" and "+" both
    // mean 62, so a mix would be a second spelling of the same bytes.
    if (allow_std && in.find_first_of("-_") != ::std::string::npos && in.find_first_of("+/") != ::std::string::npos)
        return false;
    size_t n = in.size();
    size_t pad = 0;
    while (pad < 2 && n > 0 && in[n - 1] == '=') { --n; ++pad; }
    if (pad && !allow_padding) return false;
    if (n % 4 == 1) return false;                         // no such length
    if (pad && (n + pad) % 4 != 0) return false;          // wrong amount of padding
    out.clear(); out.reserve(n * 3 / 4);
    unsigned int val = 0; int bits = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)in[i];
        int d;
        if      (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '-' || (allow_std && c == '+')) d = 62;
        else if (c == '_' || (allow_std && c == '/')) d = 63;
        else return false;                                // includes '=', whitespace, NUL
        val = ((val << 6) | (unsigned)d) & 0xFFFFFFu; bits += 6;
        if (bits >= 8) { bits -= 8; out += (char)((val >> bits) & 0xff); }
    }
    if (bits && (val & ((1u << bits) - 1u))) return false; // non-canonical trailing bits
    return true;
}
// A JOSE segment (JWT header / payload / signature): base64url, unpadded.
bool jose_decode_(const ::std::string& in, ::std::string& out) {
    return b64_decode_strict_(in, /*allow_std=*/false, /*allow_padding=*/false, out);
}
// A KeyPair signature or ciphertext: what sign:/encrypt: emit (base64url, unpadded),
// and standard base64 with or without padding for values produced elsewhere.
bool sig_decode_(const ::std::string& in, ::std::string& out) {
    return b64_decode_strict_(in, /*allow_std=*/true, /*allow_padding=*/true, out);
}
}  // namespace

::std::string Password::hashWithIterations(const ::std::string& password, int64_t iterations) {
    ErrQueueGuard eq;
    if (password.empty()) throw ::Yeet::Core::Exception("Password.hash: the password is empty");
    if (iterations < 1) throw ::Yeet::Core::Exception("Password.hash: iterations must be >= 1");
    // same truncation as Crypto.pbkdf2 — 4294967297 hashed with ONE
    // iteration, recorded 4294967297, and could then never verify. The ceiling is the
    // one Password.verify: enforces, so every hash this produces can be verified.
    if (iterations > PBKDF2_MAX_ITERATIONS)
        throw ::Yeet::Core::Exception("Password.hash: iterations must be <= " + ::std::to_string(PBKDF2_MAX_ITERATIONS));
    ::std::string saltHex = Random::hexToken(SALT_BYTES);
    ::std::string hashHex  = bytes_to_hex_(
        pbkdf2_raw_(password, hex_to_bytes_(saltHex), (uint32_t)iterations, (size_t)HASH_BYTES));
    return "pbkdf2-sha256$" + ::std::to_string(iterations) + "$" + saltHex + "$" + hashHex;
}

::std::string Password::hash(const ::std::string& password) {
    if (password.empty()) throw ::Yeet::Core::Exception("Password.hash: the password is empty");
    // New hashes use argon2id (memory-hard). argon2 emits the standard PHC
    // string "$argon2id$v=19$m=...,t=...,p=...$salt$hash", which carries its own
    // parameters, so verify needs no out-of-band cost configuration.
    ::Yeet::Core::Bytes salt = Random::secureBytes(SALT_BYTES);
    size_t encLen = argon2_encodedlen(ARGON2_T_COST, ARGON2_M_COST_KIB, ARGON2_PARALLELISM,
                                      (uint32_t)SALT_BYTES, (uint32_t)HASH_BYTES, Argon2_id);
    ::std::string encoded(encLen, '\0');
    int rc = argon2id_hash_encoded(
        ARGON2_T_COST, ARGON2_M_COST_KIB, ARGON2_PARALLELISM,
        password.data(), password.size(),
        salt._buf.data(), salt._buf.size(),
        (size_t)HASH_BYTES, &encoded[0], encoded.size());
    if (rc != ARGON2_OK) throw ::Yeet::Core::Exception(::std::string("Password.hash (argon2id): ") + argon2_error_message(rc));
    encoded.resize(::std::strlen(encoded.c_str()));   // trim to the NUL-terminated string
    return encoded;
}

namespace {
// The ceilings on what verify: will do for a stored argon2 hash — process-wide, set by
// Password setArgon2MaxMemoryKiB:maxWorkKiB:maxParallelism:, read on every verify.
::std::atomic<uint64_t> g_argon2_max_m{Password::ARGON2_MAX_M_COST_KIB};
::std::atomic<uint64_t> g_argon2_max_work{Password::ARGON2_MAX_WORK_KIB};
::std::atomic<uint64_t> g_argon2_max_lanes{Password::ARGON2_MAX_PARALLELISM};

// A stored hash that names more work than the ceiling allows. Thrown inside verify:'s
// PBKDF2 parser, whose catch-all turns every OTHER failure into `false`; this one is
// let through as a Yeet Exception (: over the limit throws, for PBKDF2
// as for argon2 — it is not a wrong password, and `false` would say it was).
struct CostExceeded_ { ::std::string msg; };

// The m (KiB), t (passes) and p (lanes) a PHC argon2 string names:
// "$argon2id$v=19$m=19456,t=2,p=1$salt$hash". False if the block is not exactly that
// shape (digits only, at most 10 of them, in that order).
bool argon2_cost_(const ::std::string& stored, uint64_t& m, uint64_t& t, uint64_t& lanes) {
    size_t p = stored.find("$m=");
    if (p == ::std::string::npos) return false;
    p += 1;
    auto field = [&](char name, char end, uint64_t& out) -> bool {
        if (p + 1 >= stored.size() || stored[p] != name || stored[p + 1] != '=') return false;
        p += 2;
        size_t s0 = p; out = 0;
        // parse the full digit run (saturating a too-long one instead of
        // rejecting it) so this parser accepts the same cost blocks argon2's own parser does. A
        // value too large for the field clamps to UINT64_MAX, where verify:'s ceiling check
        // refuses it as "more work than allowed" — rather than the old >10-digit reject silently
        // skipping the ceiling and handing the string straight to argon2id_verify.
        while (p < stored.size() && stored[p] >= '0' && stored[p] <= '9') {
            if (out > (UINT64_MAX - 9) / 10) out = UINT64_MAX;          // saturate; cannot overflow
            else out = out * 10 + (uint64_t)(stored[p] - '0');
            ++p;
        }
        if (p == s0) return false;                                      // no digits
        if (p >= stored.size() || stored[p] != end) return false;
        ++p;
        return true;
    };
    return field('m', ',', m) && field('t', ',', t) && field('p', '$', lanes);
}

// RSA under 2048 bits is refused wherever a key comes in from outside (third review
// T-9; the owner took the recommendation). generateRSA: has always refused to make one;
// a 512-bit key that loaded, encrypted and verified was the same weakness by another
// door. 1024-bit RSA has been disallowed for new use since 2013, and a key that small
// in a configuration is a mistake worth hearing about (design principle 4).
void require_rsa_strength_(EVP_PKEY* pkey, const char* what) {
    int id = EVP_PKEY_base_id(pkey);
    if (id != EVP_PKEY_RSA && id != EVP_PKEY_RSA_PSS) return;
    int bits = EVP_PKEY_get_bits(pkey);
    if (bits < 2048)
        throw ::Yeet::Core::Exception(::std::string(what) + ": the RSA key is " + ::std::to_string(bits)
                                      + " bits; RSA keys under 2048 bits are refused");
}
struct PkeyGuard {
    EVP_PKEY* k;
    explicit PkeyGuard(EVP_PKEY* p) : k(p) {}
    PkeyGuard(const PkeyGuard&) = delete;
    PkeyGuard& operator=(const PkeyGuard&) = delete;
    ~PkeyGuard() { if (k) EVP_PKEY_free(k); }
    EVP_PKEY* release() { EVP_PKEY* p = k; k = nullptr; return p; }
};
}  // namespace

bool Password::verify(const ::std::string& password, const ::std::string& stored) {
    // argon2 hashes are PHC strings beginning "$argon2", dispatched BEFORE the
    // catch-all below: argon2's own verify parses the parameters and compares in
    // constant time.
    if (stored.rfind("$argon2", 0) == 0) {
        // The hash names its own cost; look at it before paying it (T-6). A parameter
        // block this cannot read is left to argon2's own parser, which refuses it.
        {
            uint64_t m = 0, t = 0, lanes = 0;
            const uint64_t maxM = g_argon2_max_m.load(), maxWork = g_argon2_max_work.load(), maxLanes = g_argon2_max_lanes.load();
            // t alone is compared first so that m * t cannot overflow (both are at most 10 digits).
            if (argon2_cost_(stored, m, t, lanes)
                    && (m > maxM || lanes > maxLanes || t > maxWork || m * t > maxWork))
                throw ::Yeet::Core::Exception(
                    "Password.verify: the stored argon2 hash names more work than verify: will do (m=" + ::std::to_string(m)
                    + " KiB, t=" + ::std::to_string(t) + ", p=" + ::std::to_string(lanes) + "; the limits are m <= "
                    + ::std::to_string(maxM) + " KiB, m x t <= " + ::std::to_string(maxWork)
                    + ", p <= " + ::std::to_string(maxLanes)
                    + " — see Password setArgon2MaxMemoryKiB:maxWorkKiB:maxParallelism:)");
        }
        return argon2id_verify(stored.c_str(), password.data(), password.size()) == ARGON2_OK;
    }
    try {
        // The PBKDF2 format from CRYPTO-3.
        ::std::vector<::std::string> parts;
        size_t start = 0;
        for (size_t i = 0; i <= stored.size(); ++i)
            if (i == stored.size() || stored[i] == '$') { parts.push_back(stored.substr(start, i - start)); start = i + 1; }
        if (parts.size() != 4 || parts[0] != "pbkdf2-sha256") return false;
        ErrQueueGuard eq;
        // The iteration field is digits only: stoll alone also takes " 1000", "+1000"
        // and "1000abc", so one stored hash had several accepted spellings.
        if (parts[1].empty()) return false;
        // More than 9 digits is over the ceiling whatever the digits are (and too long for
        // stoll to be worth trusting): the same answer as a 9-digit count over it.
        if (parts[1].size() > 9) {
            for (char ch : parts[1]) if (ch < '0' || ch > '9') return false;
            throw CostExceeded_{"Password.verify: the stored PBKDF2 hash names " + parts[1].substr(0, 20) + (parts[1].size() > 20 ? "…" : "")
                                + " iterations; the limit is " + ::std::to_string(PBKDF2_MAX_ITERATIONS)};
        }
        for (char ch : parts[1]) if (ch < '0' || ch > '9') return false;
        int64_t iters = ::std::stoll(parts[1]);
        // ADV-§4 Med: the count was cast straight to uint32_t, so a stored value of
        // e.g. 4294967297 ("2^32 + 1") truncated to 1 and "verified" with a single
        // iteration. Reject anything that doesn't fit uint32, and cap at a sane
        // ceiling so a hostile hash can't force a multi-billion-iteration verify.
        if (iters < 1) return false;
        if (iters > PBKDF2_MAX_ITERATIONS)
            throw CostExceeded_{"Password.verify: the stored PBKDF2 hash names " + parts[1] + " iterations; the limit is "
                                + ::std::to_string(PBKDF2_MAX_ITERATIONS)};
        const ::std::string& expectHex = parts[3];
        // as many bytes are derived as the stored hash
        // has, so a stored hash ONE byte long was matched by a wrong password within a
        // few hundred guesses. Refuse anything under 16 bytes (hash:iterations: writes
        // 32); a truncated or planted hash is not a hash to verify against.
        if (expectHex.size() % 2 != 0) return false;
        size_t dkLen = expectHex.size() / 2;
        if (dkLen < 16) return false;
        // …and nothing over 64: the work is one PBKDF2 pass per 32 bytes of stored hash,
        // so a stored hash 3,200 bytes long cost a hundred times the iterations it named
        //SHA-256 gives 32 bytes; nobody stores more than 64.
        if (dkLen > 64)
            throw CostExceeded_{"Password.verify: the stored PBKDF2 hash is " + ::std::to_string(dkLen)
                                + " bytes long; the limit is 64 (the work grows with its length)"};
        ::std::string actualHex = bytes_to_hex_(
            pbkdf2_raw_(password, hex_to_bytes_(parts[2]), (uint32_t)iters, dkLen));
        return ct_equal_(actualHex, expectHex);              // constant-time
    } catch (const CostExceeded_& e) {
        throw ::Yeet::Core::Exception(e.msg);
    } catch (...) { return false; }
}

void Password::setArgon2Limits(int64_t maxMemoryKiB, int64_t maxWorkKiB, int64_t maxParallelism) {
    if (maxMemoryKiB < 1 || maxWorkKiB < 1 || maxParallelism < 1)
        throw ::Yeet::Core::Exception("Password.setArgon2MaxMemoryKiB:maxWorkKiB:maxParallelism: each limit must be at least 1 (got "
                                      + ::std::to_string(maxMemoryKiB) + ", " + ::std::to_string(maxWorkKiB) + ", "
                                      + ::std::to_string(maxParallelism) + ")");
    g_argon2_max_m.store((uint64_t)maxMemoryKiB);
    g_argon2_max_work.store((uint64_t)maxWorkKiB);
    g_argon2_max_lanes.store((uint64_t)maxParallelism);
}

::std::string JWT::signHS256(const ::std::string& claimsJson, const ::std::string& key) {
    static const ::std::string header = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";
    ErrQueueGuard eq;
    // Fail loudly (design principle 4): a token signed under an empty key is one anyone
    // can forge, and an empty key is what a missing secret looks like.
    if (key.empty()) throw ::Yeet::Core::Exception("JWT.signHS256: the key is empty — an HS256 token signed with an empty key can be forged by anyone");
    ::std::string signingInput = b64url_encode_(header) + "." + b64url_encode_(claimsJson);
    return signingInput + "." + b64url_encode_(hmac_raw_(key, signingInput));
}

//  C-3. The expiry check used to find `"exp"` by substring search and
// treat "not found, or not a number" as "no expiry", so it FAILED OPEN: "exp":"1",
// "exp":null, an out-of-range number, an `exp` nested in an earlier object, and the
// first of two `exp` keys all read as "never expires". This is a small strict reader
// for the one shape that matters — a JSON object — that looks only at TOP-LEVEL keys
// and fails CLOSED: anything malformed, a duplicated exp/nbf, or an exp/nbf that is
// not a number makes the claims not active.
namespace {
struct ClaimsReader {
    const ::std::string& j;
    size_t p = 0;
    explicit ClaimsReader(const ::std::string& s) : j(s) {}

    void ws() { while (p < j.size() && (j[p]==' '||j[p]=='\t'||j[p]=='\n'||j[p]=='\r')) ++p; }

    // A JSON string starting at the opening quote. `raw` gets the text between the
    // quotes, escapes left as written; `escaped` says whether there were any.
    bool string(::std::string& raw, bool& escaped) {
        if (p >= j.size() || j[p] != '"') return false;
        ++p; raw.clear(); escaped = false;
        while (p < j.size()) {
            char c = j[p++];
            if (c == '"') return true;
            if ((unsigned char)c < 0x20) return false;          // raw control character
            if (c == '\\') {
                if (p >= j.size()) return false;
                escaped = true; raw += c; raw += j[p++];
                continue;
            }
            raw += c;
        }
        return false;                                            // unterminated
    }
    // A JSON number starting at p; leaves p after it.
    bool number(double& out) {
        size_t s0 = p;
        if (p < j.size() && j[p] == '-') ++p;
        if (p >= j.size() || j[p] < '0' || j[p] > '9') return false;
        if (j[p] == '0') ++p; else while (p < j.size() && j[p] >= '0' && j[p] <= '9') ++p;
        if (p < j.size() && j[p] == '.') {
            ++p; if (p >= j.size() || j[p] < '0' || j[p] > '9') return false;
            while (p < j.size() && j[p] >= '0' && j[p] <= '9') ++p;
        }
        if (p < j.size() && (j[p] == 'e' || j[p] == 'E')) {
            ++p; if (p < j.size() && (j[p] == '+' || j[p] == '-')) ++p;
            if (p >= j.size() || j[p] < '0' || j[p] > '9') return false;
            while (p < j.size() && j[p] >= '0' && j[p] <= '9') ++p;
        }
        ::std::string tok = j.substr(s0, p - s0);
        out = ::std::strtod(tok.c_str(), nullptr);               // huge values become ±inf: still ordered
        return !::std::isnan(out);
    }
    bool literal(const char* w) {
        size_t n = ::std::strlen(w);
        if (j.compare(p, n, w) != 0) return false;
        p += n; return true;
    }
    // Skip any JSON value. Depth-limited so hostile nesting cannot exhaust the stack.
    bool skip(int depth) {
        if (depth > 64) return false;
        ws();
        if (p >= j.size()) return false;
        char c = j[p];
        if (c == '"') { ::std::string r; bool e; return string(r, e); }
        if (c == '{') {
            ++p; ws();
            if (p < j.size() && j[p] == '}') { ++p; return true; }
            while (true) {
                ws(); ::std::string k; bool e;
                if (!string(k, e)) return false;
                ws(); if (p >= j.size() || j[p] != ':') return false; ++p;
                if (!skip(depth + 1)) return false;
                ws(); if (p >= j.size()) return false;
                if (j[p] == ',') { ++p; continue; }
                if (j[p] == '}') { ++p; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++p; ws();
            if (p < j.size() && j[p] == ']') { ++p; return true; }
            while (true) {
                if (!skip(depth + 1)) return false;
                ws(); if (p >= j.size()) return false;
                if (j[p] == ',') { ++p; continue; }
                if (j[p] == ']') { ++p; return true; }
                return false;
            }
        }
        if (c == 't') return literal("true");
        if (c == 'f') return literal("false");
        if (c == 'n') return literal("null");
        double d; return number(d);
    }
};


// The value of a top-level string member `want` of a JSON object. False if the text is
// not one well-formed object, if `want` is absent, appears twice, is not a string, or
// if any key or the value is written with escapes (no issuer writes "alg" that way,
// and readers differ on what an escaped spelling means).
bool read_top_level_string_(const ::std::string& json, const char* want, ::std::string& out) {
    bool found = false;
    ClaimsReader r(json);
    r.ws();
    if (r.p >= json.size() || json[r.p] != '{') return false;
    ++r.p; r.ws();
    if (r.p < json.size() && json[r.p] == '}') { ++r.p; }
    else while (true) {
        r.ws();
        ::std::string key; bool escaped = false;
        if (!r.string(key, escaped) || escaped) return false;
        r.ws(); if (r.p >= json.size() || json[r.p] != ':') return false; ++r.p;
        if (key == want) {
            if (found) return false;                             // duplicate key
            r.ws();
            bool vesc = false;
            if (!r.string(out, vesc) || vesc) return false;      // not a plain string
            found = true;
        } else if (!r.skip(1)) return false;
        r.ws(); if (r.p >= json.size()) return false;
        if (json[r.p] == ',') { ++r.p; continue; }
        if (json[r.p] == '}') { ++r.p; break; }
        return false;
    }
    r.ws();
    return found && r.p == json.size();
}
}  // namespace

// RFC 8725 §3.1: pin the header "alg" to the algorithm the verifier implements,
// so a token can't be steered to the wrong verifier or carry "alg":"none". The
// separate per-algorithm verifiers already make confusion non-exploitable (each
// does its own crypto), but this rejects a mismatched header up front rather than
// relying on the signature check to fail. Returns true only when the first
// segment decodes to a JSON object whose TOP-LEVEL "alg" is exactly `expected`.
//
// this used to find `"alg"` by substring search — the same
// habit  removed from the expiry check — so {"x":{"alg":"HS256"},"alg":"none"}
// read as HS256. Not exploitable (the signature is still checked with this verifier's
// algorithm), but the header was not being read as what it is.
static bool jwt_alg_is_(const ::std::string& token, const char* expected) {
    size_t d1 = token.find('.');
    if (d1 == ::std::string::npos) return false;
    ::std::string hdr, alg;
    if (!jose_decode_(token.substr(0, d1), hdr)) return false;
    return read_top_level_string_(hdr, "alg", alg) && alg == expected;
}

bool JWT::verifyHS256(const ::std::string& token, const ::std::string& key) {
    ErrQueueGuard eq;
    // An empty key is a configuration error (a secret that was never loaded), not a bad
    // token: `false` would hide it, and `true` for a token forged under the empty key
    // would be an authentication bypass. Throw, as Password.verify: does for a
    // capability the build lacks.
    if (key.empty()) throw ::Yeet::Core::Exception("JWT.verifyHS256: the key is empty — refusing to verify against an empty secret");
    if (!jwt_alg_is_(token, "HS256")) return false;   // RFC 8725: reject a non-HS256 header
    size_t d1 = token.find('.');
    if (d1 == ::std::string::npos) return false;
    size_t d2 = token.find('.', d1 + 1);
    if (d2 == ::std::string::npos) return false;
    if (token.find('.', d2 + 1) != ::std::string::npos) return false;   // exactly two dots
    ::std::string signingInput = token.substr(0, d2);
    ::std::string providedSig  = token.substr(d2 + 1);
    ::std::string expectedSig   = b64url_encode_(hmac_raw_(key, signingInput));
    return ct_equal_(providedSig, expectedSig);              // constant-time
}

::std::string JWT::claimsOf(const ::std::string& token) {
    size_t d1 = token.find('.');
    if (d1 == ::std::string::npos) return "";
    size_t d2 = token.find('.', d1 + 1);
    if (d2 == ::std::string::npos) return "";
    ::std::string claims;
    if (!jose_decode_(token.substr(d1 + 1, d2 - (d1 + 1)), claims)) return "";   // malformed segment
    return claims;
}

namespace {
// Reads the top-level exp and nbf of a claims object. Returns false if the text is not
// one well-formed JSON object, if exp or nbf appears twice, or if either is present
// but not a number. has_exp / has_nbf say which were present.
bool read_time_claims_(const ::std::string& json, bool& has_exp, double& exp, bool& has_nbf, double& nbf) {
    has_exp = has_nbf = false;
    ClaimsReader r(json);
    r.ws();
    if (r.p >= json.size() || json[r.p] != '{') return false;
    ++r.p; r.ws();
    if (r.p < json.size() && json[r.p] == '}') { ++r.p; }
    else while (true) {
        r.ws();
        ::std::string key; bool escaped = false;
        if (!r.string(key, escaped)) return false;
        // An escaped key could spell "exp" another way (a unicode escape for the 'e'), and JSON readers
        // would differ on it. No legitimate issuer writes one: refuse.
        if (escaped) return false;
        r.ws(); if (r.p >= json.size() || json[r.p] != ':') return false; ++r.p;
        if (key == "exp" || key == "nbf") {
            bool& has = (key == "exp") ? has_exp : has_nbf;
            double& v = (key == "exp") ? exp : nbf;
            if (has) return false;                               // duplicate key
            r.ws();
            if (!r.number(v)) return false;                      // present but not a number
            has = true;
        } else if (!r.skip(1)) return false;
        r.ws(); if (r.p >= json.size()) return false;
        if (json[r.p] == ',') { ++r.p; continue; }
        if (json[r.p] == '}') { ++r.p; break; }
        return false;
    }
    r.ws();
    return r.p == json.size();                                   // nothing after the object
}
}  // namespace

bool JWT::claimsActive(const ::std::string& claimsJson) {
    const double leeway = 60;                        // clock-skew tolerance (seconds)
    double now = static_cast<double>(::std::time(nullptr));
    bool has_exp = false, has_nbf = false;
    double exp = 0, nbf = 0;
    if (!read_time_claims_(claimsJson, has_exp, exp, has_nbf, nbf)) return false;   // malformed: not active
    // Compared as doubles: exact for any real timestamp, and a huge exp cannot
    // overflow (INT64_MAX + leeway used to wrap and read as "expired").
    if (has_exp && now > exp + leeway) return false;   // expired
    if (has_nbf && now + leeway < nbf) return false;   // not yet valid
    return true;
}

// ADV-§4 Med: expose the internal constant-time compare so callers stop using ==
// (which short-circuits and leaks timing) to compare HMACs / tokens / secrets.
bool Hash::equalsConstantTime(const ::std::string& a, const ::std::string& b) {
    return ct_equal_(a, b);
}

// ---- CRYPTO-4: X.509 certificate inspection (OpenSSL X509) -------------------
namespace {
inline ::X509* x509_of(const ::x509_st* p) { return reinterpret_cast<::X509*>(const_cast<::x509_st*>(p)); }

// One-line distinguished name. X509_NAME_oneline is legacy but gives the stable
// "/CN=.../O=..." form callers expect; empty string on a null name.
::std::string name_oneline(::X509_NAME* nm) {
    if (!nm) return "";
    char buf[512];
    char* r = X509_NAME_oneline(nm, buf, (int)sizeof(buf));
    return r ? ::std::string(buf) : ::std::string();
}

// Render an ASN1_TIME via the standard printer ("Jun 25 15:00:00 2026 GMT").
::std::string asn1_time_str(const ::ASN1_TIME* t) {
    if (!t) return "";
    ::BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return "";
    ::std::string out;
    if (ASN1_TIME_print(bio, t)) {
        char* data = nullptr;
        long n = BIO_get_mem_data(bio, &data);
        if (data && n > 0) out.assign(data, (size_t)n);
    }
    BIO_free(bio);
    return out;
}

::std::string digest_hex(const ::x509_st* p, const ::EVP_MD* md) {
    unsigned char buf[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (!X509_digest(x509_of(p), md, buf, &n)) return "";
    static const char* H = "0123456789abcdef";
    ::std::string out;
    out.reserve(n * 2);
    for (unsigned int i = 0; i < n; ++i) { out += H[buf[i] >> 4]; out += H[buf[i] & 0xF]; }
    return out;
}
}  // namespace

Certificate::~Certificate() {
    if (_x) { X509_free(x509_of(_x)); _x = nullptr; }
}

// Null-safety follow-up 5: the parsers throw (OpenSSL's reason attached) and return
// NonNull<Certificate>; an undecodable input is a failure, not a nil.
namespace {
::std::string ssl_reason_() {
    unsigned long e = ERR_peek_last_error();
    ERR_clear_error();
    if (!e) return "not a valid X.509 certificate";
    const char* r = ERR_reason_error_string(e);
    return r ? ::std::string(r) : "OpenSSL error " + ::std::to_string(e);
}
}  // namespace

::Yeet::Core::NonNull<Certificate> Certificate::fromPEM(const ::std::string& pem) {
    ErrQueueGuard eq;
    ::BIO* bio = BIO_new_mem_buf(pem.data(), (int)pem.size());
    if (!bio) throw ::Yeet::Core::Exception("Certificate.fromPEM: BIO_new_mem_buf failed: " + ssl_reason_());
    ::X509* x = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!x) throw ::Yeet::Core::Exception("Certificate.fromPEM: cannot parse the PEM certificate: " + ssl_reason_());
    auto c = ::std::make_shared<Certificate>();
    c->_x = reinterpret_cast<::x509_st*>(x);
    return c;
}

::Yeet::Core::NonNull<Certificate> Certificate::fromDER(const ::Yeet::Core::Bytes& der) {
    ErrQueueGuard eq;
    if (der._buf.empty()) throw ::Yeet::Core::Exception("Certificate.fromDER: the bytes are empty");
    const unsigned char* p = der._buf.data();
    ::X509* x = d2i_X509(nullptr, &p, (long)der._buf.size());
    if (!x) throw ::Yeet::Core::Exception("Certificate.fromDER: cannot parse the DER certificate: " + ssl_reason_());
    auto c = ::std::make_shared<Certificate>();
    c->_x = reinterpret_cast<::x509_st*>(x);
    return c;
}

namespace {
// The subjectAltName value for a certificate whose CN is `cn`: "IP:<cn>" for an IP
// literal, "DNS:<cn>" for a host name (letters, digits and hyphens in dot-separated
// labels of 1–63 characters, 253 in all, optionally a leading "*."), "" for anything
// else — "My Test Server" names no host.
::std::string san_for_cn_(const ::std::string& cn) {
    unsigned char buf[16];
    if (::inet_pton(AF_INET, cn.c_str(), buf) == 1 || ::inet_pton(AF_INET6, cn.c_str(), buf) == 1)
        return "IP:" + cn;
    ::std::string host = (cn.rfind("*.", 0) == 0) ? cn.substr(2) : cn;
    if (host.empty() || cn.size() > 253) return "";
    size_t label = 0;
    for (size_t i = 0; i < host.size(); ++i) {
        char c = host[i];
        if (c == '.') {
            if (label == 0 || host[i - 1] == '-') return "";      // empty label, or one ending in '-'
            label = 0;
            continue;
        }
        bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && !(c == '-' && label > 0)) return "";        // bad character, or a leading '-'
        if (++label > 63) return "";
    }
    if (label == 0 || host.back() == '-') return "";
    return "DNS:" + cn;
}
}  // namespace

// CRYPTO-6 (TLS enablement): mint a self-signed X.509 v3 certificate over an
// in-process KeyPair — the SSH model's server half. SHA-256 signature, random
// 63-bit serial, basicConstraints critical CA:FALSE, subject == issuer == CN=cn.
// Pairs with Sockets' TLSContext serverWithCertificate:key: so a pinnable TLS
// server needs no PEM files and no external openssl call.
::Yeet::Core::NonNull<Certificate> Certificate::selfSignedWith(const ::std::shared_ptr<KeyPair>& key,
                                                               const ::std::string& cn,
                                                               int64_t days) {
    if (!key || !key->_pkey)
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: the key pair is nil or empty");
    if (!key->_hasPrivate)
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: the key pair is public-only — signing a certificate needs the private key");
    if (days < 1)
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: days must be >= 1");
    // `days * 86400` overflowed for a huge value. An X.509 date
    // cannot go past year 9999 anyway, so refuse well before the arithmetic can wrap.
    if (days > 3650000)
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: days is too large (an X.509 date cannot go past year 9999)");
    ErrQueueGuard eq;
    if (cn.empty())
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: the subject CN is empty");

    ::X509* x = X509_new();
    if (!x) throw ::Yeet::Core::Exception("Certificate.selfSignedWith: X509_new failed: " + ssl_reason_());
    auto fail = [&](const ::std::string& what) -> void {
        X509_free(x);
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: " + what + ": " + ssl_reason_());
    };

    if (X509_set_version(x, 2) != 1) fail("X509_set_version");          // 2 = v3
    // Random positive 63-bit serial — distinct serials for certs re-minted
    // under the same CN (clients cache/pin by fingerprint, not serial).
    {
        ::Yeet::Core::Bytes rnd = Random::secureBytes(8);
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v = (v << 8) | rnd._buf[(size_t)i];
        v &= 0x7fffffffffffffffULL;
        ::ASN1_INTEGER* serial = ASN1_INTEGER_new();
        if (!serial) fail("ASN1_INTEGER_new");
        ASN1_INTEGER_set_uint64(serial, v);
        int ok = X509_set_serialNumber(x, serial);
        ASN1_INTEGER_free(serial);
        if (ok != 1) fail("X509_set_serialNumber");
    }
    // Valid from five minutes ago, not from this second: a peer whose clock runs a little
    // behind would otherwise see a brand-new certificate as "not yet valid".
    if (!X509_gmtime_adj(X509_getm_notBefore(x), -300)) fail("notBefore");
    // The limit above only keeps the arithmetic safe; how many days still fit before
    // year 9999 depends on today's date (about 2.9 million as this is written), and
    // OpenSSL is the one that knows. Its refusal used to surface as "notAfter: not a
    // valid X.509 certificate".
    if (!X509_gmtime_adj(X509_getm_notAfter(x), (long)days * 24 * 60 * 60)) {
        X509_free(x);
        throw ::Yeet::Core::Exception("Certificate.selfSignedWith: days is too large (an X.509 date cannot go past year 9999)");
    }
    {
        ::X509_NAME* name = X509_get_subject_name(x);
        if (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                                       (const unsigned char*)cn.data(), (int)cn.size(), -1, 0) != 1)
            fail("setting the subject CN");
        if (X509_set_issuer_name(x, name) != 1) fail("X509_set_issuer_name");   // self-signed: issuer == subject
    }
    if (X509_set_pubkey(x, key->_pkey) != 1) fail("X509_set_pubkey");
    {
        // A leaf, not a CA — said explicitly (critical basicConstraints).
        ::X509V3_CTX v3{};
        X509V3_set_ctx(&v3, x, x, nullptr, nullptr, 0);
        ::X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &v3, NID_basic_constraints,
                                                    const_cast<char*>("critical,CA:FALSE"));
        if (!ext) fail("basicConstraints");
        int ok = X509_add_ext(x, ext, -1);
        X509_EXTENSION_free(ext);
        if (ok != 1) fail("X509_add_ext");
    }
    {
        // Clients match a certificate to a host by its subjectAltName; a CN alone has
        // not counted since RFC 6125. The caller already said which host this is — the
        // CN — so say it where verification looks, instead of making them repeat it.
        // Only when the CN can be one: an IP literal, or a syntactically valid host name.
        ::std::string san = san_for_cn_(cn);
        if (!san.empty()) {
            ::X509V3_CTX v3{};
            X509V3_set_ctx(&v3, x, x, nullptr, nullptr, 0);
            ::X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &v3, NID_subject_alt_name, san.c_str());
            if (!ext) fail("subjectAltName");
            int ok = X509_add_ext(x, ext, -1);
            X509_EXTENSION_free(ext);
            if (ok != 1) fail("X509_add_ext (subjectAltName)");
        }
    }
    if (!X509_sign(x, key->_pkey, EVP_sha256())) fail("signing");

    auto c = ::std::make_shared<Certificate>();
    c->_x = reinterpret_cast<::x509_st*>(x);
    return c;
}

::std::string Certificate::get_pem() const {
    ErrQueueGuard eq;
    if (!_x) return "";
    ::BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return "";
    ::std::string out;
    if (PEM_write_bio_X509(bio, x509_of(_x)) == 1) {
        BUF_MEM* mem = nullptr;
        BIO_get_mem_ptr(bio, &mem);
        if (mem && mem->data && mem->length) out.assign(mem->data, mem->length);
    }
    BIO_free(bio);
    return out;
}

::std::string Certificate::get_subject() const {
    return _x ? name_oneline(X509_get_subject_name(x509_of(_x))) : "";
}
::std::string Certificate::get_issuer() const {
    return _x ? name_oneline(X509_get_issuer_name(x509_of(_x))) : "";
}
::std::string Certificate::get_serialNumber() const {
    ErrQueueGuard eq;
    if (!_x) return "";
    ::ASN1_INTEGER* s = X509_get_serialNumber(x509_of(_x));
    if (!s) return "";
    ::BIGNUM* bn = ASN1_INTEGER_to_BN(s, nullptr);
    if (!bn) return "";
    char* hex = BN_bn2hex(bn);
    ::std::string out = hex ? ::std::string(hex) : ::std::string();
    OPENSSL_free(hex);
    BN_free(bn);
    return out;
}
::std::string Certificate::get_notBefore() const {
    return _x ? asn1_time_str(X509_get0_notBefore(x509_of(_x))) : "";
}
::std::string Certificate::get_notAfter() const {
    return _x ? asn1_time_str(X509_get0_notAfter(x509_of(_x))) : "";
}
int64_t Certificate::get_version() const {
    // X509_get_version returns 0 for v1, 2 for v3 — report the human "version N".
    return _x ? (int64_t)X509_get_version(x509_of(_x)) + 1 : 0;
}
::std::string Certificate::get_signatureAlgorithm() const {
    if (!_x) return "";
    int nid = X509_get_signature_nid(x509_of(_x));
    const char* n = OBJ_nid2ln(nid);
    return n ? ::std::string(n) : ::std::string();
}
::std::string Certificate::get_publicKeyAlgorithm() const {
    ErrQueueGuard eq;
    if (!_x) return "";
    ::EVP_PKEY* pk = X509_get_pubkey(x509_of(_x));
    if (!pk) return "";
    const char* n = OBJ_nid2ln(EVP_PKEY_base_id(pk));
    ::std::string out = n ? ::std::string(n) : ::std::string();
    EVP_PKEY_free(pk);
    return out;
}
int64_t Certificate::get_publicKeyBits() const {
    ErrQueueGuard eq;
    if (!_x) return 0;
    ::EVP_PKEY* pk = X509_get_pubkey(x509_of(_x));
    if (!pk) return 0;
    int bits = EVP_PKEY_bits(pk);
    EVP_PKEY_free(pk);
    return (int64_t)bits;
}
::std::string Certificate::get_fingerprintSHA256() const { return _x ? digest_hex(_x, EVP_sha256()) : ""; }
::std::string Certificate::get_fingerprintSHA1()   const { return _x ? digest_hex(_x, EVP_sha1())   : ""; }

bool Certificate::get_isCA() const {
    // ADV-§4 Low: require an explicit basicConstraints CA:TRUE. X509_check_ca returns
    // 1 for that, but also > 0 (e.g. 3) for a self-signed v1 cert with no
    // basicConstraints at all — which RFC 5280 does not treat as a CA. Accept only 1.
    return _x ? (X509_check_ca(x509_of(_x)) == 1) : false;
}
bool Certificate::get_isSelfSigned() const {
    if (!_x) return false;
    if (X509_NAME_cmp(X509_get_subject_name(x509_of(_x)),
                      X509_get_issuer_name(x509_of(_x))) != 0) return false;
    // equal names make a certificate self-ISSUED. It is
    // self-SIGNED only if its own key made the signature — anyone can write their own
    // name in both fields of a certificate some other key signed.
    ErrQueueGuard eq;
    ::EVP_PKEY* pk = X509_get_pubkey(x509_of(_x));
    if (!pk) return false;
    bool ok = (X509_verify(x509_of(_x), pk) == 1);
    EVP_PKEY_free(pk);
    return ok;
}
bool Certificate::get_isValidNow() const {
    if (!_x) return false;
    // X509_cmp_current_time: <0 if the time is in the past, >0 if in the future.
    bool started = X509_cmp_current_time(X509_get0_notBefore(x509_of(_x))) < 0;
    bool notDone = X509_cmp_current_time(X509_get0_notAfter(x509_of(_x))) > 0;
    return started && notDone;
}
bool Certificate::get_isExpired() const {
    if (!_x) return false;
    return X509_cmp_current_time(X509_get0_notAfter(x509_of(_x))) < 0;
}
int64_t Certificate::get_daysUntilExpiry() const {
    ErrQueueGuard eq;
    if (!_x) return 0;
    int days = 0, secs = 0;
    if (!ASN1_TIME_diff(&days, &secs, nullptr, X509_get0_notAfter(x509_of(_x)))) return 0;
    return (int64_t)days;
}

::std::vector<::std::string> Certificate::subjectAltNames() const {
    ErrQueueGuard eq;
    ::std::vector<::std::string> out;
    if (!_x) return out;
    auto* names = (STACK_OF(GENERAL_NAME)*)X509_get_ext_d2i(x509_of(_x), NID_subject_alt_name, nullptr, nullptr);
    if (!names) return out;
    int count = sk_GENERAL_NAME_num(names);
    for (int i = 0; i < count; ++i) {
        const GENERAL_NAME* gn = sk_GENERAL_NAME_value(names, i);
        if (!gn) continue;
        if (gn->type == GEN_DNS) {
            const unsigned char* d = ASN1_STRING_get0_data(gn->d.dNSName);
            int len = ASN1_STRING_length(gn->d.dNSName);
            if (d && len > 0) out.push_back("DNS:" + ::std::string((const char*)d, (size_t)len));
        } else if (gn->type == GEN_IPADD) {
            const unsigned char* ip = ASN1_STRING_get0_data(gn->d.iPAddress);
            int len = ASN1_STRING_length(gn->d.iPAddress);
            // Render via inet_ntop so both families come out in their canonical textual form
            //IPv6 was previously printed group-by-group with %x — no
            // zero-padding and no :: compression — so a caller comparing these strings saw a
            // non-standard spelling. One spelling per address now.
            char ipbuf[INET6_ADDRSTRLEN];
            if (ip && len == 4) {
                if (::inet_ntop(AF_INET, ip, ipbuf, sizeof(ipbuf)))
                    out.push_back(::std::string("IP:") + ipbuf);
            } else if (ip && len == 16) {
                if (::inet_ntop(AF_INET6, ip, ipbuf, sizeof(ipbuf)))
                    out.push_back(::std::string("IP:") + ipbuf);
            }
        }
    }
    GENERAL_NAMES_free(names);
    return out;
}

bool Certificate::verifyAgainstCA(const CertificatePtr& ca) const {
    ErrQueueGuard eq;
    if (!_x || !ca || !ca->_x) return false;
    ::X509_STORE* store = X509_STORE_new();
    if (!store) return false;
    bool ok = false;
    // Check the signature of a self-signed anchor too. OpenSSL skips it by default (a
    // trust anchor is trusted by being one), which let `[c verifyAgainstCA:c]` answer
    // true for a self-issued certificate that its own key never signed (U-3).
    X509_STORE_set_flags(store, X509_V_FLAG_CHECK_SS_SIGNATURE);
    if (X509_STORE_add_cert(store, x509_of(ca->_x)) == 1) {
        ::X509_STORE_CTX* ctx = X509_STORE_CTX_new();
        if (ctx) {
            if (X509_STORE_CTX_init(ctx, store, x509_of(_x), nullptr) == 1) {
                ok = (X509_verify_cert(ctx) == 1);
            }
            X509_STORE_CTX_free(ctx);
        }
    }
    X509_STORE_free(store);
    return ok;
}


// ─────────────────────────────────────────────────────────────────────────────
// CRYPTO-2 — Asymmetric (public-key) crypto over OpenSSL EVP_PKEY.
// All helpers below are file-static (internal linkage) so they cannot collide
// with the OpenSSL helpers in net.cpp when both are linked into one binary.
// ─────────────────────────────────────────────────────────────────────────────

static ::std::string kp_bio_to_string_(BIO* bio) {
    BUF_MEM* mem = nullptr;
    BIO_get_mem_ptr(bio, &mem);
    return (mem && mem->data) ? ::std::string(mem->data, (size_t)mem->length) : ::std::string();
}
// ADV-§4 Med: with a null password callback, OpenSSL prompts on the controlling
// tty/stdin for the passphrase of an encrypted PEM (`Proc-Type: 4,ENCRYPTED`),
// which blocks a server forever on attacker-supplied input. This callback refuses
// (returns -1 → "no passphrase available"), so an encrypted PEM fails cleanly.
static int pem_no_password_cb_(char*, int, int, void*) { return -1; }

static EVP_PKEY* kp_load_private_(const ::std::string& pem) {
    BIO* bio = BIO_new_mem_buf(pem.data(), (int)pem.size());
    if (!bio) return nullptr;
    EVP_PKEY* k = PEM_read_bio_PrivateKey(bio, nullptr, pem_no_password_cb_, nullptr);
    BIO_free(bio);
    return k;
}
static EVP_PKEY* kp_load_public_(const ::std::string& pem) {
    BIO* bio = BIO_new_mem_buf(pem.data(), (int)pem.size());
    if (!bio) return nullptr;
    EVP_PKEY* k = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    return k;
}
// ECDSA signature: OpenSSL emits DER (SEQUENCE{ r, s }); JOSE wants the fixed-
// width raw r||s (each coordinate left-padded to coordLen). Convert both ways.
static ::std::string ecdsa_der_to_jose_(const ::std::string& der, int coordLen) {
    const unsigned char* p = (const unsigned char*)der.data();
    ECDSA_SIG* sig = d2i_ECDSA_SIG(nullptr, &p, (long)der.size());
    if (!sig) throw ::Yeet::Core::Exception("JWT.signES256: could not parse ECDSA signature");
    const BIGNUM* r = nullptr; const BIGNUM* s = nullptr;
    ECDSA_SIG_get0(sig, &r, &s);
    ::std::string raw((size_t)(2 * coordLen), '\0');
    BN_bn2binpad(r, (unsigned char*)&raw[0], coordLen);
    BN_bn2binpad(s, (unsigned char*)&raw[coordLen], coordLen);
    ECDSA_SIG_free(sig);
    return raw;
}
static ::std::string ecdsa_jose_to_der_(const ::std::string& raw, int coordLen) {
    if ((int)raw.size() != 2 * coordLen) return "";
    BIGNUM* r = BN_bin2bn((const unsigned char*)raw.data(),            coordLen, nullptr);
    BIGNUM* s = BN_bin2bn((const unsigned char*)raw.data() + coordLen, coordLen, nullptr);
    ECDSA_SIG* sig = ECDSA_SIG_new();
    if (!r || !s || !sig) { if (r) BN_free(r); if (s) BN_free(s); if (sig) ECDSA_SIG_free(sig); return ""; }
    ECDSA_SIG_set0(sig, r, s);            // takes ownership of r and s
    unsigned char* der = nullptr;
    int len = i2d_ECDSA_SIG(sig, &der);
    ::std::string out;
    if (len > 0 && der) out.assign((char*)der, (size_t)len);
    if (der) OPENSSL_free(der);
    ECDSA_SIG_free(sig);
    return out;
}

KeyPair::~KeyPair() {
    if (_pkey) EVP_PKEY_free(_pkey);
}

// KeyPair factories are declared NonNull<KeyPair> (null-safety, Option A): each throws on
// every failure and never returns null; the return type now says so.
::Yeet::Core::NonNull<KeyPair> KeyPair::generateRSA(int64_t bits) {
    ErrQueueGuard eq;
    if (bits < 2048 || bits > 8192)
        throw ::Yeet::Core::Exception("KeyPair.generateRSA: bits must be between 2048 and 8192");
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    EVP_PKEY* pkey = nullptr;
    if (ctx && EVP_PKEY_keygen_init(ctx) > 0
            && EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, (int)bits) > 0) {
        EVP_PKEY_keygen(ctx, &pkey);
    }
    if (ctx) EVP_PKEY_CTX_free(ctx);
    if (!pkey) throw ::Yeet::Core::Exception("KeyPair.generateRSA: key generation failed");
    auto kp = ::std::make_shared<KeyPair>();
    kp->_pkey = pkey; kp->_hasPrivate = true;
    return kp;
}

::Yeet::Core::NonNull<KeyPair> KeyPair::generateEC(const ::std::string& curve) {
    ErrQueueGuard eq;
    int nid;
    if      (curve=="P-256"||curve=="p256"||curve=="prime256v1"||curve=="secp256r1") nid = NID_X9_62_prime256v1;
    else if (curve=="P-384"||curve=="p384"||curve=="secp384r1")                      nid = NID_secp384r1;
    else if (curve=="P-521"||curve=="p521"||curve=="secp521r1")                      nid = NID_secp521r1;
    else throw ::Yeet::Core::Exception("KeyPair.generateEC: unsupported curve '" + curve + "' (use P-256, P-384, or P-521)");
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
    EVP_PKEY* pkey = nullptr;
    if (ctx && EVP_PKEY_keygen_init(ctx) > 0
            && EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, nid) > 0) {
        EVP_PKEY_keygen(ctx, &pkey);
    }
    if (ctx) EVP_PKEY_CTX_free(ctx);
    if (!pkey) throw ::Yeet::Core::Exception("KeyPair.generateEC: key generation failed");
    auto kp = ::std::make_shared<KeyPair>();
    kp->_pkey = pkey; kp->_hasPrivate = true;
    return kp;
}

::Yeet::Core::NonNull<KeyPair> KeyPair::fromPrivatePEM(const ::std::string& pem) {
    ErrQueueGuard eq;
    PkeyGuard pk(kp_load_private_(pem));
    if (!pk.k) throw ::Yeet::Core::Exception("KeyPair.fromPrivatePEM: not a valid private key PEM");
    require_rsa_strength_(pk.k, "KeyPair.fromPrivatePEM");
    auto kp = ::std::make_shared<KeyPair>();
    kp->_pkey = pk.release(); kp->_hasPrivate = true;
    return kp;
}

::Yeet::Core::NonNull<KeyPair> KeyPair::fromPublicPEM(const ::std::string& pem) {
    ErrQueueGuard eq;
    PkeyGuard pk(kp_load_public_(pem));
    if (!pk.k) throw ::Yeet::Core::Exception("KeyPair.fromPublicPEM: not a valid public key PEM");
    require_rsa_strength_(pk.k, "KeyPair.fromPublicPEM");
    auto kp = ::std::make_shared<KeyPair>();
    kp->_pkey = pk.release(); kp->_hasPrivate = false;
    return kp;
}

::std::string KeyPair::get_algorithm() const {
    if (!_pkey) return "";
    int id = EVP_PKEY_base_id(_pkey);
    if (id == EVP_PKEY_RSA) return "RSA";
    if (id == EVP_PKEY_EC)  return "EC";
    return "";
}
int64_t KeyPair::get_bits() const {
    return _pkey ? (int64_t)EVP_PKEY_get_bits(_pkey) : 0;
}
bool KeyPair::get_hasPrivateKey() const { return _hasPrivate; }

::std::string KeyPair::publicPEM() const {
    ErrQueueGuard eq;
    if (!_pkey) return "";
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return "";
    PEM_write_bio_PUBKEY(bio, _pkey);
    ::std::string s = kp_bio_to_string_(bio);
    BIO_free(bio);
    return s;
}
::std::string KeyPair::privatePEM() const {
    ErrQueueGuard eq;
    if (!_pkey) return "";
    if (!_hasPrivate) throw ::Yeet::Core::Exception("KeyPair.privatePEM: this key pair holds only the public key");
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return "";
    PEM_write_bio_PKCS8PrivateKey(bio, _pkey, nullptr, nullptr, 0, nullptr, nullptr);
    ::std::string s = kp_bio_to_string_(bio);
    BIO_free(bio);
    return s;
}

::std::string KeyPair::sign(const ::std::string& message) const {
    ErrQueueGuard eq;
    if (!_pkey)       throw ::Yeet::Core::Exception("KeyPair.sign: no key");
    if (!_hasPrivate) throw ::Yeet::Core::Exception("KeyPair.sign: signing requires the private key");
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) throw ::Yeet::Core::Exception("KeyPair.sign: out of memory");
    EVP_PKEY_CTX* pctx = nullptr;
    ::std::string sig;
    bool ok = false, padOk = true;
    if (EVP_DigestSignInit(ctx, &pctx, EVP_sha256(), nullptr, _pkey) > 0) {
        if (EVP_PKEY_base_id(_pkey) == EVP_PKEY_RSA) {
            // If PSS cannot be selected the signature must fail, not quietly fall
            // back to the default padding.
            padOk = EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) > 0
                 && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) > 0;
        }
        size_t siglen = 0;
        if (padOk && EVP_DigestSign(ctx, nullptr, &siglen, (const unsigned char*)message.data(), message.size()) > 0) {
            sig.resize(siglen);
            if (EVP_DigestSign(ctx, (unsigned char*)&sig[0], &siglen,
                               (const unsigned char*)message.data(), message.size()) > 0) {
                sig.resize(siglen);
                ok = true;
            }
        }
    }
    EVP_MD_CTX_free(ctx);
    if (!ok) throw ::Yeet::Core::Exception("KeyPair.sign: signing failed");
    return b64url_encode_(sig);
}

bool KeyPair::verify(const ::std::string& message, const ::std::string& signatureB64) const {
    ErrQueueGuard eq;    // leave the queue clean too, not just start clean
    ERR_clear_error();   // ADV-§4 Low: don't let a prior op's errors leak into this one
    if (!_pkey) return false;
    ::std::string sig;
    if (!sig_decode_(signatureB64, sig)) return false;   // one spelling per signature (C-5)
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return false;
    EVP_PKEY_CTX* pctx = nullptr;
    bool ok = false, padOk = true;
    if (EVP_DigestVerifyInit(ctx, &pctx, EVP_sha256(), nullptr, _pkey) > 0) {
        if (EVP_PKEY_base_id(_pkey) == EVP_PKEY_RSA) {
            padOk = EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) > 0
                 && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) > 0;
        }
        int rc = padOk ? EVP_DigestVerify(ctx, (const unsigned char*)sig.data(), sig.size(),
                                          (const unsigned char*)message.data(), message.size()) : 0;
        ok = (rc == 1);
    }
    EVP_MD_CTX_free(ctx);
    return ok;
}

::std::string KeyPair::encrypt(const ::std::string& plaintext) const {
    ErrQueueGuard eq;
    if (!_pkey) throw ::Yeet::Core::Exception("KeyPair.encrypt: no key");
    if (EVP_PKEY_base_id(_pkey) != EVP_PKEY_RSA)
        throw ::Yeet::Core::Exception("KeyPair.encrypt: only RSA keys support direct encryption; "
                        "for EC use sharedSecretWith: then a symmetric cipher");
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(_pkey, nullptr);
    if (!ctx || EVP_PKEY_encrypt_init(ctx) <= 0) {
        if (ctx) EVP_PKEY_CTX_free(ctx);
        throw ::Yeet::Core::Exception("KeyPair.encrypt: init failed");
    }
    // OAEP with SHA-256 for both the label hash and MGF1, rather than
    // OpenSSL's SHA-1 default. decrypt() accepts both SHA-256 and legacy SHA-1 ciphertexts, so
    // this is a forward-compatible default change, not a hard cutover. (The MySQL-interop path
    // Crypto::rsaEncryptOAEP deliberately keeps SHA-1, which that protocol requires.)
    if (EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) <= 0 ||
        EVP_PKEY_CTX_set_rsa_oaep_md(ctx, EVP_sha256()) <= 0 ||
        EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, EVP_sha256()) <= 0) {
        EVP_PKEY_CTX_free(ctx);
        throw ::Yeet::Core::Exception("KeyPair.encrypt: could not select OAEP padding");
    }
    ::std::string out;
    size_t outlen = 0;
    const unsigned char* in = (const unsigned char*)plaintext.data();
    if (EVP_PKEY_encrypt(ctx, nullptr, &outlen, in, plaintext.size()) > 0) {
        out.resize(outlen);
        if (EVP_PKEY_encrypt(ctx, (unsigned char*)&out[0], &outlen, in, plaintext.size()) > 0) {
            out.resize(outlen);
            EVP_PKEY_CTX_free(ctx);
            return b64url_encode_(out);
        }
    }
    EVP_PKEY_CTX_free(ctx);
    throw ::Yeet::Core::Exception("KeyPair.encrypt: encryption failed (plaintext too large for this RSA key?)");
}

::std::string KeyPair::decrypt(const ::std::string& blobB64) const {
    ErrQueueGuard eq;
    if (!_pkey)       throw ::Yeet::Core::Exception("KeyPair.decrypt: no key");
    if (!_hasPrivate) throw ::Yeet::Core::Exception("KeyPair.decrypt: decryption requires the private key");
    if (EVP_PKEY_base_id(_pkey) != EVP_PKEY_RSA)
        throw ::Yeet::Core::Exception("KeyPair.decrypt: only RSA keys support direct decryption");
    ::std::string blob;
    if (!sig_decode_(blobB64, blob)) throw ::Yeet::Core::Exception("KeyPair.decrypt: invalid base64");
    // try OAEP-SHA-256 first (the new encrypt default), then fall back to
    // OAEP-SHA-1 so blobs produced before this change — and ciphertexts from SHA-1 peers — still
    // decrypt. OAEP carries no in-ciphertext marker for its hash, so this trial decryption is how
    // both are accepted; the worst case is one extra RSA operation on a legacy blob.
    const unsigned char* in = (const unsigned char*)blob.data();
    auto try_decrypt = [&](const EVP_MD* md, ::std::string& out) -> bool {
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(_pkey, nullptr);
        if (!ctx || EVP_PKEY_decrypt_init(ctx) <= 0) { if (ctx) EVP_PKEY_CTX_free(ctx); return false; }
        bool setup = EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) > 0
                  && EVP_PKEY_CTX_set_rsa_oaep_md(ctx, md) > 0
                  && EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) > 0;
        bool ok = false;
        size_t outlen = 0;
        if (setup && EVP_PKEY_decrypt(ctx, nullptr, &outlen, in, blob.size()) > 0) {
            out.resize(outlen);
            if (EVP_PKEY_decrypt(ctx, (unsigned char*)&out[0], &outlen, in, blob.size()) > 0) {
                out.resize(outlen);
                ok = true;
            }
        }
        EVP_PKEY_CTX_free(ctx);
        return ok;
    };
    ::std::string out;
    if (try_decrypt(EVP_sha256(), out)) return out;
    ERR_clear_error();                       // the SHA-256 attempt's failure is expected for a legacy SHA-1 blob
    if (try_decrypt(EVP_sha1(),   out)) return out;
    throw ::Yeet::Core::Exception("KeyPair.decrypt: decryption failed (wrong key or corrupt data)");
}

::std::string KeyPair::sharedSecretWith(const ::std::shared_ptr<KeyPair>& peer) const {
    ErrQueueGuard eq;
    if (!_pkey || !peer || !peer->_pkey) throw ::Yeet::Core::Exception("KeyPair.sharedSecretWith: missing key");
    if (!_hasPrivate) throw ::Yeet::Core::Exception("KeyPair.sharedSecretWith: needs this side's private key");
    if (EVP_PKEY_base_id(_pkey) != EVP_PKEY_EC || EVP_PKEY_base_id(peer->_pkey) != EVP_PKEY_EC)
        throw ::Yeet::Core::Exception("KeyPair.sharedSecretWith: ECDH requires EC keys on both sides");
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(_pkey, nullptr);
    if (!ctx || EVP_PKEY_derive_init(ctx) <= 0) {
        if (ctx) EVP_PKEY_CTX_free(ctx);
        throw ::Yeet::Core::Exception("KeyPair.sharedSecretWith: init failed");
    }
    if (EVP_PKEY_derive_set_peer(ctx, peer->_pkey) <= 0) {
        EVP_PKEY_CTX_free(ctx);
        throw ::Yeet::Core::Exception("KeyPair.sharedSecretWith: could not set peer key (curve mismatch?)");
    }
    ::std::string secret;
    size_t slen = 0;
    if (EVP_PKEY_derive(ctx, nullptr, &slen) > 0) {
        secret.resize(slen);
        if (EVP_PKEY_derive(ctx, (unsigned char*)&secret[0], &slen) > 0) {
            secret.resize(slen);
            EVP_PKEY_CTX_free(ctx);
            ::std::string hex = bytes_to_hex_(secret);
            // ADV-§4 Low: wipe the raw shared secret from the local buffer.
            if (!secret.empty()) OPENSSL_cleanse(&secret[0], secret.size());
            return hex;
        }
    }
    EVP_PKEY_CTX_free(ctx);
    throw ::Yeet::Core::Exception("KeyPair.sharedSecretWith: key derivation failed");
}

::std::string KeyPair::deriveSharedKeyWith(const ::std::shared_ptr<KeyPair>& peer) const {
    ErrQueueGuard eq;
    // Raw ECDH, then full HKDF-SHA256 (Extract + Expand). The ECDH coordinate is
    // not uniformly random, so (unlike the PBKDF2 output elsewhere) it needs the
    // Extract step before Expand. Result: a 32-byte key safe to use directly.
    ::std::string raw = hex_to_bytes_(sharedSecretWith(peer));
    unsigned char zero_salt[32] = {0};
    unsigned char prk[32]; unsigned int prklen = 0;
    // HKDF-Extract (OpenSSL ::HMAC). Checked: had it failed, prk would have been empty and
    // the "shared key" derived from nothing — the same for everyone.
    if (::HMAC(EVP_sha256(), zero_salt, sizeof zero_salt,
               (const unsigned char*)raw.data(), raw.size(), prk, &prklen) == nullptr || prklen != sizeof prk) {
        if (!raw.empty()) OPENSSL_cleanse(&raw[0], raw.size());
        throw ::Yeet::Core::Exception("KeyPair.deriveSharedKeyWith: key derivation failed");
    }
    ::std::string prkstr((char*)prk, prklen);
    ::std::string okm = hkdf_expand_(prkstr, ::std::string("YEET ECDH shared key v1"), 32); // Expand
    ::std::string out = bytes_to_hex_(okm);
    // ADV-§4 Low: wipe every intermediate secret.
    if (!raw.empty())    OPENSSL_cleanse(&raw[0], raw.size());
    OPENSSL_cleanse(prk, sizeof prk);
    if (!prkstr.empty()) OPENSSL_cleanse(&prkstr[0], prkstr.size());
    if (!okm.empty())    OPENSSL_cleanse(&okm[0], okm.size());
    return out;
}

// ── JWT asymmetric algorithms (CRYPTO-2) ─────────────────────────────────────

::std::string JWT::signRS256(const ::std::string& claimsJson, const ::std::string& privateKeyPEM) {
    ErrQueueGuard eq;
    EVP_PKEY* pkey = kp_load_private_(privateKeyPEM);
    if (!pkey) throw ::Yeet::Core::Exception("JWT.signRS256: invalid private key PEM");
    if (EVP_PKEY_base_id(pkey) != EVP_PKEY_RSA) { EVP_PKEY_free(pkey); throw ::Yeet::Core::Exception("JWT.signRS256: key is not RSA"); }
    { PkeyGuard g(pkey); require_rsa_strength_(pkey, "JWT.signRS256"); g.release(); }
    ::std::string signingInput = b64url_encode_("{\"alg\":\"RS256\",\"typ\":\"JWT\"}") + "." + b64url_encode_(claimsJson);
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = nullptr;
    ::std::string sig;
    bool ok = false;
    if (ctx && EVP_DigestSignInit(ctx, &pctx, EVP_sha256(), nullptr, pkey) > 0) {
        bool padOk = EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PADDING) > 0;   // RS256 = RSASSA-PKCS1-v1_5
        size_t siglen = 0;
        if (padOk && EVP_DigestSign(ctx, nullptr, &siglen, (const unsigned char*)signingInput.data(), signingInput.size()) > 0) {
            sig.resize(siglen);
            if (EVP_DigestSign(ctx, (unsigned char*)&sig[0], &siglen,
                               (const unsigned char*)signingInput.data(), signingInput.size()) > 0) {
                sig.resize(siglen); ok = true;
            }
        }
    }
    if (ctx) EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    if (!ok) throw ::Yeet::Core::Exception("JWT.signRS256: signing failed");
    return signingInput + "." + b64url_encode_(sig);
}

bool JWT::verifyRS256(const ::std::string& token, const ::std::string& publicKeyPEM) {
    ErrQueueGuard eq;
    if (!jwt_alg_is_(token, "RS256")) return false;   // RFC 8725: reject a non-RS256 header
    ERR_clear_error();   // ADV-§4 Low: clear any stale OpenSSL error-queue state
    size_t p1 = token.find('.');         if (p1 == ::std::string::npos) return false;
    size_t p2 = token.find('.', p1 + 1); if (p2 == ::std::string::npos) return false;
    if (token.find('.', p2 + 1) != ::std::string::npos) return false;   // ADV-§4 Low: exactly two dots
    ::std::string signingInput = token.substr(0, p2);
    ::std::string sig;
    if (!jose_decode_(token.substr(p2 + 1), sig)) return false;   // one spelling per signature (C-5)
    EVP_PKEY* pkey = kp_load_public_(publicKeyPEM);
    if (!pkey) return false;
    // A key too small to trust is a configuration error, not a bad token: throw, as an
    // empty HS256 key does.
    { PkeyGuard g(pkey); require_rsa_strength_(pkey, "JWT.verifyRS256"); g.release(); }
    bool ok = false;
    if (EVP_PKEY_base_id(pkey) == EVP_PKEY_RSA) {
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        EVP_PKEY_CTX* pctx = nullptr;
        if (ctx && EVP_DigestVerifyInit(ctx, &pctx, EVP_sha256(), nullptr, pkey) > 0) {
            int rc = (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PADDING) > 0)
                   ? EVP_DigestVerify(ctx, (const unsigned char*)sig.data(), sig.size(),
                                      (const unsigned char*)signingInput.data(), signingInput.size())
                   : 0;
            ok = (rc == 1);
        }
        if (ctx) EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(pkey);
    return ok;
}

// ADV-§4 Low: ES256 is ECDSA over P-256 specifically. A 256-bit coordinate length
// is not enough to confirm it (secp256k1 is also 256-bit), so check the group name.
static bool ec_is_p256_(EVP_PKEY* pkey) {
    char grp[80] = {0};
    size_t glen = 0;
    if (EVP_PKEY_get_utf8_string_param(pkey, OSSL_PKEY_PARAM_GROUP_NAME, grp, sizeof grp, &glen) != 1)
        return false;
    ::std::string g(grp, glen);
    return g == "prime256v1" || g == "P-256";   // OpenSSL's two names for NIST P-256
}

::std::string JWT::signES256(const ::std::string& claimsJson, const ::std::string& privateKeyPEM) {
    ErrQueueGuard eq;
    EVP_PKEY* pkey = kp_load_private_(privateKeyPEM);
    if (!pkey) throw ::Yeet::Core::Exception("JWT.signES256: invalid private key PEM");
    if (EVP_PKEY_base_id(pkey) != EVP_PKEY_EC) { EVP_PKEY_free(pkey); throw ::Yeet::Core::Exception("JWT.signES256: key is not EC (need a P-256 key)"); }
    if (!ec_is_p256_(pkey)) { EVP_PKEY_free(pkey); throw ::Yeet::Core::Exception("JWT.signES256: EC key is not on curve P-256 (ES256 requires prime256v1)"); }
    int coordLen = (EVP_PKEY_get_bits(pkey) + 7) / 8;
    ::std::string signingInput = b64url_encode_("{\"alg\":\"ES256\",\"typ\":\"JWT\"}") + "." + b64url_encode_(claimsJson);
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    ::std::string der;
    bool ok = false;
    if (ctx && EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) > 0) {
        size_t siglen = 0;
        if (EVP_DigestSign(ctx, nullptr, &siglen, (const unsigned char*)signingInput.data(), signingInput.size()) > 0) {
            der.resize(siglen);
            if (EVP_DigestSign(ctx, (unsigned char*)&der[0], &siglen,
                               (const unsigned char*)signingInput.data(), signingInput.size()) > 0) {
                der.resize(siglen); ok = true;
            }
        }
    }
    if (ctx) EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    if (!ok) throw ::Yeet::Core::Exception("JWT.signES256: signing failed");
    return signingInput + "." + b64url_encode_(ecdsa_der_to_jose_(der, coordLen));
}

bool JWT::verifyES256(const ::std::string& token, const ::std::string& publicKeyPEM) {
    ErrQueueGuard eq;
    if (!jwt_alg_is_(token, "ES256")) return false;   // RFC 8725: reject a non-ES256 header
    ERR_clear_error();   // ADV-§4 Low: clear any stale OpenSSL error-queue state
    size_t p1 = token.find('.');         if (p1 == ::std::string::npos) return false;
    size_t p2 = token.find('.', p1 + 1); if (p2 == ::std::string::npos) return false;
    if (token.find('.', p2 + 1) != ::std::string::npos) return false;   // ADV-§4 Low: exactly two dots
    ::std::string signingInput = token.substr(0, p2);
    ::std::string raw;
    if (!jose_decode_(token.substr(p2 + 1), raw)) return false;   // one spelling per signature (C-5)
    EVP_PKEY* pkey = kp_load_public_(publicKeyPEM);
    if (!pkey) return false;
    bool ok = false;
    // ADV-§4 Low: ES256 requires P-256; reject any other EC curve (e.g. a P-384 key).
    if (EVP_PKEY_base_id(pkey) == EVP_PKEY_EC && ec_is_p256_(pkey)) {
        int coordLen = (EVP_PKEY_get_bits(pkey) + 7) / 8;
        ::std::string der = ecdsa_jose_to_der_(raw, coordLen);
        if (!der.empty()) {
            EVP_MD_CTX* ctx = EVP_MD_CTX_new();
            if (ctx && EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) > 0) {
                int rc = EVP_DigestVerify(ctx, (const unsigned char*)der.data(), der.size(),
                                          (const unsigned char*)signingInput.data(), signingInput.size());
                ok = (rc == 1);
            }
            if (ctx) EVP_MD_CTX_free(ctx);
        }
    }
    EVP_PKEY_free(pkey);
    return ok;
}

// RSA-OAEP public-key encryption of a short blob (the non-deprecated OpenSSL 3 EVP API).
// Public-key encrypt: parse the PEM public key, then OAEP-pad and encrypt.
::Yeet::Core::Bytes Crypto::rsaEncryptOAEP(const ::Yeet::Core::Bytes& data,
                                          const ::std::string& publicKeyPEM) {
    ErrQueueGuard eq;
    BIO* bio = BIO_new_mem_buf(publicKeyPEM.data(), (int)publicKeyPEM.size());
    if (!bio) throw ::Yeet::Core::Exception("Crypto.rsaEncryptOAEP: out of memory reading the public key");
    EVP_PKEY* pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!pkey) throw ::Yeet::Core::Exception("Crypto.rsaEncryptOAEP: could not parse the RSA public key (PEM)");
    { PkeyGuard g(pkey); require_rsa_strength_(pkey, "Crypto.rsaEncryptOAEP"); g.release(); }
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(pkey, nullptr);
    if (!ctx) { EVP_PKEY_free(pkey); throw ::Yeet::Core::Exception("Crypto.rsaEncryptOAEP: OpenSSL context allocation failed"); }
    ::std::string in_s = data.toString();
    ::std::vector<uint8_t> in(in_s.begin(), in_s.end());
    ::std::vector<uint8_t> out;
    bool ok = false;
    if (EVP_PKEY_encrypt_init(ctx) > 0 &&
        EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) > 0) {
        size_t outlen = 0;
        if (EVP_PKEY_encrypt(ctx, nullptr, &outlen, in.data(), in.size()) > 0) {
            out.resize(outlen);
            if (EVP_PKEY_encrypt(ctx, out.data(), &outlen, in.data(), in.size()) > 0) {
                out.resize(outlen); ok = true;
            }
        }
    }
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    if (!ok) throw ::Yeet::Core::Exception("Crypto.rsaEncryptOAEP: encryption failed (is the data too large for the key?)");
    return ::Yeet::Core::Bytes(::std::move(out));
}

}  // namespace Yeet::Foundation::Crypto
