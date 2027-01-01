// Review  of Yeet.Database.MySQL (Q-1 … Q-6). The "server" is the far end of a
// socketpair that has its packets written in advance; what the client sent is read back
// from it afterwards. Each test failed before its fix.
#include <catch2/catch_all.hpp>
#include "yeet_database_mysql.h"
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <string>
#include <vector>

using namespace ::Yeet::Database::MySQL;

namespace {
using Pkt = ::std::vector<uint8_t>;
struct Fake {
    int peer = -1; uint8_t seq = 1;
    ::std::shared_ptr<MySQLDB> db;
    Fake() {
        int sp[2]; REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
        db = ::std::make_shared<MySQLDB>(); db->_fd = sp[0]; peer = sp[1];
        MySQLDB::_set_io_timeout(db->_fd, 300);
    }
    ~Fake() { if (db->_fd >= 0) { ::close(db->_fd); db->_fd = -1; } ::close(peer); }
    void send(const Pkt& payload) {
        Pkt f = { (uint8_t)payload.size(), (uint8_t)(payload.size() >> 8), (uint8_t)(payload.size() >> 16), seq++ };
        f.insert(f.end(), payload.begin(), payload.end());
        // MSG_NOSIGNAL: in the Q-1 test the client has already closed its end
        ssize_t w = ::send(peer, f.data(), f.size(), MSG_NOSIGNAL); (void)w;
    }
    void newCommand() { seq = 1; }
    // every command byte the client has sent so far (first payload byte of each packet)
    ::std::vector<uint8_t> commandsSent() {
        ::std::vector<uint8_t> all(1 << 16), cmds;
        int fl = ::fcntl(peer, F_GETFL); ::fcntl(peer, F_SETFL, fl | O_NONBLOCK);
        ssize_t n = ::read(peer, all.data(), all.size());
        ::fcntl(peer, F_SETFL, fl);
        for (size_t i = 0; n > 0 && i + 4 < (size_t)n; ) {
            size_t len = all[i] | (size_t)all[i + 1] << 8 | (size_t)all[i + 2] << 16;
            cmds.push_back(all[i + 4]); i += 4 + len;
        }
        return cmds;
    }
};
Pkt lenstr(const ::std::string& s) { Pkt p; p.push_back((uint8_t)s.size()); p.insert(p.end(), s.begin(), s.end()); return p; }
Pkt colDef(const ::std::string& name, uint8_t type = 0xFD) {
    Pkt p;
    for (const char* f : { "def", "db", "t", "t" }) { auto x = lenstr(f); p.insert(p.end(), x.begin(), x.end()); }
    auto n = lenstr(name); p.insert(p.end(), n.begin(), n.end()); p.insert(p.end(), n.begin(), n.end());
    Pkt fixed = { 0x0C, 45, 0, 0xFF, 0, 0, 0, type, 0, 0, 0, 0, 0 };
    p.insert(p.end(), fixed.begin(), fixed.end());
    return p;
}
Pkt eof(uint16_t status = 0x0002) { return { 0xFE, 0, 0, (uint8_t)status, (uint8_t)(status >> 8) }; }
Pkt ok(uint8_t affected = 0, uint16_t status = 0x0002) { return { 0x00, affected, 0, (uint8_t)status, (uint8_t)(status >> 8), 0, 0 }; }
Pkt err(uint16_t code, const ::std::string& msg) { Pkt p = { 0xFF, (uint8_t)code, (uint8_t)(code >> 8), '#', '2', '3', '0', '0', '0' }; p.insert(p.end(), msg.begin(), msg.end()); return p; }
// a one-column text result set
void textResult(Fake& f, const ::std::string& col, const ::std::vector<::std::string>& values, uint16_t finalStatus = 0x0002) {
    f.send({ 0x01 }); f.send(colDef(col)); f.send(eof());
    for (auto& v : values) f.send(lenstr(v));
    f.send(eof(finalStatus));
}
Pkt prepareOk(uint32_t id, uint16_t cols, uint16_t params) {
    return { 0x00, (uint8_t)id, (uint8_t)(id >> 8), (uint8_t)(id >> 16), (uint8_t)(id >> 24), (uint8_t)cols, (uint8_t)(cols >> 8), (uint8_t)params, (uint8_t)(params >> 8), 0, 0, 0 };
}
}  // namespace

