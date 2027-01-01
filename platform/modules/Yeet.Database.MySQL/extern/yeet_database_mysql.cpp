// yeet_database_mysql.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_database_mysql.h"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <sys/time.h>
#include <sys/un.h>                      // AF_UNIX connect (P2-8)
#include "yeet_foundation_crypto.h"      // caching_sha2 full-auth RSA-OAEP lives in Crypto (P2-8)

namespace Yeet::Database::MySQL {

// caching_sha2_password full authentication over an insecure channel (no TLS): the
// password is XORed with the connection nonce and then RSA-OAEP-encrypted with the
// server's public key. The RSA/OAEP/PEM step is Crypto.rsaEncryptOAEP:publicPEM: (one
// module owns OpenSSL); only this MySQL-specific scramble lives here. External linkage
// so the unit test can exercise it without a live server (P2-8).
namespace auth_detail {
::std::vector<uint8_t> scramble_password(const ::std::string& password,
                                         const ::std::vector<uint8_t>& nonce) {
    // XOR the NUL-terminated password with the nonce, cycling the nonce.
    ::std::string pw = password; pw.push_back('\0');
    ::std::vector<uint8_t> out;
    out.reserve(pw.size());
    if (nonce.empty()) { out.assign(pw.begin(), pw.end()); return out; }
    for (size_t i = 0; i < pw.size(); ++i)
        out.push_back((uint8_t)pw[i] ^ nonce[i % nonce.size()]);
    return out;
}
} // namespace auth_detail

// ---- capability flags we negotiate --------------------------------------
static constexpr uint32_t CAP_LONG_PASSWORD     = 0x00000001;
static constexpr uint32_t CAP_LONG_FLAG         = 0x00000004;
static constexpr uint32_t CAP_CONNECT_WITH_DB   = 0x00000008;
static constexpr uint32_t CAP_SSL               = 0x00000800;   // CLIENT_SSL (P2-8)
static constexpr uint32_t CAP_PROTOCOL_41       = 0x00000200;
static constexpr uint32_t CAP_TRANSACTIONS      = 0x00002000;
static constexpr uint32_t CAP_SECURE_CONNECTION = 0x00008000;
static constexpr uint32_t CAP_MULTI_RESULTS     = 0x00020000;
static constexpr uint32_t CAP_PS_MULTI_RESULTS  = 0x00040000;
static constexpr uint32_t CAP_PLUGIN_AUTH       = 0x00080000;

// ---- MYSQL_TYPE_* codes we decode from binary rows ----------------------
static constexpr uint8_t T_DECIMAL    = 0x00;
static constexpr uint8_t T_TINY       = 0x01;
static constexpr uint8_t T_SHORT      = 0x02;
static constexpr uint8_t T_LONG       = 0x03;
static constexpr uint8_t T_FLOAT      = 0x04;
static constexpr uint8_t T_DOUBLE     = 0x05;
static constexpr uint8_t T_NULL       = 0x06;
static constexpr uint8_t T_TIMESTAMP  = 0x07;
static constexpr uint8_t T_LONGLONG   = 0x08;
static constexpr uint8_t T_INT24      = 0x09;
static constexpr uint8_t T_DATE       = 0x0A;
static constexpr uint8_t T_TIME       = 0x0B;
static constexpr uint8_t T_DATETIME   = 0x0C;
static constexpr uint8_t T_YEAR       = 0x0D;

static constexpr uint16_t FLAG_UNSIGNED = 0x0020;

::std::optional<::std::string> MySQLRow::text(const ::std::string& col) const {
auto it = _cols.find(col);
if (it != _cols.end()) return it->second;
return ::std::nullopt;
}

::std::optional<int64_t> MySQLRow::get_int(const ::std::string& col) const {
auto it = _cols.find(col);
if (it == _cols.end()) return ::std::nullopt;
// the whole value must be the number ("12abc" read as 12, "1.9" as 1).
try { size_t used = 0; int64_t v = ::std::stoll(it->second, &used); if (used != it->second.size()) return ::std::nullopt; return v; }
catch (...) { return ::std::nullopt; }
}

::std::optional<double> MySQLRow::get_float(const ::std::string& col) const {
auto it = _cols.find(col);
if (it == _cols.end()) return ::std::nullopt;
try { size_t used = 0; double v = ::std::stod(it->second, &used); if (used != it->second.size()) return ::std::nullopt; return v; }   // L-3
catch (...) { return ::std::nullopt; }
}

::std::optional<bool> MySQLRow::get_bool(const ::std::string& col) const {
auto it = _cols.find(col);
if (it == _cols.end()) return ::std::nullopt;
const ::std::string& v = it->second;
if (v == "true"  || v == "1") return true;
if (v == "false" || v == "0") return false;
try { size_t used = 0; long long n = ::std::stoll(v, &used); if (used != v.size()) return ::std::nullopt; return n != 0; }   // L-3
catch (...) { return ::std::nullopt; }
}

#ifndef YEET_MYSQL_IO_TIMEOUT_MS
#define YEET_MYSQL_IO_TIMEOUT_MS 30000
#endif

void MySQLDB::_set_io_timeout(int fd, int64_t ms) {
struct timeval tv{};
if (ms > 0) { tv.tv_sec = (time_t)(ms / 1000); tv.tv_usec = (suseconds_t)((ms % 1000) * 1000); }
::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void MySQLDB::_write_raw(const uint8_t* p, size_t n) {
if (_tls) {
    // Over TLS, Net.Sockets owns the framing; writeBytes writes all n bytes or throws.
    _tls->writeBytes(::Yeet::Core::Bytes(::std::string((const char*)p, n)));
    return;
}
size_t sent = 0;
while (sent < n) {
    ssize_t r = ::send(_fd, p + sent, n - sent, MSG_NOSIGNAL);
    if (r < 0) {
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)          // SO_SNDTIMEO expired (P2-8)
            throw MySQLException("MySQL: timed out sending to the server (it is not reading)");
        throw MySQLException("Write failed");
    }
    sent += r;
}
}

void MySQLDB::_read_raw(uint8_t* p, size_t n) {
if (_tls) {
    if (n == 0) return;
    ::Yeet::Core::Bytes b = _tls->readBytes((int64_t)n);   // reads exactly n or throws
    ::std::string s = b.toString();
    if (s.size() != n) throw MySQLException("MySQL: short read over TLS");
    ::std::memcpy(p, s.data(), n);
    return;
}
size_t got = 0;
while (got < n) {
    ssize_t r = ::recv(_fd, p + got, n - got, MSG_WAITALL);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))   // SO_RCVTIMEO expired (P2-8)
        throw MySQLException("MySQL: timed out waiting for the server (no answer within the I/O timeout)");
    if (r <= 0) throw MySQLException("Connection closed");
    got += r;
}
}

