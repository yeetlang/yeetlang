// yeet_database_mysql.h — Yeet Standard Library: Yeet.Database.MySQL
// Yeet usage: import Yeet.Database.MySQL: <names>;
// Part of the Yeet stdlib: module Yeet.Database.MySQL. Compiles on its own after yeet_core.h.
//
// Pure-socket MySQL/MariaDB client (protocol v10, no system libmysql).
// Supports mysql_native_password and caching_sha2_password (fast path)
// auth, COM_QUERY text result sets, and COM_STMT_PREPARE/EXECUTE with
// binary result set decoding for parameterized queries.
//
// TLS comes from Yeet.Foundation.TLS: sslMode "REQUIRED" encrypts the connection,
// "DISABLED" (the default) is plaintext. The certificate is not verified:
// VERIFY_CA / VERIFY_IDENTITY (and PREFERRED) raise MySQLException rather than
// connect with less than was asked for.
//
// caching_sha2_password: the fast path, and full authentication — over TLS the password
// goes through the tunnel; without TLS it is RSA-encrypted with the server's public key,
// which the client fetches only with allowPublicKeyRetrieval (or on a Unix socket).
//
// Known limits (deliberate, documented):
//   * No certificate verification (above), no connection pooling.
//   * Single-packet payloads only (< 16 MiB per packet, either direction).
//     Oversized packets raise MySQLException instead of corrupting state.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <netinet/tcp.h>