// ── Q-1 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("Q-1: after a timeout the connection is closed; a late answer is never read as the next query's", "[mysql][review]") {
    Fake f;
    REQUIRE_THROWS_AS(f.db->query("SELECT slow"), MySQLException);        // nothing arrives: timeout
    // the slow answer turns up now, followed by the answer to the next query
    textResult(f, "who", { "answer to the FIRST query" });
    f.newCommand(); textResult(f, "who", { "answer to the SECOND query" });
    ::std::string got, what;
    try { auto rows = f.db->query("SELECT second"); if (!rows.empty()) got = rows[0]->text("who").value_or(""); }
    catch (const MySQLException& e) { what = e.what(); }
    REQUIRE(got.empty());                                                 // was: "answer to the FIRST query"
    REQUIRE(what.find("closed") != ::std::string::npos);
}
TEST_CASE("Q-1: a packet that does not parse closes the connection", "[mysql][review]") {
    Fake f;
    f.send({ 0x01 }); f.send({ 0x05, 'x' });                               // a column definition cut short
    REQUIRE_THROWS_AS(f.db->query("SELECT 1"), MySQLException);
    REQUIRE(f.db->_fd < 0);
}
TEST_CASE("Q-1: an error the server reports leaves the connection usable", "[mysql][review]") {
    Fake f;
    f.send(err(1064, "You have an error in your SQL syntax"));
    try { f.db->query("SELEC 1"); FAIL("expected the server's error"); }
    catch (const MySQLException& e) { REQUIRE(e.code == 1064); }
    REQUIRE(f.db->_fd >= 0);
    f.newCommand(); textResult(f, "n", { "1" });
    REQUIRE(f.db->query("SELECT 1").size() == 1);
}

// ── Q-2 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("Q-2: every result of a statement is read (CALL), so the next query gets its own answer", "[mysql][review]") {
    Fake f;
    // CALL p(): a result set flagged "more follow", a second one, then the closing OK
    textResult(f, "a", { "first" }, 0x0002 | 0x0008);
    textResult(f, "b", { "second", "third" }, 0x0002 | 0x0008);
    f.send(ok(0));
    auto rows = f.db->query("CALL p()");
    REQUIRE(rows.size() == 1);
    REQUIRE(rows[0]->text("a").value_or("") == "first");
    f.newCommand(); textResult(f, "n", { "42" });
    auto next = f.db->query("SELECT 42");
    REQUIRE(next.size() == 1);
    REQUIRE(next[0]->text("n").value_or("") == "42");                      // was: the CALL's leftovers
}
TEST_CASE("Q-2: exec reads every result too", "[mysql][review]") {
    Fake f;
    textResult(f, "a", { "x" }, 0x0002 | 0x0008);
    f.send(ok(3));
    REQUIRE_NOTHROW(f.db->exec("CALL p()"));
    REQUIRE(f.db->affectedRows() == 3);
    f.newCommand(); f.send(ok(1));
    REQUIRE_NOTHROW(f.db->exec("DELETE FROM t"));
    REQUIRE(f.db->affectedRows() == 1);
}