::std::vector<uint8_t> MySQLDB::_read_packet() {
uint8_t hdr[4]; _read_raw(hdr, 4);
uint32_t len = hdr[0] | ((uint32_t)hdr[1]<<8) | ((uint32_t)hdr[2]<<16);
if (len == 0xFFFFFF)
    throw MySQLException("Multi-packet responses (>=16MiB) are not supported");
_seq = hdr[3] + 1;
::std::vector<uint8_t> payload(len);
if (len > 0) _read_raw(payload.data(), len);
return payload;
}

void MySQLDB::_send_packet(const ::std::vector<uint8_t>& payload) {
if (payload.size() >= 0xFFFFFF) {
    _in_step = true;   // refused before a byte was sent: the connection is untouched (Q-1)
    throw MySQLException("Packet too large (>=16MiB payloads are not supported)");
}
uint32_t len = (uint32_t)payload.size();
uint8_t hdr[4] = { (uint8_t)(len), (uint8_t)(len>>8), (uint8_t)(len>>16), _seq++ };
_write_raw(hdr, 4);
if (len > 0) _write_raw(payload.data(), len);
}

uint64_t MySQLDB::_read_lenenc(const ::std::vector<uint8_t>& p, size_t& pos) {
_need(p, pos, 1);
uint8_t b = p[pos++];
if (b < 0xFB) return b;
if (b == 0xFC) { _need(p, pos, 2); uint64_t v = p[pos]|(uint64_t)p[pos+1]<<8; pos+=2; return v; }
if (b == 0xFD) { _need(p, pos, 3); uint64_t v = p[pos]|(uint64_t)p[pos+1]<<8|(uint64_t)p[pos+2]<<16; pos+=3; return v; }
// 0xFB (NULL marker) is handled by callers; 0xFE here is an 8-byte length.
_need(p, pos, 8);
uint64_t v=0; for(int i=0;i<8;i++) v|=(uint64_t)p[pos+i]<<(8*i); pos+=8; return v;
}

::std::string MySQLDB::_read_lenenc_str(const ::std::vector<uint8_t>& p, size_t& pos) {
uint64_t len = _read_lenenc(p, pos);
// A server-supplied 64-bit length must not reach past the packet (this was the
// heap-over-read that copied adjacent memory into a column value).
_need(p, pos, (size_t)len);
::std::string s(p.begin()+pos, p.begin()+pos+len); pos+=len; return s;
}

void MySQLDB::_put_lenenc(::std::vector<uint8_t>& out, uint64_t v) {
if (v < 251) { out.push_back((uint8_t)v); return; }
if (v < 0x10000) {
    out.push_back(0xFC);
    out.push_back(v&0xFF); out.push_back((v>>8)&0xFF);
    return;
}
if (v < 0x1000000) {
    out.push_back(0xFD);
    out.push_back(v&0xFF); out.push_back((v>>8)&0xFF); out.push_back((v>>16)&0xFF);
    return;
}
out.push_back(0xFE);
for (int i=0;i<8;i++) out.push_back((v>>(8*i))&0xFF);
}

::std::string MySQLDB::_read_cstring(const ::std::vector<uint8_t>& p, size_t& pos) {
::std::string s;
while (pos < p.size() && p[pos]) s += (char)p[pos++];
// Second -12-05 (Q-8): consume the NUL only if there is one. A string that runs
// to the end of the packet used to leave pos one PAST the end; the AuthSwitchRequest
// reader then built a vector from (begin + pos, end) — a negative range, which is a
// std::length_error (not a MySQLException, so nothing in a Yeet program can catch it)
// or worse. Reachable by whoever answers the connection, before authentication.
if (pos < p.size()) pos++;
return s;
}

uint32_t MySQLDB::_read_u32(const ::std::vector<uint8_t>& p, size_t& pos) {
_need(p, pos, 4);
uint32_t v = p[pos]|(uint32_t)p[pos+1]<<8|(uint32_t)p[pos+2]<<16|(uint32_t)p[pos+3]<<24;
pos += 4; return v;
}

void MySQLDB::_check_err(const ::std::vector<uint8_t>& p) {
if (p.empty()) return;
if (p[0] != 0xFF) return;
size_t pos = 1;
uint16_t code = _read_u16(p, pos);
if (pos < p.size() && p[pos] == '#') pos += 6; // skip sqlstate (#HHHHH)
if (pos > p.size()) pos = p.size();            // a truncated sqlstate must not overrun
::std::string msg(p.begin()+pos, p.end());
_in_step = true;   // an ERR packet ends the server's answer: the next command starts clean (Q-1)
throw MySQLException(msg, code);
}

uint16_t MySQLDB::_parse_ok(const ::std::vector<uint8_t>& p) {
if (p.empty()) throw MySQLException("malformed packet from server (empty OK packet)");
size_t pos = 1; // skip 0x00 or 0xFE
_affected_rows = (int64_t)_read_lenenc(p, pos);
_last_insert_id = (int64_t)_read_lenenc(p, pos);
// status flags follow (CLIENT_PROTOCOL_41); a server that leaves them out says "no more"
return (pos + 2 <= p.size()) ? (uint16_t)(p[pos] | (uint16_t)p[pos + 1] << 8) : (uint16_t)0;
}

