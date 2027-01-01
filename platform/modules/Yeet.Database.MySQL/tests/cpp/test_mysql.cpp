// test_mysql.cpp — offline C++ tests for the MySQL facade (yeet_database_mysql.{h,cpp})
//
// Step 2c added `MySQL`, a stateless static facade over MySQLDB, so the Yeet
// name maps to a same-named C++ type (contract R0). The client speaks the wire
// protocol over a plain socket (no libmysqlclient), so the facade's forwarding
// can be exercised without a server: every failure path before the handshake
// returns nullptr, and must do so identically through MySQL and MySQLDB.
// Live-server behaviour stays in demos/mysql_*.yeet.

#include <catch2/catch_all.hpp>
#include "yeet_database_mysql.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <sys/time.h>

using namespace ::Yeet::Core;
using namespace ::Yeet::Foundation::Data;
using namespace ::Yeet::Database::MySQL;

// P2-8: the MySQL-specific caching_sha2 scramble (the RSA-OAEP step lives in Crypto now).
namespace Yeet::Database::MySQL { namespace auth_detail {
    ::std::vector<uint8_t> scramble_password(const ::std::string&, const ::std::vector<uint8_t>&);
}}

namespace {

// A local TCP port with nothing listening: bind an ephemeral port, then close it.
int64_t closed_port() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    REQUIRE(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    socklen_t len = sizeof(a);
    REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) == 0);
    ::close(fd);
    return ntohs(a.sin_port);
}

}  // namespace

// Null-safety follow-up 5: connect is NonNull<MySQLDB> and THROWS MySQLException (with
// the host, port and OS reason) when the server cannot be reached — it used to return
// nullptr for that and only throw once a link was up.
TEST_CASE("MySQL facade — is a stateless class returning non-null MySQLDB handles", "[mysql]") {
    STATIC_REQUIRE(::std::is_empty_v<MySQL>);
    STATIC_REQUIRE(::std::is_same_v<decltype(MySQL::connect("", 0, "", "", "")),
                                    ::Yeet::Core::NonNull<MySQLDB>>);
    STATIC_REQUIRE(::std::is_same_v<decltype(MySQL::connectFromConfig(DataTreePtr{})),
                                    ::Yeet::Core::NonNull<MySQLDB>>);
}

TEST_CASE("MySQL facade — connection refused throws MySQLException naming host:port, same as MySQLDB", "[mysql]") {
    int64_t port = closed_port();
    REQUIRE_THROWS_AS(MySQL::connect("127.0.0.1", port, "db", "u", "p"), MySQLException);
    REQUIRE_THROWS_WITH(MySQLDB::connect("127.0.0.1", port, "db", "u", "p"),
                        Catch::Matchers::ContainsSubstring("127.0.0.1:" + ::std::to_string(port)));
}

TEST_CASE("MySQL facade — unresolvable host throws MySQLException", "[mysql]") {
    REQUIRE_THROWS_WITH(MySQL::connect("no-such-host.invalid", 3306, "db", "u", "p"),
                        Catch::Matchers::ContainsSubstring("cannot resolve no-such-host.invalid:3306"));
}

TEST_CASE("MySQL facade — connectFromConfig reads host/port from the DataTree (and throws like connect)", "[mysql]") {
    int64_t port = closed_port();
    auto cfg = DataTree::init();
    cfg->set_to("host", "127.0.0.1");
    cfg->set_to("port", ::std::to_string(port));
    cfg->set_to("database", "db");
    cfg->set_to("user", "u");
    cfg->set_to("password", "p");
    REQUIRE_THROWS_WITH(MySQL::connectFromConfig(cfg),
                        Catch::Matchers::ContainsSubstring("127.0.0.1:" + ::std::to_string(port)));
    REQUIRE_THROWS_AS(MySQLDB::connectFromConfig(cfg), MySQLException);
}

