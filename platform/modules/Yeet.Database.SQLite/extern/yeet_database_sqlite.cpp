// yeet_database_sqlite.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_database_sqlite.h"
#include <climits>

namespace Yeet::Database::SQLite {

::std::optional<::std::string> DBRow::text(const ::std::string& col) const {
auto it = _cols.find(col);
if (it != _cols.end()) return it->second;
return ::std::nullopt;
}

::std::optional<int64_t> DBRow::get_int(const ::std::string& col) const {
auto it = _cols.find(col);
if (it == _cols.end()) return ::std::nullopt;
// the whole value must be the number. stoll stops at the first
// character it cannot use, so "12abc" read as 12 and "1.9" as 1.
try { size_t used = 0; int64_t v = ::std::stoll(it->second, &used); if (used != it->second.size()) return ::std::nullopt; return v; }
catch (...) { return ::std::nullopt; }
}

::std::optional<double> DBRow::get_float(const ::std::string& col) const {
auto it = _cols.find(col);
if (it == _cols.end()) return ::std::nullopt;
try { size_t used = 0; double v = ::std::stod(it->second, &used); if (used != it->second.size()) return ::std::nullopt; return v; }   // L-3
catch (...) { return ::std::nullopt; }
}

::std::optional<bool> DBRow::get_bool(const ::std::string& col) const {
auto it = _cols.find(col);
if (it == _cols.end()) return ::std::nullopt;
const ::std::string& v = it->second;
if (v == "true" || v == "1") return true;
if (v == "false" || v == "0") return false;
return ::std::nullopt;
}

// Declared NonNull<DB> (null-safety, Option A): this function never returns null — it
// throws on every failure — and the return type now says so in a form the compiler
// checks (the NonNull ctor refuses a null; `return nullptr;` does not compile).
::Yeet::Core::NonNull<DB> DB::open(const ::std::string& path) {
// L-4: a NUL in the path would end the name SQLite sees ("data.db\0x" opens data.db).
if (path.find('\0') != ::std::string::npos) throw SQLiteException("DB open failed: the path contains a NUL character");
auto d = ::std::make_shared<DB>();
if (sqlite3_open(path.c_str(), &d->_db) != SQLITE_OK) {
    // sqlite3_open hands back a handle even on failure (for the message);
    // the destructor closes it. A null handle means allocation failed.
    ::std::string msg = d->_db ? sqlite3_errmsg(d->_db) : "out of memory";
    throw SQLiteException("DB open failed: " + msg);
}
// ADV-§4 High: without a busy timeout, a second connection holding a write lock
// makes every query here fail (SQLITE_BUSY) instantly. Wait up to 5s for the lock
// instead, so ordinary concurrent access doesn't spuriously error.
sqlite3_busy_timeout(d->_db, 5000);
return d;
}

// Every operation on a closed database throws a catchable SQLiteException
// (C1). Before this guard, exec() ran sqlite3_exec(nullptr, …), which fails
// without an error string, and `::std::string msg = err;` on that nullptr threw
// std::logic_error — a native exception no Yeet `catch` sees, so a use after
// [db close] aborted the program. The other operations ran on the null handle
// too: sqlite3_prepare_v2 failed with sqlite3_errmsg(nullptr) ("out of memory"),
// a misleading message, and lastInsertId() returned 0.
void DB::_require_open() const {
if (!_db) throw SQLiteException("DB: the database is closed");
}

void DB::exec(const ::std::string& sql) {
_require_open();
// L-4: sqlite3_exec takes a C string; a NUL would cut the script short without a word.
if (sql.find('\0') != ::std::string::npos) throw SQLiteException("the SQL text contains a NUL character");
char* err = nullptr;
if (sqlite3_exec(_db, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
    // err is null when SQLite could not allocate the message (or on a few
    // failure paths that set no message): fall back to the handle's errmsg.
    ::std::string msg = err ? err : sqlite3_errmsg(_db);
    if (err) sqlite3_free(err);
    throw SQLiteException(msg);
}
}

// #12a: bind one positional parameter by its Yeet value type, so a number stores and
// compares as a number and nil stores as SQL NULL — the text path (exec:params:) made
// every bound value a string, so `WHERE id = ?` with an Int never matched an INTEGER
// column and ORDER BY sorted lexically. Int/Float/Bool/String/nil are supported; any
// other value type (an object, say) is not a SQL scalar and raises.
static void _bind_value(sqlite3_stmt* stmt, int idx, const ::Yeet::Core::Value& v, sqlite3* db) {
    int rc;
    if      (v.isNull())   rc = sqlite3_bind_null  (stmt, idx);
    else if (v.isInt())    rc = sqlite3_bind_int64 (stmt, idx, v.asInt());
    else if (v.isBool())   rc = sqlite3_bind_int64 (stmt, idx, v.asBool() ? 1 : 0);
    else if (v.isFloat())  rc = sqlite3_bind_double (stmt, idx, v.asFloat());
    else if (v.isString()) { ::std::string s = v.asString();
                             rc = sqlite3_bind_text(stmt, idx, s.data(), (int)s.size(), SQLITE_TRANSIENT); }
    else { sqlite3_finalize(stmt);
           throw SQLiteException("cannot bind this value as a SQL parameter (expected Int, Float, Bool, String, or nil)"); }
    if (rc != SQLITE_OK) { sqlite3_finalize(stmt);
        throw SQLiteException(::std::string("bind failed: ") + sqlite3_errmsg(db)); }
}

// One statement, prepared and checked: nothing after it in the string, and exactly as
// many ? as values given. : SQLite leaves an unbound parameter
// NULL, so `WHERE id = ?` with an empty params list matched nothing and an INSERT with
// one value short stored a NULL — both without a word. (One value too many already
// threw.) The four entry points below shared this code as four copies.
static sqlite3_stmt* _prepare_one(sqlite3* db, const ::std::string& sql, size_t given) {
    sqlite3_stmt* stmt = nullptr;
    const char* tail = nullptr;
    if (sql.size() > (size_t)INT_MAX) throw SQLiteException("the SQL text is too long");
    if (sqlite3_prepare_v2(db, sql.data(), (int)sql.size(), &stmt, &tail) != SQLITE_OK)
        throw SQLiteException(sqlite3_errmsg(db));
    if (!stmt) throw SQLiteException("the SQL text holds no statement");   // empty or comment-only
    // the tail is inside sql's buffer, which may hold NULs: walk it by length
    for (const char* q = tail; q && q < sql.data() + sql.size(); ++q) {
        if (*q==' '||*q=='\t'||*q=='\n'||*q=='\r'||*q==';') continue;
        sqlite3_finalize(stmt);
        throw SQLiteException("this call takes a single statement; use exec: for a multi-statement script");
    }
    int wanted = sqlite3_bind_parameter_count(stmt);
    if ((size_t)wanted != given) {
        sqlite3_finalize(stmt);
        throw SQLiteException("Parameter count mismatch: statement expects " + ::std::to_string(wanted)
                              + ", got " + ::std::to_string(given));
    }
    return stmt;
}
static void _bind_text(sqlite3* db, sqlite3_stmt* stmt, const ::std::vector<::std::string>& params) {
    for (int i = 0; i < (int)params.size(); i++) {
        // ADV-§4 Med: bind with the explicit byte length (not -1, which truncates a
        // parameter at the first NUL) and check the result.
        if (params[i].size() > (size_t)INT_MAX ||
            sqlite3_bind_text(stmt, i + 1, params[i].data(), (int)params[i].size(), SQLITE_TRANSIENT) != SQLITE_OK) {
            ::std::string msg = ::std::string("bind failed: ") + sqlite3_errmsg(db);
            sqlite3_finalize(stmt);
            throw SQLiteException(msg);
        }
    }
}
// Run a statement to its end, keeping its rows. Finalizes the statement.
static ::std::vector<::std::shared_ptr<DBRow>> _collect(sqlite3* db, sqlite3_stmt* stmt, bool keepRows, bool nullAsEmptyText) {
    ::std::vector<::std::shared_ptr<DBRow>> rows;
    // ADV-§4 High: capture the TERMINAL step code. A loop that only tests for
    // SQLITE_ROW makes SQLITE_BUSY / SQLITE_IOERR / SQLITE_CORRUPT / a constraint
    // failure look like a clean end with fewer rows. Throw on any non-DONE end.
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        if (!keepRows) continue;   // exec:params: runs the statement to its end and drops any rows
        auto row = ::std::make_shared<DBRow>();
        int ncols = sqlite3_column_count(stmt);
        for (int i = 0; i < ncols; i++) {
            const char* nm = sqlite3_column_name(stmt, i);
            ::std::string col = nm ? nm : "";
            row->_names.push_back(col);
            // L-1: a SQL NULL is absent from the row, so text:/int:/float:/bool: answer nil
            // for it, as their documentation says and as Yeet.Database.MySQL does. It used
            // to be stored as "", which no caller could tell from an empty string.
            // Owner's decision : nil is the default; setNullAsEmptyText: brings back
            // the earlier behaviour for one connection (NULL stored as "", so text: answers ""
            // and int:/float:/bool: answer nil), for programs written against it.
            if (sqlite3_column_type(stmt, i) == SQLITE_NULL) { if (nullAsEmptyText) row->_cols[col] = ::std::string(); continue; }
            // ADV-§4 Med: read with the byte length so a value holding a NUL is whole.
            const char* val = (const char*)sqlite3_column_text(stmt, i);
            int nb = sqlite3_column_bytes(stmt, i);
            row->_cols[col] = val ? ::std::string(val, (size_t)nb) : ::std::string();
        }
        rows.push_back(row);
    }
    ::std::string step_err = (rc != SQLITE_DONE) ? sqlite3_errmsg(db) : ::std::string();
    int frc = sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE)
        throw SQLiteException(step_err.empty() ? "query failed" : step_err);
    if (frc != SQLITE_OK)
        throw SQLiteException(sqlite3_errmsg(db));
    return rows;
}

