// test_sqlite.cpp — C++ unit tests for the SQLite module (yeet_database_sqlite.h/.cpp)
//
// DB wraps a sqlite3 handle (open/exec/exec_params/query/queryOne/lastInsertId/
// close); DBRow is a materialised result row (text/get_int/get_float/get_bool/
// columnNames). Every Yeet program using `import SQLite` drives these, so the
// error paths, NULL handling, and parameter binding pinned here are what callers
// actually rely on.
//
// All databases are in-memory (":memory:") so the suite is self-contained and
// leaves nothing on disk. This mirrors the Yeet-level SQLiteTests/DataRobustness
// suites from the C++ side, and additionally exercises error/edge paths the Yeet
// layer cannot safely reach (notably use-after-close — see the C1 note below).

#include <catch2/catch_all.hpp>
#include "yeet_database_sqlite.h"

#include <stdexcept>

using namespace ::Yeet::Core;
using namespace ::Yeet::Database::SQLite;

// helper: param vector
using Params = std::vector<std::string>;

// ── open / exec / lastInsertId ────────────────────────────────────────────────

TEST_CASE("DB — open in-memory, insert, and lastInsertId increments", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT)");
    db->exec("INSERT INTO t (name) VALUES ('a')");
    REQUIRE(db->lastInsertId() == 1);
    db->exec("INSERT INTO t (name) VALUES ('b')");
    REQUIRE(db->lastInsertId() == 2);
}

TEST_CASE("DB — query returns all matching rows with cell values", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, name TEXT)");
    db->exec("INSERT INTO t VALUES (1, 'alice'), (2, 'bob')");
    auto rows = db->query("SELECT id, name FROM t ORDER BY id");
    REQUIRE(rows.size() == 2);
    REQUIRE(rows[0]->text("name").value() == "alice");
    REQUIRE(rows[1]->text("name").value() == "bob");
}

TEST_CASE("DB — queryOne returns the first row, or nullptr when empty", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER)");
    db->exec("INSERT INTO t VALUES (7)");
    auto row = db->queryOne("SELECT id FROM t");
    REQUIRE(row != nullptr);
    REQUIRE(row->get_int("id").value() == 7);

    auto none = db->queryOne("SELECT id FROM t WHERE id = 999");
    REQUIRE(none == nullptr);
}

// ── parameter binding ─────────────────────────────────────────────────────────

TEST_CASE("DB — exec_params binds positional parameters", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, name TEXT)");
    db->exec_params("INSERT INTO t VALUES (?, ?)", Params{"1", "carol"});
    auto row = db->queryOne("SELECT name FROM t WHERE id = 1");
    REQUIRE(row != nullptr);
    REQUIRE(row->text("name").value() == "carol");
}

TEST_CASE("DB — query_params binds in a WHERE clause", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, name TEXT)");
    db->exec("INSERT INTO t VALUES (1, 'x'), (2, 'y')");
    auto rows = db->query_params("SELECT name FROM t WHERE id = ?", Params{"2"});
    REQUIRE(rows.size() == 1);
    REQUIRE(rows[0]->text("name").value() == "y");
}

TEST_CASE("DB — a bound parameter is not interpreted as SQL (injection-safe)", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, name TEXT)");
    db->exec("INSERT INTO t VALUES (1, 'real')");
    // classic injection attempt passed as a value must match nothing, not drop the table
    auto rows = db->query_params("SELECT * FROM t WHERE name = ?",
                                 Params{"'; DROP TABLE t; --"});
    REQUIRE(rows.empty());
    // table still intact
    auto all = db->query("SELECT * FROM t");
    REQUIRE(all.size() == 1);
}

// ── error paths ───────────────────────────────────────────────────────────────

TEST_CASE("DB — malformed SQL throws SQLiteException", "[sqlite]") {
    auto db = DB::open(":memory:");
    REQUIRE_THROWS_AS(db->exec("THIS IS NOT SQL"), SQLiteException);
}

TEST_CASE("DB — a query with bad SQL throws SQLiteException", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER)");
    REQUIRE_THROWS_AS(db->query("SELECT nope FROM t"), SQLiteException);
}