// ── P2-8: ssl_mode validation is fail-fast (before any socket) ──────────────────
// Only DISABLED and REQUIRED are supported; the verifying modes and PREFERRED are
// rejected rather than silently downgraded. Validation runs before the TCP connect, so
// a dead port still surfaces the ssl_mode error (not a connection error) for a bad mode.
TEST_CASE("MySQL — unsupported ssl_mode values are rejected before connecting (P2-8)", "[mysql][tls]") {
    REQUIRE_THROWS_WITH(MySQL::connectSSL("127.0.0.1", 1, "db", "u", "p", "VERIFY_CA"),
                        Catch::Matchers::ContainsSubstring("not supported"));
    REQUIRE_THROWS_WITH(MySQL::connectSSL("127.0.0.1", 1, "db", "u", "p", "VERIFY_IDENTITY"),
                        Catch::Matchers::ContainsSubstring("not supported"));
    REQUIRE_THROWS_WITH(MySQL::connectSSL("127.0.0.1", 1, "db", "u", "p", "PREFERRED"),
                        Catch::Matchers::ContainsSubstring("not supported"));
    REQUIRE_THROWS_WITH(MySQL::connectSSL("127.0.0.1", 1, "db", "u", "p", "bogus"),
                        Catch::Matchers::ContainsSubstring("unknown ssl_mode"));
}

TEST_CASE("MySQL — DISABLED and REQUIRED pass validation and reach the connect attempt (P2-8)", "[mysql][tls]") {
    int64_t port = closed_port();
    // A supported mode is accepted, so the error is the TCP failure (host:port), not ssl_mode.
    REQUIRE_THROWS_WITH(MySQL::connectSSL("127.0.0.1", port, "db", "u", "p", "DISABLED"),
                        Catch::Matchers::ContainsSubstring("127.0.0.1:" + ::std::to_string(port)));
    REQUIRE_THROWS_WITH(MySQL::connectSSL("127.0.0.1", port, "db", "u", "p", "required"),  // case-insensitive
                        Catch::Matchers::ContainsSubstring("127.0.0.1:" + ::std::to_string(port)));
}