// ── Q-3 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("Q-3: a prepared statement whose execution fails is released", "[mysql][review]") {
    Fake f;
    f.send(prepareOk(7, 0, 1)); f.send(colDef("?")); f.send(eof());      // prepare: 1 parameter
    f.newCommand(); f.send(err(1062, "Duplicate entry 'x' for key 'PRIMARY'"));
    try { f.db->exec_params("INSERT INTO t VALUES (?)", { "x" }); FAIL("expected the server's error"); }
    catch (const MySQLException& e) { REQUIRE(e.code == 1062); }
    auto cmds = f.commandsSent();                                          // PREPARE, EXECUTE, and now CLOSE
    REQUIRE(cmds == ::std::vector<uint8_t>({ 0x16, 0x17, 0x19 }));
    REQUIRE(f.db->_fd >= 0);
}
TEST_CASE("Q-3: a parameter-count mismatch releases the statement and keeps the connection", "[mysql][review]") {
    Fake f;
    f.send(prepareOk(9, 0, 2)); f.send(colDef("?")); f.send(colDef("?")); f.send(eof());
    REQUIRE_THROWS_AS(f.db->exec_params("INSERT INTO t VALUES (?, ?)", { "only one" }), MySQLException);
    REQUIRE(f.commandsSent() == ::std::vector<uint8_t>({ 0x16, 0x19 }));
    REQUIRE(f.db->_fd >= 0);
}

// ── Q-5 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("Q-5: connectFromConfig refuses a port that is not a number", "[mysql][review]") {
    auto cfg = ::Yeet::Foundation::Data::JSON::parse(R"({"host":"127.0.0.1","port":"33o6"})");
    ::std::string what;
    try { MySQLDB::connectFromConfig(cfg); } catch (const MySQLException& e) { what = e.what(); }
    REQUIRE(what.find("not a number") != ::std::string::npos);
    REQUIRE_THROWS_AS(MySQLDB::connect("127.0.0.1", 0, "", "u", "p"), MySQLException);
    REQUIRE_THROWS_AS(MySQLDB::connect("127.0.0.1", 70000, "", "u", "p"), MySQLException);
}

// ── Q-6 ─────────────────────────────────────────────────────────────────────────────────
TEST_CASE("Q-6: a binary date value is consumed whole, so the next column is read from the right place", "[mysql][review]") {
    Fake f;
    f.send(prepareOk(3, 2, 1)); f.send(colDef("?")); f.send(eof()); f.send(colDef("d", 0x0A)); f.send(colDef("s")); f.send(eof());
    f.newCommand();
    f.send({ 0x02 }); f.send(colDef("d", 0x0A)); f.send(colDef("s")); f.send(eof());
    // binary row: header, null bitmap, DATE with a declared length of 5 (4 understood + 1), then the string "ok"
    f.send({ 0x00, 0x00, 5, 0xE8, 0x07, 12, 5, 0x00, 2, 'o', 'k' });
    f.send(eof());
    auto rows = f.db->query_params("SELECT d, s FROM t WHERE id = ?", { "1" });
    REQUIRE(rows.size() == 1);
    REQUIRE(rows[0]->text("d").value_or("") == "2024-12-05");
    REQUIRE(rows[0]->text("s").value_or("") == "ok");
}


// ── Q-8 (second pass) ───────────────────────────────────────────────────────────────────
// An AuthSwitchRequest whose plugin name runs to the end of the packet (no NUL). The
// reader stepped one past the end and built a vector from a negative range: a
// std::length_error — not a MySQLException, so not catchable from Yeet — before the
// client had authenticated anything. Found by the handshake fuzzer.
TEST_CASE("Q-8: an unterminated plugin name in an auth switch is a MySQLException", "[mysql][review]") {
    Fake f; f.seq = 0;
    Pkt hs = { 10, '8', '.', '0', 0, 1, 0, 0, 0, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 0, 0xFF, 0xF7, 45, 2, 0, 0xFF, 0x81, 21,
               0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 0 };
    for (char c : ::std::string("mysql_native_password")) hs.push_back((uint8_t)c);
    hs.push_back(0);
    f.send(hs);
    f.seq = 2; f.send({ 0xFE, 'm', 'y', 's', 'q', 'l', '_', 'n', 'a', 't', 'i', 'v', 'e', '_', 'p', 'a', 's', 's', 'w', 'o', 'r', 'd' });   // no NUL, no challenge
    f.send(err(1045, "Access denied"));
    REQUIRE_THROWS_AS(f.db->_authenticate("h", "db", "user", "secret", "DISABLED"), MySQLException);
}


