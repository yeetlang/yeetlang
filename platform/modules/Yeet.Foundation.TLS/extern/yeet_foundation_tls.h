// yeet_foundation_tls.h — Yeet Standard Library: Yeet.Foundation.TLS
// Yeet usage: import Yeet.Foundation.TLS: <names>;
// Part of the Yeet stdlib: module Yeet.Foundation.TLS. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"
#include "yeet_foundation_crypto.h"   // Certificate — peerCertificate's return type

// OpenSSL handle types, forward-declared at global scope so this header does not drag
// <openssl/ssl.h> into every program that imports TLS; the implementation includes
// OpenSSL in yeet_foundation_tls.cpp only. (SSL / SSL_CTX are typedefs for these.)
struct ssl_st;
struct ssl_ctx_st;

#include <string>
#include <memory>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h is
// itself converted to marks and #undefs YEET_API at its end, so defining ours earlier
// would let that #undef remove it. No-ops in a normal build. This module sets
// "derive_ptr_nullability": a bare shared_ptr<T> return is nullable (Yeet `T?`), a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`).
#if defined(YEET_GENERATING)
  #define YEET_API                [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)        [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP               [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Foundation::TLS {

class TLSException : public ::Yeet::Core::Exception {
public:
    TLSException(const ::std::string& msg) : ::Yeet::Core::Exception(msg) {}
};

// The shared client TLS transport. Owns an fd and its OpenSSL SSL (and, for a client
// connection, the SSL_CTX). Blocking I/O. Reused across packages: Net.Sockets.TLSSocket
// wraps one, and Database.MySQL upgrades its connection through one.
/// @lane handle
class TLSStream : public ::std::enable_shared_from_this<TLSStream>, public ::Yeet::Core::rt::Homed {
public:
    int           _fd       = -1;
    ::ssl_st*     _ssl      = nullptr;
    ::ssl_ctx_st* _ctx      = nullptr;   // owned only by client streams
    bool          _owns_ctx = false;

    TLSStream() = default;
    ~TLSStream();

    /// Client: TCP connect plus TLS handshake, verifying that the server's certificate chains to the system trust store AND was issued for `host` — a name, or an IP address (matched against the certificate's IP subjectAltName). SNI = host when it is a name. Throws on failure.
    /// @blocking
    YEET_API_AS("connect:port:") static ::Yeet::Core::NonNull<TLSStream> connect(const ::std::string& host, int64_t port);
    /// Client connect where verify=false accepts any/self-signed certificate (encrypt-only, or pinned out of band). Throws on failure.
    /// @blocking
    YEET_API_AS("connect:port:verify:") static ::Yeet::Core::NonNull<TLSStream> connectVerify(const ::std::string& host, int64_t port, bool verify);
    /// STARTTLS: take an already-connected plaintext socket fd and run the TLS client handshake over it in place, for protocols that negotiate in plaintext before upgrading (MySQL's SSLRequest, SMTP/IMAP STARTTLS, PostgreSQL). verify=false accepts any/self-signed certificate (encrypt-only); host sets SNI and, when verifying, the name or IP address the certificate must be for ("" is allowed only with verify:false: verifying needs something to check the certificate against). On success the returned stream OWNS the fd (its close/destructor closes it); on failure the fd is left open for the caller to close. Throws on handshake failure.
    /// @blocking
    YEET_API_AS("upgradeFd:host:verify:") static ::Yeet::Core::NonNull<TLSStream> upgradeFd(int64_t fd, const ::std::string& host, bool verify);

    /// Read exactly n bytes over TLS (blocking until they arrive); raises on a negative n, one above 1 GiB, a timeout, EOF before n, or a closed stream.
    /// @blocking
    YEET_API_AS("readBytes:") ::Yeet::Core::Bytes readBytes(int64_t n);
    /// Read UP TO n bytes over TLS in one read: fewer than n when that is all that has arrived, empty only at a clean EOF (the peer's TLS close), raising on a timeout, an error, a connection cut without a TLS close, or a closed stream.
    /// @blocking
    YEET_API_AS("readSome:") ::Yeet::Core::Bytes readSome(int64_t n);
    /// Write all the given bytes over TLS; raises if the stream is closed or the write fails.
    YEET_API_AS("writeBytes:") void writeBytes(const ::Yeet::Core::Bytes& b);
    /// Write a string over TLS.
    YEET_API_AS("writeString:") void writeString(const ::std::string& s);
    /// Close the TLS connection. Idempotent.
    YEET_API_AS("close") void close();
    /// Set how long a read may wait for the peer, in milliseconds; 0 means no limit. A new stream allows 30000 (30 seconds): a read that waits longer raises. Raise it, or, for a connection that is expected to sit idle. Throws on a negative value or a closed stream.
    YEET_API_AS("setReadTimeoutMs:") void setReadTimeoutMs(int64_t ms);
    /// Set how long a write may wait for the peer to take the data, in milliseconds; 0 means no limit. A new stream allows 30000 (30 seconds). Throws on a negative value or a closed stream.
    YEET_API_AS("setWriteTimeoutMs:") void setWriteTimeoutMs(int64_t ms);
    /// The underlying OS socket descriptor, or -1 when closed.
    /// @query
    YEET_API int rawFd() const { return _fd; }
    /// The certificate the peer presented in the handshake, or nil when there is none (closed stream, or a server-side stream whose client sent no certificate). A client that connected with verify:false pins its fingerprint here.
    YEET_API_AS("peerCertificate") ::std::shared_ptr<::Yeet::Foundation::Crypto::Certificate> peerCertificate() const;

    // Internal glue — NOT a Yeet selector (unmarked). Net.Sockets.TLSSocket::acceptOn runs
    // the server handshake with its own TLSContext and hands the resulting (fd, ssl) here;
    // the stream owns the fd and ssl, but not the ctx (which stays with the TLSContext).
    static ::std::shared_ptr<TLSStream> adoptServer(int fd, ::ssl_st* ssl);
};

}  // namespace Yeet::Foundation::TLS

// Leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