// ── M-1: a malformed COM_STMT_PREPARE reply must be rejected, not over-read ─────
// The prepared-statement path reads fixed header offsets (prep_pkt[1..8]) out of
// the server's StatementPrepareOK. _check_err only catches the 0xFF error packet,
// so a hostile or MITM server (on a plaintext connection, or over TLS, which does not verify the certificate) could send a short non-error
// packet and drive those reads past the end of the vector. These tests speak the
// wire over a socketpair: the fix makes the client throw MySQLException instead.
namespace {
// Frame a MySQL packet: 3-byte little-endian length + sequence byte + payload.
void mysql_write_packet(int fd, uint8_t seq, const ::std::vector<uint8_t>& payload) {
    ::std::vector<uint8_t> f;
    uint32_t n = (uint32_t)payload.size();
    f.push_back(n & 0xFF); f.push_back((n >> 8) & 0xFF); f.push_back((n >> 16) & 0xFF);
    f.push_back(seq);
    f.insert(f.end(), payload.begin(), payload.end());
    ::ssize_t w = ::write(fd, f.data(), f.size()); (void)w;
}
// A MySQLDB whose _fd is one end of a socketpair; `peer` receives the other end.
::std::shared_ptr<MySQLDB> mysql_on_socketpair(int& peer) {
    int sp[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
    auto db = ::std::make_shared<MySQLDB>();
    db->_fd = sp[0]; peer = sp[1];
    return db;
}
}  // namespace

// a server that accepts the query and never answers used
// to block the caller for good — recv had no timeout. With the I/O timeout set (connect()
// sets it on every connection) the call ends in a MySQLException that says so.
TEST_CASE("MySQL — a server that never answers times out instead of hanging (P2-8)", "[mysql][robustness]") {
    int peer; auto db = mysql_on_socketpair(peer);
    MySQLDB::_set_io_timeout(db->_fd, 200);
    auto t0 = ::std::chrono::steady_clock::now();
    ::std::string what;
    try { db->query("SELECT 1"); } catch (const MySQLException& e) { what = e.what(); }
    auto ms = ::std::chrono::duration_cast<::std::chrono::milliseconds>(::std::chrono::steady_clock::now() - t0).count();
    REQUIRE(what.find("timed out waiting for the server") != ::std::string::npos);
    REQUIRE(ms >= 150);
    REQUIRE(ms < 5000);
    db->_fd = -1;
    ::close(peer);
}

TEST_CASE("MySQL — a silent peer that then closes is still \"Connection closed\", not a timeout (P2-8)", "[mysql][robustness]") {
    int peer; auto db = mysql_on_socketpair(peer);
    MySQLDB::_set_io_timeout(db->_fd, 2000);
    ::close(peer);
    ::std::string what;
    try { db->query("SELECT 1"); } catch (const MySQLException& e) { what = e.what(); }
    REQUIRE(what.find("timed out") == ::std::string::npos);
    REQUIRE_FALSE(what.empty());
    db->_fd = -1;
}

TEST_CASE("MySQL — an I/O timeout of 0 clears the timeout (P2-8)", "[mysql][robustness]") {
    int peer; auto db = mysql_on_socketpair(peer);
    MySQLDB::_set_io_timeout(db->_fd, 200);
    MySQLDB::_set_io_timeout(db->_fd, 0);
    struct timeval tv{}; socklen_t len = sizeof(tv);
    REQUIRE(::getsockopt(db->_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, &len) == 0);
    REQUIRE(tv.tv_sec == 0);
    REQUIRE(tv.tv_usec == 0);
    db->_fd = -1;
    ::close(peer);
}

TEST_CASE("MySQL — a 1-byte COM_STMT_PREPARE reply is rejected, not over-read (M-1)", "[mysql][robustness]") {
    int peer; auto db = mysql_on_socketpair(peer);
    mysql_write_packet(peer, 1, {0x00});   // non-error, but far shorter than a prepare-OK
    REQUIRE_THROWS_AS(db->_run_query("SELECT ?", {"x"}), MySQLException);
    db->_fd = -1;                          // the peer is not a server; skip COM_QUIT in the dtor
    ::close(peer);
}

TEST_CASE("MySQL — an 8-byte prepare-OK (below the 12-byte minimum) is rejected (M-1 boundary)", "[mysql][robustness]") {
    int peer; auto db = mysql_on_socketpair(peer);
    mysql_write_packet(peer, 1, {0x00, 1, 0, 0, 0, 0, 0, 0});   // 8 bytes: still too short
    REQUIRE_THROWS_AS(db->_run_query("SELECT ?", {"x"}), MySQLException);
    db->_fd = -1;
    ::close(peer);
}

// M-2: a result-set header whose column count is a bogus server-supplied value must
// be rejected up front, not drive the client to block on recv for that many column
// packets. Feed a COM_QUERY response whose first packet is a lenenc column count of
// 100000 (> the 65535 guard, and far past MySQL's real 4096 limit).
TEST_CASE("MySQL — an implausible column count is rejected (M-2)", "[mysql][robustness]") {
    int peer; auto db = mysql_on_socketpair(peer);
    mysql_write_packet(peer, 1, {0xFD, 0xA0, 0x86, 0x01});   // lenenc 0xFD + 100000 (LE)
    REQUIRE_THROWS_AS(db->query("SELECT * FROM t"), MySQLException);
    db->_fd = -1;
    ::close(peer);
}

// P2-8: the caching_sha2_password scramble — the cyclic XOR of the NUL-terminated
// password with the connection nonce. (The RSA-OAEP step that follows it is Crypto's,
// tested there.)
TEST_CASE("MySQL — caching_sha2 full-auth password scramble (P2-8)", "[mysql][auth]") {
    using namespace ::Yeet::Database::MySQL::auth_detail;

    const ::std::string pw = "Yeet_Test_1#";
    ::std::vector<uint8_t> nonce;
    for (int i = 0; i < 20; ++i) nonce.push_back((uint8_t)(i * 7 + 3));

    auto obf = scramble_password(pw, nonce);
    REQUIRE(obf.size() == pw.size() + 1);   // password plus its NUL terminator
    for (size_t i = 0; i < obf.size(); ++i) {
        uint8_t plain = (i < pw.size()) ? (uint8_t)pw[i] : 0;
        REQUIRE(obf[i] == (uint8_t)(plain ^ nonce[i % nonce.size()]));
    }

    // an empty nonce must not divide by zero — the password passes through unscrambled
    auto passthrough = scramble_password(pw, {});
    REQUIRE(passthrough.size() == pw.size() + 1);
    REQUIRE((char)passthrough[0] == pw[0]);
}
