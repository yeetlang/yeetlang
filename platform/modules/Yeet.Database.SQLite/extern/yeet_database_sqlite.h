// yeet_database_sqlite.h — Yeet Standard Library: Yeet.Database.SQLite
// Yeet usage: import Yeet.Database.SQLite: <names>;
// Part of the Yeet stdlib: module Yeet.Database.SQLite. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_core.h"

// System headers — included at global scope, never inside a namespace.
#include <sqlite3.h>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h is
// itself converted to marks and #undefs YEET_API at its end, so defining ours earlier
// would let that #undef remove it. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`), and the compiler/runtime
// enforce that claim where the value is produced. There is no YEET_NULLABLE here any
// more: bare IS the nullable signal.
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Database::SQLite {

// ---- Module: SQLite ----

class SQLiteException : public ::Yeet::Core::Exception {
public:
SQLiteException(const ::std::string& msg) : ::Yeet::Core::Exception(msg) {}
};

/// @lane record
class DBRow {
public:
::std::unordered_map<::std::string, ::std::string> _cols;
::std::vector<::std::string> _names;

    /// The text value of the named column, or nil if the column is NULL or absent. (On a connection with setNullAsEmptyText: on, a NULL column reads as "".)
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
class DB : public ::Yeet::Core::rt::Homed {
public:
sqlite3* _db = nullptr;
bool _nullAsEmptyText = false;
/// Choose how a NULL column reads through text: on rows this connection returns from now on: false (the default) gives nil, true gives "" — the behaviour before 2026-12, kept for programs written against it. int:, float: and bool: answer nil for NULL either way.
YEET_API_AS("setNullAsEmptyText:") void setNullAsEmptyText(bool on) { _nullAsEmptyText = on; }

~DB() { if (_db) { sqlite3_close(_db); _db = nullptr; } }

    /// Open the SQLite database at the given path, creating it if it does not exist. Throws SQLiteException if it cannot be opened.
    YEET_API_AS("open:") static ::Yeet::Core::NonNull<DB> open(const ::std::string& path);

    // Throws SQLiteException("DB: the database is closed") once close() has run
    // (C1); every operation below checks it first, so a use after [db close] is
    // a catchable Yeet exception, never a native crash.
    void _require_open() const;

    /// Execute a statement that returns no rows (DDL or INSERT/UPDATE/DELETE).
    YEET_API_AS("exec:") void exec(const ::std::string& sql);

    /// Execute a non-query statement with positional ? parameters bound from the array; throws SQLiteException unless the array holds exactly one value per parameter.
    YEET_API_AS("exec:params:") void exec_params(const ::std::string& sql, const ::std::vector<::std::string>& params);

    /// Execute a non-query statement, binding each positional ? parameter by its value type (Int→INTEGER, Float→REAL, Bool→INTEGER, nil→NULL, String→TEXT) instead of as text.
    YEET_API_AS("exec:valueParams:") void exec_value_params(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params);

    ::std::vector<::std::shared_ptr<DBRow>> _run_query(const ::std::string& sql, const ::std::vector<::std::string>& params);
    ::std::vector<::std::shared_ptr<DBRow>> _run_query_v(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params);

/// Run a query and return all matching rows.
YEET_API_AS("query:") ::std::vector<::std::shared_ptr<DBRow>> query(const ::std::string& sql) {
return _run_query(sql, {});
}

/// Run a query with positional ? parameters and return all matching rows; throws SQLiteException unless the array holds exactly one value per parameter.
YEET_API_AS("query:params:") ::std::vector<::std::shared_ptr<DBRow>> query_params(const ::std::string& sql, const ::std::vector<::std::string>& params) {
return _run_query(sql, params);
}

/// Run a query with positional ? parameters bound by value type, and return all matching rows.
YEET_API_AS("query:valueParams:") ::std::vector<::std::shared_ptr<DBRow>> query_value_params(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params) {
return _run_query_v(sql, params);
}

    /// Run a query and return its first row, or nil if there are none.
    YEET_API_AS("queryOne:") ::std::shared_ptr<DBRow> queryOne(const ::std::string& sql);

    /// Run a query with positional ? parameters and return its first row, or nil.
    YEET_API_AS("queryOne:params:") ::std::shared_ptr<DBRow> queryOne_params(const ::std::string& sql, const ::std::vector<::std::string>& params);

    /// Run a query with positional ? parameters bound by value type, and return its first row, or nil.
    YEET_API_AS("queryOne:valueParams:") ::std::shared_ptr<DBRow> queryOne_value_params(const ::std::string& sql, const ::std::vector<::Yeet::Core::Value>& params);

    /// The rowid of the most recent successful INSERT on this connection.
    YEET_API_AS("lastInsertId") int64_t lastInsertId() const;

// Idempotent: a second close is harmless. Afterwards every other operation throws.
/// Close the database. Idempotent; afterwards every other operation throws.
YEET_API_AS("close") void close() { if (_db) { sqlite3_close(_db); _db = nullptr; } }
};


}  // namespace Yeet::Database::SQLite

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