// Read one whole answer to a command: an OK packet, or a result set (column count,
// column definitions, EOF, rows, EOF). Rows go to `rows` when it is given. Returns the
// server status flags that closed it.
uint16_t MySQLDB::_read_one_result(bool binary, ::std::vector<::std::shared_ptr<MySQLRow>>* rows) {
auto first = _read_packet(); _check_err(first);
if (first.empty() || first[0] == 0x00) return _parse_ok(first);
size_t fpos = 0; uint64_t ncols = _read_lenenc(first, fpos);
// M-2: reject an implausible server-supplied column count before it drives the
// read loop (and the reserve below). MySQL's hard limit is 4096 columns per row.
if (ncols > 65535) throw MySQLException("implausible column count from server");
::std::vector<_ColMeta> cols;
cols.reserve(ncols);
for (uint64_t i = 0; i < ncols; i++) {
    auto cd = _read_packet(); _check_err(cd);
    cols.push_back(_parse_col_def(cd));
}
_drain_eof();
while (true) {
    auto rp = _read_packet(); _check_err(rp);
    if (_is_eof(rp)) {
        // EOF: 0xFE, warnings(2), status(2)
        return rp.size() >= 5 ? (uint16_t)(rp[3] | (uint16_t)rp[4] << 8) : (uint16_t)0;
    }
    if (rows) rows->push_back(binary ? _parse_binary_row(rp, cols) : _parse_text_row(rp, cols));
}
}

// Read the answer to a command, all of it. A statement can produce more than one result
// (CALL of a stored procedure always does: its result sets, then an OK). The server marks
// each one that is followed by another with SERVER_MORE_RESULTS_EXISTS. This client used to
// stop after the first, leaving the rest in the stream, where the *next* query read them as
// its own answer. The first result's rows are the ones returned.
void MySQLDB::_read_results(bool binary, ::std::vector<::std::shared_ptr<MySQLRow>>* rows) {
static constexpr uint16_t SERVER_MORE_RESULTS_EXISTS = 0x0008;
uint16_t status = _read_one_result(binary, rows);
for (int extra = 0; status & SERVER_MORE_RESULTS_EXISTS; ++extra) {
    if (extra >= 4096) throw MySQLException("implausible number of results from server");
    status = _read_one_result(binary, nullptr);   // read and dropped; affectedRows is the last OK's
}
(void)rows;
}

// After a failure the server did not report — a timeout, a closed socket, a packet that
// does not parse, a row over the 16 MiB limit — nobody knows how much of the answer is
// still on its way. The connection used to stay open, and the next query read those
// leftover packets as its own rows (Q-1). It is closed instead: the next call says
// "Connection is closed".
void MySQLDB::_abandon() {
if (_tls) { try { _tls->close(); } catch (...) {} _tls.reset(); }
else if (_fd >= 0) { ::close(_fd); }
_fd = -1;
}

void MySQLDB::_close_stmt(uint32_t stmt_id) {
// COM_STMT_CLOSE — fire-and-forget, the server sends no response
_seq = 0;
::std::vector<uint8_t> cl; cl.push_back(0x19);
cl.push_back(stmt_id&0xFF); cl.push_back((stmt_id>>8)&0xFF);
cl.push_back((stmt_id>>16)&0xFF); cl.push_back((stmt_id>>24)&0xFF);
_send_packet(cl);
}

::std::vector<uint8_t> MySQLDB::_sha1(const ::std::vector<uint8_t>& data) {
// RFC 3174 SHA1
uint32_t h[5] = {0x67452301,0xEFCDAB89,0x98BADCFE,0x10325476,0xC3D2E1F0};
::std::vector<uint8_t> msg = data;
uint64_t bit_len = data.size() * 8;
msg.push_back(0x80);
while (msg.size() % 64 != 56) msg.push_back(0);
for (int i=7;i>=0;i--) msg.push_back((uint8_t)(bit_len>>(8*i)));
for (size_t chunk=0; chunk < msg.size(); chunk+=64) {
    uint32_t w[80];
    for(int i=0;i<16;i++) w[i]=(uint32_t)msg[chunk+i*4]<<24|(uint32_t)msg[chunk+i*4+1]<<16|(uint32_t)msg[chunk+i*4+2]<<8|msg[chunk+i*4+3];
    for(int i=16;i<80;i++){uint32_t t=w[i-3]^w[i-8]^w[i-14]^w[i-16];w[i]=(t<<1)|(t>>31);}
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4];
    for(int i=0;i<80;i++){
        uint32_t f,k;
        if(i<20){f=(b&c)|((~b)&d);k=0x5A827999;}
        else if(i<40){f=b^c^d;k=0x6ED9EBA1;}
        else if(i<60){f=(b&c)|(b&d)|(c&d);k=0x8F1BBCDC;}
        else{f=b^c^d;k=0xCA62C1D6;}
        uint32_t t=((a<<5)|(a>>27))+f+e+k+w[i];
        e=d;d=c;c=(b<<30)|(b>>2);b=a;a=t;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;
}
::std::vector<uint8_t> out(20);
for(int i=0;i<5;i++){out[i*4]=(uint8_t)(h[i]>>24);out[i*4+1]=(uint8_t)(h[i]>>16);out[i*4+2]=(uint8_t)(h[i]>>8);out[i*4+3]=(uint8_t)h[i];}
return out;
}

::std::vector<uint8_t> MySQLDB::_native_auth(const ::std::string& password, const ::std::vector<uint8_t>& challenge) {
// mysql_native_password: SHA1(pw) XOR SHA1(challenge || SHA1(SHA1(pw)))
if (password.empty()) return {};
::std::vector<uint8_t> pw(password.begin(), password.end());
auto s1 = _sha1(pw);
auto s2 = _sha1(s1);
::std::vector<uint8_t> concat = challenge;
concat.insert(concat.end(), s2.begin(), s2.end());
auto s3 = _sha1(concat);
for (size_t i=0;i<20;i++) s3[i] ^= s1[i];
return s3;
}