TEST_CASE("DB — a UNIQUE constraint violation throws SQLiteException", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT UNIQUE)");
    db->exec_params("INSERT INTO t VALUES (?, ?)", Params{"1", "dup"});
    REQUIRE_THROWS_AS(
        db->exec_params("INSERT INTO t VALUES (?, ?)", Params{"2", "dup"}),
        SQLiteException);
}

// ── DBRow accessors ───────────────────────────────────────────────────────────

TEST_CASE("DBRow — text returns the value; a missing column is nullopt", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, name TEXT)");
    db->exec("INSERT INTO t VALUES (1, 'present')");
    auto row = db->queryOne("SELECT id, name FROM t");
    REQUIRE(row->text("name").value() == "present");
    REQUIRE_FALSE(row->text("does_not_exist").has_value());
}

// this test pinned NULL reading as "" through text: (while int:
// answered nil for the same column). A NULL is now nil through every accessor — what the
// accessors' documentation says, and what Yeet.Database.MySQL does.
TEST_CASE("DBRow — a NULL column reads as nil through every accessor", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, val TEXT)");
    db->exec("INSERT INTO t (id) VALUES (5)");   // val is NULL
    auto row = db->queryOne("SELECT id, val FROM t");
    REQUIRE(row != nullptr);
    REQUIRE_FALSE(row->text("val").has_value());
    REQUIRE_FALSE(row->get_int("val").has_value());
    REQUIRE_FALSE(row->get_float("val").has_value());
    REQUIRE_FALSE(row->get_bool("val").has_value());
    // the column is still listed, and an empty string is still an empty string
    REQUIRE(row->columnNames() == std::vector<std::string>({"id", "val"}));
    db->exec("INSERT INTO t (id, val) VALUES (6, '')");
    auto empty = db->queryOne("SELECT val FROM t WHERE id = 6");
    REQUIRE(empty->text("val").has_value());
    REQUIRE(empty->text("val").value() == "");
}

TEST_CASE("DBRow — get_int/get_float/get_bool parse and reject", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (i INTEGER, f REAL, b TEXT, s TEXT)");
    db->exec("INSERT INTO t VALUES (42, 3.5, '1', 'notanumber')");
    auto row = db->queryOne("SELECT i, f, b, s FROM t");

    REQUIRE(row->get_int("i").value() == 42);
    REQUIRE(row->get_float("f").value() == Catch::Approx(3.5));
    REQUIRE(row->get_bool("b").value() == true);

    // a non-numeric string parses to nullopt for int and float
    REQUIRE_FALSE(row->get_int("s").has_value());
    REQUIRE_FALSE(row->get_float("s").has_value());
    // a non-boolean string is nullopt for bool
    REQUIRE_FALSE(row->get_bool("s").has_value());
}

TEST_CASE("DBRow — get_bool recognises the accepted spellings", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (v TEXT)");
    db->exec("INSERT INTO t VALUES ('true'), ('false'), ('1'), ('0')");
    auto rows = db->query("SELECT v FROM t");
    REQUIRE(rows.size() == 4);
    REQUIRE(rows[0]->get_bool("v").value() == true);
    REQUIRE(rows[1]->get_bool("v").value() == false);
    REQUIRE(rows[2]->get_bool("v").value() == true);
    REQUIRE(rows[3]->get_bool("v").value() == false);
}

TEST_CASE("DBRow — columnNames lists the selected columns in order", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (a INTEGER, b INTEGER, c INTEGER)");
    db->exec("INSERT INTO t VALUES (1, 2, 3)");
    auto row = db->queryOne("SELECT a, b, c FROM t");
    REQUIRE(row->columnNames() == std::vector<std::string>{"a", "b", "c"});
}

// ── transactions / scale ──────────────────────────────────────────────────────

TEST_CASE("DB — a 500-row transaction commits and COUNT matches", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE big (id INTEGER, v TEXT)");
    db->exec("BEGIN");
    for (int i = 0; i < 500; ++i) {
        db->exec_params("INSERT INTO big VALUES (?, ?)",
                        Params{std::to_string(i), "row"});
    }
    db->exec("COMMIT");
    auto cnt = db->queryOne("SELECT COUNT(*) AS c FROM big");
    REQUIRE(cnt->get_int("c").value() == 500);
}