// ── Q-7 ─────────────────────────────────────────
namespace {
Pkt sha2Handshake() {
    Pkt hs = { 10, '8', '.', '0', 0, 1, 0, 0, 0, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 0, 0xFF, 0xF7, 45, 2, 0, 0xFF, 0x81, 21,
               0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 0 };
    for (char c : ::std::string("caching_sha2_password")) hs.push_back((uint8_t)c);
    hs.push_back(0);
    return hs;
}
// the payloads of every packet the client has sent
::std::vector<Pkt> packetsSent(Fake& f) {
    ::std::vector<uint8_t> all(1 << 16); ::std::vector<Pkt> out;
    int fl = ::fcntl(f.peer, F_GETFL); ::fcntl(f.peer, F_SETFL, fl | O_NONBLOCK);
    ssize_t n = ::read(f.peer, all.data(), all.size());
    ::fcntl(f.peer, F_SETFL, fl);
    for (size_t i = 0; n > 0 && i + 4 <= (size_t)n; ) {
        size_t len = all[i] | (size_t)all[i + 1] << 8 | (size_t)all[i + 2] << 16;
        out.emplace_back(all.begin() + i + 4, all.begin() + i + 4 + len); i += 4 + len;
    }
    return out;
}
}  // namespace
TEST_CASE("Q-7: without TLS, a full-password request is refused and nothing more is sent", "[mysql][review]") {
    Fake f; f.seq = 0;
    f.send(sha2Handshake());
    f.seq = 2; f.send({ 0x01, 0x04 });                       // "perform full authentication"
    ::std::string what;
    try { f.db->_authenticate("db.example", "db", "user", "secret", "DISABLED"); } catch (const MySQLException& e) { what = e.what(); }
    REQUIRE(what.find("not encrypted") != ::std::string::npos);
    REQUIRE(what.find("allowPublicKeyRetrieval") != ::std::string::npos);
    auto sent = packetsSent(f);
    REQUIRE(sent.size() == 1);                               // the handshake response only: no key request, no password
}
TEST_CASE("Q-7: with allowPublicKeyRetrieval the key is requested", "[mysql][review]") {
    Fake f; f.seq = 0;
    f.send(sha2Handshake());
    f.seq = 2; f.send({ 0x01, 0x04 });
    f.seq = 4; f.send(err(1045, "Access denied"));           // instead of a key: ends the exchange
    try { f.db->_authenticate("db.example", "db", "user", "secret", "DISABLED", true); FAIL("expected the server's error"); }
    catch (const MySQLException& e) { REQUIRE(e.code == 1045); }
    auto sent = packetsSent(f);
    REQUIRE(sent.size() == 2);
    REQUIRE(sent[1] == Pkt({ 0x02 }));                       // "send me your public key"
}
TEST_CASE("Q-7: a unix-socket path needs no opt-in", "[mysql][review]") {
    Fake f; f.seq = 0;
    f.send(sha2Handshake());
    f.seq = 2; f.send({ 0x01, 0x04 });
    f.seq = 4; f.send(err(1045, "Access denied"));
    try { f.db->_authenticate("/var/run/mysqld/mysqld.sock", "db", "user", "secret", "DISABLED"); FAIL("expected the server's error"); }
    catch (const MySQLException& e) { REQUIRE(e.code == 1045); }
    REQUIRE(packetsSent(f).size() == 2);
}
TEST_CASE("Q-7: connectFromConfig reads allow_public_key_retrieval strictly", "[mysql][review]") {
    auto cfg = ::Yeet::Foundation::Data::JSON::parse(R"({"host":"127.0.0.1","port":"1","allow_public_key_retrieval":"yes"})");
    ::std::string what;
    try { MySQLDB::connectFromConfig(cfg); } catch (const MySQLException& e) { what = e.what(); }
    REQUIRE(what.find("allow_public_key_retrieval must be true or false") != ::std::string::npos);
}