::std::vector<uint8_t> MySQLDB::_sha256(const ::std::vector<uint8_t>& data) {
// RFC 6234 SHA-256
static const uint32_t K[64]={
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
uint32_t h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
::std::vector<uint8_t> msg=data;
uint64_t bit_len=data.size()*8;
msg.push_back(0x80);
while(msg.size()%64!=56) msg.push_back(0);
for(int i=7;i>=0;i--) msg.push_back((uint8_t)(bit_len>>(8*i)));
for(size_t chunk=0;chunk<msg.size();chunk+=64){
    uint32_t w[64];
    for(int i=0;i<16;i++) w[i]=(uint32_t)msg[chunk+i*4]<<24|(uint32_t)msg[chunk+i*4+1]<<16|(uint32_t)msg[chunk+i*4+2]<<8|msg[chunk+i*4+3];
    for(int i=16;i<64;i++){
        uint32_t s0=((w[i-15]>>7)|(w[i-15]<<25))^((w[i-15]>>18)|(w[i-15]<<14))^(w[i-15]>>3);
        uint32_t s1=((w[i-2]>>17)|(w[i-2]<<15))^((w[i-2]>>19)|(w[i-2]<<13))^(w[i-2]>>10);
        w[i]=w[i-16]+s0+w[i-7]+s1;
    }
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
    for(int i=0;i<64;i++){
        uint32_t S1=((e>>6)|(e<<26))^((e>>11)|(e<<21))^((e>>25)|(e<<7));
        uint32_t ch=(e&f)^((~e)&g);
        uint32_t temp1=hh+S1+ch+K[i]+w[i];
        uint32_t S0=((a>>2)|(a<<30))^((a>>13)|(a<<19))^((a>>22)|(a<<10));
        uint32_t maj=(a&b)^(a&c)^(b&c);
        uint32_t temp2=S0+maj;
        hh=g;g=f;f=e;e=d+temp1;d=c;c=b;b=a;a=temp1+temp2;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
}
::std::vector<uint8_t> out(32);
for(int i=0;i<8;i++){out[i*4]=(uint8_t)(h[i]>>24);out[i*4+1]=(uint8_t)(h[i]>>16);out[i*4+2]=(uint8_t)(h[i]>>8);out[i*4+3]=(uint8_t)h[i];}
return out;
}

::std::vector<uint8_t> MySQLDB::_sha2_auth(const ::std::string& password, const ::std::vector<uint8_t>& challenge) {
// caching_sha2_password fast path:
//   SHA256(pw) XOR SHA256( SHA256(SHA256(pw)) || challenge )
if (password.empty()) return {};
::std::vector<uint8_t> pw(password.begin(), password.end());
auto s1 = _sha256(pw);
auto s2 = _sha256(s1);
::std::vector<uint8_t> concat = s2;
concat.insert(concat.end(), challenge.begin(), challenge.end());
auto s3 = _sha256(concat);
for (size_t i=0;i<32;i++) s3[i] ^= s1[i];
return s3;
}

::std::vector<uint8_t> MySQLDB::_auth_for_plugin(const ::std::string& plugin, const ::std::string& password, const ::std::vector<uint8_t>& challenge) {
if (plugin == "caching_sha2_password") return _sha2_auth(password, challenge);
if (plugin == "mysql_native_password" || plugin.empty()) return _native_auth(password, challenge);
throw MySQLException("Unsupported auth plugin: " + plugin +
    " (supported: mysql_native_password, caching_sha2_password)");
}

// Null-safety follow-up 5: an unreachable server throws MySQLException (naming the host,
// port and OS reason) like every other failure here; the result is NonNull<MySQLDB>.
// P2-8: normalize and validate ssl_mode, returning whether TLS is wanted. Only DISABLED
// (plaintext) and REQUIRED (encrypt-only TLS) are supported; the verifying modes and
// PREFERRED are rejected rather than silently downgraded. Called at the top of connect()
// so a bad mode fails before any socket work, and again in _authenticate() to get the flag.
static bool _ssl_wants_tls(const ::std::string& ssl_mode) {
    ::std::string mode = ssl_mode.empty() ? ::std::string("DISABLED") : ssl_mode;
    for (auto& c : mode) if (c >= 'a' && c <= 'z') c = (char)(c - 32);   // uppercase, no <cctype>
    if (mode == "DISABLED") return false;
    if (mode == "REQUIRED") return true;
    if (mode == "VERIFY_CA" || mode == "VERIFY_IDENTITY")
        throw MySQLException("MySQL: ssl_mode=" + mode + " (certificate verification) is not supported in this build; use REQUIRED for encrypt-only TLS, or DISABLED for plaintext");
    if (mode == "PREFERRED")
        throw MySQLException("MySQL: ssl_mode=PREFERRED (try TLS then fall back to plaintext) is not supported; choose REQUIRED (TLS) or DISABLED (plaintext) explicitly");
    throw MySQLException("MySQL: unknown ssl_mode '" + ssl_mode + "' (use DISABLED or REQUIRED)");
}

::Yeet::Core::NonNull<MySQLDB> MySQLDB::connect( const ::std::string& host, int64_t port, const ::std::string& database, const ::std::string& user, const ::std::string& password, const ::std::string& ssl_mode, bool allow_public_key_retrieval) {
_ssl_wants_tls(ssl_mode);   // fail fast on an invalid ssl_mode, before any socket work
// P2-8: a host that is an absolute path is a unix-domain socket (local MySQL/MariaDB),
// not a TCP endpoint — connect over AF_UNIX rather than resolving it as a hostname.
if (!host.empty() && host[0] == '/') {
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) throw MySQLException(::std::string("MySQL.connect: socket(AF_UNIX) failed: ") + ::std::strerror(errno));
    _set_io_timeout(fd, YEET_MYSQL_IO_TIMEOUT_MS);
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (host.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        throw MySQLException("MySQL.connect: socket path too long (" + ::std::to_string(host.size())
                             + " >= " + ::std::to_string(sizeof(addr.sun_path)) + "): " + host);
    }
    ::std::memcpy(addr.sun_path, host.c_str(), host.size() + 1);
    if (::connect(fd, (struct sockaddr*)&addr, (socklen_t)sizeof(addr)) < 0) {
        int e = errno; ::close(fd);
        throw MySQLException("MySQL.connect: " + host + ": " + ::std::strerror(e));
    }
    auto db = ::std::make_shared<MySQLDB>();
    db->_fd = fd;
    db->_authenticate(host, database, user, password, ssl_mode, allow_public_key_retrieval);
    return db;
}
struct addrinfo hints{}, *res=nullptr;
hints.ai_family=AF_UNSPEC; hints.ai_socktype=SOCK_STREAM;
const ::std::string where = host + ":" + ::std::to_string(port);
if (port < 1 || port > 65535) throw MySQLException("MySQL.connect: port " + ::std::to_string(port) + " is not a TCP port (1-65535)");
int gai = getaddrinfo(host.c_str(), ::std::to_string(port).c_str(), &hints, &res);
if (gai!=0 || res==nullptr) throw MySQLException("MySQL.connect: cannot resolve " + where + ": " + ::std::string(gai_strerror(gai)));
// try every address the name resolves to, in order. Only the
// first was tried, so "localhost" resolving to ::1 first, with the server listening on
// 127.0.0.1 alone (MySQL's default bind), was "Connection refused".
int fd = -1; ::std::string why;
for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
    // SOCK_CLOEXEC: the connection must not be inherited by a program this one execs (P2-8).
    fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
    if (fd < 0) { why = ::std::string("socket() failed: ") + ::std::strerror(errno); continue; }
    // Bound the connect itself (Linux applies SO_SNDTIMEO to connect: it fails with
    // EINPROGRESS when the timer runs out) and every read and write after it (P2-8).
    _set_io_timeout(fd, YEET_MYSQL_IO_TIMEOUT_MS);
    if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
    int e = errno; ::close(fd); fd = -1;
    why = (e == EINPROGRESS || e == EAGAIN || e == EWOULDBLOCK) ? ::std::string("timed out connecting") : ::std::string(::std::strerror(e));
}
freeaddrinfo(res);
if (fd < 0) throw MySQLException("MySQL.connect: " + where + ": " + why);
int one=1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
auto db = ::std::make_shared<MySQLDB>();
db->_fd = fd;
db->_authenticate(host, database, user, password, ssl_mode, allow_public_key_retrieval);
return db;
}