void DB::exec_params(const ::std::string& sql, const ::std::vector<::std::string>& params) {
_require_open();
sqlite3_stmt* stmt = _prepare_one(_db, sql, params.size());
_bind_text(_db, stmt, params);
_collect(_db, stmt, false, _nullAsEmptyText);
}

::std::vector<::std::shared_ptr<DBRow>> DB::_run_query(const ::std::string& sql, const ::std::vector<::std::string>& params) {
_require_open();
sqlite3_stmt* stmt = _prepare_one(_db, sql, params.size());
_bind_text(_db, stmt, params);
return _collect(_db, stmt, true, _nullAsEmptyText);
}

// #12a: value-typed variants. Identical plumbing; only the bind differs (_bind_value).
void DB::exec_value_params(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params) {
_require_open();
sqlite3_stmt* stmt = _prepare_one(_db, sql, params.size());
for (int i = 0; i < (int)params.size(); i++) _bind_value(stmt, i + 1, params[i], _db);
_collect(_db, stmt, false, _nullAsEmptyText);
}

::std::vector<::std::shared_ptr<DBRow>> DB::_run_query_v(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params) {
_require_open();
sqlite3_stmt* stmt = _prepare_one(_db, sql, params.size());
for (int i = 0; i < (int)params.size(); i++) _bind_value(stmt, i + 1, params[i], _db);
return _collect(_db, stmt, true, _nullAsEmptyText);
}

::std::shared_ptr<DBRow> DB::queryOne(const ::std::string& sql) {
auto rows = _run_query(sql, {});
return rows.empty() ? nullptr : rows[0];
}

::std::shared_ptr<DBRow> DB::queryOne_params(const ::std::string& sql, const ::std::vector<::std::string>& params) {
auto rows = _run_query(sql, params);
return rows.empty() ? nullptr : rows[0];
}

::std::shared_ptr<DBRow> DB::queryOne_value_params(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params) {
auto rows = _run_query_v(sql, params);
return rows.empty() ? nullptr : rows[0];
}

int64_t DB::lastInsertId() const {
_require_open();
return (int64_t)sqlite3_last_insert_rowid(_db);
}

}  // namespace Yeet::Database::SQLite