#include "yeet_core.h"
#include "yeet_foundation_data.h"
#include "yeet_foundation_tls.h"   // P2-8: TLS transport (encrypt-only) is reused from Foundation.TLS

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h is
// itself converted to marks and #undefs YEET_API at its end, so defining ours earlier
// would let that #undef remove it. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). No YEET_NULLABLE here any more:
// bare IS the nullable signal. connect*/connectFromConfig: throw MySQLException on every
// failure, an unreachable server included (NonNull); queryOne: is bare — nil when no row matches.
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Database::MySQL {

// ---- Module: MySQL ----

class MySQLException : public ::Yeet::Core::Exception {
public:
/// MySQL's error number when the server reported the error (1045: access denied, 1062:
/// duplicate entry, 1064: syntax error, …); nil when the error happened on this side (a
/// timeout, a closed connection, a malformed packet).
YEET_PROP ::std::optional<int64_t> code;
MySQLException(const ::std::string& msg)
: ::Yeet::Core::Exception(msg) {}
MySQLException(const ::std::string& msg, int64_t serverCode)
: ::Yeet::Core::Exception(msg), code(serverCode) {}
};

/// @lane record
class MySQLRow {
public:
// NULL columns are *absent* from _cols (accessors return nullopt);
// empty strings are present with value "". _names always lists every
// column in result-set order.
::std::unordered_map<::std::string, ::std::string> _cols;
::std::vector<::std::string> _names;

    /// The text value of the named column, or nil if the column is NULL or absent.
    YEET_API_AS("text:") ::std::optional<::std::string> text(const ::std::string& col) const;

    /// The integer value of the named column, or nil if it is absent or not an integer.
    YEET_API_AS("int:") ::std::optional<int64_t> get_int(const ::std::string& col) const;

    /// The floating-point value of the named column, or nil if it is absent or not a number.
    YEET_API_AS("float:") ::std::optional<double> get_float(const ::std::string& col) const;

    /// The boolean value of the named column, or nil if it is absent.
    YEET_API_AS("bool:") ::std::optional<bool> get_bool(const ::std::string& col) const;

/// The column names, in result-set order.
YEET_API_AS("columnNames") ::std::vector<::std::string> columnNames() const { return _names; }
};

/// @lane handle
class MySQLDB : public ::std::enable_shared_from_this<MySQLDB>, public ::Yeet::Core::rt::Homed {
public:
int _fd = -1;
uint8_t _seq = 0;
uint32_t _caps = 0;
// P2-8: set once the connection is upgraded to TLS (ssl_mode=REQUIRED). While set,
// _read_raw/_write_raw run over this TLS stream, which owns the fd; _fd is then -1.
::std::shared_ptr<::Yeet::Foundation::TLS::TLSStream> _tls;
int64_t _last_insert_id = 0;
int64_t _affected_rows = 0;

// Column metadata from a ColumnDefinition41 packet (needed to decode
// binary-protocol rows returned by COM_STMT_EXECUTE).
struct _ColMeta {
    ::std::string name;
    uint8_t  type  = 0;
    uint16_t flags = 0;
};

~MySQLDB() { if (_fd >= 0) { ::close(_fd); _fd = -1; } }

// --- low-level packet I/O ---
    void _write_raw(const uint8_t* p, size_t n);
    // every read and write is bounded. A server that
    // stops answering used to block the calling lane for good (recv with no timeout).
    // Sets SO_RCVTIMEO and SO_SNDTIMEO on `fd`; `ms` <= 0 clears them. connect() applies
    // YEET_MYSQL_IO_TIMEOUT_MS (30 s unless the build defines another value).
    static void _set_io_timeout(int fd, int64_t ms);

    void _read_raw(uint8_t* p, size_t n);

    ::std::vector<uint8_t> _read_packet();

    void _send_packet(const ::std::vector<uint8_t>& payload);

// --- packet parsing helpers ---
    // ADV-§4 High: every reader below indexes server-supplied offsets. A hostile
    // or MITM server could drive pos/len past the packet, segfaulting the client
    // or copying adjacent heap (including the password std::string) into a result
    // value. _need throws a catchable MySQLException the instant a field would
    // read past the end, so no reader ever indexes out of bounds. Written to
    // avoid pos+n overflow.
    static void _need(const ::std::vector<uint8_t>& p, size_t pos, size_t n) {
        if (pos > p.size() || n > p.size() - pos)
            throw MySQLException("malformed packet from server (field exceeds packet)");
    }

    static uint64_t _read_lenenc(const ::std::vector<uint8_t>& p, size_t& pos);

    static ::std::string _read_lenenc_str(const ::std::vector<uint8_t>& p, size_t& pos);

    static void _put_lenenc(::std::vector<uint8_t>& out, uint64_t v);

    static ::std::string _read_cstring(const ::std::vector<uint8_t>& p, size_t& pos);

    static uint32_t _read_u32(const ::std::vector<uint8_t>& p, size_t& pos);

static uint16_t _read_u16(const ::std::vector<uint8_t>& p, size_t& pos) {
_need(p, pos, 2);
uint16_t v = p[pos]|(uint16_t)p[pos+1]<<8; pos+=2; return v;
}

    void _check_err(const ::std::vector<uint8_t>& p);

    // Returns the server status flags carried by the OK packet.
    uint16_t _parse_ok(const ::std::vector<uint8_t>& p);
    // Review. _in_step: the last exception came from the server's own ERR
    // packet (or was raised with the whole answer already read), so the connection can
    // go on. Any other failure closes it (_abandon) — see the .cpp (Q-1, Q-2, Q-3).
    bool _in_step = false;
    void _abandon();
    void _close_stmt(uint32_t stmt_id);
    uint16_t _read_one_result(bool binary, ::std::vector<::std::shared_ptr<MySQLRow>>* rows);
    void _read_results(bool binary, ::std::vector<::std::shared_ptr<MySQLRow>>* rows);

// --- auth hashing (self-contained, no OpenSSL) ---
    static ::std::vector<uint8_t> _sha1(const ::std::vector<uint8_t>& data);

    static ::std::vector<uint8_t> _native_auth(const ::std::string& password, const ::std::vector<uint8_t>& challenge);

    static ::std::vector<uint8_t> _sha256(const ::std::vector<uint8_t>& data);

    static ::std::vector<uint8_t> _sha2_auth(const ::std::string& password, const ::std::vector<uint8_t>& challenge);

    static ::std::vector<uint8_t> _auth_for_plugin(const ::std::string& plugin, const ::std::string& password, const ::std::vector<uint8_t>& challenge);

    static ::Yeet::Core::NonNull<MySQLDB> connect( const ::std::string& host, int64_t port, const ::std::string& database, const ::std::string& user, const ::std::string& password, const ::std::string& ssl_mode = "DISABLED", bool allow_public_key_retrieval = false);

    static ::Yeet::Core::NonNull<MySQLDB> connectFromConfig(const ::Yeet::Foundation::Data::DataTreePtr& cfg);

    void _authenticate(const ::std::string& host, const ::std::string& database, const ::std::string& user, const ::std::string& password, const ::std::string& ssl_mode, bool allow_public_key_retrieval = false);

// --- result-set plumbing ---
    _ColMeta _parse_col_def(const ::std::vector<uint8_t>& p);

    static ::std::string _fmt_double(double v);

    ::std::shared_ptr<MySQLRow> _parse_text_row(const ::std::vector<uint8_t>& p, const ::std::vector<_ColMeta>& cols);

    ::std::shared_ptr<MySQLRow> _parse_binary_row(const ::std::vector<uint8_t>& p, const ::std::vector<_ColMeta>& cols);

    /// Execute a statement that returns no rows (DDL or INSERT/UPDATE/DELETE).
    YEET_API_AS("exec:") void exec(const ::std::string& sql);

bool _is_eof(const ::std::vector<uint8_t>& p) { return !p.empty() && p[0]==0xFE && p.size()<9; }
void _drain_eof() { auto p=_read_packet(); _check_err(p); }

    ::std::vector<::std::shared_ptr<MySQLRow>> _run_query(const ::std::string& sql, const ::std::vector<::std::string>& params);

/// Run a query and return all matching rows. When a statement produces several results (CALL), the rows are the first result's and the rest are read and dropped. A failure the server did not report (a timeout, a dropped or malformed answer) closes the connection.
YEET_API_AS("query:") ::std::vector<::std::shared_ptr<MySQLRow>> query(const ::std::string& sql) {
return _run_query(sql, {});
}

/// Run a query with positional ? parameters and return all matching rows.
YEET_API_AS("query:params:") ::std::vector<::std::shared_ptr<MySQLRow>> query_params(const ::std::string& sql, const ::std::vector<::std::string>& params) {
return _run_query(sql, params);
}

/// Run a query and return its first row, or nil if there are none.
YEET_API_AS("queryOne:") ::std::shared_ptr<MySQLRow> queryOne(const ::std::string& sql) {
auto rows = _run_query(sql, {}); return rows.empty() ? nullptr : rows[0];
}

/// Run a query with positional ? parameters and return its first row, or nil.
YEET_API_AS("queryOne:params:") ::std::shared_ptr<MySQLRow> queryOne_params(const ::std::string& sql, const ::std::vector<::std::string>& params) {
auto rows = _run_query(sql, params); return rows.empty() ? nullptr : rows[0];
}

/// Execute a non-query statement with positional ? parameters bound from the array.
YEET_API_AS("exec:params:") void exec_params(const ::std::string& sql, const ::std::vector<::std::string>& params) {
_run_query(sql, params);
}

/// The AUTO_INCREMENT id generated by the most recent INSERT.
YEET_API_AS("lastInsertId") int64_t lastInsertId() const { return _last_insert_id; }
/// The number of rows changed by the most recent statement.
YEET_API_AS("affectedRows") int64_t affectedRows() const { return _affected_rows; }

/// Close the connection (sending COM_QUIT). Idempotent.
YEET_API_AS("close") void close() {
if (_fd >= 0 || _tls) {
    // COM_QUIT (best-effort; server closes the socket). _send_packet routes over TLS
    // when the connection was upgraded.
    _seq = 0;
    ::std::vector<uint8_t> q; q.push_back(0x01);
    try { _send_packet(q); } catch (...) {}
    if (_tls) { try { _tls->close(); } catch (...) {} _tls.reset(); }   // TLS owns and closes the fd
    else if (_fd >= 0) { ::close(_fd); }
    _fd = -1;
}
}
};

// `MySQL` — the Yeet-visible class behind [MySQL connect:…]. A thin static
// facade over MySQLDB so the Yeet name maps to a real C++ type of the same name
// (native wad contract R0). It holds no state.
class MySQL {
public:
    /// Connect to a MySQL/MariaDB server over TCP and authenticate; returns the open connection. Throws MySQLException when the server cannot be reached (name resolution, socket, or TCP connect failure — the message names the host, port and OS reason) and when the handshake or authentication fails; the result is never null.
    YEET_API_AS("connect:port:database:user:password:") static ::Yeet::Core::NonNull<MySQLDB> connect(const ::std::string& host, int64_t port,
                                              const ::std::string& database,
                                              const ::std::string& user,
                                              const ::std::string& password) {
        return MySQLDB::connect(host, port, database, user, password);
    }
    /// Connect as connect:port:database:user:password:, choosing the transport with sslMode: "DISABLED" (plaintext, the default) or "REQUIRED" (TLS, encrypt-only — the connection is encrypted but the server certificate is NOT verified, so it protects against passive eavesdropping, not an active man-in-the-middle). "VERIFY_CA", "VERIFY_IDENTITY" and "PREFERRED" are rejected (not supported in this build) rather than silently downgraded. Throws MySQLException as the other connect selectors do, including when sslMode is REQUIRED but the server does not offer TLS; never returns null.
    YEET_API_AS("connect:port:database:user:password:sslMode:") static ::Yeet::Core::NonNull<MySQLDB> connectSSL(const ::std::string& host, int64_t port,
                                              const ::std::string& database,
                                              const ::std::string& user,
                                              const ::std::string& password,
                                              const ::std::string& sslMode) {
        return MySQLDB::connect(host, port, database, user, password, sslMode);
    }
    /// Connect using host/port/database/user/password read from a configuration tree; throws MySQLException on any failure, as connect:port:database:user:password:, and never returns null. Optional keys: ssl_mode ("DISABLED" or "REQUIRED") and allow_public_key_retrieval (true or false; see connect:…:allowPublicKeyRetrieval:).
    /// Connect as connect:port:database:user:password:sslMode:, also saying whether the password may be sent encrypted with a key the server supplies over an unencrypted connection. That happens with sslMode "DISABLED" when a MySQL 8 server (caching_sha2_password) has no cached entry for the account; the default, false, refuses with a MySQLException that says so, because someone on the network path could substitute the key and read the password. Not needed with sslMode "REQUIRED" or a unix-socket path.
    YEET_API_AS("connect:port:database:user:password:sslMode:allowPublicKeyRetrieval:") static ::Yeet::Core::NonNull<MySQLDB> connectSSLAllowKey(const ::std::string& host, int64_t port,
                                              const ::std::string& database,
                                              const ::std::string& user,
                                              const ::std::string& password,
                                              const ::std::string& sslMode,
                                              bool allowPublicKeyRetrieval) {
        return MySQLDB::connect(host, port, database, user, password, sslMode, allowPublicKeyRetrieval);
    }
    YEET_API_AS("connectFromConfig:") static ::Yeet::Core::NonNull<MySQLDB> connectFromConfig(const ::Yeet::Foundation::Data::DataTreePtr& cfg) {
        return MySQLDB::connectFromConfig(cfg);
    }
};

}  // namespace Yeet::Database::MySQL

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