::Yeet::Core::NonNull<MySQLDB> MySQLDB::connectFromConfig(const ::Yeet::Foundation::Data::DataTreePtr& cfg) {
auto _s = [&](const ::std::string& k, const ::std::string& def) -> ::std::string {
    auto node = cfg->at(k); return (node && node->_type==::Yeet::Foundation::Data::DataTree::NodeType::Leaf) ? node->_leaf_value : def;
};
::std::string host = _s("host", "localhost");
::std::string port_s = _s("port", "3306");
// Q-5: a port that is not a number used to be replaced by 3306 without a word.
int64_t port = 3306;
{
    size_t used = 0; bool ok = true;
    try { port = ::std::stoll(port_s, &used); } catch (...) { ok = false; }
    if (!ok || used != port_s.size())
        throw MySQLException("MySQL.connectFromConfig: port '" + port_s + "' is not a number");
}
::std::string database = _s("database", "");
::std::string user = _s("user", "");
::std::string password = _s("password", "");
::std::string ssl_mode = _s("ssl_mode", "DISABLED");
// Q-7: "allow_public_key_retrieval": true | false (default false). Anything else raises.
::std::string apk = _s("allow_public_key_retrieval", "false");
if (apk != "true" && apk != "false")
    throw MySQLException("MySQL.connectFromConfig: allow_public_key_retrieval must be true or false, not '" + apk + "'");
return connect(host, port, database, user, password, ssl_mode, apk == "true");
}