// ── close ─────────────────────────────────────────────────────────────────────

TEST_CASE("DB — close is idempotent (double close is safe)", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER)");
    REQUIRE_NOTHROW(db->close());
    REQUIRE_NOTHROW(db->close());   // second close is a guarded no-op
}

TEST_CASE("DB — every operation on a closed handle throws SQLiteException (C1)", "[sqlite]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER)");
    db->exec("INSERT INTO t VALUES (1)");
    db->close();
    // C1: this used to throw std::logic_error (a std::string built from the null
    // error message sqlite3_exec(nullptr, …) leaves), which Yeet's try/catch
    // never sees (it catches Yeet::Core::Exception only), so a use after close
    // aborted the program. Every operation now checks the handle first and
    // throws a SQLiteException that says so.
    REQUIRE_THROWS_AS(db->exec("INSERT INTO t VALUES (2)"), SQLiteException);
    REQUIRE_THROWS_AS(db->exec_params("INSERT INTO t VALUES (?)", Params{"2"}), SQLiteException);
    REQUIRE_THROWS_AS(db->query("SELECT * FROM t"), SQLiteException);
    REQUIRE_THROWS_AS(db->query_params("SELECT * FROM t WHERE id = ?", Params{"1"}), SQLiteException);
    REQUIRE_THROWS_AS(db->queryOne("SELECT * FROM t"), SQLiteException);
    REQUIRE_THROWS_AS(db->queryOne_params("SELECT * FROM t WHERE id = ?", Params{"1"}), SQLiteException);
    REQUIRE_THROWS_AS(db->lastInsertId(), SQLiteException);
    try {
        db->exec("SELECT 1");
        FAIL("expected a SQLiteException");
    } catch (const SQLiteException& e) {
        REQUIRE(e.message.find("closed") != std::string::npos);
    }
    REQUIRE_NOTHROW(db->close());   // still idempotent
}

// ── #12a: value-typed parameter binding ────────────────────────────────────────
// exec:valueParams: / query:valueParams: bind each parameter by its Yeet value type,
// so a number stores and compares as a number (not text) and nil stores as SQL NULL.
using VParams = std::vector<::Yeet::Core::Value>;

TEST_CASE("DB — valueParams bind Int/Float as numbers and nil as NULL", "[sqlite][valueparams]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER, amt REAL, note TEXT)");
    db->exec_value_params("INSERT INTO t (id, amt, note) VALUES (?, ?, ?)",
                          VParams{ Value::from((int64_t)42), Value::from(3.5), Value() });
    auto rows = db->query_value_params(
        "SELECT typeof(id) AS tid, typeof(amt) AS tamt, typeof(note) AS tnote FROM t WHERE id = ?",
        VParams{ Value::from((int64_t)42) });
    REQUIRE(rows.size() == 1);                      // Int param matched the INTEGER column
    REQUIRE(rows[0]->text("tid").value_or("")   == "integer");
    REQUIRE(rows[0]->text("tamt").value_or("")  == "real");
    REQUIRE(rows[0]->text("tnote").value_or("") == "null");
}

TEST_CASE("DB — text valueParams still bind as TEXT", "[sqlite][valueparams]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (v)");
    db->exec_value_params("INSERT INTO t VALUES (?)", VParams{ Value::from(::std::string("hi")) });
    auto r = db->queryOne_value_params("SELECT typeof(v) AS tv, v FROM t WHERE v = ?",
                                       VParams{ Value::from(::std::string("hi")) });
    REQUIRE(r);
    REQUIRE(r->text("tv").value_or("") == "text");
    REQUIRE(r->text("v").value_or("")  == "hi");
}

TEST_CASE("DB — valueParams reject a non-scalar value", "[sqlite][valueparams]") {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (v)");
    // An object Value is not a SQL scalar; binding it must raise, not miscompile.
    auto obj = ::std::make_shared<DBRow>();
    REQUIRE_THROWS_AS(db->exec_value_params("INSERT INTO t VALUES (?)",
                      VParams{ Value::object(obj) }), SQLiteException);
}
