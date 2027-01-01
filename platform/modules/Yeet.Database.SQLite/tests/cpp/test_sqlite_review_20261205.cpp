// Review of Yeet.Database.SQLite (L-1 … L-4). Each L-test failed before its fix.
#include <catch2/catch_all.hpp>
#include "yeet_database_sqlite.h"
#include <string>
#include <vector>

using namespace ::Yeet::Database::SQLite;
using V = ::Yeet::Core::Value;

static ::std::shared_ptr<DB> fresh() {
    auto db = DB::open(":memory:");
    db->exec("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, score REAL)");
    return db;
}

TEST_CASE("L-1: NULL is nil, an empty string is an empty string", "[sqlite][review]") {
    auto db = fresh();
    db->exec("INSERT INTO t (id, name) VALUES (1, NULL), (2, '')");
    auto null = db->queryOne("SELECT name, score FROM t WHERE id = 1");
    auto empty = db->queryOne("SELECT name FROM t WHERE id = 2");
    REQUIRE_FALSE(null->text("name").has_value());
    REQUIRE_FALSE(null->get_float("score").has_value());
    REQUIRE(null->columnNames().size() == 2);
    REQUIRE(empty->text("name").value() == "");
}

TEST_CASE("L-2: too few parameters is an error, not a NULL", "[sqlite][review]") {
    auto db = fresh();
    db->exec("INSERT INTO t (id, name) VALUES (1, 'a')");
    REQUIRE_THROWS_AS(db->query_params("SELECT * FROM t WHERE id = ?", {}), SQLiteException);
    REQUIRE_THROWS_AS(db->exec_params("INSERT INTO t (id, name) VALUES (?, ?)", { "2" }), SQLiteException);
    REQUIRE_THROWS_AS(db->exec_value_params("INSERT INTO t (id, name) VALUES (?, ?)", { V((int64_t)2) }), SQLiteException);
    REQUIRE_THROWS_AS(db->query_value_params("SELECT * FROM t WHERE id = ? AND name = ?", { V((int64_t)1) }), SQLiteException);
    REQUIRE_THROWS_AS(db->query_params("SELECT * FROM t", { "extra" }), SQLiteException);
    REQUIRE(db->query("SELECT * FROM t").size() == 1);                       // nothing was inserted
    ::std::string what;
    try { db->query_params("SELECT * FROM t WHERE id = ?", {}); } catch (const SQLiteException& e) { what = e.what(); }
    REQUIRE(what.find("expects 1, got 0") != ::std::string::npos);
    REQUIRE(db->query_params("SELECT * FROM t WHERE id = ?", { "1" }).size() == 1);
}

TEST_CASE("L-3: int:/float: take the whole value or answer nil", "[sqlite][review]") {
    auto db = fresh();
    db->exec("INSERT INTO t (id, name, score) VALUES (1, '12abc', 1.9), (2, '42', 3.0), (3, '1.5x', NULL)");
    auto a = db->queryOne("SELECT name, score FROM t WHERE id = 1");
    REQUIRE_FALSE(a->get_int("name").has_value());        // was 12
    REQUIRE_FALSE(a->get_int("score").has_value());       // was 1
    REQUIRE(a->get_float("score").value() == 1.9);
    auto b = db->queryOne("SELECT name FROM t WHERE id = 2");
    REQUIRE(b->get_int("name").value() == 42);
    REQUIRE(b->get_float("name").value() == 42.0);
    auto c = db->queryOne("SELECT name FROM t WHERE id = 3");
    REQUIRE_FALSE(c->get_float("name").has_value());      // was 1.5
}

TEST_CASE("L-4: a NUL in the path or in a script is refused", "[sqlite][review]") {
    REQUIRE_THROWS_AS(DB::open(::std::string(":memory:\0x", 10)), SQLiteException);
    auto db = fresh();
    REQUIRE_THROWS_AS(db->exec(::std::string("INSERT INTO t (id) VALUES (1);\0INSERT INTO t (id) VALUES (2);", 61)), SQLiteException);
    REQUIRE(db->query("SELECT * FROM t").empty());
    REQUIRE_THROWS_AS(db->query(""), SQLiteException);
    REQUIRE_THROWS_AS(db->query("-- only a comment"), SQLiteException);
}

// Not a finding: this passed before the review too. It guards the code the four entry
// points now share — a failure on a later row of a RETURNING statement is reported and
// the statement leaves nothing behind.
TEST_CASE("exec:params: reports a failure on a later row of a RETURNING statement", "[sqlite][review]") {
    auto db = fresh();
    db->exec("CREATE TABLE c (id INTEGER PRIMARY KEY, v INTEGER CHECK (v < 3))");
    db->exec("INSERT INTO c VALUES (1, 0), (2, 0), (3, 0)");
    REQUIRE_THROWS_AS(db->exec_params("UPDATE c SET v = id WHERE id >= ? RETURNING id", { "1" }), SQLiteException);
    REQUIRE(db->queryOne("SELECT sum(v) AS s FROM c")->get_int("s").value() == 0);
}


// Owner's decision : nil is the default for NULL; one connection can ask for the
// earlier "" through text:.
TEST_CASE("L-1: setNullAsEmptyText: brings back \"\" for NULL on that connection only", "[sqlite][review]") {
    auto db = fresh();
    db->exec("INSERT INTO t (id, name, score) VALUES (1, NULL, NULL)");
    REQUIRE_FALSE(db->queryOne("SELECT name FROM t")->text("name").has_value());      // default: nil
    db->setNullAsEmptyText(true);
    auto row = db->queryOne("SELECT name, score FROM t");
    REQUIRE(row->text("name").value() == "");
    REQUIRE_FALSE(row->get_int("name").has_value());
    REQUIRE_FALSE(row->get_float("score").has_value());
    REQUIRE(db->query_params("SELECT name FROM t WHERE id = ?", { "1" })[0]->text("name").value() == "");
    REQUIRE(db->query_value_params("SELECT name FROM t WHERE id = ?", { V((int64_t)1) })[0]->text("name").value() == "");
    db->setNullAsEmptyText(false);
    REQUIRE_FALSE(db->queryOne("SELECT name FROM t")->text("name").has_value());
    auto other = fresh();                                                               // another connection: unaffected
    other->exec("INSERT INTO t (id) VALUES (1)");
    REQUIRE_FALSE(other->queryOne("SELECT name FROM t")->text("name").has_value());
}