void MySQLDB::_authenticate(const ::std::string& host, const ::std::string& database, const ::std::string& user, const ::std::string& password, const ::std::string& ssl_mode, bool allow_public_key_retrieval) {
// P2-8: resolve the TLS policy (validated again here; connect() already failed fast on
// a bad mode). want_tls drives the SSLRequest + upgrade below.
bool want_tls = _ssl_wants_tls(ssl_mode);

auto pkt = _read_packet();
_check_err(pkt);
if (pkt.empty() || pkt[0] != 10)
    throw MySQLException("Unsupported handshake protocol version");
// Parse HandshakeV10
size_t pos = 1; // skip protocol version byte
_read_cstring(pkt, pos); // server version
pos += 4; // connection id
::std::vector<uint8_t> challenge;
_need(pkt, pos, 8);
challenge.insert(challenge.end(), pkt.begin()+pos, pkt.begin()+pos+8); pos+=8;
pos++; // filler
uint32_t caps_lo = _read_u16(pkt, pos);
pos++; // charset
pos+=2; // status flags
uint32_t caps_hi = _read_u16(pkt, pos);
_caps = caps_lo | (caps_hi << 16);
_need(pkt, pos, 1);
uint8_t auth_data_len = pkt[pos++];
pos += 10; // reserved
// Part 2 of challenge: max(13, auth_data_len-8) bytes, last is a NUL we drop
size_t part2_len = ::std::max(13, (int)auth_data_len - 8);
_need(pkt, pos, part2_len > 0 ? part2_len - 1 : 0);
challenge.insert(challenge.end(), pkt.begin()+pos, pkt.begin()+pos+part2_len-1);
pos += part2_len;
::std::string auth_plugin = (pos < pkt.size()) ? _read_cstring(pkt, pos) : "mysql_native_password";

// Build HandshakeResponse41
uint32_t client_caps = CAP_LONG_PASSWORD | CAP_LONG_FLAG | CAP_PROTOCOL_41 |
                       CAP_TRANSACTIONS | CAP_SECURE_CONNECTION |
                       CAP_MULTI_RESULTS | CAP_PS_MULTI_RESULTS | CAP_PLUGIN_AUTH;
if (!database.empty()) client_caps |= CAP_CONNECT_WITH_DB;

// P2-8: if TLS was requested, negotiate it before the HandshakeResponse (which carries
// the username and auth response). The SSLRequest is the first 32 bytes of the response
// — capabilities (now with CLIENT_SSL), max packet, charset, 23 reserved — and no
// username; it is sent in the clear, then the socket is upgraded and everything after
// travels encrypted.
if (want_tls) {
    if (!(_caps & CAP_SSL))
        throw MySQLException("MySQL: ssl_mode=REQUIRED but the server does not offer TLS (it did not advertise CLIENT_SSL)");
    client_caps |= CAP_SSL;
    ::std::vector<uint8_t> sslreq;
    sslreq.push_back(client_caps&0xFF); sslreq.push_back((client_caps>>8)&0xFF);
    sslreq.push_back((client_caps>>16)&0xFF); sslreq.push_back((client_caps>>24)&0xFF);
    sslreq.push_back(0xFF); sslreq.push_back(0xFF); sslreq.push_back(0xFF); sslreq.push_back(0x00);
    sslreq.push_back(45);                 // charset utf8mb4
    sslreq.insert(sslreq.end(), 23, 0);   // reserved
    _send_packet(sslreq);                 // seq 1, still plaintext
    // Upgrade the fd in place; encrypt-only means verify=false. No SNI for a unix socket.
    bool is_unix = (!host.empty() && host[0] == '/');
    _tls = ::Yeet::Foundation::TLS::TLSStream::upgradeFd((int64_t)_fd, is_unix ? ::std::string() : host, false);
    _fd = -1;   // the TLSStream now owns the fd; all later I/O goes through _tls
}

auto auth_resp = _auth_for_plugin(auth_plugin, password, challenge);
// Track the nonce in play for a possible caching_sha2 full-auth (P2-8): it is the
// handshake challenge, or the new one from an AuthSwitchRequest below.
::std::vector<uint8_t> cur_challenge = challenge;
::std::vector<uint8_t> resp;
// caps (4 bytes LE)
resp.push_back(client_caps&0xFF); resp.push_back((client_caps>>8)&0xFF);
resp.push_back((client_caps>>16)&0xFF); resp.push_back((client_caps>>24)&0xFF);
// max packet size
resp.push_back(0xFF);resp.push_back(0xFF);resp.push_back(0xFF);resp.push_back(0x00);
resp.push_back(45); // charset utf8mb4
resp.insert(resp.end(), 23, 0); // reserved
// username + null terminator
resp.insert(resp.end(), user.begin(), user.end()); resp.push_back(0);
// auth response: 1-byte length + data (CLIENT_SECURE_CONNECTION form)
resp.push_back((uint8_t)auth_resp.size());
resp.insert(resp.end(), auth_resp.begin(), auth_resp.end());
// database name + null — only when CONNECT_WITH_DB was requested
if (client_caps & CAP_CONNECT_WITH_DB) {
    resp.insert(resp.end(), database.begin(), database.end()); resp.push_back(0);
}
// auth plugin name + null (CLIENT_PLUGIN_AUTH is always requested)
resp.insert(resp.end(), auth_plugin.begin(), auth_plugin.end()); resp.push_back(0);
_send_packet(resp);

auto p = _read_packet();
_check_err(p);

// AuthSwitchRequest: 0xFE + plugin name (NUL) + new challenge
if (!p.empty() && p[0] == 0xFE) {
    if (p.size() < 2)
        throw MySQLException("Server requested legacy (pre-4.1) authentication — unsupported");
    size_t sp = 1;
    ::std::string plugin = _read_cstring(p, sp);
    ::std::vector<uint8_t> chal(p.begin()+sp, p.end());
    while (!chal.empty() && chal.back() == 0) chal.pop_back();
    cur_challenge = chal;      // full-auth below XORs the password with this nonce
    auto ar = _auth_for_plugin(plugin, password, chal);
    _send_packet(ar);          // sequence continues from the server's packet
    p = _read_packet();
    _check_err(p);
}

// caching_sha2_password AuthMoreData: 0x01 + status byte
if (!p.empty() && p[0] == 0x01) {
    if (p.size() >= 2 && p[1] == 0x03) {
        // fast-auth success (the server had the credential cached); final OK follows
        p = _read_packet();
        _check_err(p);
    } else if (p.size() >= 2 && p[1] == 0x04) {
        // P2-8: full authentication required (cache miss). Over TLS the channel is
        // already encrypted, so MySQL's protocol sends the password as cleartext
        // (NUL-terminated) through the tunnel. Without TLS, the documented fallback is to
        // encrypt the password with the server's RSA public key: ask for the key (0x02),
        // then send the OAEP-encrypted, nonce-scrambled password.
        if (_tls) {
            ::std::vector<uint8_t> clear(password.begin(), password.end());
            clear.push_back(0x00);
            _send_packet(clear);
            p = _read_packet();
            _check_err(p);
        } else {
        // Review, Q-7: on a connection that is not encrypted,
        // the key the password would be encrypted with comes from whoever is answering —
        // someone between this program and the server can send their own and read the
        // password. So this step is refused unless the caller asked for it. (Oracle's
        // client does the same: --get-server-public-key.) A unix-domain socket is local to
        // the machine; there is no path to sit in, so it is allowed.
        const bool is_unix_socket = (!host.empty() && host[0] == '/');
        if (!allow_public_key_retrieval && !is_unix_socket)
            throw MySQLException("MySQL: the server asks for the full password, and this connection is not encrypted. "
                                 "Sending it would mean encrypting it with a key received over the same unprotected connection, "
                                 "which anyone on the network path could replace. Connect with sslMode \"REQUIRED\", "
                                 "or pass allowPublicKeyRetrieval: true to accept that risk.");
        _send_packet(::std::vector<uint8_t>{ 0x02 });   // request the server's public key
        auto keypkt = _read_packet();
        _check_err(keypkt);
        if (keypkt.empty() || keypkt[0] != 0x01)
            throw MySQLException("caching_sha2_password: expected the server's public key, got an unexpected packet");
        ::std::string pem(keypkt.begin() + 1, keypkt.end());
        auto obf = auth_detail::scramble_password(password, cur_challenge);
        // RSA-OAEP of the scrambled password — delegated to Crypto (it owns OpenSSL).
        auto enc_b = ::Yeet::Foundation::Crypto::Crypto::rsaEncryptOAEP(::Yeet::Core::Bytes(obf), pem);
        ::std::string enc_s = enc_b.toString();
        _send_packet(::std::vector<uint8_t>(enc_s.begin(), enc_s.end()));
        p = _read_packet();
        _check_err(p);
        }   // end non-TLS RSA path
    } else {
        throw MySQLException("caching_sha2_password: unexpected authentication status from the server");
    }
}

if (p.empty() || p[0] != 0x00)
    throw MySQLException("Authentication failed");
_parse_ok(p);
}

