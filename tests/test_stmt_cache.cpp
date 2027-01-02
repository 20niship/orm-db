// prepared statement の再利用。引数のある文だけが対象。
#include "test_util.hpp"

namespace {

std::int64_t number(const orm::Value& v) {
  return std::get<std::int64_t>(v);
}

void setup(orm::Db& db) {
  test::drop_tables(db, {"stmt_cache"});
  db.query("CREATE TABLE stmt_cache (id INTEGER PRIMARY KEY, n INTEGER)");
  db.query("INSERT INTO stmt_cache VALUES (?, ?)", 1, 10);
}

} // namespace

TEST_CASE("prepared statement: 容量を超えて追い出しても、無効にしても、結果は同じ") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      for(const std::size_t capacity : {2, 0, 64}) {
        db.set_statement_cache(capacity);
        for(int round = 0; round < 3; ++round)
          for(int i = 0; i < 5; ++i) {
            const auto r = db.query(orm::unsafe_sql("SELECT n + " + std::to_string(i) + " FROM stmt_cache WHERE id = ?"), 1);
            REQUIRE(r.rows.size() == 1);
            CHECK(number(r.rows[0][0]) == 10 + i);
          }
      }
    }
  }
}

TEST_CASE("prepared statement: 失敗した文の後も同じ SQL を実行できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      const orm::Sql insert = "INSERT INTO stmt_cache VALUES (?, ?)";
      CHECK_THROWS_AS(db.query(insert, 1, 11), orm::UniqueViolation);
      CHECK(db.query(insert, 2, 20).affected == 1);
      CHECK_THROWS_AS(db.query(insert, 2, 21), orm::UniqueViolation);
      CHECK(db.query(insert, 3, 30).affected == 1);
      CHECK_THROWS_AS(db.query(insert, 4), orm::Error); // 引数の数が違う
      CHECK(db.query(insert, 4, 40).affected == 1);
    }
  }
}

TEST_CASE("prepared statement: 列を増やした後は、新しい列も返る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      const orm::Sql select = "SELECT * FROM stmt_cache WHERE id = ?";
      CHECK(db.query(select, 1).columns.size() == 2);
      db.query("ALTER TABLE stmt_cache ADD COLUMN extra INTEGER");
      const auto r = db.query(select, 1);
      REQUIRE(r.columns.size() == 3);
      REQUIRE(r.rows.size() == 1);
      CHECK(r.rows[0].size() == 3);
    }
  }
}

TEST_CASE("prepared statement: rollback の後と、server 側で解放した後も実行できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      const orm::Sql select = "SELECT n FROM stmt_cache WHERE id = ?";
      CHECK_THROWS(db.transaction([&] {
        CHECK(db.query(select, 1).rows.size() == 1);
        throw orm::Error("rollback");
      }));
      CHECK(db.query(select, 1).rows.size() == 1);
      if(db.dialect() == orm::Dialect::postgres) {
        db.query("DEALLOCATE ALL");
        CHECK(db.query(select, 1).rows.size() == 1);
        db.query("DISCARD ALL");
        CHECK(db.query(select, 1).rows.size() == 1);
        CHECK(number(db.query("SELECT count(*) FROM pg_prepared_statements WHERE name LIKE 'orm\\_s%'").rows[0][0]) == 1);
        // DO の中の解放は command tag に出ないので、26000 を受けてやり直す。
        db.query("DO $$ BEGIN EXECUTE 'DEALLOCATE ALL'; END $$");
        CHECK(db.query(select, 1).rows.size() == 1);
      }
    }
  }
}

#ifdef ORM_WITH_POSTGRES
TEST_CASE("prepared statement: PostgreSQL では引数のある文だけを、容量まで server に残す") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  setup(db);
  const auto count = [&] { return number(db.query("SELECT count(*) FROM pg_prepared_statements").rows[0][0]); };
  db.set_statement_cache(2);
  CHECK(count() == 0);
  for(int i = 0; i < 5; ++i) db.query(orm::unsafe_sql("SELECT n + " + std::to_string(i) + " FROM stmt_cache WHERE id = ?"), 1);
  CHECK(count() == 2);
  db.set_statement_cache(0);
  CHECK(count() == 0);
}
#endif