MySQLDB::_ColMeta MySQLDB::_parse_col_def(const ::std::vector<uint8_t>& p) {
// ColumnDefinition41:
//   catalog, schema, table, org_table, name, org_name  (lenenc strings)
//   lenenc length-of-fixed-fields (0x0C), charset(2), column_length(4),
//   type(1), flags(2), decimals(1), filler(2)
_ColMeta m;
size_t cp = 0;
_read_lenenc_str(p, cp); // catalog
_read_lenenc_str(p, cp); // schema
_read_lenenc_str(p, cp); // table
_read_lenenc_str(p, cp); // org_table
m.name = _read_lenenc_str(p, cp);
_read_lenenc_str(p, cp); // org_name
_read_lenenc(p, cp);     // length of fixed fields (0x0C)
cp += 2;                 // charset
cp += 4;                 // column length
_need(p, cp, 1); m.type = p[cp++];
_need(p, cp, 2); m.flags = (uint16_t)(p[cp] | (uint16_t)p[cp+1] << 8);
return m;
}

::std::string MySQLDB::_fmt_double(double v) {
char buf[64];
auto r = ::std::to_chars(buf, buf + sizeof(buf), v);
if (r.ec != ::std::errc()) return "0";
return ::std::string(buf, r.ptr);
}

::std::shared_ptr<MySQLRow> MySQLDB::_parse_text_row(const ::std::vector<uint8_t>& p, const ::std::vector<_ColMeta>& cols) {
auto row = ::std::make_shared<MySQLRow>();
size_t rpos = 0;
for (auto& col : cols) {
    _need(p, rpos, 1);
    if (p[rpos] == 0xFB) { rpos++; /* NULL — leave absent from _cols */ }
    else { row->_cols[col.name] = _read_lenenc_str(p, rpos); }
    row->_names.push_back(col.name);
}
return row;
}

::std::shared_ptr<MySQLRow> MySQLDB::_parse_binary_row(const ::std::vector<uint8_t>& p, const ::std::vector<_ColMeta>& cols) {
// Binary row: 0x00 header, NULL bitmap ((ncols+7+2)/8 bytes, offset 2),
// then values for non-NULL columns in order.
auto row = ::std::make_shared<MySQLRow>();
size_t ncols = cols.size();
size_t bm_len = (ncols + 7 + 2) / 8;
size_t pos = 1 + bm_len;
_need(p, 0, pos);   // 0x00 header + full NULL bitmap must be present
const uint8_t* bm = p.data() + 1;

for (size_t i = 0; i < ncols; i++) {
    const _ColMeta& c = cols[i];
    row->_names.push_back(c.name);
    size_t bit = i + 2;
    if (bm[bit / 8] & (1u << (bit % 8))) continue; // NULL — absent
    bool uns = (c.flags & FLAG_UNSIGNED) != 0;

    switch (c.type) {
    case T_TINY: {
        _need(p, pos, 1);
        uint8_t v = p[pos++];
        row->_cols[c.name] = uns ? ::std::to_string((uint64_t)v)
                                 : ::std::to_string((int64_t)(int8_t)v);
        break;
    }
    case T_SHORT:
    case T_YEAR: {
        uint16_t v = _read_u16(p, pos);
        row->_cols[c.name] = (uns || c.type == T_YEAR)
            ? ::std::to_string((uint64_t)v)
            : ::std::to_string((int64_t)(int16_t)v);
        break;
    }
    case T_LONG:
    case T_INT24: {
        uint32_t v = _read_u32(p, pos);
        row->_cols[c.name] = uns ? ::std::to_string((uint64_t)v)
                                 : ::std::to_string((int64_t)(int32_t)v);
        break;
    }
    case T_LONGLONG: {
        _need(p, pos, 8);
        uint64_t v = 0;
        for (int b = 0; b < 8; b++) v |= (uint64_t)p[pos + b] << (8 * b);
        pos += 8;
        row->_cols[c.name] = uns ? ::std::to_string(v)
                                 : ::std::to_string((int64_t)v);
        break;
    }
    case T_FLOAT: {
        uint32_t bits = _read_u32(p, pos);
        float f; ::std::memcpy(&f, &bits, 4);
        char buf[48];
        auto r = ::std::to_chars(buf, buf + sizeof(buf), f);
        row->_cols[c.name] = (r.ec == ::std::errc())
            ? ::std::string(buf, r.ptr) : _fmt_double((double)f);
        break;
    }
    case T_DOUBLE: {
        _need(p, pos, 8);
        uint64_t bits = 0;
        for (int b = 0; b < 8; b++) bits |= (uint64_t)p[pos + b] << (8 * b);
        pos += 8;
        double d; ::std::memcpy(&d, &bits, 8);
        row->_cols[c.name] = _fmt_double(d);
        break;
    }
    case T_DATE:
    case T_DATETIME:
    case T_TIMESTAMP: {
        _need(p, pos, 1);
        uint8_t len = p[pos++];
        _need(p, pos, len);   // the whole datetime body must be present
        const size_t body_end = pos + len;   // Q-6: the value is `len` bytes, whatever part of it is understood
        uint16_t yr = 0; uint8_t mo = 0, dy = 0, hh = 0, mi = 0, ss = 0;
        uint32_t us = 0;
        if (len >= 4) { size_t q = pos; yr = _read_u16(p, q); mo = p[q++]; dy = p[q++]; pos = q; }
        if (len >= 7) { hh = p[pos++]; mi = p[pos++]; ss = p[pos++]; }
        if (len >= 11) { us = _read_u32(p, pos); }
        char buf[40];
        if (c.type == T_DATE) {
            ::std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u", yr, mo, dy);
        } else if (us > 0) {
            ::std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u.%06u",
                            yr, mo, dy, hh, mi, ss, us);
        } else {
            ::std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
                            yr, mo, dy, hh, mi, ss);
        }
        row->_cols[c.name] = buf;
        pos = body_end;
        break;
    }
    case T_TIME: {
        _need(p, pos, 1);
        uint8_t len = p[pos++];
        _need(p, pos, len);   // the whole time body must be present
        const size_t body_end = pos + len;
        bool neg = false; uint32_t days = 0;
        uint8_t hh = 0, mi = 0, ss = 0; uint32_t us = 0;
        if (len >= 8) {
            neg = p[pos++] != 0;
            days = _read_u32(p, pos);
            hh = p[pos++]; mi = p[pos++]; ss = p[pos++];
        }
        if (len >= 12) { us = _read_u32(p, pos); }
        uint64_t hours = (uint64_t)days * 24 + hh;
        char buf[40];
        if (us > 0)
            ::std::snprintf(buf, sizeof(buf), "%s%02llu:%02u:%02u.%06u",
                            neg ? "-" : "", (unsigned long long)hours, mi, ss, us);
        else
            ::std::snprintf(buf, sizeof(buf), "%s%02llu:%02u:%02u",
                            neg ? "-" : "", (unsigned long long)hours, mi, ss);
        row->_cols[c.name] = buf;
        pos = body_end;
        break;
    }
    case T_NULL:
        break; // covered by bitmap, defensive
    default:
        // DECIMAL/NEWDECIMAL, VARCHAR/VAR_STRING/STRING, BLOB/TEXT family,
        // BIT, ENUM, SET, JSON, GEOMETRY — all lenenc strings on the wire.
        row->_cols[c.name] = _read_lenenc_str(p, pos);
        break;
    }
}
return row;
}

void MySQLDB::exec(const ::std::string& sql) {
if (_fd < 0 && !_tls) throw MySQLException("Connection is closed");
_in_step = false;
try {
    _seq = 0;
    ::std::vector<uint8_t> cmd; cmd.push_back(0x03);
    cmd.insert(cmd.end(), sql.begin(), sql.end());
    _send_packet(cmd);
    _read_results(false, nullptr);   // any rows are read and dropped
} catch (...) {
    if (!_in_step) _abandon();       // Q-1
    throw;
}
}

::std::vector<::std::shared_ptr<MySQLRow>> MySQLDB::_run_query(const ::std::string& sql, const ::std::vector<::std::string>& params) {
if (_fd < 0 && !_tls) throw MySQLException("Connection is closed");
bool prepared = false;
uint32_t stmt_id = 0;
::std::vector<::std::shared_ptr<MySQLRow>> rows;
_in_step = false;
try {

if (params.empty()) {
    _seq = 0;
    ::std::vector<uint8_t> cmd; cmd.push_back(0x03); // COM_QUERY
    cmd.insert(cmd.end(), sql.begin(), sql.end());
    _send_packet(cmd);
} else {
    // COM_STMT_PREPARE
    _seq = 0;
    ::std::vector<uint8_t> prep; prep.push_back(0x16);
    prep.insert(prep.end(), sql.begin(), sql.end());
    _send_packet(prep);
    auto prep_pkt = _read_packet(); _check_err(prep_pkt);
    // A well-formed StatementPrepareOK is: 0x00 status + stmt_id(4) + num_columns(2)
    // + num_params(2) + reserved(1) + warning_count(2) = 12 bytes. _check_err only
    // catches the 0xFF error packet, so without this guard a hostile or MITM server
    // could send a short non-error packet and drive the fixed-offset reads below past
    // the end of the vector (heap over-read).
    if (prep_pkt.size() < 12 || prep_pkt[0] != 0x00)
        throw MySQLException("malformed COM_STMT_PREPARE response from server");
    // StatementPrepareOK: 0x00 + stmt_id(4) + num_columns(2) + num_params(2)
    stmt_id = prep_pkt[1]|(uint32_t)prep_pkt[2]<<8|(uint32_t)prep_pkt[3]<<16|(uint32_t)prep_pkt[4]<<24;
    prepared = true;   // from here the server holds a statement that must be released
    uint16_t num_cols   = prep_pkt[5]|(uint16_t)prep_pkt[6]<<8;
    uint16_t num_params = prep_pkt[7]|(uint16_t)prep_pkt[8]<<8;
    // Drain param + column definition packets (each block EOF-terminated)
    // BEFORE any validation throw, or stale packets desync the connection.
    for (int i=0;i<num_params;i++) { auto dp=_read_packet(); _check_err(dp); }
    if (num_params>0) _drain_eof();
    for (int i=0;i<num_cols;i++)  { auto dc=_read_packet(); _check_err(dc); }
    if (num_cols>0) _drain_eof();
    if ((size_t)num_params != params.size()) {
        _in_step = true;   // the whole prepare answer was read; the catch below releases the statement
        throw MySQLException("Parameter count mismatch: statement expects "
            + ::std::to_string(num_params) + ", got " + ::std::to_string(params.size()));
    }
    // COM_STMT_EXECUTE
    _seq = 0;
    ::std::vector<uint8_t> exec_pkt;
    exec_pkt.push_back(0x17);
    exec_pkt.push_back(stmt_id&0xFF); exec_pkt.push_back((stmt_id>>8)&0xFF);
    exec_pkt.push_back((stmt_id>>16)&0xFF); exec_pkt.push_back((stmt_id>>24)&0xFF);
    exec_pkt.push_back(0x00); // flags: CURSOR_TYPE_NO_CURSOR
    exec_pkt.push_back(1);exec_pkt.push_back(0);exec_pkt.push_back(0);exec_pkt.push_back(0); // iteration count
    // NULL bitmap (all zeros — every param is bound)
    size_t null_bm_len = (params.size()+7)/8;
    exec_pkt.insert(exec_pkt.end(), null_bm_len, 0);
    exec_pkt.push_back(1); // new-params-bound flag
    // types: MYSQL_TYPE_VAR_STRING (0xFD), signed
    for (size_t i=0;i<params.size();i++) { exec_pkt.push_back(0xFD); exec_pkt.push_back(0x00); }
    for (auto& prm : params) {
        _put_lenenc(exec_pkt, prm.size());
        exec_pkt.insert(exec_pkt.end(), prm.begin(), prm.end());
    }
    _send_packet(exec_pkt);
}

_read_results(prepared, &rows);

} catch (...) {
    // Q-1: a failure the server did not report leaves the stream in an unknown state.
    // Q-3: a statement the server prepared is released when its execution fails. It used
    // to be left behind — one per failed parameterized statement, for the life of the
    // connection, counted against the server-wide max_prepared_stmt_count.
    if (!_in_step) _abandon();
    else if (prepared) { try { _close_stmt(stmt_id); } catch (...) { _abandon(); } }
    throw;
}

if (prepared) _close_stmt(stmt_id);
return rows;
}

}  // namespace Yeet::Database::MySQL
